# Benchmark methodology

Results: [benchmark-results.md](benchmark-results.md). What was learned from them:
[performance-analysis.md](performance-analysis.md).

## Running

```sh
scripts/run_benchmarks.sh                 # everything, about 4 minutes, rewrites benchmark-results.md
build/bench/benchmarks/titan_bench --filter engine,index --quick
scripts/ab_bench.py OLD_BINARY NEW_BINARY --rounds 8
```

The harness is a few hundred lines in `benchmarks/`. Google Benchmark was considered; it reports means
and standard deviations of iterations, and what is needed here is latency percentiles, paired A/B runs
and open-loop load.

## Timer

`mach_absolute_time` on macOS, `CLOCK_MONOTONIC_RAW` on Linux. On the M3 the counter runs at 24 MHz: one
tick is 41.67 ns, and a read costs about 5 ns. Most engine operations are shorter than a tick, so:

- **Operation latency** is measured over batches of 32 and divided. The mean is sound. The percentiles
  describe batches; a single slow operation inside one is diluted by a factor of 32. An event that
  slows a whole batch (as the hash problem did) shows fully.
- **Mixed workload and ITCH per-message latency** time every operation individually. Values are
  multiples of 41.67 ns and include one timer read. A p50 of 41.7 means "one tick or less"; the tail is
  where these numbers are useful.
- **Throughput** is measured in a separate pass with no timer reads inside the loop.

## Workloads

- *Single operations*: one instrument, 20,000 resting orders, prices geometric around the mid. Setup
  and cleanup for each batch are untimed. Each call is the whole `MatchingEngine::process`: validation,
  risk, book, events delivered to a sink that consumes every field it is given.
- *Mixed*: a million commands recorded once from the seeded workload generator (8 instruments, 32
  clients, about 5,000 open orders each) and replayed byte for byte into both engines.
- *ITCH*: a synthetic day and, if present, the first 4 million messages of a real file. Both are in
  memory, so neither disk nor decompression is timed. The real prefix is pre-market, which means few
  executions and many adds and deletes.
- *Queues*: two spinning threads, 48-byte payload, capacity 1024. Round trips go through two queues.
- *Journal*: 64-byte records in the system temporary directory, i.e. the internal SSD.
- *Gateway*: loopback TCP, one client, IOC orders that find nothing, so state stays constant.

Both implementations always get identical input. The reference is meant to be a competent version of
the obvious design: it reserves nothing it should not know, but it also does no needless work. (It
once did; see the analysis.)

## Coordinated omission

The gateway benchmark is open loop. Request *i* is due at `start + i * interval`, and its latency counts
from that moment even if the client was late sending it. Nothing waits for an answer before the next
send; answers are read on a separate thread. If the server cannot keep up, latency grows without bound
and the achieved rate falls below the offered one, as the 200,000/s row shows.

The same client also runs against a plain TCP echo. That row is the floor: kernel, scheduler, client.

Single-operation and mixed benchmarks are closed loop. They measure service time, not response time
under load, and should be read that way.

## Repetitions, warmup, spread

One untimed repetition, then seven. Tables give the median with the minimum and maximum over
repetitions. Percentiles pool the samples of all timed repetitions.

## Thermals and scheduling

The machine has no fan. The same binary drifts by 10 to 15% as it heats up, which is more than most
changes are worth, so before/after comparisons never come from two separate runs. `ab_bench.py`
alternates the binaries, pairs neighbouring runs, alternates the order within pairs, and calls a
difference real only if every pair agrees on its sign. It overturned one result that looked solid.

macOS has no thread pinning. Benchmark threads ask for the user-interactive QoS class, which biases
them to performance cores but guarantees nothing. Maxima and p99.9 in multi-threaded benchmarks
(roughly 1 to 2 ms) are largely preemption. The runs were on battery, with normal desktop applications
open.

## Allocation counts and memory

The benchmark binary replaces global `operator new` with a counting version. It counts what the thread
under test allocates between the two timer reads. Allocations through `malloc` directly would be
missed; the code has none. Peak RSS is `getrusage` for the whole process and is dominated by benchmark
buffers and sample vectors.

## Not measured

Hardware counters (cache and TLB misses, branch mispredictions, IPC). On macOS they need root or
Instruments, and Instruments needs a full Xcode installation this machine does not have. Statements
about caches in this repository are therefore inferences and say so.

## Profiling elsewhere

macOS with Xcode:

```sh
xctrace record --template 'CPU Counters' --output run.trace --launch -- \
    build/bench/benchmarks/titan_bench --filter engine --quick
```

macOS without Xcode: `sample titan_bench 5` while it runs.

Linux:

```sh
cmake --preset bench && cmake --build --preset bench
sudo cpupower frequency-set -g performance
taskset -c 2 perf stat -d -r 5 build/bench/benchmarks/titan_bench --filter engine
taskset -c 2 perf record --call-graph dwarf build/bench/benchmarks/titan_bench --filter engine --quick
perf c2c record build/bench/benchmarks/titan_bench --filter queue   # false sharing
```

Isolate cores with `isolcpus`/`nohz_full` and pin the two queue threads to cores sharing an L3 before
drawing conclusions about queues. None of the Linux commands have been run as part of this repository's
published numbers.

## Regressions

CI runs the benchmarks to show that they work and uploads raw output. It does not gate on it: shared
runners vary by far more than any threshold worth having. Compare locally with `ab_bench.py`.
