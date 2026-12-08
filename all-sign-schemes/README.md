# Go signature benchmark

The benchmark covers ECDSA P-256 with SHA-256 and Ed25519 from the Go
standard library, ML-DSA-44/65/87 and all 12 pure SLH-DSA parameter sets
from CIRCL, and Falcon-512, Falcon-1024, Falcon-padded-512, and
Falcon-padded-1024 from liboqs. [CIRCL signature APIs][circl] ·
[liboqs Falcon parameter sets][falcon]

## Run

From the repository root:

```sh
cd all-sign-schemes
./run.sh            # measure every scheme with the default settings
python3 plot.py     # make graphs and tables for the newest run
```

All paths below are relative to this `all-sign-schemes` folder.

A run with the default settings takes about two minutes. Run it on one
dedicated core: on a CHPC Granite node, an unpinned process that moved between
cores measured SLH-DSA with SHA2 about three times slower. On a Slurm cluster,
start it as a one-core job step inside an allocation:

```sh
srun -n1 -c1 ./run.sh
```

Each run creates its own directory, `results/<date>_<time>_<host>/`:

| File | Contents |
|---|---|
| `summary.csv` | One row per scheme: sizes, sample count, and the mean, median, 95th percentile, and standard deviation of each operation in microseconds |
| `samples.csv` | One row per timed sample: key generation, signing, and verification time in nanoseconds, plus the signature length |
| `metadata.json` | Host, CPU model, allowed CPUs, load average, Slurm job ID, Go and liboqs versions, message fingerprint, and the sampling settings. `complete` is `false` until the run finishes |
| `plots/` | Created by `python3 plot.py`, one graph per file: `signing_time_vs_signature_size.png`, `verification_time_vs_signature_size.png`, `key_generation_time_vs_public_key_size.png`, and `key_generation_time_vs_private_key_size.png` |
| `tables/` | Created by `python3 plot.py`, each table as Markdown (`.md`) and CSV (`.csv`): `key_and_signature_sizes` and `key_generation_signing_verification_times` |

The program prints progress to standard error and the run directory to
standard output. It writes each scheme's rows as soon as that scheme
finishes, so an interrupted run keeps its completed schemes.
`python3 plot.py results/<run>` makes the graphs and tables for a specific run.
The script needs only matplotlib and NumPy.

The graphs and the time table report each operation's median, the typical
cost of one operation, and its 95th percentile, which shows how slow the slow
cases get. In the graphs, the marker is the median and the vertical line spans
the 5th to 95th percentile. The mean is left out of both: a long tail of slow
samples, as in ML-DSA signing, pulls it well above the typical time. The size
table gives exact sizes; for signatures whose length varies (regular Falcon and
ECDSA), it gives the mean and the observed range.

On the first run, the launcher calls [setup.sh](setup.sh). Setup downloads and
verifies the pinned [liboqs 0.15.0][liboqs] source archive, builds the four Falcon
variants, and statically links them into `.deps/pq-sig-bench`. It uses Go 1.25 or
newer when available and downloads a local Go toolchain on Linux and macOS
with x86-64 or ARM64 when needed. Go resolves the module dependencies from
`go.mod` and checks them against `go.sum`.

Setup needs internet access on the first run. It installs missing build tools
through `apt-get` on Debian and Ubuntu, `dnf` on Fedora, or Homebrew on macOS.
Linux package installs may prompt for `sudo`. On macOS, install Apple's Command
Line Tools with `xcode-select --install` if needed. Windows users can run the
Linux setup under WSL. Other systems need a C compiler, CMake, Make, curl,
`pkg-config`, and tar already available.

Use `./setup.sh` to build without running the benchmark. If you already have
the verified source archive, set `LIBOQS_ARCHIVE` to its path to skip the
liboqs download. After setup, `./run.sh` reuses the built executable when the
source is unchanged. Compute nodes often lack internet access, so build on a
login node after changing the source. You can also run `.deps/pq-sig-bench`
directly offline; it then writes to `results/` in the current directory.

## Options

| Option | Default | Meaning |
|---|---|---|
| `-warmup N` | 2 | Untimed samples per scheme before measuring |
| `-min-samples N` | 10 | Minimum timed samples per scheme. A bare number as the first argument to `run.sh` sets it |
| `-min-time D` | `2s` | Minimum measured time per scheme, such as `500ms` or `5s` |
| `-max-samples N` | 10000 | Maximum timed samples per scheme |
| `-message-bytes N` | 1024 | Length of the shared message |
| `-results-dir DIR` | `results` | Directory that receives one subdirectory per run |

The program generates the message once with `crypto/rand` and uses its exact
bytes for every sample of every scheme. `metadata.json` records its SHA-256
fingerprint.

## Sampling

Each scheme first runs `-warmup` untimed samples. These absorb one-time costs
such as building lookup tables and loading code, which would otherwise inflate
the first timed sample: Ed25519's first key generation took 50 to 180 times as
long as later ones in our tests. The program then collects garbage, so the timed samples
do not pay for earlier work.

Each scheme then keeps taking timed samples until it has at least
`-min-samples` samples and at least `-min-time` of measured time, and stops at
`-max-samples`. One sample costs from tens of microseconds for ML-DSA to about
two seconds for SLH-DSA-SHAKE-192s, so a single sample count would either
starve the fast schemes or take hours on the slow ones. With the defaults,
fast schemes get thousands of samples, while the slow SLH-DSA "s" variants
stop at 10, where each sample already lasts long enough that brief
interruptions barely change it. Measured time counts only the timed
operations, not warm-up or bookkeeping.

## Measurements

- `classical_security_bits` reports nominal classical strength. For
  post-quantum schemes it shows the classical strength of the NIST category's
  reference problem. Categories 1 and 2 both show 128 bits and use AES-128
  key search and SHA-256 collision search, respectively. Categories 3 and 5
  use AES-192 and AES-256 key search. `nist_pqc_category` gives the parameter
  set's claimed category and is blank for ECDSA and Ed25519.
  [NIST evaluation criteria][nist-categories] · [FIPS 204][fips204] ·
  [FIPS 205][fips205] · [liboqs Falcon parameter sets][falcon]
- Each sample generates a fresh key pair, signs the shared message, and
  verifies the resulting signature. Each operation is timed in nanoseconds.
  `summary.csv` reports, in microseconds, the mean, the median, the 95th
  percentile (`p95`, interpolated linearly between ranks), and the sample
  standard deviation. Prefer the median on shared machines, because a few
  slow samples move it much less than the mean. With few samples, `p95` lies
  close to the slowest sample. ECDSA includes SHA-256 hashing in signing and
  verification. Falcon timings include cgo calls and the output buffer
  allocations in the Go wrapper.
- ML-DSA signing and Falcon key generation repeat internal steps a random
  number of times, so their times vary from sample to sample by design.
- Public and private key sizes are measured on the first timed sample,
  outside the timed operations. ECDSA uses a SEC 1 uncompressed public point
  and a fixed-width private scalar. Ed25519 uses Go's 64-byte private key
  representation. ML-DSA and SLH-DSA use CIRCL's binary key encodings,
  and Falcon uses liboqs's raw key buffers.
- Signature sizes are the mean, minimum, and maximum observed lengths in bytes.
  ECDSA uses ASN.1 DER, and regular Falcon uses the actual length returned
  by liboqs. ML-DSA uses CIRCL's deterministic scheme API. SLH-DSA uses
  randomized pure signing with an empty context.

[liboqs]: https://github.com/open-quantum-safe/liboqs/tree/0.15.0#quickstart
[circl]: https://github.com/cloudflare/circl/tree/v1.6.5/sign
[falcon]: https://github.com/open-quantum-safe/liboqs/blob/main/docs/algorithms/sig/falcon.md
[nist-categories]: https://csrc.nist.gov/projects/post-quantum-cryptography/post-quantum-cryptography-standardization/evaluation-criteria/security-%28evaluation-criteria%29
[fips204]: https://csrc.nist.gov/pubs/fips/204/final
[fips205]: https://csrc.nist.gov/pubs/fips/205/final
