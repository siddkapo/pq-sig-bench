#!/usr/bin/env python3
"""Make the graphs and the summary table for one run of run.sh.

Usage: python3 plot.py [RUN_DIR]

RUN_DIR is a directory that run.sh wrote, such as
results/2026-12-08_101500_grn054. Without it, the newest run in results/ is
used. Each graph goes to its own PNG file in RUN_DIR/plots/. The summary table
goes to RUN_DIR/tables/ twice: as Markdown to read or paste, and as CSV to
import. Needs only matplotlib. On CHPC, `module load python/3.10.3` provides
it on any node; the system python3 has it on the login nodes but may not on
compute nodes.
"""

import csv
import json
import math
import os
import re
import statistics
import sys
from collections import OrderedDict, namedtuple

try:
    import matplotlib
except ImportError:
    sys.exit("plot.py: matplotlib is not installed for {} (Python {}).\nOn CHPC, run"
             " 'module load python/3.10.3' first, or use the system python3 on a login node."
             .format(sys.executable, sys.version.split()[0]))

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.lines import Line2D  # noqa: E402
from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter  # noqa: E402
from matplotlib.transforms import blended_transform_factory  # noqa: E402

SURFACE = "#ffffff"
INK = "#191919"
INK_SECONDARY = "#666666"
GRID = "#e7e7e7"
AXIS = "#c2c2c2"

# Each mode keeps its color in every graph, whichever modes a run includes:
# the first three slots of a categorical palette that stays distinguishable
# for colorblind readers. default runs naive up to a threshold and
# agg_pub_salt above it, so its points land on theirs; it is drawn as a wide
# translucent band beneath them rather than as a third set of markers.
MODES = OrderedDict([
    ("naive", {"color": "#257de0", "marker": "o"}),
    ("agg_pub_salt", {"color": "#f47230", "marker": "s"}),
    ("default", {"color": "#00b894", "marker": None}),
])

Stats = namedtuple("Stats", "median low high")
Point = namedtuple("Point", "mode signatures error aggregate verify size effective_mode "
                            "proof_bytes salt_bytes individual_bytes keygen_ms peak_kib")
Run = namedtuple("Run", "metadata points modes")

# Each graph plots one value of every point that finished against the number of
# signatures. Time values come with the spread over the iterations.
Graph = namedtuple("Graph", "filename title ylabel value formatter timed")
GRAPHS = [
    Graph("aggregation_time_vs_signatures", "Aggregation time vs number of signatures",
          "Aggregation time", lambda point: point.aggregate, "duration", True),
    Graph("verification_time_vs_signatures", "Verification time vs number of signatures",
          "Verification time", lambda point: point.verify, "duration", True),
    Graph("aggregate_size_vs_signatures", "Aggregate signature size vs number of signatures",
          "Aggregate signature size", lambda point: point.size, "bytes", False),
    Graph("bytes_per_signature_vs_signatures",
          "Aggregate signature size per signature vs number of signatures",
          "Aggregate signature size per signature",
          lambda point: point.size / point.signatures, "bytes", False),
]

SUMMARY_TABLE = "summary"


def stats(values):
    return Stats(statistics.median(values), min(values), max(values))


def load_run(directory):
    with open(os.path.join(directory, "metadata.json")) as handle:
        metadata = json.load(handle)
    samples = {}
    path = os.path.join(directory, "samples.csv")
    if os.path.exists(path):
        with open(path, newline="") as handle:
            for row in csv.DictReader(handle):
                samples.setdefault((row["mode"], int(row["signatures"])), []).append(row)
    points = []
    with open(os.path.join(directory, "points.csv"), newline="") as handle:
        for row in csv.DictReader(handle):
            mode, signatures = row["mode"], int(row["signatures"])
            rows = samples.get((mode, signatures), [])
            keygen_ms = float(row["keygen_and_sign_ms"]) if row["keygen_and_sign_ms"] else None
            peak_kib = int(row["peak_rss_kib"]) if row["peak_rss_kib"] else None
            if row["exit_status"] != "0" or not rows:
                error = row["error"] or "exit status " + row["exit_status"]
                # A failed point has no sizes to tell its format; default's
                # threshold still does.
                effective_mode = mode if mode != "default" else None
                threshold = metadata.get("default_threshold")
                if mode == "default" and threshold:
                    effective_mode = "naive" if signatures <= threshold else "agg_pub_salt"
                points.append(Point(mode, signatures, error, None, None, None, effective_mode,
                                    None, None, None, keygen_ms, peak_kib))
                continue

            def column(name):
                return [float(sample[name]) for sample in rows]

            # Sizes do not change between iterations; the median guards the
            # table anyway.
            proof_bytes = statistics.median(column("proof_bytes"))
            points.append(Point(
                mode, signatures, None, stats(column("aggregate_ms")), stats(column("verify_ms")),
                statistics.median(column("aggregate_signature_bytes")),
                "agg_pub_salt" if proof_bytes else "naive", proof_bytes,
                statistics.median(column("public_salt_bytes")),
                statistics.median(column("individual_signatures_total_bytes")),
                keygen_ms, peak_kib))
    modes = [mode for mode in MODES if any(point.mode == mode for point in points)]
    return Run(metadata, points, modes)


def round_significant(value, digits=3):
    if value <= 0:
        return value
    return round(value, digits - 1 - int(math.floor(math.log10(value))))


def format_duration(milliseconds):
    """Three significant figures, in the largest unit that keeps the number at least 1."""
    value = round_significant(milliseconds)
    for scale, unit in ((1000, "s"), (1, "ms"), (0.001, "µs")):
        if value >= scale:
            scaled = round_significant(value / scale)
            decimals = max(0, 2 - int(math.floor(math.log10(scaled))))
            return "{:.{}f} {}".format(scaled, decimals, unit)
    return "{:.3g} µs".format(value * 1000)


def format_memory(kib):
    """Three significant figures, in GiB from 1,024 MiB up."""
    value, unit = kib / 1024, "MiB"
    if round_significant(value) >= 1024:
        value, unit = value / 1024, "GiB"
    value = round_significant(value)
    decimals = max(0, 2 - int(math.floor(math.log10(value))))
    return "{:.{}f} {}".format(value, decimals, unit)


def tick_duration(milliseconds, _position=None):
    for scale, unit in ((1000, "s"), (1, "ms"), (0.001, "µs")):
        if milliseconds >= scale * 0.999:
            return "{:g} {}".format(round_significant(milliseconds / scale), unit)
    return "{:g} µs".format(round_significant(milliseconds * 1000))


def tick_bytes(count, _position=None):
    for scale, unit in ((1e6, "MB"), (1e3, "kB")):
        if count >= scale * 0.999:
            return "{:g} {}".format(round_significant(count / scale), unit)
    return "{:g} B".format(round_significant(count))


FORMATTERS = {"duration": tick_duration, "bytes": tick_bytes}


def count_cpus(cpu_list):
    """Count the CPUs in a Linux list such as "3,67" or "0-63"."""
    total = 0
    for part in cpu_list.split(","):
        first, _, last = part.partition("-")
        if first:
            total += int(last or first) - int(first) + 1
    return total


def mode_label(mode, metadata):
    threshold = metadata.get("default_threshold")
    if mode == "default" and threshold:
        return "default (naive up to {:,} signatures, agg_pub_salt above)".format(threshold)
    return mode


def short_error(error):
    """Turn "aggregate failed (status 5; 5=backend/size limit, ...)" into
    "aggregate failed with status 5 (backend/size limit)", using the meanings
    the benchmark prints alongside the status."""
    match = re.match(r"(.*) \(status (\d+); (.*)\)$", error)
    if match:
        meanings = dict(re.findall(r"(\d+)=([^,]+)", match.group(3)))
        if match.group(2) in meanings:
            return "{} with status {} ({})".format(match.group(1), match.group(2),
                                                   meanings[match.group(2)])
    return error


def join_names(names):
    if len(names) <= 2:
        return " and ".join(names)
    return ", ".join(names[:-1]) + ", and " + names[-1]


def failure_notes(run):
    """One sentence per failure: modes that failed the same way at a count share it."""
    groups = OrderedDict()
    for point in run.points:
        if point.error:
            groups.setdefault((point.signatures, short_error(point.error)), []).append(point.mode)
    return ["{} did not finish {:,} signatures: {}.".format(join_names(modes), signatures, reason)
            for (signatures, reason), modes in groups.items()]


def warnings(run):
    metadata = run.metadata
    found = []
    # Count the points rather than trust "complete": a run can measure every
    # point and still stop before it records that it finished.
    expected = len(metadata["modes"]) * len(metadata["signature_counts"])
    if len(run.points) < expected:
        found.append("This run stopped after {} of its {} points, so some are missing."
                     .format(len(run.points), expected))
    cpus = metadata.get("cpus_allowed", "")
    if cpus and count_cpus(cpus) > 2:
        found.append("This run could use {} CPUs ({}), so it was not pinned to one core;"
                     " its times may be inflated.".format(count_cpus(cpus), cpus))
    if not metadata.get("slurm_job_id"):
        found.append("This run was not inside a Slurm job, so other users may have shared"
                     " the machine.")
    if metadata.get("simd") and metadata["simd"] != "avx512":
        found.append("This build used the {} SIMD backend, so these are not native AVX-512"
                     " timings.".format(metadata["simd"]))
    return found


def workload(metadata):
    return "Falcon-512 signatures, each with its own key pair and {:,}-byte message".format(
        metadata["message_bytes"])


def machine(metadata):
    parts = [metadata["host"], metadata.get("cpu_model", "")]
    return ", ".join(part for part in parts if part)


def draw_graph(run, graph, path):
    metadata = run.metadata
    fig, ax = plt.subplots(figsize=(10, 7))
    fig.patch.set_facecolor(SURFACE)
    ax.set_facecolor(SURFACE)
    # Every measured count gets an equally wide slot on the x axis, whatever
    # its value, so 384, 640, and 768 get as much room as each doubling.
    counts = sorted({point.signatures for point in run.points})
    slot = {count: index for index, count in enumerate(counts)}
    ends, lows, highs, lines = [], [], [], {}
    for mode in run.modes:
        spec = MODES[mode]
        finished = sorted((point for point in run.points if point.mode == mode and not point.error),
                          key=lambda point: point.signatures)
        if not finished:
            continue
        xs = [slot[point.signatures] for point in finished]
        values = [graph.value(point) for point in finished]
        if graph.timed:
            ys = [value.median for value in values]
            lows += [value.low for value in values]
            highs += [value.high for value in values]
        else:
            ys = values
            lows += ys
            highs += ys
        lines[mode] = (xs, ys)
        if mode == "default":
            ax.plot(xs, ys, color=spec["color"], linewidth=10, alpha=0.3, zorder=1,
                    solid_capstyle="round", solid_joinstyle="round")
            continue
        if graph.timed:
            # The vertical line spans the fastest to the slowest iteration.
            for x, value in zip(xs, values):
                ax.plot([x, x], [value.low, value.high], color=spec["color"], linewidth=1.5,
                        alpha=0.5, solid_capstyle="round", zorder=2)
        ax.plot(xs, ys, color=spec["color"], linewidth=1.5, zorder=3, marker=spec["marker"],
                markersize=7, markerfacecolor=spec["color"], markeredgecolor=SURFACE,
                markeredgewidth=1.5)
        ends.append((mode, xs[-1], ys[-1]))

    ax.set_yscale("log")
    # The margin on the right leaves room for the names at the ends of the lines.
    ax.set_xlim(-0.5, len(counts) - 1 + max(0.8, 0.12 * len(counts)))
    failures = [point for point in run.points if point.error]
    if lows:
        # Leave room at the top for the failure markers.
        ax.set_ylim(min(lows) / 2, max(highs) * (4 if failures else 2))
    ax.set_xticks(range(len(counts)))
    ax.set_xticklabels(["{:,}".format(count) for count in counts])
    limits = ax.get_ylim()
    short = math.log10(limits[1] / limits[0]) < 3
    ax.yaxis.set_major_locator(LogLocator(base=10, subs=(1.0, 2.0, 5.0) if short else (1.0,)))
    ax.yaxis.set_major_formatter(FuncFormatter(FORMATTERS[graph.formatter]))
    ax.yaxis.set_minor_formatter(NullFormatter())
    ax.grid(True, which="major", color=GRID, linewidth=1, linestyle="-")
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(AXIS)
    ax.tick_params(which="both", colors=INK_SECONDARY, labelsize=9, length=0)
    ax.set_xlabel("Number of signatures", color=INK_SECONDARY, fontsize=10)
    ax.set_ylabel(graph.ylabel, color=INK_SECONDARY, fontsize=10)

    # A failed point gets an x at the top of its column, one per mode.
    top = blended_transform_factory(ax.transData, ax.transAxes)
    stacked = {}
    for point in failures:
        height = 0.97 - 0.045 * stacked.get(point.signatures, 0)
        stacked[point.signatures] = stacked.get(point.signatures, 0) + 1
        ax.plot([slot[point.signatures]], [height], transform=top, linestyle="", marker="x",
                markersize=8, markeredgewidth=2, color=MODES[point.mode]["color"],
                clip_on=False, zorder=4)

    fig.text(0.012, 0.985, graph.title, ha="left", va="top", fontsize=14, color=INK,
             weight="bold")
    fig.text(0.012, 0.945, workload(metadata), ha="left", va="top", fontsize=9.5,
             color=INK_SECONDARY)
    handles = []
    for mode in run.modes:
        spec = MODES[mode]
        if mode == "default":
            handle = Line2D([], [], color=spec["color"], linewidth=8, alpha=0.3,
                            solid_capstyle="butt")
        else:
            handle = Line2D([], [], color=spec["color"], linewidth=1.5, marker=spec["marker"],
                            markersize=7, markerfacecolor=spec["color"],
                            markeredgecolor=SURFACE)
        handle.set_label(mode_label(mode, metadata))
        handles.append(handle)
    if failures:
        handles.append(Line2D([], [], linestyle="", marker="x", markersize=8, markeredgewidth=2,
                              color=INK_SECONDARY, label="failed (see below)"))
    legend = fig.legend(handles=handles, loc="upper left", bbox_to_anchor=(0.005, 0.915),
                        ncol=len(handles), frameon=False, fontsize=9.5, handletextpad=0.5,
                        columnspacing=1.6, handlelength=2.2)
    for text in legend.get_texts():
        text.set_color(INK_SECONDARY)

    # Failures and flaws of the run go in a footer, so the graph can't pass for
    # a clean, complete one.
    notes = ["× " + note for note in failure_notes(run)]
    notes += ["Warning: " + warning for warning in warnings(run)]
    for index, note in enumerate(reversed(notes)):
        fig.text(0.012, 0.012 + 0.026 * index, note, ha="left", va="bottom", fontsize=8,
                 color=INK_SECONDARY)

    fig.tight_layout(rect=(0, 0.01 + 0.026 * len(notes), 1, 0.87))
    label_ends(ax, ends, lines)
    fig.savefig(path, dpi=150, facecolor=SURFACE)
    plt.close(fig)


def value_at(xs, ys, x):
    """Where the line through the points (xs, ys) is at x, drawn straight
    between them over the slots and the log y axis; None outside its first
    and last point."""
    for x0, y0, x1, y1 in zip(xs, ys, xs[1:], ys[1:]):
        if x0 <= x <= x1:
            return y0 * (y1 / y0) ** ((x - x0) / (x1 - x0))
    return None


def label_ends(ax, ends, lines):
    """Name each line at its last point, so color is not the only cue. The
    label sits right of the point, or just below or above it when another
    line runs on to the right close by. Call after the layout is final."""
    for mode, x, y in ends:
        y_pixels = ax.transData.transform((x, y))[1]
        offset, va = (9, 0), "center"
        for other, (xs, ys) in lines.items():
            if other == mode or not xs[0] <= x < xs[-1]:
                continue
            other_pixels = ax.transData.transform((x, value_at(xs, ys, x)))[1]
            if abs(other_pixels - y_pixels) < 14:
                offset, va = ((9, -5), "top") if other_pixels >= y_pixels else ((9, 5), "bottom")
        ax.annotate(mode, (x, y), xytext=offset, textcoords="offset points", ha="left",
                    va=va, fontsize=9, color=INK_SECONDARY)


def markdown_table(header, rows):
    lines = ["| " + " | ".join(header) + " |",
             "|:---|" + "---:|" * (len(header) - 1)]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines)


def write_summary(run, directory):
    metadata = run.metadata
    order = {mode: index for index, mode in enumerate(MODES)}
    points = sorted(run.points, key=lambda point: (order[point.mode], point.signatures))
    csv_header = ["mode", "effective_mode", "signatures", "status", "iterations",
                  "aggregate_ms_median", "aggregate_ms_min", "aggregate_ms_max",
                  "verify_ms_median", "verify_ms_min", "verify_ms_max",
                  "aggregate_signature_bytes", "bytes_per_signature", "proof_bytes",
                  "public_salt_bytes", "individual_signatures_total_bytes",
                  "keygen_and_sign_ms", "peak_rss_mib", "error"]
    csv_rows, markdown_rows = [], []
    for point in points:
        memory = format_memory(point.peak_kib) if point.peak_kib else "–"
        peak_mib = "{:.1f}".format(point.peak_kib / 1024) if point.peak_kib else ""
        keygen_ms = "{:.3f}".format(point.keygen_ms) if point.keygen_ms is not None else ""
        mode = point.mode
        if mode == "default" and point.effective_mode:
            mode += " (" + point.effective_mode + ")"
        if point.error:
            csv_rows.append([point.mode, point.effective_mode or "", point.signatures, "failed",
                             "", "", "", "", "", "", "", "", "", "", "", "", keygen_ms, peak_mib,
                             point.error])
            markdown_rows.append([mode, "{:,}".format(point.signatures), short_error(point.error),
                                  "–", "–", "–", memory])
            continue
        per_signature = point.size / point.signatures
        csv_rows.append([point.mode, point.effective_mode, point.signatures, "ok",
                         metadata["iterations"]]
                        + ["{:.3f}".format(value) for value in point.aggregate + point.verify]
                        + ["{:.0f}".format(point.size), "{:.1f}".format(per_signature),
                           "{:.0f}".format(point.proof_bytes), "{:.0f}".format(point.salt_bytes),
                           "{:.0f}".format(point.individual_bytes), keygen_ms, peak_mib, ""])
        markdown_rows.append([mode, "{:,}".format(point.signatures),
                              format_duration(point.aggregate.median),
                              format_duration(point.verify.median),
                              "{:,.0f}".format(point.size), "{:,.0f}".format(per_signature),
                              memory])
    with open(os.path.join(directory, SUMMARY_TABLE + ".csv"), "w", newline="",
              encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(csv_header)
        writer.writerows(csv_rows)

    commit = metadata.get("lazer_commit", "unknown")[:12]
    if metadata.get("lazer_modified"):
        commit += " with uncommitted changes"
    provenance = " · ".join(part for part in [
        "Run " + metadata["run_id"], machine(metadata),
        "CPUs allowed: " + metadata.get("cpus_allowed", "?"),
        "-march=native: " + (metadata.get("march_native") or "unknown"),
        "SIMD: " + (metadata.get("simd") or "unknown"), metadata.get("compiler", ""),
        "lazer " + commit] if part)
    threshold = metadata.get("default_threshold")
    notes = [
        workload(metadata) + ".",
        "Aggregate and verify are medians of {:,} iterations; summary.csv also has the"
        " fastest and slowest. Aggregation includes checking every input signature, building"
        " the statement and proof parameters, proving, and serializing; verification"
        " includes rebuilding the statement and parameters, decoding, and checking the"
        " proof. Key generation and signing come before and are not timed in either."
        .format(metadata["iterations"]),
        "Aggregate size is the complete serialized result in bytes: a 16-byte header, then"
        " every original signature with a 2-byte length (naive), or 40 bytes of public salt"
        " per signature and the joint proof (agg_pub_salt). Public keys and messages are"
        " not included. Per signature divides it by the number of signatures.",
        "Peak memory is the benchmark process's peak resident set size, key generation and"
        " signing included.",
    ]
    if threshold:
        notes.append("default uses naive up to {:,} signatures and agg_pub_salt above;"
                     " the mode it used is in parentheses.".format(threshold))
    notes += failure_notes(run) + warnings(run)
    table = markdown_table(["Mode", "Signatures", "Aggregate", "Verify", "Aggregate size (bytes)",
                            "Per signature (bytes)", "Peak memory"], markdown_rows)
    with open(os.path.join(directory, SUMMARY_TABLE + ".md"), "w", encoding="utf-8") as handle:
        handle.write("# Falcon-512 signature aggregation: times and sizes\n\n")
        handle.write("{}\n\n{}\n\n".format(provenance, table))
        handle.write("".join("- {}\n".format(note) for note in notes))


def newest_run(results_dir):
    runs = sorted(entry for entry in os.listdir(results_dir)
                  if os.path.isfile(os.path.join(results_dir, entry, "points.csv")))
    if not runs:
        sys.exit("no runs found in {}".format(results_dir))
    return os.path.join(results_dir, runs[-1])


def main():
    if len(sys.argv) > 2:
        sys.exit(__doc__)
    here = os.path.dirname(os.path.abspath(__file__))
    run_dir = sys.argv[1] if len(sys.argv) == 2 else newest_run(os.path.join(here, "results"))
    run = load_run(run_dir)
    if not run.points:
        sys.exit("{} has no finished points yet".format(run_dir))
    plots_dir = os.path.join(run_dir, "plots")
    tables_dir = os.path.join(run_dir, "tables")
    os.makedirs(plots_dir, exist_ok=True)
    os.makedirs(tables_dir, exist_ok=True)
    for graph in GRAPHS:
        path = os.path.join(plots_dir, graph.filename + ".png")
        draw_graph(run, graph, path)
        print(path)
    write_summary(run, tables_dir)
    for extension in (".md", ".csv"):
        print(os.path.join(tables_dir, SUMMARY_TABLE + extension))


if __name__ == "__main__":
    main()
