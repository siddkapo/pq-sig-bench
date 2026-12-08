#!/usr/bin/env bash
# Benchmark LaZer's Falcon-512 signature aggregation: run agg-falcon-bench in
# each mode for 1, 2, 4, ..., 2048 signatures, every signature with its own key
# pair and its own 256-byte message. README.md explains how to run it and what
# each result file holds.

# Bash reads a script as it runs it, so saving an edit to this file during a
# run would change the commands that run next. The braces make bash read the
# whole script before it starts, and the exit before the closing brace keeps it
# from reading further.
{
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: bench/run.sh [-i ITERATIONS] [-m MODES] [-c COUNTS] [-o DIR]

  -i ITERATIONS  timed aggregate + verify calls per point (default 10)
  -m MODES       comma-separated modes (default naive,agg_pub_salt,default)
  -c COUNTS      comma-separated signature counts (default 1,2,4,...,2048)
  -o DIR         directory that receives the run directory (default bench/results)
EOF
}

fail() {
    printf 'run.sh: %s\n' "$*" >&2
    exit 1
}

bench_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
lazer_dir=$(dirname -- "$bench_dir")

# Fixed for every run. "distinct" generates a key pair per signature; the
# benchmark gives every signature its own message with either key setting.
keys=distinct
message_bytes=256

iterations=10
modes=(naive agg_pub_salt default)
counts=(1 2 4 8 16 32 64 128 256 384 512 640 768 1024)
results_dir=$bench_dir/results

while getopts 'i:m:c:o:h' option; do
    case $option in
        i) iterations=$OPTARG ;;
        m) IFS=, read -r -a modes <<< "$OPTARG" ;;
        c) IFS=, read -r -a counts <<< "$OPTARG" ;;
        o) results_dir=$OPTARG ;;
        h) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
if (( OPTIND <= $# )); then
    usage >&2
    exit 2
fi

[[ $iterations =~ ^[1-9][0-9]*$ ]] || fail "ITERATIONS must be a positive integer, not '$iterations'"
(( ${#modes[@]} && ${#counts[@]} )) || fail "give at least one mode and one count"
for mode in "${modes[@]}"; do
    case $mode in
        naive | agg_pub_salt | default) ;;
        *) fail "unknown mode '$mode' (use naive, agg_pub_salt or default)" ;;
    esac
done
for count in "${counts[@]}"; do
    [[ $count =~ ^[1-9][0-9]*$ ]] || fail "COUNTS must be positive integers, not '$count'"
done

# make uses $CC, or cc when it is unset.
cc=${CC:-cc}
compiler=$("$cc" --version 2> /dev/null) || fail "cannot run the C compiler '$cc'"
compiler=${compiler%%$'\n'*}
# lazer needs GCC 13.2 or newer; the default gcc on CHPC's Rocky 8 nodes is 8.5.
if [[ $("$cc" -dumpfullversion 2> /dev/null || true) =~ ^([0-9]+)\.([0-9]+) ]] &&
    (( BASH_REMATCH[1] < 13 || (BASH_REMATCH[1] == 13 && BASH_REMATCH[2] < 2) )); then
    fail "$compiler is too old: lazer needs GCC 13.2 or newer (on CHPC: module load gcc/13.4.0)"
fi
march=$("$cc" -march=native -Q --help=target 2> /dev/null | awk '$1 == "-march=" {print $2}' || true)

host=$(hostname -s)
run_id=$(date +%Y-%m-%d_%H%M%S)_$host
run_dir=$results_dir/$run_id
mkdir -p -- "$results_dir"
mkdir -- "$run_dir" || fail "$run_dir already exists"
mkdir -- "$run_dir/logs"
started=$(date --iso-8601=seconds)
start_seconds=$(date +%s)
cpu_model=$(awk -F': *' '$1 ~ /^model name/ {print $2; exit}' /proc/cpuinfo)
cpus_allowed=$(awk '$1 == "Cpus_allowed_list:" {print $2}' /proc/self/status)
load_average=$(cut -d ' ' -f 1-3 /proc/loadavg)
printf 'Run %s on %s (%s), CPUs %s%s\n' "$run_id" "$host" "$cpu_model" "$cpus_allowed" \
    "${SLURM_JOB_ID:+, Slurm job $SLURM_JOB_ID}" >&2
if [[ -z ${SLURM_JOB_ID:-} ]]; then
    printf 'Note: not inside a Slurm job, so other users may share this machine and slow the run.\n' >&2
fi

# The build compiles with -march=native, whose meaning differs between CPU
# models, and the Makefile does not notice when it changes: a binary last built
# on a login node or another node type would be reused as is. Marking two
# headers that all of the benchmark's objects depend on as changed (make -W)
# rebuilds every one of them for this CPU, in about 10 seconds, without the
# second unzip of the Falcon sources that make -B would start. Make itself
# gives their paths, so they follow the Makefile.
headers=$(make -s --no-print-directory -C "$lazer_dir" \
    --eval 'bench-headers: ; @echo $(LABRADOR_DIR)/agg_falcon.h $(FALCON_DIR)/config.h' bench-headers)
read -r agg_header falcon_header <<< "$headers"
printf 'Building agg-falcon-bench for this CPU (-march=native is %s); log: %s\n' \
    "${march:-unknown}" "$run_dir/build.log" >&2
if ! make -C "$lazer_dir" -j2 -W "$agg_header" -W "$falcon_header" agg-falcon-bench \
    > "$run_dir/build.log" 2>&1; then
    tail -n 20 "$run_dir/build.log" >&2
    fail "the build failed; see $run_dir/build.log"
fi
simd=$(make -s --no-print-directory -C "$lazer_dir" simd-info | awk -F'selected: ' 'NF > 1 {print $2}')

work_dir=$(mktemp -d "${TMPDIR:-/tmp}/agg-falcon-bench.XXXXXX")
trap 'rm -rf -- "$work_dir"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Time a private copy of the binary, so that rebuilding the checkout during the
# run cannot change the code partway through it.
bench=$work_dir/agg-falcon-bench
cp -- "$lazer_dir/.build/agg-falcon-bench" "$bench"
bench_sha256=$(sha256sum < "$bench")
bench_sha256=${bench_sha256%% *}

# GNU time reports each point's peak memory; without it that column stays empty.
measure=()
if [[ -x /usr/bin/time ]]; then
    measure=(/usr/bin/time -f %M -o "$work_dir/peak_kib")
fi

lazer_commit=$(git -C "$lazer_dir" rev-parse HEAD 2> /dev/null || echo unknown)
lazer_modified=false
if [[ -n $(git -C "$lazer_dir" status --porcelain --untracked-files=no 2> /dev/null || true) ]]; then
    lazer_modified=true
fi
default_threshold=$(awk '$2 == "LAZER_FALCON_DEFAULT_THRESHOLD" {sub(/u$/, "", $3); print $3}' \
    "$lazer_dir/$agg_header")
[[ $default_threshold =~ ^[0-9]+$ ]] || default_threshold=null

json() {
    local text=${1//\\/\\\\}
    text=${text//\"/\\\"}
    printf '"%s"' "${text//[[:cntrl:]]/ }"
}

json_list() {
    local item items=()
    for item in "$@"; do
        items+=("$(json "$item")")
    done
    local IFS=,
    printf '[%s]' "${items[*]}"
}

write_metadata() {
    local fields=(
        "\"run_id\": $(json "$run_id")"
        "\"complete\": $1"
        "\"started\": $(json "$started")"
    )
    if [[ $1 == true ]]; then
        fields+=("\"finished\": $(json "$(date --iso-8601=seconds)")"
                 "\"duration_seconds\": $(( $(date +%s) - start_seconds ))")
    fi
    fields+=(
        "\"host\": $(json "$host")"
        "\"slurm_job_id\": $(json "${SLURM_JOB_ID:-}")"
        "\"cpu_model\": $(json "$cpu_model")"
        "\"cpus_allowed\": $(json "$cpus_allowed")"
        "\"load_average_at_start\": $(json "$load_average")"
        "\"compiler\": $(json "$compiler")"
        "\"march_native\": $(json "$march")"
        "\"simd\": $(json "$simd")"
        "\"lazer_commit\": $(json "$lazer_commit")"
        "\"lazer_modified\": $lazer_modified"
        "\"benchmark_sha256\": $(json "$bench_sha256")"
        "\"default_threshold\": $default_threshold"
        "\"keys\": $(json "$keys")"
        "\"message_bytes\": $message_bytes"
        "\"iterations\": $iterations"
        "\"modes\": $(json_list "${modes[@]}")"
        "\"signature_counts\": [$(IFS=,; printf '%s' "${counts[*]}")]"
        "\"points_run\": $run"
        "\"points_failed\": $failed"
    )
    {
        printf '{\n'
        printf '  %s,\n' "${fields[@]}" | sed '$ s/,$//'
        printf '}\n'
    } > "$run_dir/metadata.json.tmp"
    mv -f -- "$run_dir/metadata.json.tmp" "$run_dir/metadata.json"
}

samples=$run_dir/samples.csv
points=$run_dir/points.csv
printf 'mode,signatures,exit_status,seconds,keygen_and_sign_ms,peak_rss_kib,error\n' > "$points"
total=$(( ${#counts[@]} * ${#modes[@]} ))
run=0
failed=0
write_metadata false

# All modes for one count before the next count, so an interrupted run still
# has every mode for the counts it finished.
for count in "${counts[@]}"; do
    for mode in "${modes[@]}"; do
        run=$(( run + 1 ))
        log=$run_dir/logs/$mode-$count.txt
        rm -f -- "$work_dir/peak_kib"
        status=0
        begin=$(date +%s%N)
        "${measure[@]}" "$bench" "$mode" "$count" "$message_bytes" "$iterations" "$keys" \
            > "$log" 2>&1 || status=$?
        elapsed=$(( ($(date +%s%N) - begin) / 1000000 ))
        seconds=$(( elapsed / 1000 )).$(printf '%03d' $(( elapsed % 1000 )))
        peak=
        if [[ -s $work_dir/peak_kib ]]; then
            peak=$(tail -n 1 "$work_dir/peak_kib")
        fi
        keygen=$(awk -F'[= ]' '$1 == "keygen_and_sign_ms" {print $2}' "$log")
        error=
        if (( status == 0 )); then
            if [[ ! -e $samples ]]; then
                awk '/^iteration,/ {print "mode,signatures," $0; exit}' "$log" > "$samples"
            fi
            awk -v prefix="$mode,$count," '
                /^iteration,/ { table = 1; next }
                table && /^[0-9]+,/ { print prefix $0 }
            ' "$log" >> "$samples"
            result=$(awk -F'[= ]' '$1 == "mean_aggregate_ms" {
                printf "aggregate %s ms, verify %s ms (means)", $2, $4 }' "$log")
        else
            failed=$(( failed + 1 ))
            if (( status > 128 )); then
                error="killed by signal $(( status - 128 ))"
                if (( status == 137 )); then
                    error+=" (out of memory?)"
                fi
            else
                # The benchmark's last line on failure says what failed.
                error=$(tail -n 1 "$log")
            fi
            result="FAILED: $error"
        fi
        printf '%s,%s,%s,%s,%s,%s,"%s"\n' "$mode" "$count" "$status" "$seconds" "$keygen" \
            "$peak" "${error//\"/\"\"}" >> "$points"
        printf '[%d/%d] %s, %d signatures: %s; %s s\n' "$run" "$total" "$mode" "$count" \
            "$result" "$seconds" >&2
        write_metadata false
    done
done
write_metadata true

if (( failed )); then
    printf '%d of %d points failed; points.csv and logs/ in the run directory have the details.\n' \
        "$failed" "$total" >&2
fi
printf 'Make the graphs and tables with: python3 %s %s\n' "$bench_dir/plot.py" "$run_dir" >&2
printf '%s\n' "$run_dir"
exit
}
