#!/usr/bin/env python3
"""Make the graphs and tables for one benchmark run.

Usage: python3 plot.py [RUN_DIR]

RUN_DIR is a directory that run.sh wrote, such as
results/2026-12-06_202643_grn054. Without it, the newest run in results/ is
used. Each graph goes to its own PNG file in RUN_DIR/plots/. Each table goes
to RUN_DIR/tables/ twice: as Markdown to read or paste, and as CSV to import.
Needs matplotlib and NumPy; the system python3 on CHPC has both.
"""

import csv
import json
import math
import os
import sys
from collections import OrderedDict, namedtuple

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
from matplotlib.lines import Line2D  # noqa: E402
from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter  # noqa: E402
from matplotlib.transforms import Bbox  # noqa: E402

SURFACE = "#ffffff"
INK = "#191919"
INK_SECONDARY = "#666666"
GRID = "#e7e7e7"
AXIS = "#c2c2c2"

# Classical schemes are a gray baseline. The three post-quantum families use
# the first three slots of a categorical palette that stays distinguishable
# for colorblind readers; marker shapes repeat the family as a second cue.
FAMILIES = OrderedDict([
    ("Classical", {"color": "#8a8a8a", "marker": "D"}),
    ("ML-DSA", {"color": "#257de0", "marker": "o"}),
    ("Falcon", {"color": "#f47230", "marker": "s"}),
    ("SLH-DSA", {"color": "#00b894", "marker": "^"}),
])

OPERATIONS = OrderedDict([("keygen", "Key generation"), ("sign", "Signing"),
                          ("verify", "Verification")])

# Each graph puts the median time of one operation against one size.
Graph = namedtuple("Graph", "filename operation size_column size_name")
GRAPHS = [
    Graph("signing_time_vs_signature_size", "sign", "signature_bytes_mean",
          "signature size"),
    Graph("verification_time_vs_signature_size", "verify", "signature_bytes_mean",
          "signature size"),
    Graph("key_generation_time_vs_public_key_size", "keygen", "public_key_bytes",
          "public key size"),
    Graph("key_generation_time_vs_private_key_size", "keygen", "private_key_bytes",
          "private key size"),
]

SIZES_TABLE = "key_and_signature_sizes"
TIMES_TABLE = "key_generation_signing_verification_times"

Run = namedtuple("Run", "summary times metadata order")
Point = namedtuple("Point", "scheme x low median high")


def family(scheme):
    for name in ("ML-DSA", "Falcon", "SLH-DSA"):
        if scheme.startswith(name):
            return name
    return "Classical"


def display_key(item):
    """Group schemes by family. Within SLH-DSA, put each SHA2 parameter set
    next to its SHAKE twin; within Falcon, put each padded variant next to
    its regular one."""
    index, scheme = item
    group = list(FAMILIES).index(family(scheme))
    if family(scheme) == "SLH-DSA":
        hash_name, parameters = scheme[len("SLH-DSA-"):].split("-")
        return (group, int(parameters[:-1]), "sf".index(parameters[-1]), hash_name != "SHA2")
    if family(scheme) == "Falcon":
        return (group, int(scheme.split("-")[-1]), "padded" in scheme, 0)
    return (group, index, 0, 0)


def load_run(directory):
    with open(os.path.join(directory, "summary.csv"), newline="") as handle:
        rows = list(csv.DictReader(handle))
    values = {row["scheme"]: {operation: [] for operation in OPERATIONS} for row in rows}
    with open(os.path.join(directory, "samples.csv"), newline="") as handle:
        for row in csv.DictReader(handle):
            for operation in OPERATIONS:
                values[row["scheme"]][operation].append(int(row[operation + "_ns"]) / 1000)
    # np.percentile interpolates linearly between ranks, as summary.csv does.
    times = {}
    for scheme, operations in values.items():
        times[scheme] = {}
        for operation, samples in operations.items():
            low, median, high = np.percentile(samples, [5, 50, 95])
            times[scheme][operation] = {"p5": low, "median": median, "p95": high}
    with open(os.path.join(directory, "metadata.json")) as handle:
        metadata = json.load(handle)
    order = [scheme for _, scheme in sorted(enumerate(row["scheme"] for row in rows),
                                            key=display_key)]
    return Run({row["scheme"]: row for row in rows}, times, metadata, order)


def round_significant(value, digits=3):
    if value <= 0:
        return value
    return round(value, digits - 1 - int(math.floor(math.log10(value))))


def format_duration(microseconds):
    """Three significant figures, in the largest unit that keeps the number at least 1."""
    value = round_significant(microseconds)
    for scale, unit in ((1e6, "s"), (1e3, "ms"), (1, "µs")):
        if value >= scale:
            scaled = round_significant(value / scale)
            decimals = max(0, 2 - int(math.floor(math.log10(scaled))))
            return "{:.{}f} {}".format(scaled, decimals, unit)
    return "{:.3g} µs".format(value)


def tick_duration(microseconds, _position=None):
    for scale, unit in ((1e6, "s"), (1e3, "ms"), (1, "µs")):
        if microseconds >= scale * 0.999:
            return "{:g} {}".format(round_significant(microseconds / scale), unit)
    return "{:g} µs".format(round_significant(microseconds))


def tick_bytes(count, _position=None):
    if count >= 999:
        return "{:g} kB".format(round_significant(count / 1000))
    return "{:g} B".format(round_significant(count))


def count_cpus(cpu_list):
    """Count the CPUs in a Linux list such as "3,67" or "0-63"."""
    total = 0
    for part in cpu_list.split(","):
        first, _, last = part.partition("-")
        if first:
            total += int(last or first) - int(first) + 1
    return total


def provenance(metadata):
    parts = ["Run " + metadata["run_id"], metadata.get("cpu_model", ""),
             metadata["go_version"].split(" ")[0], "liboqs " + metadata["liboqs_version"],
             "{:,}-byte message".format(metadata["message_bytes"])]
    return " · ".join(part for part in parts if part)


def warnings(metadata):
    found = []
    if not metadata.get("complete"):
        found.append("This run did not finish, so some schemes are missing.")
    cpus = metadata.get("cpus_allowed", "")
    if cpus and count_cpus(cpus) > 2:
        found.append("This run could use {} CPUs ({}), so it was not pinned to one core;"
                     " its times may be inflated.".format(count_cpus(cpus), cpus))
    return found


def short_label(scheme):
    if scheme.startswith("SLH-DSA-"):
        return scheme[len("SLH-DSA-"):]
    if scheme == "ECDSA-P256-SHA256":
        return "ECDSA P-256"
    return scheme


def label_text(points):
    """Name the points that share one label, such as Falcon-512 and its padded twin."""
    regular = [point.scheme for point in points if "padded" not in point.scheme]
    if len(points) == 2 and len(regular) == 1:
        return short_label(regular[0]) + " + padded"
    # Name the points left to right, in the order their markers sit.
    return " / ".join(short_label(point.scheme)
                      for point in sorted(points, key=lambda point: point.x))


def place_labels(ax, points):
    """Label every point at the first nearby spot that covers no marker, range
    line, or other label, falling back to a leader line. Points drawn on top
    of each other share one label. Call after the layout is final."""
    renderer = ax.figure.canvas.get_renderer()
    area = ax.get_window_extent(renderer)
    taken, groups = [], []
    for point in points:
        px, py = ax.transData.transform((point.x, point.median))
        low = ax.transData.transform((point.x, point.low))[1]
        high = ax.transData.transform((point.x, point.high))[1]
        taken.append(Bbox.from_extents(px - 7, py - 7, px + 7, py + 7))
        taken.append(Bbox.from_extents(px - 2, low, px + 2, high))
        for group in groups:
            if abs(group["x"] - px) < 6 and abs(group["y"] - py) < 6:
                group["points"].append(point)
                break
        else:
            groups.append({"x": px, "y": py, "points": [point]})

    # Label the most crowded points first, while they still have room.
    def neighbors(group):
        return sum(1 for other in groups
                   if abs(other["x"] - group["x"]) < 90 and abs(other["y"] - group["y"]) < 40)
    groups.sort(key=neighbors, reverse=True)

    near = [((9, 0), "left", "center"), ((-9, 0), "right", "center"),
            ((8, 7), "left", "bottom"), ((8, -7), "left", "top"),
            ((-8, 7), "right", "bottom"), ((-8, -7), "right", "top"),
            ((0, 10), "center", "bottom"), ((0, -10), "center", "top")]
    far = [((28, 16), "left", "bottom"), ((28, -16), "left", "top"),
           ((-28, 16), "right", "bottom"), ((-28, -16), "right", "top"),
           ((0, 26), "center", "bottom"), ((0, -26), "center", "top")]
    style = {"textcoords": "offset points", "fontsize": 8.5, "color": INK_SECONDARY}
    for group in groups:
        anchor = group["points"][0]
        target = (anchor.x, anchor.median)
        text = label_text(group["points"])
        for offset, ha, va in near + far:
            label = ax.annotate(text, target, xytext=offset, ha=ha, va=va, **style)
            box = label.get_window_extent(renderer).padded(2)
            inside = (box.x0 >= area.x0 and box.x1 <= area.x1 and
                      box.y0 >= area.y0 and box.y1 <= area.y1)
            if inside and not any(box.overlaps(other) for other in taken):
                if abs(offset[0]) > 20 or abs(offset[1]) > 20:
                    # Measured without the line, which would overlap its own marker.
                    label.remove()
                    ax.annotate(text, target, xytext=offset, ha=ha, va=va,
                                arrowprops={"arrowstyle": "-", "color": AXIS,
                                            "linewidth": 0.8, "shrinkA": 1, "shrinkB": 6},
                                **style)
                taken.append(box)
                break
            label.remove()
        else:
            label = ax.annotate(text, target, xytext=(9, 0), ha="left", va="center", **style)
            taken.append(label.get_window_extent(renderer))


def draw_graph(run, graph, path):
    operation_name = OPERATIONS[graph.operation]
    fig, ax = plt.subplots(figsize=(10, 7))
    fig.patch.set_facecolor(SURFACE)
    points = []
    for scheme in run.order:
        spec = FAMILIES[family(scheme)]
        stats = run.times[scheme][graph.operation]
        point = Point(scheme, float(run.summary[scheme][graph.size_column]),
                      stats["p5"], stats["median"], stats["p95"])
        ax.plot([point.x, point.x], [point.low, point.high], color=spec["color"],
                linewidth=1.5, alpha=0.5, solid_capstyle="round", zorder=2)
        ax.scatter([point.x], [point.median], s=70, marker=spec["marker"], c=spec["color"],
                   edgecolors=SURFACE, linewidths=1.5, zorder=3)
        points.append(point)

    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlim(min(point.x for point in points) / 2, max(point.x for point in points) * 2.5)
    ax.set_ylim(min(point.low for point in points) / 2, max(point.high for point in points) * 2)
    for axis, limits, formatter in ((ax.xaxis, ax.get_xlim(), tick_bytes),
                                    (ax.yaxis, ax.get_ylim(), tick_duration)):
        # Short axes also get ticks at 2 and 5 times each power of ten.
        short = math.log10(limits[1] / limits[0]) < 3
        axis.set_major_locator(LogLocator(base=10, subs=(1.0, 2.0, 5.0) if short else (1.0,)))
        axis.set_major_formatter(FuncFormatter(formatter))
        axis.set_minor_formatter(NullFormatter())
    ax.set_facecolor(SURFACE)
    ax.grid(True, which="major", color=GRID, linewidth=1, linestyle="-")
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(AXIS)
    ax.tick_params(which="both", colors=INK_SECONDARY, labelsize=9, length=0)
    ax.set_xlabel(graph.size_name.capitalize(), color=INK_SECONDARY, fontsize=10)
    ax.set_ylabel(operation_name + " time", color=INK_SECONDARY, fontsize=10)

    title = "{} time vs {}".format(operation_name, graph.size_name)
    if graph.operation != "keygen":
        # Signing and verification process the message; key generation never sees it.
        title += " ({:,}-byte message)".format(run.metadata["message_bytes"])
    fig.text(0.012, 0.985, title, ha="left", va="top", fontsize=14, color=INK, weight="bold")
    handles = [Line2D([], [], linestyle="", marker=spec["marker"], markersize=8,
                      markerfacecolor=spec["color"], markeredgecolor=SURFACE, label=name)
               for name, spec in FAMILIES.items()]
    legend = fig.legend(handles=handles, loc="upper left", bbox_to_anchor=(0.005, 0.95),
                        ncol=len(handles), frameon=False, fontsize=9.5, handletextpad=0.3,
                        columnspacing=1.6)
    for text in legend.get_texts():
        text.set_color(INK_SECONDARY)
    # Only a flawed run gets a footer, so its graphs can't pass for clean ones.
    problems = warnings(run.metadata)
    if problems:
        fig.text(0.012, 0.012, "Warning: " + " ".join(problems), ha="left", va="bottom",
                 fontsize=8, color=INK_SECONDARY)

    fig.tight_layout(rect=(0, 0.035 if problems else 0, 1, 0.9))
    place_labels(ax, points)
    fig.savefig(path, dpi=150, facecolor=SURFACE)
    plt.close(fig)


def markdown_table(header, rows):
    lines = ["| " + " | ".join(header) + " |",
             "|:---|" + "---:|" * (len(header) - 1)]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines)


def write_csv(path, header, rows):
    with open(path, "w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(header)
        writer.writerows(rows)


def write_markdown(path, title, subtitle, table, notes):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("# {}\n\n{}\n\n{}\n\n".format(title, subtitle, table))
        handle.write("".join("- {}\n".format(note) for note in notes))


def write_sizes_table(run, directory):
    markdown_rows, csv_rows = [], []
    for scheme in run.order:
        row = run.summary[scheme]
        public, private = int(row["public_key_bytes"]), int(row["private_key_bytes"])
        shortest, longest = int(row["signature_bytes_min"]), int(row["signature_bytes_max"])
        mean = float(row["signature_bytes_mean"])
        signature = "{:,}".format(shortest)
        if shortest != longest:
            signature = "{:,} ({:,}–{:,})".format(int(round(mean)), shortest, longest)
        category = row["nist_pqc_category"]
        markdown_rows.append([scheme, category or "–", "{:,}".format(public),
                              "{:,}".format(private), signature])
        csv_rows.append([scheme, category, public, private, row["signature_bytes_mean"],
                         shortest, longest])
    write_csv(os.path.join(directory, SIZES_TABLE + ".csv"),
              ["scheme", "nist_category", "public_key_bytes", "private_key_bytes",
               "signature_bytes_mean", "signature_bytes_min", "signature_bytes_max"],
              csv_rows)
    table = markdown_table(["Scheme", "NIST category", "Public key (bytes)",
                            "Private key (bytes)", "Signature (bytes)"], markdown_rows)
    notes = [
        "Sizes are in bytes, as each library encodes the keys and signatures; the README"
        " lists the encodings.",
        "A signature size with a range varies from signature to signature: the first number"
        " is the mean over all timed samples, and the range is the shortest and longest"
        " signature observed. Regular Falcon compresses its signatures, so their length"
        " varies; liboqs allows up to 752 bytes for Falcon-512 and 1,462 for Falcon-1024."
        " Padded Falcon always uses 666 and 1,280 bytes. ECDSA's DER encoding takes at most"
        " 72 bytes for P-256.",
        "NIST category is the security level a post-quantum parameter set claims, from 1"
        " (as hard to break as AES-128) to 5 (AES-256). ECDSA P-256 and Ed25519 give about"
        " 128 bits of security against classical computers and none against a large"
        " quantum computer.",
    ] + warnings(run.metadata)
    write_markdown(os.path.join(directory, SIZES_TABLE + ".md"), "Key and signature sizes",
                   provenance(run.metadata), table, notes)


def write_times_table(run, directory):
    markdown_rows, csv_rows = [], []
    for scheme in run.order:
        row = run.summary[scheme]
        category = row["nist_pqc_category"]
        markdown_row = [scheme, category or "–", "{:,}".format(int(row["samples"]))]
        csv_row = [scheme, category, row["samples"]]
        for operation in OPERATIONS:
            stats = run.times[scheme][operation]
            markdown_row += [format_duration(stats["median"]), format_duration(stats["p95"])]
            csv_row += ["{:.2f}".format(stats["median"]), "{:.2f}".format(stats["p95"])]
        markdown_rows.append(markdown_row)
        csv_rows.append(csv_row)
    csv_header = ["scheme", "nist_category", "samples"]
    markdown_header = ["Scheme", "NIST category", "Samples"]
    for operation, name in OPERATIONS.items():
        csv_header += [operation + "_median_us", operation + "_p95_us"]
        markdown_header += [name + " median", name + " p95"]
    write_csv(os.path.join(directory, TIMES_TABLE + ".csv"), csv_header, csv_rows)

    metadata = run.metadata
    subtitle = provenance(metadata)
    if metadata.get("cpus_allowed"):
        subtitle += " · CPUs allowed: " + metadata["cpus_allowed"]
    if metadata.get("load_average_at_start"):
        subtitle += " · load average at start: " + metadata["load_average_at_start"]
    notes = [
        "Median: half of the timed samples were faster. It is the typical cost of one"
        " operation.",
        "p95: 95% of the timed samples were faster. It shows how slow the slow cases get."
        " ML-DSA signing and Falcon key generation repeat internal steps a random number"
        " of times, so their p95 sits well above their median by design.",
        "Samples: timed samples per scheme. Each scheme first ran {} untimed warm-up"
        " samples, then sampled until it had at least {:,} samples and {:g} s of measured"
        " time, up to {:,}. With only a few samples, p95 is close to the slowest sample."
        .format(metadata["warmup_samples"], metadata["min_samples"],
                metadata["min_time_seconds"], metadata["max_samples"]),
        "Each sample generated a fresh key pair, signed the same {:,}-byte message, and"
        " verified the signature.".format(metadata["message_bytes"]),
        "Times are rounded to three significant figures: µs = microseconds,"
        " ms = milliseconds, s = seconds. The CSV version and summary.csv give microseconds"
        " with two decimals; summary.csv also has the mean and standard deviation.",
    ] + warnings(metadata)
    write_markdown(os.path.join(directory, TIMES_TABLE + ".md"),
                   "Key generation, signing, and verification times", subtitle,
                   markdown_table(markdown_header, markdown_rows), notes)


def newest_run(results_dir):
    runs = sorted(entry for entry in os.listdir(results_dir)
                  if os.path.isfile(os.path.join(results_dir, entry, "summary.csv")))
    if not runs:
        sys.exit("no runs found in {}".format(results_dir))
    return os.path.join(results_dir, runs[-1])


def main():
    if len(sys.argv) > 2:
        sys.exit(__doc__)
    here = os.path.dirname(os.path.abspath(__file__))
    run_dir = sys.argv[1] if len(sys.argv) == 2 else newest_run(os.path.join(here, "results"))
    run = load_run(run_dir)
    plots_dir = os.path.join(run_dir, "plots")
    tables_dir = os.path.join(run_dir, "tables")
    os.makedirs(plots_dir, exist_ok=True)
    os.makedirs(tables_dir, exist_ok=True)
    for graph in GRAPHS:
        path = os.path.join(plots_dir, graph.filename + ".png")
        draw_graph(run, graph, path)
        print(path)
    write_sizes_table(run, tables_dir)
    write_times_table(run, tables_dir)
    for name in (SIZES_TABLE, TIMES_TABLE):
        for extension in (".md", ".csv"):
            print(os.path.join(tables_dir, name + extension))


if __name__ == "__main__":
    main()
