# Performance analysis

An engineering report: what was tried, what worked, what did not, and how the numbers misled along the
way. All measurements are from one MacBook Air M3 on battery; see
[benchmark-methodology.md](benchmark-methodology.md). Current tables are in
[benchmark-results.md](benchmark-results.md).

## Where things stand

| | reference (`std::map`) | flat | ratio |
|---|---:|---:|---:|
| insert, ns | 46.4 | 14.6 | 3.2x |
| cancel, ns | 82.0 | 16.9 | 4.9x |
| replace, ns | 102.2 | 28.6 | 3.6x |
| match, 1 fill, ns | 25.7 | 14.7 | 1.7x |
| match, 8 fills, ns | 159.1 | 65.6 | 2.4x |
| mixed workload, M commands/s | 10.8 | 41.9 | 3.9x |
| ITCH rebuild, real data, M messages/s | 10.4 | 33.2 | 3.2x |
| allocations per mixed command | 1.05 | 0 | |

Matching gains least. A list node at the front of the best level is about as cheap to reach as a pooled
one; what the flat book saves there is `free` and the hash table erase. Cancel gains most because the
reference chases three unrelated pointers (hash node, list node, tree node).

## The index hash

The most useful afternoon of the project.

**Starting point.** Open addressing with Fibonacci hashing. First benchmark of the finished book:

| | reference | flat |
|---|---:|---:|
| insert | 48 ns | 48 ns |
| cancel | 90 ns | 20 ns |

No allocations, no tree, and no faster at inserting. Replace, which contains an insert, took 31 ns. The
difference is that replace reuses existing ids while insert uses new ones. Fibonacci hashing sends
consecutive ids to unrelated places in an 8 MB table, so every new order touches a line it has not seen
for a while.

**Attempt 1: identity hash.** Ids are sequential, so use the low bits.

| | Fibonacci | identity |
|---|---:|---:|
| insert | 46 ns | 14 ns |
| ITCH rebuild, real data | 21.4 M/s | 37.2 M/s |
| replace | 32 ns | **5,519 ns** |
| match, 8 fills | 68 ns | **911 ns** |

Contiguous ids occupy contiguous slots. Backward-shift deletion scans to the end of the probe run, and
the run is now the whole block of live orders.

**Attempt 2: blocked hash.** Scatter groups of eight, keep order inside the group. Insert 25 ns, replace
45 ns, ITCH 24.5 M/s. Better than Fibonacci in some places, worse in others, best in none.

**Attempt 3: spaced.** Put consecutive ids in *alternate* slots. Neighbours still share cache lines, but
a solid block of ids has run length one. High bits are scrambled into an offset so that keys a multiple
of the table size apart still spread. Paired runs against Fibonacci:

| | change | every pair agrees |
|---|---:|---|
| insert | +234% speed | yes |
| cancel | +29% | yes |
| replace | +0.4% | no |
| match, 1 fill | -1.9% | yes, slower |
| mixed workload | +3.0% | no |
| ITCH rebuild, synthetic | +42% | yes |
| ITCH rebuild, real | +39% | yes |

**The bug in attempt 3.** The full benchmark run showed this for 8-fill matches:

| p50 | p95 | p99 |
|---:|---:|---:|
| 70 ns | 75 ns | 2,169 ns |

The quick runs had been too short to reach it. After 2^18 orders the ids wrap around the table and a
burst of fresh ids interleaves with a block of 20,000 old ones: even slots old, odd slots new, one solid
run. Every entry is in its home slot and no shift is needed, but plain linear probing cannot know that
and scans the run to find out. The median hid it completely.

**Fix: Robin Hood ordering.** Runs sorted by home position allow an erase to stop at the first entry
that is in its home slot. Full-length runs, before and after, repeated twice:

| match, 8 fills | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| without | 69.0 / 70.3 | 2,046 / 2,090 | 2,159 / 2,238 |
| with | 70.3 / 70.3 | 79.4 / 78.1 | 85.9 / 85.9 |

Cost: 4% on synthetic ITCH rebuild (every pair), 7% median on real (pairs disagree, -10% to +4%). Taken:
a 25-fold tail for a few percent of throughput is not a hard decision in this domain.

`tests/test_structures.cpp` now reproduces the overlap and bounds displacement, and the index benchmark
has a stream for it. Identity hashing takes 1,556 ns per operation there; spaced takes 1.1.

**What the isolated benchmark said.** On its own index benchmark, Fibonacci and spaced are within noise
of each other (4.7 and 4.7 ns sequential, 5.7 and 5.6 with gaps). The out-of-order core overlaps
independent misses when there is nothing else to do. Inside the engine the same misses are on the
critical path. Choosing the hash by its microbenchmark would have left a factor of three on insert.

**Incidental.** `std::unordered_map<uint64_t, ...>` in libc++ uses an identity hash, and
`reserve(1 << 18)` gives it a power-of-two bucket count. Keys 2^20 apart all land in one bucket. It hung
the first benchmark run.

## Smaller changes

| Change | Result | Kept |
|--------|--------|:---:|
| Locate an order once per cancel/replace instead of twice (find, then cancel by id) | replace 36 -> 31 ns, cancel 18.7 -> 17.7 ns in unpaired runs; not re-measured paired | yes, also simpler |
| Prefetch the next maker while filling | +0.7% on 8 fills, range -4% to +22%, no consistent sign | no |
| Multiply by a precomputed reciprocal instead of dividing by the tick | +2.6% mixed, range -0.2% to +5.2%; everything else no consistent sign | no, and it needed a special case for tick 1 |
| Window of 256, 1024, 4096 or 16384 levels | no difference beyond drift | kept 4096 |
| Re-centre only when the touch is off-centre | avoids rebuilds caused by deep or off-grid orders | yes |

## Two results that were wrong

**Thermal drift.** Switching to the spaced hash first looked like +24% on the mixed workload (32.4 to
40.3 M/s). Later the unchanged baseline measured 10 to 15% slower than itself a few minutes earlier. Run A, then run
B, on a fanless machine compares temperatures. `ab_bench.py` interleaves the two; the paired figure is
+3.0% with the sign changing between pairs, i.e. nothing. The insert and ITCH gains survived.

**Unfair baseline.** The flat engine once showed 36 M/s against 3.7 on the mixed workload, a tenfold
gain. The reference's fill-or-kill check walked the entire book instead of stopping when it had enough.
That was sloppy code, not a property of `std::map`. Fixed, the reference does 10.8 M/s.

## ITCH

Decoding alone runs at about 110 M messages/s on the real prefix, reading every field; rebuild at 33.
So roughly two thirds of rebuild time is the book, and within it the index, as the hash experiments
show. Field loads through `memcpy` plus byte swap compile to a load and a `rev`.

The 83,303 allocations on the real prefix are ladder construction for 8,887 instruments, about nine each,
plus growth of sparse vectors. They stop once every instrument has been seen.

p99.9 is 667 ns on real data against 208 on synthetic. The synthetic day has 64 instruments whose books
all stay cached; the real one has thousands, and pre-market activity jumps between them.

## Queues

| | M items/s | round trip p50 |
|---|---:|---:|
| mutex | 36 | 2,042 ns |
| naive atomics (seq_cst, shared line) | 22 | 167 ns |
| acquire/release, padded | 35 | 125 ns |
| plus cached indices (`SpscRing`) | 178 | 125 ns |
| plus batches of 32 | 403 | |

Padding and weaker ordering buy 60% over the naive version. Caching the opposite index buys another
factor of five, because it is what removes a coherence miss from each operation.

The mutex queue streams faster than the naive atomics. A thread that holds the lock tends to push
several items before the other gets it, so it batches by accident, and it pays with a 2 us hand-off.
Throughput and latency rank these implementations differently.

Round trips are three to five timer ticks; differences between the last two rows are below resolution.

## Journal

`fsync` costs 20 us and `F_FULLFSYNC` 3 ms on this SSD. That gap is the drive cache, and it is why macOS
databases that care use the second. With one command per commit, full durability is 400 commands/s;
with 64 it is 22,500. Group commit is not an optimization here, it is the only way to use it.

CRC-32C by instruction is 23 times faster than by table (10.0 against 0.44 GB/s). At 64 bytes per record
that is 6 ns against 145 ns, so with the table version the checksum would cost several times more than
matching.

## Gateway

Order to acknowledgement at 10,000/s: 22 us busy polling, 32 us when threads sleep, 22 us for a TCP echo
with no exchange at all. Matching an order takes 15 ns. The exchange is a rounding error in its own
latency.

A `sample` profile at 50,000/s agrees: nearly all non-waiting samples in the gateway and client threads
are in `sendto` and `recvfrom`, with `kevent` for the rest. The engine thread's samples are its spin
loop and the doorbell. No matching function reaches the reporting threshold.

Observations that surprised:

- At 1,000/s latency is *worse* than at 10,000/s (69 us against 32). The echo shows the same (67 against
  22), so it is not the exchange. Cores probably clock down and sleep deeper between requests. Busy
  polling in the server changes little there, since the client's reader thread still has to be woken.
- At 50,000/s the echo is slower than the exchange at p50 (26 against 24 us). The likely reason is that
  the echo makes two system calls per message while the gateway reads and writes in batches.
- The journal-to-page-cache row at 50,000/s has a p50 of 42 us and a p95 of 97 *milliseconds*. One
  stall of about a quarter second inside `write(2)` delayed thousands of scheduled requests. A
  closed-loop benchmark would have recorded one slow request and reported a p95 near the median. It did
  not happen in an earlier run, which is the nature of tail events on a desktop machine.
- 200,000/s is past saturation: 163,000/s achieved and a queue that grows until the run ends.

What would help, in order: fewer system calls (batch per poll, which the gateway does), then kernel
bypass on Linux, which is out of scope. Nothing in the matching engine would be noticed.

## Not done

- No hardware counters, so "touches a cold line" above is inference from which workloads changed and
  which did not.
- Nothing was tuned on x86. The 24-byte `Level` and the 32-byte node may prefer different layouts with
  64-byte lines.
- Order nodes hold a price they could derive from their level. Dropping it would free 4 bytes; nothing
  currently wants them.
