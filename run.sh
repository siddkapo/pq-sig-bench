#!/usr/bin/env bash
set -euo pipefail

repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
executable="$repo_dir/.deps/pq-sig-bench"

if [[ ${1:-} =~ ^0*([0-9]+)$ ]]; then
    set -- "-iterations=${BASH_REMATCH[1]}" "${@:2}"
fi

for source in "$repo_dir"/setup.sh "$repo_dir"/go.mod "$repo_dir"/go.sum "$repo_dir"/*.go; do
    if [[ ! -x $executable || $source -nt $executable ]]; then
        "$repo_dir/setup.sh" >&2
        break
    fi
done

exec "$executable" "$@" > output.csv
