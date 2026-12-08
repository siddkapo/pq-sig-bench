lazer
=====
A library for lattice-based zero-knowledge proofs.


Dependencies
------------
The following hardware and software is required to build
and run lazer:

- Linux amd64 / x86-64 system
- kernel version >= 4.18
- AVX2, FMA and AES instruction set extensions; AVX-512 is optional (see below)
- gcc compiler >= 13.2
- make >= 4.2, cmake >= 3.26
- sagemath >= 10.2
- python3 >= 3.10, its development package and the cffi package 

The following software is required to build the documentation:

 - sphinx >= 5.3 and the sphinxcontrib-bibtex package

CPU selection
-------------

Build from this repository's root. `make all` selects the original AVX-512
implementation when the build CPU supports all of Labrador's required
extensions (F, BW, DQ, VL, VBMI, VBMI2, VNNI, and VAES). Otherwise it selects
the portable instruction implementation, using AVX2 and scalar operations.
The complete library still requires AVX2, FMA and AES for its existing Falcon
and AES code; this is not a port to older x86 CPUs or other architectures.

```
make simd-info                       # show the selected implementation
make -j2 all                         # automatic selection (SIMD=auto)
make -j2 all SIMD=portable           # force compatible instructions
make -j2 all SIMD=avx512             # force original AVX-512 instructions
make -j2 check-simd-backends          # instruction, AES, polynomial, proof and hash checks
```

Selection happens at **build time**, not when the library is loaded. Rebuild
on each destination machine: these builds use `-march=native`. A forced
`SIMD=avx512` build must only be run on a CPU/OS supporting all required
instructions. Changing SIMD modes automatically rebuilds the affected targets.
Do not build different modes concurrently in the same checkout.

The portable path uses bundled, pinned SIMDe headers plus compatibility
helpers for missing instructions; native builds bypass them. The cryptographic
algorithms and proof parameters are unchanged. Record the selected SIMD mode
with benchmark results: portable timings are not native AVX-512 timings.

The standalone `src/lattice-hash` Makefile accepts the same flags. The upstream
`src/labrados` Makefile is unmodified; use the root targets above for
the portable build and its tests. `make -C python` checks the Python binding
structure sizes, alignments and field offsets against the backend before
building the extension.

The package was tested on Ubuntu 20.04 LTS and RHEL 8.10
with an 11th Gen Intel Core i7-11850H @ 2.50GHz and
with the dependencies' versions equal to the listed above.
We assume that it works with greater versions as well,
as long as they are backward compatible. It *may*
work with lesser versions as well.
Note that during compilation, the cpu_features package
will be cloned from GitHub, so also git and an internet
connection are required.


Building the library
--------------------
To reproduce the results from the paper "The LaZer Library: Lattice-Based Zero Knowledge and Succinct Proofs for Quantum-Safe Privacy", check out commit
`10eafeca4cd53ff4fc54193dce904dbd0026fefd`.

To reproduce the results from the paper "A Toolkit for Succinct Lattice-Based Zero Knowledge Proofs", check out commit
`51baa16c4a642ad90b964b9c1592c230aa0c0941`.

Labrador is vendored in `src/labrados` from
`lazer-crypto/labrador` revision `c1ae0e612d5accd9e7d9d1c264951c1afe949c83`,
with LaZer integration changes. Its upstream license is included in that directory.
To build the LaZer C library, run `make all` from the base directory.

To build lazer's python module, change to the `python` subdirectory and run:

`make`

(If this step fails, check that the python development package is installed.)

Now continue with the section corresponding to the commit you chose in the beginning.


The LaZer Library: Lattice-Based Zero Knowledge and Succinct Proofs for Quantum-Safe Privacy
============================================================================================

Building and viewing the documentation
--------------------------------------
To build the html documentation, change to the `docs` subdirectory and run:

`make html`

(If you have multiple python versions installed, make sure sphinx uses the same version that was used to build the python module.)

To view the documentation open `build/html/index.html` in a browser e.g.:

`firefox build/html/index.html`


Building the C demos
--------------------
The `demos` subdirectory has the C demos:

- a blind signature implementation in `blindsig` 
- a PoK of Kyber1024 secrets (paper section 3.2,3.3) in `kyber1024`

To build a demo, go to the corresponding subdirectory and run:

`make`

This creates an executable called `<name>-demo`.
Run the demo via:

`./<name>-demo`


Building and running the python demos for linear relations with norms
---------------------------------------------------------------------
In the `python` subdirectory are all the python demos mentioned in the paper:

- an anonymous credentials (paper section 6.2) in `anon_cred` 
- a blind signature implementation in `blindsig` 
- a PoK of Kyber1024 secrets (paper section 6.1) in `kyber1024`
- the proof required in the Swoosh NIKE in `swoosh` 
- a proof for the general lattice relation As=t in `demo`

To build a demo, go to the corresponding subdirectory and run:

`make`

Each demo is implemented in a python script with the same name as its directory i.e., `<demo>.py`. To run a demo,
go to the corresponding subdirectory `<demo>` and run:

`python3 <demo>.py`


Running the python demo for LaBRADOR
------------------------------------
An aggregate signature (paper section 6.3) implementation is in the `python` subdirectory.

From the repository root, run:

```
make -j2 all
make -C python
cd python/agg_sig
python3 -u agg_sig.py
```

Success requires both `Simple Verify = True` and `Pack Verify = True`.
The demo defaults to 1,024 signatures and a shared key. It generates Falcon
preimages and applies its own norm filtering; it does not consume serialized
Fabric endorsements.

Falcon-512 aggregation Go API
----------------------------

The `github.com/siddkapo/lazer/golang/aggregation` package wraps the native
aggregation API through cgo. It accepts real unpadded liboqs Falcon-512
signatures and runs in the calling process.

```go
type Mode uint8

const (
    ModeNaive Mode = iota + 1
    ModePublicSalt
    ModeDefault
    ModeAllSalts // Reserved; returns ErrUnsupported.
)

type PublicInput struct {
    PublicKey []byte
    Message   []byte
}

type Endorsement struct {
    PublicInput PublicInput
    Signature   []byte
}

type AggregateSignature []byte

func Aggregate(mode Mode, endorsements []Endorsement) (AggregateSignature, error)
func Verify(mode Mode, inputs []PublicInput, aggregate AggregateSignature) error
```

`Aggregate` validates the input signatures and returns the serialized aggregate.
Supply raw 897-byte public keys, the exact full messages signed, and signatures
at their actual lengths. `Verify` accepts the ordered public inputs and returns
`nil` on success. Preserve the endorsement order when constructing its inputs.
The aggregate includes its header and public salts. The wrapper manages native
memory and returns Go-owned bytes. Keep input slices immutable during calls.
Errors support `errors.Is` with the package's exported sentinel errors.

`ModeNaive` bundles individual signatures. `ModePublicSalt` produces a joint
Dachshund/Labrador proof with public salts. `ModeDefault` selects naive through
the native configured threshold (currently 243), and public-salt above it.
Pass the mode directly on each call; no setup call is required.

Build and test from the LaZer root on Linux with Go, cgo, a C compiler, and pkg-config:

```sh
make -j2 install-aggfalcon PREFIX=$PWD/.build/aggfalcon
cd golang/aggregation
PKG_CONFIG_PATH=$PWD/../../.build/aggfalcon/lib/pkgconfig CGO_ENABLED=1 go test ./...
```

Go applications find the installed archive through pkg-config (`aggfalcon`),
so they can depend on the package as an ordinary or vendored module. Install
the native archive on the machine that runs the binaries. See the
[Go package instructions](golang/aggregation/README.md) and
[native API documentation](docs/agg-falcon-native.md) for further details.


Generating the demos' proof parameters from a specification
-----------------------------------------------------------

A demo's proof parameters are specified in files named `*params.py` in the demo's subdirectory. For convenience, the code gererated from those specifications is included in the package (the `*params.h` header files) such that make only runs the code generator when the specification is changed (or when the header file was deleted).
Since the code generator is a sagemath script (`scripts/lin-codegen.sage`) that calls the lattice-estimator multiple times, the code generation process may take multiple minutes, especially for large parameter set, like for Swoosh.

The code generator can be used from the `scripts` subdirectory via:

`sage lin-codegen.sage <specification> > <headerfile>`


Instructions for artifact evaluation and result reproduction
------------------------------------------------------------

1. Set up a system that meets lazer's requirements decribed above.
2. Obtain and build the library and demos as described above.
3. The code for kyber proof in C from sections 3.2, 3.3 was extended by a main function and sample inpts and is available as a runnable demo in `demos/kyber1024/kyber1024-demo`.
4. The code for kyber proof in python from section 6.1 is available as a runnable demo in `python/kyber1024/kyber1024.py`.
5. The code for the anonymous credentials from section 6.2 is avalable as a runnable demo in `python/anon_cred/anon_cred.py`.
6. The code for the aggregate signature from section 6.3 is available as a runnable demo in `python/agg_sig/agg_sig.py`.
7. Detailed descriptions of the demos are in the documentation.
8. If you want to do anything beyond verifying the paper's results, check out the documentation of the python module's interface.


A Toolkit for Succinct Lattice-Based Zero Knowledge Proofs
==========================================================

Building the benchmarks
------------------------
To build the benchmarks, change to the `python/succinct_zkp` subdirectory and run `make`:

`cd python/succinct_zkp`

`make`

Instructions for artifact evaluation and result reproduction
------------------------------------------------------------

1.   Set up a system that meets the dependencies decribed above.
2.   Download and build the library as described above.
3.   Build the benchmarks as described above.
4.   Run the following benchmarks from the `python/succinct_zkp` subdirectory:
     - `python3 benchmark_expansion.py` (corresponds to Table 1)
     - `python3 benchmark_compression.py` (corresponds to Table 2)
     - `python3 benchmark_membership_proof.py` (corresponds to Table 3)
     - `python3 benchmark_blind_sign.py` (corresponds to Table 4)

The timings reported in the paper correspond to the medians printed when running the above benchmarks on a single core of an Intel Tiger Lake-H CPU.


