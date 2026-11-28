# Implementation plan

Target machine: MacBook Air M3 (4P+4E, 8 GB, fanless), macOS, Apple Clang. Linux x86-64 is
covered by CI. No dependency beyond a C++20 compiler, CMake and a vendored copy of doctest.

## Ground rules

- The reference book and the optimized book share an interface and nothing else. Each has its
  own matching loop, otherwise differential testing only proves that a bug equals itself.
- The engine never reads a clock, allocates IDs from anything but a counter, or iterates an
  unordered container to produce output. Same commands in, same bytes out.
- The journal records *inputs*. State is a pure function of (config, inputs).
- ITCH reconstruction does not go through the matching engine. A historical feed says what
  happened; it must not be re-matched. The two sides share containers, not logic.
- A number goes in the README only if a script in this repo printed it.

## Phases

| # | Scope | Exit test |
|---|-------|-----------|
| 1 | Types, reference book, unit tests | price-time, IOC/FOK/market, replace, STP cases pass |
| 2 | Engine, risk, pool, index, ladder, flat book | 1M+ random ops, reference == flat, 0 allocations |
| 3 | ITCH 5.0 decode, framing, rebuild, generator | all 23 types round-trip; independent Python check agrees |
| 4 | SPSC ring, TCP gateway, UDP feed, recovery | TSan clean; feed converges under loss and reorder |
| 5 | Journal, snapshot, recovery | every truncation offset, every bit flip, SIGKILL loops |
| 6 | Benchmarks, profiling, optimization | before/after under identical workloads, failures recorded too |
| 7 | CI, docs, audit | green on macOS ARM64 and Linux x86-64 |

## Budget

- Build with at most 4 jobs (the presets set this); templates are kept out of test TUs where
  that is cheap.
- Default workloads stay under 512 MB RSS. Large ITCH files are streamed through a 1 MiB buffer.
- Generated data lives under the build tree and is never committed.
