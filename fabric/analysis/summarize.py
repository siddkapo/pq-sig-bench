#!/usr/bin/env python3
"""Summarize benchmark runs: throughput, latency and transaction size per variant.

Usage: python3 analysis/summarize.py DIR... [--out DIR] [--min-ratio 0.95]
                                     [--max-p95-ms 2000] [--max-failed 0.001]

Each DIR is searched for the directories bench-driver wrote, those holding
steps.csv; results/<job>/ holds one per variant. Several jobs (repetitions) can
be given together: numbers for the same variant and rate are their medians.

Definitions, per rate step:
  throughput  VALID transactions in the blocks received during the measured
              window, divided by its length
  latency     submit-to-commit time of the VALID transactions sent during the
              window: from the driver starting the transaction to the Gateway's
              peer reporting it committed; endorse, submit and commit split it
  failed      transactions sent during the window that did not commit VALID
A rate is sustained when throughput is at least --min-ratio of the offered rate,
failed, skipped and outstanding transactions are at most --max-failed of those
sent, and p95 latency is at most --max-p95-ms. A variant's max sustainable
throughput is the highest throughput among its sustained steps.

Writes summary-steps.csv and summary-variants.csv to --out (default: the first
DIR), prints both, and draws plots/ there if matplotlib is installed.
"""
import argparse
import csv
import gzip
import json
import math
import os
import statistics
import sys
from collections import defaultdict

ORDER = ["classic", "pq", "pq-agg", "pq-agg-reg"]
SIZE_FIELDS = ["bytes", "creator_bytes", "client_signature_bytes", "endorser_bytes",
               "endorsement_signature_bytes", "aggregate_bytes"]
NAN = float("nan")


def open_csv(path):
    if os.path.exists(path):
        return open(path, newline="")
    if os.path.exists(path + ".gz"):
        return gzip.open(path + ".gz", "rt", newline="")
    return None


def percentile(values, p):
    """values must be sorted. Linear interpolation between ranks."""
    if not values:
        return NAN
    k = (len(values) - 1) * p
    low, high = math.floor(k), math.ceil(k)
    return values[low] + (values[high] - values[low]) * (k - low)


def median(values):
    values = [v for v in values if not math.isnan(v)]
    return statistics.median(values) if values else NAN


def load(path):
    """One variant directory -> (variant, job, list of step dicts, size dict)."""
    with open(os.path.join(path, "run.json")) as f:
        info = json.load(f)
    variant = info.get("label") or os.path.basename(path)
    job = os.path.basename(os.path.dirname(os.path.abspath(path)))
    seconds = float(info["duration_seconds"])

    with open(os.path.join(path, "steps.csv"), newline="") as f:
        steps = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(f)]
    acc = {int(s["step"]): {"latency": [], "endorse": [], "submit": [], "commit": [], "failed": 0}
           for s in steps}

    f = open_csv(os.path.join(path, "transactions.csv"))
    if f is not None:
        with f:
            for row in csv.DictReader(f):
                a = acc.get(int(row["step"]))
                if a is None or row["phase"] != "measure":
                    continue
                if row["status"] != "VALID":
                    a["failed"] += 1
                    continue
                sent, endorsed = int(row["sent_ns"]), int(row["endorsed_ns"])
                submitted, committed = int(row["submitted_ns"]), int(row["committed_ns"])
                a["latency"].append((committed - sent) / 1e6)
                a["endorse"].append((endorsed - sent) / 1e6)
                a["submit"].append((submitted - endorsed) / 1e6)
                a["commit"].append((committed - submitted) / 1e6)

    blocks = []
    f = open_csv(os.path.join(path, "blocks.csv"))
    if f is not None:
        with f:
            for row in csv.DictReader(f):
                blocks.append((int(row["received_ns"]), int(row["transactions"]),
                               int(row["valid"]), int(row["bytes"])))

    results = []
    for s in steps:
        a = acc[int(s["step"])]
        for key in ("latency", "endorse", "submit", "commit"):
            a[key].sort()
        window = [b for b in blocks if s["measure_start_ns"] <= b[0] < s["measure_end_ns"]]
        sent = int(s["sent_measured"])
        lost = a["failed"] + int(s["skipped"]) + int(s["outstanding_after_drain"])
        results.append({
            "variant": variant, "job": job, "offered": s["rate"],
            "sent": sent / seconds,
            "throughput": sum(b[2] for b in window) / seconds,
            "p50_ms": percentile(a["latency"], 0.50),
            "p95_ms": percentile(a["latency"], 0.95),
            "p99_ms": percentile(a["latency"], 0.99),
            "endorse_ms": percentile(a["endorse"], 0.50),
            "submit_ms": percentile(a["submit"], 0.50),
            "commit_ms": percentile(a["commit"], 0.50),
            "failed": a["failed"], "skipped": int(s["skipped"]),
            "outstanding": int(s["outstanding_after_drain"]),
            "lost_fraction": lost / max(sent + int(s["skipped"]), 1),
            "tx_per_block": statistics.mean([b[1] for b in window]) if window else NAN,
            "block_kb": statistics.mean([b[3] for b in window]) / 1024 if window else NAN,
        })

    totals, count, smallest, largest = defaultdict(int), 0, None, None
    f = open_csv(os.path.join(path, "tx_sizes.csv"))
    if f is not None:
        with f:
            for row in csv.DictReader(f):
                if row["status"] != "VALID":
                    continue
                count += 1
                for field in SIZE_FIELDS:
                    totals[field] += int(row[field])
                size = int(row["bytes"])
                smallest = size if smallest is None else min(smallest, size)
                largest = size if largest is None else max(largest, size)
    sizes = {"count": count, "min": smallest or 0, "max": largest or 0}
    for field in SIZE_FIELDS:
        sizes[field] = totals[field] / count if count else NAN
    return variant, job, results, sizes


def sustained(step, args):
    return (step["throughput"] >= args.min_ratio * step["offered"]
            and step["lost_fraction"] <= args.max_failed
            and step["p95_ms"] <= args.max_p95_ms)


def variant_order(names):
    return sorted(names, key=lambda v: (ORDER.index(v) if v in ORDER else len(ORDER), v))


def fmt(value, digits=0):
    if isinstance(value, float) and math.isnan(value):
        return "-"
    return "{:,.{}f}".format(value, digits)


def table(header, rows):
    lines = ["| " + " | ".join(header) + " |", "|" + "|".join("---" for _ in header) + "|"]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("dirs", nargs="+")
    parser.add_argument("--out")
    parser.add_argument("--min-ratio", type=float, default=0.95)
    parser.add_argument("--max-p95-ms", type=float, default=2000)
    parser.add_argument("--max-failed", type=float, default=0.001)
    args = parser.parse_args()

    found = []
    for top in args.dirs:
        for path, _, files in os.walk(top):
            if "steps.csv" in files and "run.json" in files:
                found.append(path)
    if not found:
        sys.exit("no steps.csv found under " + ", ".join(args.dirs))

    steps, sizes = [], defaultdict(list)
    for path in sorted(found):
        variant, job, results, size = load(path)
        steps += results
        sizes[variant].append(size)
    variants = variant_order({s["variant"] for s in steps})

    # Per variant and offered rate: medians over jobs.
    by_rate = defaultdict(list)
    for s in steps:
        by_rate[(s["variant"], s["offered"])].append(s)
    metrics = ["sent", "throughput", "p50_ms", "p95_ms", "p99_ms", "endorse_ms", "submit_ms",
               "commit_ms", "lost_fraction", "tx_per_block", "block_kb"]
    rate_rows = []
    for (variant, offered), group in sorted(by_rate.items(), key=lambda kv: (variants.index(kv[0][0]), kv[0][1])):
        row = {"variant": variant, "offered": offered, "jobs": len(group),
               "failed": sum(s["failed"] for s in group), "skipped": sum(s["skipped"] for s in group)}
        for m in metrics:
            row[m] = median([s[m] for s in group])
        row["sustained"] = sustained(row, args)
        rate_rows.append(row)

    # Per variant: max sustainable throughput (median over jobs), latency at the
    # highest rate every variant sustains, and transaction size.
    max_tps = {}
    for variant in variants:
        per_job = defaultdict(list)
        for s in steps:
            if s["variant"] == variant and sustained(s, args):
                per_job[s["job"]].append(s["throughput"])
        jobs = {s["job"] for s in steps if s["variant"] == variant}
        max_tps[variant] = median([max(per_job[j]) if per_job[j] else 0.0 for j in jobs])
    common = [r for r in sorted({row["offered"] for row in rate_rows})
              if all(any(row["variant"] == v and row["offered"] == r and row["sustained"] for row in rate_rows)
                     for v in variants)]
    common_rate = common[-1] if common else None

    variant_rows = []
    for variant in variants:
        size = sizes[variant]
        n = sum(s["count"] for s in size)
        mean = {f: sum(s[f] * s["count"] for s in size if s["count"]) / n if n else NAN for f in SIZE_FIELDS}
        at_common = next((row for row in rate_rows if row["variant"] == variant and row["offered"] == common_rate), None)
        variant_rows.append({
            "variant": variant,
            "jobs": len({s["job"] for s in steps if s["variant"] == variant}),
            "max_sustained_tps": max_tps[variant],
            "common_rate": common_rate if common_rate is not None else NAN,
            "p50_ms_at_common_rate": at_common["p50_ms"] if at_common else NAN,
            "p95_ms_at_common_rate": at_common["p95_ms"] if at_common else NAN,
            "tx_bytes_mean": mean["bytes"],
            "tx_bytes_min": min((s["min"] for s in size if s["count"]), default=0),
            "tx_bytes_max": max((s["max"] for s in size if s["count"]), default=0),
            "client_identity_bytes": mean["creator_bytes"],
            "client_signature_bytes": mean["client_signature_bytes"],
            "endorser_bytes": mean["endorser_bytes"],
            "endorsement_signature_bytes": mean["endorsement_signature_bytes"],
            "aggregate_bytes": mean["aggregate_bytes"],
            "other_bytes": mean["bytes"] - sum(mean[f] for f in SIZE_FIELDS[1:]),
        })

    out = args.out or args.dirs[0]
    os.makedirs(out, exist_ok=True)
    for name, rows in (("summary-steps.csv", rate_rows), ("summary-variants.csv", variant_rows)):
        with open(os.path.join(out, name), "w", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            writer.writeheader()
            writer.writerows(rows)

    print("## Per variant\n")
    print("Max sustainable throughput: throughput >= {:g} x offered, at most {:g} lost, p95 <= {:g} ms; "
          "medians over jobs.\n".format(args.min_ratio, args.max_failed, args.max_p95_ms))
    common_label = "{:g} tx/s".format(common_rate) if common_rate is not None else "no common rate"
    print(table(
        ["variant", "jobs", "max tx/s", "p50 / p95 ms at " + common_label, "tx bytes (min-max)",
         "client identity (both copies)", "client sig", "endorser ids", "endorsement sigs", "aggregate", "rest"],
        [[r["variant"], str(r["jobs"]), fmt(r["max_sustained_tps"]),
          fmt(r["p50_ms_at_common_rate"]) + " / " + fmt(r["p95_ms_at_common_rate"]),
          "{} ({}-{})".format(fmt(r["tx_bytes_mean"]), fmt(r["tx_bytes_min"]), fmt(r["tx_bytes_max"])),
          fmt(r["client_identity_bytes"]), fmt(r["client_signature_bytes"]), fmt(r["endorser_bytes"]),
          fmt(r["endorsement_signature_bytes"]), fmt(r["aggregate_bytes"]), fmt(r["other_bytes"])]
         for r in variant_rows]))
    print("\n## Per rate step (medians over jobs)\n")
    print(table(
        ["variant", "offered", "sent", "throughput", "p50 ms", "p95 ms", "p99 ms", "endorse ms",
         "submit ms", "commit ms", "lost", "tx/block", "block KB", "sustained", "jobs"],
        [[r["variant"], fmt(r["offered"]), fmt(r["sent"]), fmt(r["throughput"]), fmt(r["p50_ms"]),
          fmt(r["p95_ms"]), fmt(r["p99_ms"]), fmt(r["endorse_ms"]), fmt(r["submit_ms"]), fmt(r["commit_ms"]),
          "{:.2%}".format(r["lost_fraction"]), fmt(r["tx_per_block"], 1), fmt(r["block_kb"]),
          "yes" if r["sustained"] else "no", str(r["jobs"])]
         for r in rate_rows]))
    print("\nWrote {}/summary-steps.csv and summary-variants.csv".format(out))
    plot(rate_rows, variants, os.path.join(out, "plots"))


def plot(rows, variants, directory):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("matplotlib not found: no plots")
        return
    os.makedirs(directory, exist_ok=True)
    fig, (left, right) = plt.subplots(1, 2, figsize=(12, 4.5))
    for variant in variants:
        mine = [r for r in rows if r["variant"] == variant]
        left.plot([r["offered"] for r in mine], [r["throughput"] for r in mine], marker="o", label=variant)
        right.plot([r["throughput"] for r in mine], [r["p95_ms"] for r in mine], marker="o", label=variant)
    top = max(r["offered"] for r in rows)
    left.plot([0, top], [0, top], color="0.8", linestyle="--", linewidth=1, label="offered")
    left.set(xlabel="offered (tx/s)", ylabel="throughput (tx/s)", title="Throughput")
    right.set(xlabel="throughput (tx/s)", ylabel="p95 latency (ms)", title="Latency", yscale="log")
    for axis in (left, right):
        axis.grid(alpha=0.3)
        axis.legend()
    fig.tight_layout()
    fig.savefig(os.path.join(directory, "throughput-latency.png"), dpi=150)
    print("Wrote {}/throughput-latency.png".format(directory))


if __name__ == "__main__":
    main()
