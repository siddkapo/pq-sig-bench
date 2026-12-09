#!/usr/bin/env bash
#SBATCH --job-name=fabric-bench
#SBATCH --nodes=4
#SBATCH --exclusive
#SBATCH --time=04:00:00
#SBATCH --output=fabric-bench-%j.out
# Usage: sbatch [account, partition, constraint...] scripts/run.sh [variant...]
#        scripts/run.sh [variant...]                 (outside Slurm: everything on this host)
# Submit from the benchmarking folder, or set BENCH_ROOT to it.
#
# Runs the variants (default: all four, in random order), each on a fresh network:
# node 1 runs the orderer, nodes 2 and 3 a peer and the chaincode each, node 4 the
# driver. Results go to results/<job>/<variant>/; see README.md.
set -euo pipefail

if [[ -n ${BENCH_ROOT:-} ]]; then
    ROOT=$BENCH_ROOT
elif [[ -f $(dirname "$0")/../versions.env ]]; then
    ROOT=$(cd "$(dirname "$0")/.." && pwd)
else
    ROOT=$PWD # sbatch runs a copy of this script, from the submit folder
fi
[[ -f $ROOT/versions.env ]] || { echo "run from the benchmarking folder or set BENCH_ROOT" >&2; exit 1; }
ROOT=$(cd "$ROOT" && pwd)

# Settings; override any of them in the environment.
RATES=${RATES:-200,400,800,1200,1600,2000} # offered transactions per second, one step each
WARMUP=${WARMUP:-60s}                      # per step, before measuring
DURATION=${DURATION:-300s}                 # measured, per step
DRAIN=${DRAIN:-120s}                       # longest wait for outstanding transactions after a step
VALUE_BYTES=${VALUE_BYTES:-100}            # bytes written per transaction
CONNECTIONS=${CONNECTIONS:-8}              # driver's gRPC connections to the Gateway
BATCH_TIMEOUT=${BATCH_TIMEOUT:-0.5s}
MAX_MESSAGE_COUNT=${MAX_MESSAGE_COUNT:-200}
PREFERRED_MAX_BYTES=${PREFERRED_MAX_BYTES:-4 MB} # above 200 of the largest transactions, so blocks never fill by bytes
ABSOLUTE_MAX_BYTES=${ABSOLUTE_MAX_BYTES:-10 MB}
RESULTS=${RESULTS:-$ROOT/results}
CHANNEL=bench

variants=("$@")
[[ ${#variants[@]} -gt 0 ]] || variants=(classic pq pq-agg pq-agg-reg)
mapfile -t variants < <(shuf -e "${variants[@]}")

RUN_ID=${SLURM_JOB_ID:-local}-$(date +%Y%m%d-%H%M%S)
if [[ -n ${SLURM_JOB_ID:-} ]]; then
    MODE=slurm
    mapfile -t nodes < <(scontrol show hostnames "$SLURM_JOB_NODELIST")
    ((${#nodes[@]} >= 4)) || { echo "needs 4 nodes, got ${#nodes[@]}" >&2; exit 1; }
    ORDERER_HOST=${nodes[0]} PEER1_HOST=${nodes[1]} PEER2_HOST=${nodes[2]} CLIENT_HOST=${nodes[3]}
    DATA_ROOT=${DATA_ROOT:-/scratch/local/$USER/$SLURM_JOB_ID} # node-local disk on every node
else
    MODE=local
    ORDERER_HOST=localhost PEER1_HOST=localhost PEER2_HOST=localhost CLIENT_HOST=localhost
    DATA_ROOT=${DATA_ROOT:-$RESULTS/$RUN_ID/data}
fi

# shellcheck source=network.sh
. "$ROOT/scripts/network.sh"

for variant in "${variants[@]}"; do
    [[ $variant =~ ^(classic|pq|pq-agg|pq-agg-reg)$ ]] || die "unknown variant $variant"
    for file in "bin/$variant/peer" "bin/$variant/orderer" "bin/$variant/bench-driver" bin/bench-chaincode bin/ccaas_builder/bin/release; do
        [[ -x $ROOT/$file ]] || die "$file is missing: run scripts/build.sh and scripts/build-tools.sh"
    done
done
log "run $RUN_ID: ${variants[*]}; orderer $ORDERER_HOST, peers $PEER1_HOST and $PEER2_HOST, driver $CLIENT_HOST"

# run_variant: one variant on a fresh network. Runs in a subshell, whose exit
# tears its network down, so a failure moves on to the next variant.
run_variant() {
    trap network_down EXIT
    trap 'exit 143' TERM INT
    BIN=$ROOT/bin/$variant
    SRC=$ROOT/src/fabric-$variant
    OUT=$RESULTS/$RUN_ID/$variant
    NET=$OUT/network
    LOGS=$OUT/logs
    DATA=$DATA_ROOT/$variant
    mkdir -p "$NET" "$LOGS"
    cat >"$OUT/settings.env" <<EOF
VARIANT=$variant
RUN_ID=$RUN_ID
COMMIT=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown)
MODE=$MODE
ORDERER_HOST=$ORDERER_HOST
PEER1_HOST=$PEER1_HOST
PEER2_HOST=$PEER2_HOST
CLIENT_HOST=$CLIENT_HOST
CPU="$(awk -F': *' '/^model name/ {print $2; exit}' /proc/cpuinfo)"
RATES=$RATES
WARMUP=$WARMUP
DURATION=$DURATION
DRAIN=$DRAIN
VALUE_BYTES=$VALUE_BYTES
CONNECTIONS=$CONNECTIONS
BATCH_TIMEOUT=$BATCH_TIMEOUT
MAX_MESSAGE_COUNT=$MAX_MESSAGE_COUNT
PREFERRED_MAX_BYTES="$PREFERRED_MAX_BYTES"
ABSOLUTE_MAX_BYTES="$ABSOLUTE_MAX_BYTES"
ENDORSEMENT_POLICY="$ENDORSEMENT_POLICY"
EOF

    network_up
    local org1 user
    org1=$NET/organizations/peerOrganizations/org1.example.com
    user=$org1/users/User1@org1.example.com/msp
    log "$variant: driver on $CLIENT_HOST, rates $RATES tx/s; log: $LOGS/driver.log"
    if ! on "$CLIENT_HOST" "$BIN/bench-driver" -label "$variant" -peer "$PEER1_HOST:$PEER1_PORT" \
        -tls-ca "$(peer_tls_ca 1)" -msp-id Org1MSP -cert "$user/signcerts/User1@org1.example.com-cert.pem" \
        -key "$user/keystore/priv_sk" -channel "$CHANNEL" -chaincode bench -rates "$RATES" \
        -warmup "$WARMUP" -duration "$DURATION" -drain "$DRAIN" -value-bytes "$VALUE_BYTES" \
        -connections "$CONNECTIONS" -out "$OUT" >"$LOGS/driver.log" 2>&1; then
        tail -n 20 "$LOGS/driver.log" >&2
        die "$variant: driver failed"
    fi
    grep ' step [0-9]*: offered' "$LOGS/driver.log" >&2 || true
    save_metrics "$OUT"
}

for variant in "${variants[@]}"; do
    if (run_variant); then
        log "$variant: done; results in $RESULTS/$RUN_ID/$variant"
    else
        log "$variant: failed; see $RESULTS/$RUN_ID/$variant/logs; continuing"
    fi
    gzip -f "$RESULTS/$RUN_ID/$variant"/{transactions,tx_sizes}.csv 2>/dev/null || true
done
log "run $RUN_ID finished: python3 $ROOT/analysis/summarize.py $RESULTS/$RUN_ID"
