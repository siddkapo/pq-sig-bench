# Go signature benchmark

The benchmark covers ECDSA P-256 with SHA-256 and Ed25519 from the Go
standard library, ML-DSA-44/65/87 and all 12 pure SLH-DSA parameter sets
from CIRCL, and Falcon-512, Falcon-1024, Falcon-padded-512, and
Falcon-padded-1024 from liboqs. [CIRCL signature APIs][circl] ·
[liboqs Falcon parameter sets][falcon]

## Run

```sh
./run.sh 1 > results.csv
```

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
source is unchanged. You can also run `.deps/pq-sig-bench` directly offline.

Pass the iteration count as the first argument or use `-iterations N`.
Use `-message-bytes N` to set the shared message length. The defaults are
5 samples per scheme and a 1,024-byte message. A full run can take several
minutes. The program generates the message once with `crypto/rand` and uses
its exact bytes for every sample of every scheme.
It prints the message's SHA-256 fingerprint and runtime details to standard error.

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
  verifies the resulting signature. The CSV reports the arithmetic mean
  for each operation in nanoseconds. ECDSA includes SHA-256 hashing in
  signing and verification. Falcon timings include cgo calls and the
  output buffer allocations in the Go wrapper.
- Public and private key sizes are measured on the first sample, outside
  the timed operations. ECDSA uses a SEC 1 uncompressed public point and a
  fixed-width private scalar. Ed25519 uses Go's 64-byte private key
  representation. ML-DSA and SLH-DSA use CIRCL's binary key encodings,
  and Falcon uses liboqs's raw key buffers.
- Signature sizes are the mean, minimum, and maximum observed byte lengths.
  ECDSA uses ASN.1 DER, and regular Falcon uses the actual length returned
  by liboqs. ML-DSA uses CIRCL's deterministic scheme API. SLH-DSA uses
  randomized pure signing with an empty context.

[liboqs]: https://github.com/open-quantum-safe/liboqs/tree/0.15.0#quickstart
[circl]: https://github.com/cloudflare/circl/tree/v1.6.5/sign
[falcon]: https://github.com/open-quantum-safe/liboqs/blob/main/docs/algorithms/sig/falcon.md
[nist-categories]: https://csrc.nist.gov/projects/post-quantum-cryptography/post-quantum-cryptography-standardization/evaluation-criteria/security-%28evaluation-criteria%29
[fips204]: https://csrc.nist.gov/pubs/fips/204/final
[fips205]: https://csrc.nist.gov/pubs/fips/205/final
