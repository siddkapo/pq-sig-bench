# Falcon-512 aggregation benchmark

`run.sh` runs lazer's `agg-falcon-bench` in each aggregation mode (`naive`,
`agg_pub_salt`, and `default`) for 1, 2, 4, ..., 2,048 signatures. Every
signature has its own key pair (`distinct`) and its own 256-byte message.
`plot.py` turns a run into graphs and a summary table.

## Run

On a compute node, from the `lazer` folder:

```sh
module load gcc/13.4.0 python/3.10.3   # GCC 13.2+ for lazer; a Python with matplotlib
srun -n1 -c1 bench/run.sh              # all modes and counts, 10 iterations per point
python3 bench/plot.py                  # graphs and table for the newest run
```

CHPC's default gcc (8.5) is too old for lazer. Its system `python3` has
matplotlib on the login nodes, but a compute node may lack it; the
`python/3.10.3` module has it on any node.

The aggregation is single-threaded. `srun -n1 -c1` runs it as a one-core job
step inside your allocation, so it does not move between cores. Adding up
points timed one by one on a Zen 4 login node, the full sweep takes roughly 10
minutes, mostly in `agg_pub_salt` (and `default`, which uses it) at 512 and
1,024 signatures. The 1,024-signature points use about 3 GB of memory, so the
job step needs at least 4 GB.

`bench/run.sh -c 1,4,16 -i 3` is a quick check that takes under half a minute,
including the build.

## Options

| Option | Default | Meaning |
|---|---|---|
| `-i N` | 10 | Timed aggregate and verify calls per point (the benchmark's `ITERATIONS`) |
| `-m MODES` | `naive,agg_pub_salt,default` | Comma-separated modes to run |
| `-c COUNTS` | `1,2,4,...,2048` | Comma-separated numbers of signatures |
| `-o DIR` | `bench/results` | Directory that receives one subdirectory per run |

For each count, the script runs every mode before going to the next count, so
an interrupted run still has all modes for the counts it finished. A point that
fails is recorded and the run continues.

## Results

Each run creates `results/<date>_<time>_<host>/`:

| File | Contents |
|---|---|
| `samples.csv` | One row per timed iteration: mode, number of signatures, and the benchmark's CSV columns (aggregate and verify time in ms, and the size columns) |
| `points.csv` | One row per mode and number of signatures: exit status, wall time, key generation and signing time, peak memory (KiB), and the error for a failed point |
| `metadata.json` | Host, CPU model, allowed CPUs, Slurm job ID, compiler, what `-march=native` meant, SIMD backend, lazer commit, a hash of the binary, and the settings. `complete` is `false` until the run finishes |
| `logs/` | The benchmark's full output for each point, as `<mode>-<signatures>.txt` |
| `build.log` | The build's output |
| `plots/` | Made by `plot.py`: aggregation time, verification time, aggregate signature size, and size per signature, each against the number of signatures |
| `tables/` | Made by `plot.py`: `summary.md` to read and `summary.csv` with every column, including the fastest and slowest iteration |

`python3 bench/plot.py results/<run>` plots a specific run. It needs only
matplotlib (see Run above). The graphs show the median of the iterations, with a vertical
line from the fastest to the slowest, and give every measured count the same
width on the x axis, whatever its value. They mark failed points with an ×, and
a footer warns when the run was unfinished, not pinned to one core, or
outside Slurm.

## What to know

- **`agg_pub_salt` fails at 2,048 signatures.** The proof backend's parameter
  generation accepts at most 1,440 signatures and returns status 5 above that
  ("too many individual witness parts to be handled by Labrador"). The limit
  depends only on the count, so it fails on every machine, and `default` fails
  with it. `naive` has no such limit.
- **`default`** uses `naive` up to `LAZER_FALCON_DEFAULT_THRESHOLD` (243)
  signatures and `agg_pub_salt` above, so its points repeat those of the other
  two modes. The graphs draw it as a wide band under them.
- **What is timed.** Aggregation includes checking every input signature,
  building the statement and proof parameters, proving, and serializing.
  Verification includes rebuilding the statement and parameters, decoding, and
  checking the proof. Key generation and signing happen first and are not
  timed. The benchmark does not discard the first iteration, so the median is
  more reliable than the mean.
- **Every run rebuilds the benchmark.** The build uses `-march=native`, which
  means something different on each CPU model, and the Makefile does not notice
  when it changes. A binary built on a login node or another node type would
  otherwise be reused. The rebuild takes about 10 seconds. The script then
  times a private copy of the binary, so rebuilding lazer during a run cannot
  change the code it measures. `SIMD=portable bench/run.sh` builds lazer's
  portable backend instead of AVX-512.
