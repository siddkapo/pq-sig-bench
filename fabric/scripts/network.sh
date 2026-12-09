# Sourced by scripts/run.sh. Brings up and tears down one variant's network:
# one Raft orderer and two peer organizations with one peer each, running natively
# from bin/<variant>/, with the chaincode run as a service next to each peer.
#
# Expects from run.sh: ROOT, MODE (slurm or local), CHANNEL, the hosts
# ORDERER_HOST PEER1_HOST PEER2_HOST, the block settings, and per variant
# variant, BIN (bin/<variant>), SRC (src/fabric-<variant>), NET (generated
# crypto and config), LOGS and DATA (ledgers, on node-local disk).

ORDERER_PORT=7050 ORDERER_ADMIN_PORT=7053 ORDERER_OPS_PORT=9443
PEER1_PORT=7051 PEER1_CC_LISTEN_PORT=7052 PEER1_OPS_PORT=9444 CC1_PORT=9999
PEER2_PORT=9051 PEER2_CC_LISTEN_PORT=9052 PEER2_OPS_PORT=9445 CC2_PORT=9998
ENDORSEMENT_POLICY="AND('Org1MSP.peer','Org2MSP.peer')"
LOGGING=grpc=warning:info # Fabric's logs at info, gRPC's own at warning

PIDS=()

log() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*" >&2; }
die() { log "error: $*"; exit 1; }

# Under Slurm, every process runs as a job step on its node, sharing (--overlap)
# all of the node's CPUs, so cgroups don't confine a peer to the step's default CPU.
STEP=(srun --nodes=1 --ntasks=1 --cpus-per-task="${SLURM_CPUS_ON_NODE:-1}" --overlap)

# start NAME HOST COMMAND...: runs COMMAND on HOST in the background; output goes to $LOGS/NAME.log.
# The background command is srun itself (not a function or subshell), so that
# network_down's SIGTERM reaches srun, which forwards it to the process.
start() {
    local name=$1 host=$2
    shift 2
    if [[ $MODE == slurm ]]; then
        "${STEP[@]}" --nodelist="$host" --kill-on-bad-exit=0 "$@" >"$LOGS/$name.log" 2>&1 &
    else
        "$@" >"$LOGS/$name.log" 2>&1 &
    fi
    PIDS+=($!)
}

# on HOST COMMAND...: runs COMMAND on HOST and waits for it.
on() {
    local host=$1
    shift
    if [[ $MODE == slurm ]]; then
        "${STEP[@]}" --nodelist="$host" "$@"
    else
        "$@"
    fi
}

# admin COMMAND...: runs a peer CLI command, appending its output to $LOGS/admin.log.
admin() {
    if ! "$@" >>"$LOGS/admin.log" 2>&1; then
        tail -n 20 "$LOGS/admin.log" >&2
        die "failed: $*"
    fi
}

# wait_for_log FILE TEXT: waits up to a minute for TEXT to appear in FILE.
wait_for_log() {
    local second
    for second in $(seq 60); do
        grep -q -- "$2" "$1" 2>/dev/null && return 0
        sleep 1
    done
    die "no '$2' in $1 after a minute"
}

# retry COMMAND...: runs COMMAND until it succeeds, for up to a minute.
retry() {
    local attempt
    for attempt in $(seq 30); do
        "$@" >>"$LOGS/admin.log" 2>&1 && return 0
        sleep 2
    done
    tail -n 20 "$LOGS/admin.log" >&2
    die "gave up: $*"
}

org_dir() { echo "$NET/organizations/peerOrganizations/org$1.example.com"; }
orderer_dir() { echo "$NET/organizations/ordererOrganizations/example.com/orderers/orderer.example.com"; }
peer_host() { if [[ $1 == 1 ]]; then echo "$PEER1_HOST"; else echo "$PEER2_HOST"; fi; }
peer_port() { if [[ $1 == 1 ]]; then echo "$PEER1_PORT"; else echo "$PEER2_PORT"; fi; }
peer_tls_ca() { echo "$(org_dir "$1")/peers/peer0.org$1.example.com/tls/ca.crt"; }

# as_admin N COMMAND...: runs COMMAND with org N's admin, against org N's peer.
as_admin() {
    local n=$1
    shift
    env FABRIC_CFG_PATH="$NET/peercfg" FABRIC_LOGGING_SPEC="$LOGGING" CORE_PEER_TLS_ENABLED=true \
        CORE_PEER_LOCALMSPID="Org${n}MSP" CORE_PEER_MSPCONFIGPATH="$(org_dir "$n")/users/Admin@org$n.example.com/msp" \
        CORE_PEER_ADDRESS="$(peer_host "$n"):$(peer_port "$n")" CORE_PEER_TLS_ROOTCERT_FILE="$(peer_tls_ca "$n")" "$@"
}

# Flags for CLI commands that go to the orderer, and to both peers.
set_cli_flags() {
    ORDERER_FLAGS=(-o "$ORDERER_HOST:$ORDERER_PORT" --tls --cafile "$(orderer_dir)/tls/ca.crt")
    BOTH_PEERS=(--peerAddresses "$PEER1_HOST:$PEER1_PORT" --tlsRootCertFiles "$(peer_tls_ca 1)"
        --peerAddresses "$PEER2_HOST:$PEER2_PORT" --tlsRootCertFiles "$(peer_tls_ca 2)")
}

# Crypto material and channel configuration. Each node's hostname goes into its
# TLS certificate, so nodes reach each other by name.
generate() {
    mkdir -p "$NET/peercfg" "$NET/cc"
    local key=""
    [[ $variant == classic ]] || key=falcon-512 # enrollment keys; CA and TLS keys stay ECDSA
    # algorithm INDENT: the PublicKeyAlgorithm line, or nothing for classic
    algorithm() { [[ -z $key ]] || printf '%sPublicKeyAlgorithm: %s' "$1" "$key"; }
    admin_algorithm() { [[ -z $key ]] || printf '    Admin:\n      PublicKeyAlgorithm: %s' "$key"; }
    peer_org() {
        cat <<EOF
  - Name: Org$1
    Domain: org$1.example.com
    EnableNodeOUs: true
$(admin_algorithm)
    Specs:
      - Hostname: peer0
        SANS: [$2]
$(algorithm "        ")
    Users:
      Count: 1
$(algorithm "      ")
EOF
    }
    cat >"$NET/crypto-config.yaml" <<EOF
OrdererOrgs:
  - Name: Orderer
    Domain: example.com
    EnableNodeOUs: true
$(admin_algorithm)
    Specs:
      - Hostname: orderer
        SANS: [$ORDERER_HOST]
$(algorithm "        ")
PeerOrgs:
$(peer_org 1 "$PEER1_HOST")
$(peer_org 2 "$PEER2_HOST")
EOF
    admin "$BIN/cryptogen" generate --config="$NET/crypto-config.yaml" --output="$NET/organizations"

    local orgs=$NET/organizations orderer_tls
    orderer_tls=$(orderer_dir)/tls/server.crt
    app_org() {
        cat <<EOF
  - &Org$1
    Name: Org$1MSP
    ID: Org$1MSP
    MSPDir: $orgs/peerOrganizations/org$1.example.com/msp
    Policies:
      Readers: {Type: Signature, Rule: "OR('Org$1MSP.admin', 'Org$1MSP.peer', 'Org$1MSP.client')"}
      Writers: {Type: Signature, Rule: "OR('Org$1MSP.admin', 'Org$1MSP.client')"}
      Admins: {Type: Signature, Rule: "OR('Org$1MSP.admin')"}
      Endorsement: {Type: Signature, Rule: "OR('Org$1MSP.peer')"}
    AnchorPeers:
      - Host: $(peer_host "$1")
        Port: $(peer_port "$1")
EOF
    }
    cat >"$NET/configtx.yaml" <<EOF
Organizations:
  - &OrdererOrg
    Name: OrdererOrg
    ID: OrdererMSP
    MSPDir: $orgs/ordererOrganizations/example.com/msp
    Policies:
      Readers: {Type: Signature, Rule: "OR('OrdererMSP.member')"}
      Writers: {Type: Signature, Rule: "OR('OrdererMSP.member')"}
      Admins: {Type: Signature, Rule: "OR('OrdererMSP.admin')"}
    OrdererEndpoints:
      - $ORDERER_HOST:$ORDERER_PORT
$(app_org 1)
$(app_org 2)
Capabilities:
  Channel: &ChannelCapabilities
    V2_0: true
  Orderer: &OrdererCapabilities
    V2_0: true
  Application: &ApplicationCapabilities
    V2_5: true
Application: &ApplicationDefaults
  Organizations:
  Policies:
    Readers: {Type: ImplicitMeta, Rule: "ANY Readers"}
    Writers: {Type: ImplicitMeta, Rule: "ANY Writers"}
    Admins: {Type: ImplicitMeta, Rule: "MAJORITY Admins"}
    LifecycleEndorsement: {Type: ImplicitMeta, Rule: "MAJORITY Endorsement"}
    Endorsement: {Type: ImplicitMeta, Rule: "MAJORITY Endorsement"}
  Capabilities:
    <<: *ApplicationCapabilities
Orderer: &OrdererDefaults
  Addresses:
    - $ORDERER_HOST:$ORDERER_PORT
  BatchTimeout: $BATCH_TIMEOUT
  BatchSize:
    MaxMessageCount: $MAX_MESSAGE_COUNT
    AbsoluteMaxBytes: $ABSOLUTE_MAX_BYTES
    PreferredMaxBytes: $PREFERRED_MAX_BYTES
  Organizations:
  Policies:
    Readers: {Type: ImplicitMeta, Rule: "ANY Readers"}
    Writers: {Type: ImplicitMeta, Rule: "ANY Writers"}
    Admins: {Type: ImplicitMeta, Rule: "MAJORITY Admins"}
    BlockValidation: {Type: ImplicitMeta, Rule: "ANY Writers"}
Channel: &ChannelDefaults
  Policies:
    Readers: {Type: ImplicitMeta, Rule: "ANY Readers"}
    Writers: {Type: ImplicitMeta, Rule: "ANY Writers"}
    Admins: {Type: ImplicitMeta, Rule: "MAJORITY Admins"}
  Capabilities:
    <<: *ChannelCapabilities
Profiles:
  Bench:
    <<: *ChannelDefaults
    Orderer:
      <<: *OrdererDefaults
      OrdererType: etcdraft
      EtcdRaft:
        Consenters:
          - Host: $ORDERER_HOST
            Port: $ORDERER_PORT
            ClientTLSCert: $orderer_tls
            ServerTLSCert: $orderer_tls
      Organizations:
        - *OrdererOrg
      Capabilities: *OrdererCapabilities
    Application:
      <<: *ApplicationDefaults
      Organizations:
        - *Org1
        - *Org2
      Capabilities: *ApplicationCapabilities
EOF
    admin "$BIN/configtxgen" -configPath "$NET" -profile Bench -channelID "$CHANNEL" -outputBlock "$NET/$CHANNEL.block"

    # The variant's own core.yaml, with chaincode built by the chaincode-as-a-service
    # builder instead of Docker, which CHPC doesn't have.
    sed -e 's#^\( *endpoint:\) unix:///var/run/docker.sock#\1 ""#' \
        -e "s#path: /opt/hyperledger/ccaas_builder#path: $ROOT/bin/ccaas_builder#" \
        "$SRC/sampleconfig/core.yaml" >"$NET/peercfg/core.yaml"
    grep -q "path: $ROOT/bin/ccaas_builder" "$NET/peercfg/core.yaml" || die "core.yaml: no ccaas_builder path to replace"
    grep -q '^ *endpoint: ""' "$NET/peercfg/core.yaml" || die "core.yaml: no Docker endpoint to clear"
}

start_orderer() {
    local node
    node=$(orderer_dir)
    start orderer "$ORDERER_HOST" env FABRIC_CFG_PATH="$SRC/sampleconfig" FABRIC_LOGGING_SPEC="$LOGGING" \
        ORDERER_GENERAL_LISTENADDRESS=0.0.0.0 ORDERER_GENERAL_LISTENPORT="$ORDERER_PORT" \
        ORDERER_GENERAL_LOCALMSPID=OrdererMSP ORDERER_GENERAL_LOCALMSPDIR="$node/msp" \
        ORDERER_GENERAL_TLS_ENABLED=true ORDERER_GENERAL_TLS_PRIVATEKEY="$node/tls/server.key" \
        ORDERER_GENERAL_TLS_CERTIFICATE="$node/tls/server.crt" ORDERER_GENERAL_TLS_ROOTCAS="[$node/tls/ca.crt]" \
        ORDERER_GENERAL_CLUSTER_CLIENTCERTIFICATE="$node/tls/server.crt" \
        ORDERER_GENERAL_CLUSTER_CLIENTPRIVATEKEY="$node/tls/server.key" ORDERER_GENERAL_CLUSTER_ROOTCAS="[$node/tls/ca.crt]" \
        ORDERER_GENERAL_BOOTSTRAPMETHOD=none ORDERER_CHANNELPARTICIPATION_ENABLED=true \
        ORDERER_ADMIN_TLS_ENABLED=true ORDERER_ADMIN_TLS_CERTIFICATE="$node/tls/server.crt" \
        ORDERER_ADMIN_TLS_PRIVATEKEY="$node/tls/server.key" ORDERER_ADMIN_TLS_ROOTCAS="[$node/tls/ca.crt]" \
        ORDERER_ADMIN_TLS_CLIENTROOTCAS="[$node/tls/ca.crt]" ORDERER_ADMIN_LISTENADDRESS="0.0.0.0:$ORDERER_ADMIN_PORT" \
        ORDERER_OPERATIONS_LISTENADDRESS="0.0.0.0:$ORDERER_OPS_PORT" ORDERER_METRICS_PROVIDER=prometheus \
        ORDERER_FILELEDGER_LOCATION="$DATA/orderer/ledger" ORDERER_CONSENSUS_WALDIR="$DATA/orderer/wal" \
        ORDERER_CONSENSUS_SNAPDIR="$DATA/orderer/snapshot" "$BIN/orderer"
}

# start_peer N HOST PORT CHAINCODE_LISTEN_PORT OPERATIONS_PORT
start_peer() {
    local n=$1 host=$2 port=$3 cc_port=$4 ops_port=$5 node
    node=$(org_dir "$n")/peers/peer0.org$n.example.com
    start "peer$n" "$host" env FABRIC_CFG_PATH="$NET/peercfg" FABRIC_LOGGING_SPEC="$LOGGING" \
        CORE_PEER_ID="peer0.org$n.example.com" CORE_PEER_LOCALMSPID="Org${n}MSP" CORE_PEER_MSPCONFIGPATH="$node/msp" \
        CORE_PEER_TLS_ENABLED=true CORE_PEER_TLS_CERT_FILE="$node/tls/server.crt" \
        CORE_PEER_TLS_KEY_FILE="$node/tls/server.key" CORE_PEER_TLS_ROOTCERT_FILE="$node/tls/ca.crt" \
        CORE_PEER_ADDRESS="$host:$port" CORE_PEER_LISTENADDRESS="0.0.0.0:$port" \
        CORE_PEER_CHAINCODEADDRESS="$host:$cc_port" CORE_PEER_CHAINCODELISTENADDRESS="0.0.0.0:$cc_port" \
        CORE_PEER_GOSSIP_BOOTSTRAP="$host:$port" CORE_PEER_GOSSIP_EXTERNALENDPOINT="$host:$port" \
        CORE_PEER_FILESYSTEMPATH="$DATA/peer$n" CORE_LEDGER_SNAPSHOTS_ROOTDIR="$DATA/peer$n/snapshots" \
        CORE_PEER_LIMITS_CONCURRENCY_GATEWAYSERVICE=20000 \
        CORE_OPERATIONS_LISTENADDRESS="0.0.0.0:$ops_port" CORE_METRICS_PROVIDER=prometheus \
        CHAINCODE_AS_A_SERVICE_BUILDER_CONFIG="{\"peername\":\"peer0org$n\"}" "$BIN/peer" node start
}

join_channel() {
    local node
    node=$(orderer_dir)
    retry "$BIN/osnadmin" channel join --channelID "$CHANNEL" --config-block "$NET/$CHANNEL.block" \
        -o "$ORDERER_HOST:$ORDERER_ADMIN_PORT" --ca-file "$node/tls/ca.crt" \
        --client-cert "$node/tls/server.crt" --client-key "$node/tls/server.key"
    wait_for_log "$LOGS/orderer.log" "Raft leader changed" # the orderer accepts transactions once it leads
    retry as_admin 1 "$BIN/peer" channel join -b "$NET/$CHANNEL.block"
    retry as_admin 2 "$BIN/peer" channel join -b "$NET/$CHANNEL.block"
}

# pq-agg-reg only: each organization's admin registers its peer's signing identity,
# because that variant's validator accepts only registry references in endorsements.
# The orderer signs no endorsements, so with Raft it needs no entry.
register_identities() {
    local n
    for n in 1 2; do
        admin as_admin "$n" env PEER_BIN="$BIN/peer" "$SRC/scripts/register-identities.sh" "$CHANNEL" \
            "$(org_dir "$n")/peers/peer0.org$n.example.com/msp/signcerts/peer0.org$n.example.com-cert.pem" -- \
            "${ORDERER_FLAGS[@]}" "${BOTH_PEERS[@]}"
    done
}

# Each organization installs its own package, whose connection.json points its
# peer at the chaincode process on the peer's host. Both approve one definition.
deploy_chaincode() {
    local n host cc_port package id
    local -a ids
    for n in 1 2; do
        host=$(peer_host "$n")
        if [[ $n == 1 ]]; then cc_port=$CC1_PORT; else cc_port=$CC2_PORT; fi
        package=$NET/cc/org$n
        mkdir -p "$package"
        printf '{"address":"%s:%s","dial_timeout":"10s","tls_required":false}\n' "$host" "$cc_port" >"$package/connection.json"
        printf '{"type":"ccaas","label":"bench_org%s"}\n' "$n" >"$package/metadata.json"
        tar -C "$package" -czf "$package/code.tar.gz" connection.json
        tar -C "$package" -czf "$NET/cc/org$n.tgz" metadata.json code.tar.gz
        admin as_admin "$n" "$BIN/peer" lifecycle chaincode install "$NET/cc/org$n.tgz"
        id=$(as_admin "$n" "$BIN/peer" lifecycle chaincode calculatepackageid "$NET/cc/org$n.tgz" 2>>"$LOGS/admin.log")
        ids[n]=$id
        start "chaincode$n" "$host" env CHAINCODE_ID="$id" CHAINCODE_SERVER_ADDRESS="0.0.0.0:$cc_port" "$ROOT/bin/bench-chaincode"
    done
    for n in 1 2; do
        admin as_admin "$n" "$BIN/peer" lifecycle chaincode approveformyorg "${ORDERER_FLAGS[@]}" --channelID "$CHANNEL" \
            --name bench --version 1.0 --sequence 1 --package-id "${ids[n]}" --signature-policy "$ENDORSEMENT_POLICY"
    done
    admin as_admin 1 "$BIN/peer" lifecycle chaincode commit "${ORDERER_FLAGS[@]}" "${BOTH_PEERS[@]}" --channelID "$CHANNEL" \
        --name bench --version 1.0 --sequence 1 --signature-policy "$ENDORSEMENT_POLICY"
    # One transaction through the CLI, endorsed by both peers, before the driver starts.
    retry as_admin 1 "$BIN/peer" chaincode invoke "${ORDERER_FLAGS[@]}" "${BOTH_PEERS[@]}" -C "$CHANNEL" -n bench \
        -c '{"Args":["put","smoke-test","1"]}' --waitForEvent
}

# Waits until Org1's peer, the Gateway, can plan endorsements for the chaincode:
# its discovery needs gossip to have found Org2's peer through the anchor peers.
wait_for_endorsers() {
    local user
    user=$(org_dir 1)/users/User1@org1.example.com/msp
    retry "$BIN/discover" --peerTLSCA "$(peer_tls_ca 1)" --userKey "$user/keystore/priv_sk" \
        --userCert "$user/signcerts/User1@org1.example.com-cert.pem" --MSP Org1MSP \
        endorsers --channel "$CHANNEL" --chaincode bench --server "$PEER1_HOST:$PEER1_PORT"
}

network_up() {
    log "$variant: generating crypto material and channel configuration"
    generate
    set_cli_flags
    log "$variant: starting orderer on $ORDERER_HOST, peers on $PEER1_HOST and $PEER2_HOST"
    local host
    for host in $(printf '%s\n' "$ORDERER_HOST" "$PEER1_HOST" "$PEER2_HOST" | sort -u); do
        on "$host" mkdir -p "$DATA" || die "can't create $DATA on $host; set DATA_ROOT to a node-local folder"
    done
    start_orderer
    start_peer 1 "$PEER1_HOST" "$PEER1_PORT" "$PEER1_CC_LISTEN_PORT" "$PEER1_OPS_PORT"
    start_peer 2 "$PEER2_HOST" "$PEER2_PORT" "$PEER2_CC_LISTEN_PORT" "$PEER2_OPS_PORT"
    log "$variant: joining channel $CHANNEL"
    join_channel
    if [[ $variant == pq-agg-reg ]]; then
        log "$variant: registering peer identities"
        register_identities
    fi
    log "$variant: deploying chaincode"
    deploy_chaincode
    log "$variant: waiting for the Gateway to find both endorsers"
    wait_for_endorsers
}

# Saves each node's Prometheus metrics, if curl is available.
save_metrics() {
    command -v curl >/dev/null || return 0
    curl -fsS "http://$ORDERER_HOST:$ORDERER_OPS_PORT/metrics" >"$1/metrics-orderer.txt" 2>/dev/null || true
    curl -fsS "http://$PEER1_HOST:$PEER1_OPS_PORT/metrics" >"$1/metrics-peer1.txt" 2>/dev/null || true
    curl -fsS "http://$PEER2_HOST:$PEER2_OPS_PORT/metrics" >"$1/metrics-peer2.txt" 2>/dev/null || true
}

network_down() {
    if ((${#PIDS[@]})); then
        kill -TERM "${PIDS[@]}" 2>/dev/null || true
        wait "${PIDS[@]}" 2>/dev/null || true
        PIDS=()
    fi
    [[ -n ${DATA:-} ]] || return 0
    local host
    for host in $(printf '%s\n' "$ORDERER_HOST" "$PEER1_HOST" "$PEER2_HOST" | sort -u); do
        on "$host" rm -rf "$DATA" || true
    done
}
