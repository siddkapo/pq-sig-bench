# Fabric variant benchmark

Measures throughput, latency and transaction size of four builds of the same
Fabric, pinned in [versions.env](versions.env): `classic` (ECDSA), `pq`
(Falcon-512), `pq-agg` (Falcon-512 with per-transaction aggregation) and
`pq-agg-reg` (the same, with registry references for endorser identities).

Each job takes 4 nodes. It runs the variants one after another, in random
order, each on a freshly created network:

| Node | Runs |
|---|---|
| 1 | the orderer (one Raft node) and the admin commands |
| 2 | Org1's peer, which is the Gateway the driver uses, and its chaincode |
| 3 | Org2's peer and its chaincode |
| 4 | the load driver |

- Every transaction is endorsed by both peers (`AND('Org1MSP.peer','Org2MSP.peer')`).
- Each transaction writes one new 100-byte value, so there are no read conflicts.
- TLS is on, the state database is LevelDB, and the chaincode runs as a service (no Docker).
- Ledgers go on node-local disk.

The driver sends at a fixed rate without waiting for earlier transactions. For
each rate in `RATES` it warms up, measures, then waits for outstanding
transactions. It records each transaction's endorse, submit and commit times,
and the bytes of every committed transaction.

## Build

Build on the node type you will run on: lazer compiles with `-march=native`.
The build also needs internet access.

```sh
module load gcc/13.4.0 cmake go   # lazer needs GCC 13.2 or newer; Go fetches 1.26.4 itself
IMAGES=0 scripts/build.sh         # Fabric binaries for the four variants, without Docker images
scripts/build-tools.sh            # the driver per variant, the chaincode, the chaincode-as-a-service builder
```

Both scripts take variant names to build only some of them. `build-tools.sh`
needs the clones that `build.sh` leaves in `src/`.

## Run

Submit from this folder, with the same modules loaded; the job inherits your
environment. The `pq-agg-reg` registration step runs `go run` with cgo.

```sh
# Pilot: short steps, to see where each variant saturates
RATES=200,400,800,1600,3200 WARMUP=30s DURATION=60s sbatch -A <account> -p <partition> [-C <feature>] scripts/run.sh

# Measured runs: one job per repetition
RATES=<rates from the pilot> sbatch -A <account> -p <partition> [-C <feature>] scripts/run.sh
```

`scripts/run.sh pq pq-agg` runs only those variants. The script asks for 4
exclusive nodes and 4 hours. With the defaults, a job takes about 2.5 hours:
about a minute of setup per variant, then 6 rates × (1 + 5) minutes.

Settings, as environment variables:

| Variable | Default | Meaning |
|---|---|---|
| `RATES` | `200,400,800,1200,1600,2000` | offered transactions per second, one step each |
| `WARMUP` | `60s` | per step, before measuring |
| `DURATION` | `300s` | measured time per step |
| `DRAIN` | `120s` | longest wait for outstanding transactions after a step |
| `VALUE_BYTES` | `100` | bytes written per transaction |
| `CONNECTIONS` | `8` | driver's gRPC connections to the Gateway |
| `BATCH_TIMEOUT` | `0.5s` | block cutting |
| `MAX_MESSAGE_COUNT` | `200` | transactions per block |
| `PREFERRED_MAX_BYTES` | `4 MB` | above 200 of the largest (`pq`) transactions, so blocks never fill by size |
| `ABSOLUTE_MAX_BYTES` | `10 MB` | |
| `RESULTS` | `results` | where results go; must be visible from all nodes |
| `DATA_ROOT` | `/scratch/local/$USER/$SLURM_JOB_ID` | ledgers; node-local |

Outside Slurm, `scripts/run.sh` runs everything on the current host. For example,
`RATES=20,40 WARMUP=5s DURATION=20s scripts/run.sh classic` is a check that takes
about two minutes.

## Results

Each job writes `results/<job>-<date>/<variant>/`:

| File | Contents |
|---|---|
| `settings.env`, `run.json` | settings, hosts, CPU model and Fabric commit |
| `steps.csv` | per rate: when warm-up and measurement started and ended, transactions sent and skipped |
| `transactions.csv.gz` | per transaction: rate step, warm-up or measured, send, endorse, submit and commit times (ns), status |
| `blocks.csv` | per block, as the Gateway's peer delivered it: time received, transactions, valid ones, bytes |
| `tx_sizes.csv.gz` | per committed transaction: bytes, split into client identity, client signature, endorser identities, endorsement signatures and aggregate |
| `metrics-*.txt` | each node's Prometheus metrics at the end |
| `logs/` | driver, nodes, chaincode, and every admin command (`admin.log`) |
| `network/` | generated crypto material and configuration |

If a variant fails, the job logs it and goes on with the next.

## Summarize

```sh
module load python/3.10.3   # for the plot; the tables need only python3
python3 analysis/summarize.py results/<job1> results/<job2> results/<job3> --out results/summary
```

It prints two tables and writes them as `summary-variants.csv` and
`summary-steps.csv`, plus `plots/throughput-latency.png` when matplotlib is
available. With several jobs, each number is the median across them.

- **Throughput:** valid transactions in the blocks received during a step's
  measured window, divided by the window's length.
- **Latency:** for valid transactions sent during the window, from the driver
  starting the transaction to the Gateway's peer reporting it committed. It is
  split into endorse (in `pq-agg` and `pq-agg-reg`, this includes the
  Gateway's check of both endorsements and the aggregation), submit, and
  commit.
- **Max sustainable throughput:** the highest throughput among steps where
  throughput is at least 95% of the offered rate, at most 0.1% of transactions
  failed, were skipped or were still outstanding, and p95 latency is at most
  2 s. Change these limits with `--min-ratio`, `--max-failed` and
  `--max-p95-ms`.
- **Latency comparison:** latency is also reported at the highest rate that
  every variant sustains.
- **Transaction size:** bytes per valid transaction. The client identity
  counts twice, because each Fabric transaction carries it in the payload
  header and again in the action header.

A local run gave these transaction sizes, for a sanity check:

| Variant | Bytes |
|---|---|
| `classic` | 4.1 KB |
| `pq` | 10.9 KB |
| `pq-agg` | 10.9 KB |
| `pq-agg-reg` | 6.8 KB |
