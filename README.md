# TitanExchange

[![ci](https://github.com/Hemanth-UF-CS/TitanExchange/actions/workflows/ci.yml/badge.svg)](https://github.com/Hemanth-UF-CS/TitanExchange/actions/workflows/ci.yml)

An electronic exchange simulator and a NASDAQ ITCH 5.0 book reconstruction engine in C++20. No
dependencies beyond the standard library and a vendored test header. Developed and measured on a
MacBook Air M3; CI also builds and tests it on Linux x86-64.

- **Matching engine**: price-time priority, limit/market, IOC/FOK, replace, self-trade prevention,
  pre-trade risk, many instruments. Deterministic: same commands in, same events and state hash out.
- **Two order books**: an obvious one (`std::map`) that serves as the oracle, and a pooled, indexed one
  that does no allocation after construction. Compared event by event over millions of random commands.
- **ITCH 5.0**: all 23 message types, streaming reconstruction, checked against real data with an
  independent Python implementation.
- **Networking**: TCP order entry with backpressure, sequenced UDP market data with retransmit and
  snapshot recovery, a wait-free SPSC ring between threads.
- **Persistence**: checksummed command journal, snapshots, and recovery tested by killing the process
  in the middle of writes.
- **Measurement**: open-loop latency, percentiles, interleaved A/B runs, and a
  [report](docs/performance-analysis.md) that includes the experiments that failed.

## Why

Order books are easy to write and hard to trust. The interesting questions are whether the fast one does
exactly what the simple one does, whether an acknowledged order survives a crash, and whether a benchmark
number means what it appears to mean. The code is organized around being able to answer those.

## Architecture

```mermaid
flowchart LR
  C[clients] -->|TCP| G[gateway]
  G -->|SPSC| E[engine thread<br/>sequence, journal, match]
  E -->|SPSC| G
  E --> J[(journal<br/>snapshots)]
  E -->|SPSC| P[publisher]
  P -->|UDP| S[subscribers]
  S <-->|TCP recovery| P

  F[ITCH file or pipe] --> D[frame, decode] --> B[book builder]
```

The ITCH side does not go through the matching engine: a historical feed says what happened, and
re-matching it would produce something else. The two halves share containers, not logic. More in
[docs/architecture.md](docs/architecture.md).

## Quick start

Needs CMake 3.24+, Ninja and a C++20 compiler (Apple Clang, Clang 18 and GCC 14 are tested).

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release

build/release/examples/embedded_engine            # the engine as a library
scripts/replay_check.sh build/release             # determinism and crash recovery, end to end
```

Run the exchange and trade against it:

```sh
build/release/tools/titan_server --dir /tmp/titan --durability full --port 9000 &
build/release/examples/tcp_client 9000 0
kill -9 %1                                        # then start it again: it recovers
build/release/tools/journal_replay /tmp/titan     # both engines must agree on the state
```

Rebuild books from ITCH:

```sh
build/release/tools/itch_gen --messages 1000000 --symbols 40 --out /tmp/day.itch
build/release/tools/itch_replay --top 5 /tmp/day.itch
python3 scripts/itch_crosscheck.py /tmp/day.itch  # same digest, different code

scripts/fetch_itch_sample.sh 64                   # first 64 MB of a public Nasdaq sample
build/release/tools/itch_replay --top 5 data/downloads/*.itch
```

## Results

MacBook Air M3 (8 GB, fanless, on battery), macOS 27, Apple Clang 21, `-O3 -mcpu=native`. Medians of seven
repetitions. Everything, with percentiles and spreads, is in
[docs/benchmark-results.md](docs/benchmark-results.md); how it was measured is in
[docs/benchmark-methodology.md](docs/benchmark-methodology.md).

**Engine**, whole `process()` call including risk checks and events, 20,000 resting orders:

| operation | reference ns | flat ns | flat p99 ns | flat allocs |
|---|---:|---:|---:|---:|
| insert | 46.4 | 14.6 | 15.6 | 0 |
| cancel | 82.0 | 16.9 | 23.4 | 0 |
| replace | 102.2 | 28.6 | 33.9 | 0 |
| match, 1 fill | 25.7 | 14.7 | 16.9 | 0 |
| match, 8 fills | 159.1 | 65.6 | 75.5 | 0 |

Percentiles are over batches of 32, because the timer ticks every 41.7 ns. They can hide a single slow
operation; per-operation tails of the mixed workload are in the full results.

| throughput | reference | optimized | |
|---|---:|---:|---|
| mixed commands | 10.8 M/s | 41.9 M/s | 1M recorded commands, 8 instruments |
| ITCH decode + rebuild, real data | 10.4 M/s | 33.2 M/s | first 4M messages of 2019-12-30 |
| ITCH decode only, real data | | 109.6 M/s | |
| SPSC ring, 48-byte items | 35.8 M/s (mutex) | 178.1 M/s | 403 M/s in batches of 32 |

**Gateway**, order to acknowledgement over loopback TCP, open loop, 10,000 orders/s:

| | p50 us | p99 us | p99.9 us |
|---|---:|---:|---:|
| TCP echo, no exchange (floor) | 22.4 | 33.7 | 94.2 |
| busy polling | 22.0 | 67.1 | 139.6 |
| threads sleep when idle | 32.0 | 69.8 | 130.0 |
| sleep, journal to page cache | 38.9 | 77.8 | 238.7 |

With full durability (`F_FULLFSYNC`, 1,000/s) the p50 is 4.8 ms. The network stack and the disk decide
end-to-end latency; matching is 15 ns of it.

A few things the [analysis](docs/performance-analysis.md) goes into:

- the first finished flat book did no allocation and inserted no faster than `std::map`. The cause was
  the id hash;
- the replacement hash was 3x faster on insert, 40% faster on real ITCH, and had a p99 thirty times its
  median that only a long run exposed. Robin Hood ordering fixed it for a few percent of throughput;
- a 24% improvement that turned out to be the laptop cooling down;
- a tenfold advantage over the reference that was a flaw in the reference.

## Correctness

| Claim | How it is checked |
|---|---|
| flat book == reference book | 7 scenarios x 3 seeds x 60k commands in CI; every event compared, plus an auditor that rebuilds state from events alone. Separate matching loops |
| price-time priority, conservation of quantity, no crossed book, risk limits | the auditor, after every command |
| deterministic replay | pinned event and state digests, same on ARM64 and x86-64, three compilers |
| no allocation when matching | counting `operator new`, with a control |
| ITCH layouts | hand-assembled bytes, tiling test, Python cross-check on 5.4M real messages |
| ring buffer | argument in [memory-ordering.md](docs/memory-ordering.md), TSan, and a deliberately broken copy TSan must reject |
| feed recovery | 75 seeded loss/duplicate/reorder runs end with the engine's exact book |
| crash recovery | 120 SIGKILLs inside `write(2)`, every truncation offset, every corrupted byte |
| parsers | libFuzzer + ASan + UBSan in CI, three targets |
| the tests themselves | `scripts/mutation_check.py`: 24 seeded bugs, all caught |

Limits of these claims are in [docs/limitations.md](docs/limitations.md). Short version: it is a simulator,
it binds to loopback, it has no authentication, Linux has been tested but not benchmarked, and no full ITCH
day has been replayed.

## ITCH coverage

Book-affecting: `A F E C X D U`. Trades and statistics: `P Q B`. State: `S R H h`. Decoded and validated,
no book effect: `Y L V W K J I N O`. Details and data sources in
[docs/itch-protocol.md](docs/itch-protocol.md).

No market data is included. The downloader uses HTTP range requests so that a useful sample costs megabytes
instead of gigabytes.

## Platforms

| | macOS ARM64 | Linux x86-64 |
|---|---|---|
| build, unit and integration tests | yes | yes (CI) |
| ASan + UBSan, TSan | yes (Apple Clang) | yes (CI) |
| libFuzzer | without sanitizers (`fuzz-macos`) | with ASan + UBSan (`fuzz`) |
| readiness API | kqueue | epoll |
| CRC-32C | ARMv8 instruction | SSE4.2 with `TITAN_NATIVE`, table otherwise |
| strongest sync | `F_FULLFSYNC` | `fdatasync` |
| published benchmarks | yes | no |

## Documents

[architecture](docs/architecture.md) ·
[order book](docs/orderbook-design.md) ·
[memory ordering](docs/memory-ordering.md) ·
[ITCH](docs/itch-protocol.md) ·
[failure and recovery](docs/failure-recovery.md) ·
[benchmark methodology](docs/benchmark-methodology.md) ·
[performance analysis](docs/performance-analysis.md) ·
[limitations](docs/limitations.md) ·
[plan](IMPLEMENTATION_PLAN.md) · [progress](PROGRESS.md)

## License

MIT. doctest (MIT) is vendored in `third_party/`.
