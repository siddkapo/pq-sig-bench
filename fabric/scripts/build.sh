#!/usr/bin/env bash
# Usage: scripts/build.sh [classic] [pq] [pq-agg] [pq-agg-reg]   (default: all four, in this order)
# Builds each variant's native binaries into bin/<variant>/ and its images as
# fabric-bench/fabric-{peer,orderer}:<variant>. IMAGES=0 skips the images, for
# hosts without Docker such as CHPC.
set -euo pipefail
if [[ -d ${FABRIC_REPO:-} ]]; then
    FABRIC_REPO=$(realpath "$FABRIC_REPO")  # a local clone; git would resolve it from the clone
fi
cd "$(dirname "$0")/.."
. ./versions.env

variants=("$@")
[[ ${#variants[@]} -gt 0 ]] || variants=(classic pq pq-agg pq-agg-reg)
for variant in "${variants[@]}"; do
    if [[ ! $variant =~ ^(classic|pq|pq-agg|pq-agg-reg)$ ]]; then
        echo "unknown variant $variant: use classic, pq, pq-agg or pq-agg-reg" >&2
        exit 1
    fi
done
IMAGES=${IMAGES:-1}
tools=(git make go gcc cmake pkg-config curl unzip)
[[ $IMAGES == 0 ]] || tools+=(docker)
missing=()
for tool in "${tools[@]}"; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if [[ ${#missing[@]} -gt 0 ]]; then
    echo "missing ${missing[*]}; on Ubuntu: sudo apt install build-essential cmake pkg-config curl unzip git" >&2
    exit 1
fi

# build VARIANT COMMIT NATIVE_TARGET GO_TAGS
build() {
    local variant=$1 commit=$2 native=$3 tags=$4 src=src/fabric-$1
    mkdir -p "$src" "bin/$variant"
    git -C "$src" init --quiet          # shallow: the pinned commit only
    git -C "$src" fetch --quiet --depth 1 "$FABRIC_REPO" "$commit"
    git -C "$src" checkout --quiet --detach FETCH_HEAD
    rm -rf "$src/build/bin"             # make native skips binaries that exist
    make -C "$src" "$native"
    cp "$src"/build/bin/* "bin/$variant/"
    [[ $IMAGES != 0 ]] || return 0
    # Give DOCKER_NS to image builds only: make also links it into the binaries as the
    # namespace of the chaincode images, and the Dockerfiles build theirs without it.
    make -C "$src" -B peer-docker orderer-docker GO_TAGS="$tags" DOCKER_NS=fabric-bench
    for image in peer orderer; do
        docker tag "fabric-bench/fabric-$image" "fabric-bench/fabric-$image:$variant"
    done
}

for variant in "${variants[@]}"; do
    case $variant in
    classic)    build classic    "$FABRIC_CLASSIC"    native       "" ;;
    pq)         build pq         "$FABRIC_PQ"         native-pq    liboqs ;;
    pq-agg)     build pq-agg     "$FABRIC_PQ_AGG"     native-lazer "liboqs lazer" ;;
    pq-agg-reg) build pq-agg-reg "$FABRIC_PQ_AGG_REG" native-lazer "liboqs lazer" ;;
    esac
done
