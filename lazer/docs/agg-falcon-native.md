# Native Falcon-512 aggregation

The C API in `src/labrados/agg_falcon.h` provides `aggregate` and
`verify`, plus buffer deallocation. It builds as `libaggfalcon.a` and
`libaggfalcon.so`. Everything runs in the caller's process. Fabric code is
unchanged.

## Build, test, run

Run from the LaZer directory:

```sh
cd /home/siddharth/cryptoprojects/hyperledger/lazer
make -j2 libaggfalcon.a libaggfalcon.so agg-falcon-bench
make -j2 check-agg-falcon check-agg-guard
make check-agg-falcon-liboqs
.build/agg-falcon-bench agg_pub_salt 8 256 3 distinct
.build/agg-falcon-bench default 33 256 3 distinct
.build/agg-falcon-bench naive 33 256 3 distinct
```

The liboqs test uses the existing `../fabric-lib-go/build/liboqs` installation.
For another installation, set `LIBOQS_PREFIX=/absolute/path` on that make command.
It links the shared aggregation library and signs with liboqs Falcon-512.
The other tests and benchmark link the static aggregation library and sign with
LaZer's bundled Falcon reference implementation.

`SIMD=auto` retains the existing build-time selection (portable on this AVX2
machine). `SIMD=portable` and `SIMD=avx512` remain available; only run an AVX-512
build on a CPU supporting the required instructions. The native build uses the
same SIMD adapter as the existing backend.

The runnable example is `examples/agg-falcon-bench.c`. Its arguments are:

```text
MODE COUNT MESSAGE_BYTES ITERATIONS distinct|shared
```

Modes are `naive`, `agg_pub_salt`, and `default`. Counts and iterations must be
positive. Messages may be empty or contain arbitrary bytes; the benchmark
constructs messages of the requested length. `distinct` generates a key pair
per signature; `shared` uses one key pair. Key generation and signing occur
before aggregation timing. Every measured proof is verified. Any error stops
the run with a nonzero exit status; it never substitutes another mode.

The runner prints each original compressed signature's actual byte length in
input order (`individual_signature_sizes_bytes`), including its salt and Falcon
header. The CSV reports aggregate/verify wall-clock milliseconds and:

- `individual_signatures_total_bytes`: sum of those original signature lengths.
- `proof_bytes`: joint cryptographic proof only, excluding salts and the envelope;
  zero in naive mode, which carries signatures instead of a joint proof.
- `public_salt_bytes`: 40 bytes per signature, already included in the aggregate.
- `naive_signature_payload_bytes`: original signature bytes excluding salts in
  naive mode; zero in public-salt mode.
- `serialization_overhead_bytes`: 16-byte envelope plus, in naive mode, two bytes
  per signature for its length.
- `aggregate_signature_bytes`: complete serialized API result, equal to
  `proof_bytes + public_salt_bytes + naive_signature_payload_bytes + serialization_overhead_bytes`.

These columns replace `total_proof_bytes` and `other_proof_bytes` to distinguish
the joint proof from the complete aggregate. Public keys and messages are not
included in these sizes. Default mode reports the actual selected format.
Aggregation includes
input signature verification, statement and parameter construction, proving,
and serialization. Verification includes statement and parameter
reconstruction, decoding, and proof verification. Repeat runs to characterize
variance; the first measured iteration is not discarded. There is no promise
of compression at small counts.

## API and ownership

```c
int aggregate(lazer_falcon_mode mode,
              const lazer_falcon_entry *entries, size_t count,
              lazer_falcon_bytes *proof);
int verify(lazer_falcon_mode mode,
           const lazer_falcon_entry *entries, size_t count,
           const uint8_t *proof, size_t proof_len);
```

Pass the mode directly on each call. There is no setup operation or proving /
verification artifact. This replaces the former `lazer_falcon_setup`,
`lazer_falcon_aggregate`, and `lazer_falcon_verify` API; callers must rebuild.
The proof remains version 3 with the same cryptographic statement and encoding.
The proof header's effective mode must match the requested mode (after resolving
`default`). The configured default threshold must agree between participants.
Invalid enum values return `LAZER_FALCON_BAD_ARGUMENT`; `agg_all` returns
`LAZER_FALCON_UNSUPPORTED`. Parameter generation still runs inside each
public-salt aggregate/verify call.

Each `lazer_falcon_entry` supplies a public key and the exact full message bytes.
Aggregate additionally requires its original compressed signature. Verify
ignores the signature fields: it only needs keys, messages, and the serialized
result containing salts and proof. Messages are not prehashed by the caller.
Keys may differ, messages may differ, and their order matters. The caller owns
input memory and must keep it valid and immutable for the duration of a call.
Release each successful output with `lazer_falcon_bytes_free` before reusing its
output struct. Errors leave output buffers empty.

Accepted inputs are unpadded Falcon-512: 897-byte keys beginning with `0x09`,
signatures beginning with `0x39`, 40-byte nonces, and strictly consumed compressed
signature data. Signature lengths are at most 752 bytes. Full original
signatures are verified before proving. No input signature is resampled.

- `naive`: carry and verify the full original signatures.
- `agg_pub_salt`: prove all signatures jointly with Dachshund + Pack, with public
  salts outside the Labrador proof and inside the returned serialized envelope.
- `default`: naive through `LAZER_FALCON_DEFAULT_THRESHOLD` endorsements
  (currently 243); public-salt above that threshold.
- `agg_all`: reserved and returns `LAZER_FALCON_UNSUPPORTED` from aggregate/verify.

No configured endorsement cap exists. Counts use `size_t`, with a 64-bit wire
count and checked size arithmetic. Allocation failure returns
`LAZER_FALCON_OUT_OF_MEMORY`. Parameter generation can return
`LAZER_FALCON_RESOURCE_LIMIT`: this backend has finite internal capacities
(including 200 inner-commitment slots, 150 transformed parts, and 50,000
polynomials per transformed part). These are backend constraints, not a promise
that every count below any particular number will succeed. There is no silent
fallback or automatic splitting into several proofs. Large hostile statements can consume substantial CPU and
memory; caller resource budgeting is separate from endorsement policy.

## Version 3 byte format

Version 1/2 proofs are rejected. Native proof bytes are not
interchangeable with in-memory Python demo objects or another backend profile.

Every result begins with a 16-byte header: `LZFP`, version 3, effective mode,
two zero bytes, and little-endian 64-bit count.

Naive mode then contains, for each entry, a little-endian 16-bit length and the
full compressed signature (including its salt).

Public-salt mode then contains exactly `count * 40` plaintext salt bytes in
entry order, followed by the joint proof:

1. Dachshund outer commitment polynomials.
2. Each Pack round's four-message storage, in the backend's allocation order;
   uncompressed rounds additionally carry 256 little-endian signed 32-bit
   projection coefficients.
3. The final opening witness, in backend vector order, as little-endian signed
   16-bit polynomial coefficients.

All polynomial/message counts and witness shapes are derived locally from the
public statement and parameters. No lengths, pointers, native structs, or
floating-point parameters are copied from the proof. Ring polynomials use the
existing `polz_bitpack` format with unique residues in `[0, q-1]`; decoding uses
aligned buffers and rejects noncanonical residues/padding. The profile fixes
`N=256`, `q=2^38-107`, and non-zero-knowledge Dachshund + Pack, matching the
Python aggregation demo's non-ZK selection. The decoder rejects incorrect
lengths, trailing data, wrong versions, modes and counts, and overflowing
projection norms before passing values to the verifier.

## Proof statement and correctness bounds

For each signature, Falcon's reference routines decode `s2`, compute
`c = HashToPoint(salt || message)`, reconstruct `s1`, and check
`||s1||^2 + ||s2||^2 <= 34,034,726`. Keys and targets are lifted to centered
integer coefficients in `[-6144, 6144]`.

The joint statement has, for each signature, one exact-norm vector `(s1,s2)`
with squared norm at most 34,034,726, and 18 degree-512 binary polynomials
`b[0]` through `b[17]`. Binary constraints use the existing backend machinery.
Let `U = 1 + x + ... + x^511`. The statement imposes

```text
s1 + h*s2 + 12289 * sum(2^k * b[k], k=0..17) = c + 12289*131072*U
```

in the degree-512 negacyclic extension of the existing degree-256 backend.
The auxiliary integer lifting is

```text
v = (c-s1-h*s2)/12289 = sum(2^k * b[k], k=0..17) - 131072*U.
```

It is **not a salt**. The binary vector precedes the exact-norm vectors in the
backend's input ordering. Its coefficients are bits, with the trivial squared
norm bound `18*512 = 9216` required by the existing binary-constraint interface.

For every accepted Falcon signature, Cauchy-Schwarz bounds each coefficient of
`h*s2` by `6144*floor(sqrt(512*34,034,726))`. Including `s1` and `c` gives an
integer numerator bound of 811,056,841, so each coefficient of `v` has magnitude
at most 65,999. Therefore `v + 131072*U` has nonnegative coefficients below
`2^18` and is represented exactly by the 18 binary polynomials. Every accepted
signature fits, without the demo's separate half-norm restriction or its
small-lifting resampling condition.

Conversely, *any* satisfying binary witness gives each coefficient of `v` in
`[-131072,131071]`. Together with the proven combined signature norm, every
coefficient of the integer equation's residual has absolute value at most

```text
811,056,841 + 12289*131072
= 2,421,800,649 < 2^38 - 107.
```

Consequently the proved equation cannot wrap modulo the backend modulus and
implies the Falcon equation modulo 12289. This uses exact binary constraints
instead of adding two more exact-norm vectors for a lifting decomposition;
the latter exhausted this backend's part capacity at 1,024 signatures.

Parameter generation is performed from the vector shapes and bounds before
allocating the full public coefficient matrices or witness. This profile has
only linear equations, whose coefficients do not affect backend parameter
selection. Backend capacity failures thus return before those large allocations.

The initial proof transcript uses domain-separated SHAKE256 over the protocol
profile, count, ordered full keys, length-framed full messages, and salts. The
backend uses its existing 16-byte transcript state and commitment parameters.
This implementation does not claim a new security level or replace the
security analysis of [the August 2024 revision of ePrint 2024/311](https://eprint.iacr.org/2024/311).
Its correctness also depends on the existing proof backend and its assumptions;
tests are not a new cryptographic security proof.

## Changes to existing cryptographic code

Three existing backend C files have small changes:

In `src/labrados/proofsystem.c`, under `LAZER_AGG_NATIVE`, `update_hash_polz` normalizes each polynomial to its
unique residue representation before hashing it. Hashing is streamed to avoid
a proof-length stack buffer. This makes the transcript agree with canonical
transport even when intermediate arithmetic uses partially reduced residues.
It changes the native protocol transcript, which is identified by version 3.
Without the build flag, the existing Python/backend behavior is unchanged.

In `src/labrados/labrador_core.c`, parameter selection clears the output norm
bounds for each candidate. Valgrind found a read of an uninitialized second
norm bound when a candidate has only one amortization part. Clearing the bounds
also prevents stale values from the preceding candidate. The intended bound
for an absent part is zero.

In `src/labrados/pack.c`, the two proof-size improvement tests run only when
parameter generation succeeds, avoiding reads of unset size estimates on
failure. These initialization/error-path fixes apply to the existing backend
as well as the native API; they do not alter the intended proving equations.

All other integration logic is in new `agg_*` files:

- The statement uses one combined Falcon norm and a binary lifting vector;
  it uses existing exact-norm proofs, binary constraints, and extension-ring
  linear constraints.
- A private backend build redirects allocation and explicit `exit`/`abort`
  calls to tracked allocations and a C `setjmp`/`longjmp` error boundary.
  All backend allocations receive at least 64-byte alignment because some
  containers embed SIMD objects. This changes error/ownership handling, not
  proof arithmetic, randomness distributions, or acceptance bounds.
- A mutex serializes calls into that private backend because its commitment
  key is global. Its allocations and commitment-key state are reset after
  success or failure. The public API is usable concurrently, with public-salt
  backend work serialized. No worker process or process-wide signal handler
  is installed. This handles explicit backend failures and allocation failure;
  it is not protection against arbitrary memory-corruption bugs in C.
- Private backend symbols are localized in the static bundle and hidden in
  the shared library. Existing LaZer/Python backend instances keep their state.

Falcon decoding, hashing-to-point, verification, norm acceptance, and the
Dachshund/Labrador proving/reduction algorithms were not rewritten.

## Validation

The native regression tests cover distinct keys, empty and binary messages,
a valid signature exceeding the demo's half-norm bound, default counts 32/33,
naive count 4,097, salts outside the joint proof, verification without original
signatures, altered keys/messages/salts/order/proof bytes, truncation, trailing
bytes, unsupported full-salt mode, arithmetic size rejection, concurrent verification, and explicit rejection
when the backend cannot generate parameters for 4,097 public-salt endorsements. Expected
rejection tests may print backend verification diagnostics to stderr.

`check-agg-guard` injects allocation failures at multiple points, then checks
that later prove/verify calls still work; it also exercises the fatal-error
boundary. `check-agg-falcon-liboqs` uses actual liboqs keys and signatures on
messages of lengths 0, 3, and 4,097.

Validation on this AVX2 machine also included:

- `make -j2 all check-simd-backends`: passed.
- Compilation of the native bridge and modified core files with the existing
  AVX-512 flags: passed (not executed on this CPU).
- Valgrind: allocation/failure recovery and a complete final-profile
  prove/verify run completed with zero errors and no leaked blocks.
  ASan/UBSan could not link because the host's sanitizer runtime libraries
  were absent; they are not claimed as passing checks.
- A real 1,024-signature public-salt aggregate (shared key, empty messages)
  generated and verified: 209,680 bytes total, including 40,960 salt bytes.

For a larger run:

```sh
.build/agg-falcon-bench agg_pub_salt 1024 0 1 shared
```

An illustrative three-run benchmark with 8 distinct keys and 256-byte messages
reported a mean aggregation time of 8,061.863 ms and mean verification time of
6,551.743 ms. Each serialized result was 135,632 bytes, including 320 salt
bytes. These are local measurements, not a comparison to the paper or a claim
that the configured default threshold is optimal.

## Native API simplification

Removed setup and its two 12-byte configuration artifacts. The exported
operations are now `aggregate(mode, ...)` and `verify(mode, ...)`, plus
`lazer_falcon_bytes_free`. Tests, benchmark, and library exports use these names;
the benchmark no longer reports setup timing. No proving equations, Falcon
acceptance checks, randomness, or proof serialization changed for this API edit.
The private backend's existing witness-checking function named `verify` is
renamed to `agg_backend_witness_verify` by a private-build macro to avoid
colliding with the new public symbol. Its implementation is unchanged.
