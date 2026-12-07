#!/usr/bin/env bash
set -euo pipefail

repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
deps_dir="$repo_dir/.deps"
liboqs_version=0.15.0
liboqs_checksum=3983f7cd1247f37fb76a040e6fd684894d44a84cecdcfbdb90559b3216684b5c
go_version=1.26.4

fail() {
    printf 'setup: %s\n' "$*" >&2
    exit 1
}

as_root() {
    if (( EUID == 0 )); then
        "$@"
    else
        sudo "$@"
    fi
}

install_build_tools() {
    local tool
    local missing=0
    for tool in cc cmake curl make pkg-config tar; do
        if ! command -v "$tool" >/dev/null; then
            missing=1
            break
        fi
    done
    if (( !missing )); then
        return
    fi

    case "$(uname -s)" in
        Linux)
            if command -v apt-get >/dev/null; then
                as_root apt-get update
                as_root apt-get install -y build-essential ca-certificates cmake curl pkg-config tar gzip
            elif command -v dnf >/dev/null; then
                as_root dnf install -y ca-certificates gcc glibc-devel cmake curl make pkgconf-pkg-config tar gzip
            else
                fail "install a C compiler, CMake, curl, Make, pkg-config, and tar with your package manager"
            fi
            ;;
        Darwin)
            xcode-select -p >/dev/null 2>&1 || fail "run xcode-select --install to install Apple's C compiler"
            command -v brew >/dev/null || fail "install CMake and pkg-config (for example with Homebrew)"
            brew install cmake pkgconf
            ;;
        *)
            fail "install a C compiler, CMake, curl, Make, pkg-config, and tar with your package manager"
            ;;
    esac
}

verify_archive() {
    local archive=$1 expected=$2 actual
    if command -v sha256sum >/dev/null; then
        actual=$(sha256sum < "$archive")
    else
        actual=$(shasum -a 256 < "$archive")
    fi
    [[ ${actual%% *} == "$expected" ]] || fail "SHA-256 mismatch for $archive"
}

download() {
    curl --fail --silent --show-error --location --retry 3 --output "$2" "$1"
}

select_go() {
    local installed_version go_os go_arch checksum archive
    local bootstrap="$deps_dir/go-$go_version"
    if command -v go >/dev/null; then
        installed_version=$(GOTOOLCHAIN=local go env GOVERSION)
        if [[ $installed_version =~ ^go([0-9]+)\.([0-9]+) ]] &&
            (( BASH_REMATCH[1] > 1 || (BASH_REMATCH[1] == 1 && BASH_REMATCH[2] >= 25) )); then
            go_command=$(command -v go)
            return
        fi
    fi

    go_command="$bootstrap/bin/go"
    if [[ -x $go_command ]]; then
        return
    fi
    case "$(uname -s)/$(uname -m)" in
        Linux/x86_64)
            go_os=linux go_arch=amd64
            checksum=1153d3d50e0ac764b447adfe05c2bcf08e889d42a02e0fe0259bd47f6733ad7f
            ;;
        Linux/aarch64|Linux/arm64)
            go_os=linux go_arch=arm64
            checksum=ef758ae7c6cf9267c9c0ef080b8965f453d89ab2d25d9eb22de4405925238768
            ;;
        Darwin/x86_64)
            go_os=darwin go_arch=amd64
            checksum=05dc9b5f9997744520aaebb3d5deaa7c755371aebbfb7f97c2511a9f3367538d
            ;;
        Darwin/arm64)
            go_os=darwin go_arch=arm64
            checksum=b62ad2b6d7d2464f12a5bcad7ff47f19d08325773b5efd21610e445a05a9bf53
            ;;
        *)
            fail "install Go 1.25 or newer for this platform"
            ;;
    esac

    archive="go$go_version.$go_os-$go_arch.tar.gz"
    printf 'Installing Go %s locally.\n' "$go_version" >&2
    download "https://go.dev/dl/$archive" "$work_dir/$archive"
    verify_archive "$work_dir/$archive" "$checksum"
    tar -xzf "$work_dir/$archive" -C "$lock_dir"
    mv "$lock_dir/go" "$bootstrap"
}

build_liboqs() {
    local archive=${LIBOQS_ARCHIVE:-"$work_dir/liboqs.tar.gz"}
    local prefix="$deps_dir/liboqs-$liboqs_version"
    local variants='SIG_falcon_512;SIG_falcon_1024;SIG_falcon_padded_512;SIG_falcon_padded_1024'
    if [[ -f $prefix/.complete && -f $prefix/lib/pkgconfig/liboqs.pc && -f $prefix/lib/liboqs.a ]]; then
        return
    fi

    if [[ -z ${LIBOQS_ARCHIVE:-} ]]; then
        printf 'Downloading liboqs %s.\n' "$liboqs_version" >&2
        download "https://codeload.github.com/open-quantum-safe/liboqs/tar.gz/refs/tags/$liboqs_version" "$archive"
    fi
    verify_archive "$archive" "$liboqs_checksum"
    tar -xzf "$archive" -C "$work_dir"

    cmake -S "$work_dir/liboqs-$liboqs_version" -B "$work_dir/build" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DBUILD_SHARED_LIBS=OFF -DOQS_USE_OPENSSL=OFF -DOQS_DIST_BUILD=ON \
        -DOQS_BUILD_ONLY_LIB=ON "-DOQS_MINIMAL_BUILD=$variants"
    cmake --build "$work_dir/build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
    cmake --install "$work_dir/build"
    touch "$prefix/.complete"
}

mkdir -p "$deps_dir"
lock_dir="$deps_dir/setup.lock"
mkdir "$lock_dir" 2>/dev/null || fail "setup is already running (lock directory $lock_dir)"
work_dir=
cleanup() {
    if [[ -n $work_dir ]]; then
        rm -rf -- "$work_dir"
    fi
    rm -rf -- "$lock_dir"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

install_build_tools
work_dir=$(mktemp -d "${TMPDIR:-/tmp}/pq-sig-bench.XXXXXXXX")
select_go
build_liboqs

cd "$repo_dir"
# Use the installed file's location so pkg-config also escapes spaces in the checkout path.
pc_dir="$deps_dir/liboqs-$liboqs_version/lib/pkgconfig"
sed '1s|^prefix=.*|prefix=${pcfiledir}/../..|' "$pc_dir/liboqs.pc" > "$pc_dir/liboqs.pc.tmp"
mv -f -- "$pc_dir/liboqs.pc.tmp" "$pc_dir/liboqs.pc"

# Resolve liboqs through its local pkg-config file, even if another version is installed.
export PKG_CONFIG_PATH="$pc_dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export CGO_ENABLED=1 GOTOOLCHAIN=local GOWORK=off
export GOCACHE="${GOCACHE:-$deps_dir/go-build}"
"$go_command" build -buildvcs=false -mod=readonly -o "$lock_dir/pq-sig-bench" .
mv -f -- "$lock_dir/pq-sig-bench" "$deps_dir/pq-sig-bench"
printf 'Built %s\n' "$deps_dir/pq-sig-bench" >&2
