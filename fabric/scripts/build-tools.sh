#!/usr/bin/env bash
# Usage: scripts/build-tools.sh [classic] [pq] [pq-agg] [pq-agg-reg]   (default: all four)
# Run after scripts/build.sh, which clones each variant into src/fabric-<variant>.
# Builds:
#   bin/<variant>/bench-driver  the load driver, compiled against that variant's Fabric
#                               source, so it signs as that variant's clients do
#   bin/bench-chaincode         the chaincode, run as a service (the same for every variant)
#   bin/ccaas_builder/bin/      Fabric's chaincode-as-a-service builder, for native peers
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD

variants=("$@")
[[ ${#variants[@]} -gt 0 ]] || variants=(classic pq pq-agg pq-agg-reg)
for variant in "${variants[@]}"; do
    if [[ ! $variant =~ ^(classic|pq|pq-agg|pq-agg-reg)$ ]]; then
        echo "unknown variant $variant: use classic, pq, pq-agg or pq-agg-reg" >&2
        exit 1
    fi
    if [[ ! -f src/fabric-$variant/go.mod ]]; then
        echo "src/fabric-$variant is missing: run scripts/build.sh $variant first" >&2
        exit 1
    fi
done
missing=()
for tool in go gcc pkg-config python3; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if [[ ${#missing[@]} -gt 0 ]]; then
    echo "missing ${missing[*]}" >&2
    exit 1
fi
export GOWORK=off GOFLAGS="-mod=mod${GOFLAGS:+ $GOFLAGS}"

echo "building bin/bench-chaincode" >&2
(cd chaincode && CGO_ENABLED=0 go build -o "$root/bin/bench-chaincode" .)

echo "building bin/ccaas_builder from src/fabric-${variants[0]}" >&2
(cd "src/fabric-${variants[0]}/ccaas_builder" &&
    CGO_ENABLED=0 go build -o "$root/bin/ccaas_builder/bin/" ./cmd/detect ./cmd/build ./cmd/release)

# The driver module replaces github.com/hyperledger/fabric with the variant's
# source. Replaces in a dependency's go.mod don't apply to the main module, so
# the variant's own (its fabric-lib-go and fabric-protos-go-apiv2 forks) are copied.
replaces() {
    go mod edit -json "$1" | python3 -c '
import json, sys
for r in json.load(sys.stdin).get("Replace") or []:
    side = lambda m: m["Path"] + ("@" + m["Version"] if m.get("Version") else "")
    print(side(r["Old"]) + "=" + side(r["New"]))'
}

for variant in "${variants[@]}"; do
    src=$root/src/fabric-$variant
    work=build/driver-$variant
    echo "building bin/$variant/bench-driver" >&2
    rm -rf "$work"
    mkdir -p "$work" "bin/$variant"
    cp driver/main.go driver/go.mod "$work/"
    (
        cd "$work"
        go mod edit -replace "github.com/hyperledger/fabric=$src"
        replaces "$src/go.mod" | while read -r replace; do
            go mod edit -replace "$replace"
        done
        go mod tidy
        if [[ $variant == classic ]]; then
            CGO_ENABLED=0 go build -o "$root/bin/$variant/bench-driver" .
        else
            # Falcon comes from the liboqs that scripts/build.sh built for this variant.
            CGO_ENABLED=1 PKG_CONFIG_PATH="$src/build/liboqs/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" \
                go build -tags liboqs -o "$root/bin/$variant/bench-driver" .
        fi
    )
done
