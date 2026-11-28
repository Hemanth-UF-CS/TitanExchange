# Progress

## Environment (checked before starting)

| | |
|---|---|
| Machine | MacBook Air M3, 4P+4E, 8 GB, fanless |
| OS | macOS 27.0 (26A428), arm64 |
| Compiler | Apple clang 21.0.0 (`/usr/bin/c++`); LLVM 20 from Homebrew for libFuzzer and clang-tidy |
| Tools | CMake 4.5.1, Ninja 1.13.2, xctrace |
| Caches (P-core) | 128 B lines, L1d 128 KiB, L2 16 MiB shared |
| Timebase | 24 MHz, one tick = 41.67 ns |
| Disk | 17 GB free, so no full-day ITCH files |

## Phase 1: reference book

Done. `std::map` + `std::list` book with price-time priority, limit/market, IOC/FOK, reduce, cancel
and four self-trade policies.

Decisions worth recording:

- A FOK check never counts the client's own orders. Under CancelNewest/CancelBoth it also stops at
  the first own order, because matching would stop there too.
- Trades print at the resting price.

## Phase 2: engine, risk, flat book

Done. 32-byte pooled nodes, open-addressed id index, windowed price ladder with bitmap and sorted
fallback, engine with risk checks and a deterministic event stream.

- 7 scenarios x 3 seeds x 60k commands compared event by event against the reference engine, plus
  three 4.2M-command runs (`TITAN_OPS=600000`). An independent auditor replays the events and
  checks conservation, priority and positions.
- Zero `operator new` calls over 200k commands after construction, with a control that shows the
  hook counting the reference book's allocations.
- `scripts/mutation_check.py`: 22 seeded bugs, all caught.

Things that went wrong:

- First mutation run: 21/22. Mis-anchoring the ladder window by one unit survived because results
  stay correct, everything just lands in the sorted fallback. Added a test on where levels live.
- A 600k-op run reported suspiciously few trades. The garbage generator drew random command kinds,
  which included the kill switch, so most of each long run was `ClientDisabled` rejects. The
  differential test was passing while testing very little. Fixed the generator and made the test
  fail unless every reject reason is hit and trades stay above 2% of commands.

## Phase 3: ITCH 5.0

Done. All 23 message types in the April 2023 specification, BinaryFILE framing through a fixed
buffer, book builder, synthetic generator, replay tool.

- Field offsets are declared once, so encode/decode round trips cannot catch a wrong one. Checked
  against hand-assembled bytes and against `scripts/itch_crosscheck.py`, a Python reconstruction
  that shares nothing with the C++.
- Real data: first 64 MB (compressed) of the public 2019-12-30 file, 5,403,420 messages. Zero
  undecodable, zero anomalies, same digest from all three implementations.
- Two books are crossed at the cut point. Both instruments are halted (state H), where the displayed
  book is allowed to cross. The synthetic generator never crosses.

## Phase 4: messaging and networking

Done. SPSC ring with two baselines and one intermediate step, doorbell for sleeping consumers, TCP
gateway (kqueue/epoll), UDP market data with retransmit and snapshot recovery.

- TSan clean. `negative_tsan` is the same ring with one release store weakened; TSan must flag it,
  otherwise the clean run means nothing.
- 75 seeded loss/duplication/reorder runs converge to the engine's book.

Tooling problems worth remembering:

- LLVM 20's ASan runtime hangs at startup on macOS 27 (an empty `main` does it), and Apple's linker
  asserts on libFuzzer + UBSan objects. Local fuzzing is therefore libFuzzer with assertions and
  libc++ hardening (`fuzz-macos`); ASan + libFuzzer runs on Linux in CI. Apple Clang's own ASan is
  fine and runs the whole suite including the standalone fuzz driver.
- First libFuzzer runs reported `corp: 1/1b`: the library was not built with coverage
  instrumentation, so nine million runs had explored nothing.

## Phase 5: persistence and recovery

Done. Segmented append-only command journal with per-record CRC-32C, four durability levels, atomic
snapshots, recovery that replays and verifies.

- Every truncation offset of a journal recovers the exact intact prefix. Every single-byte
  corruption is either refused or, in the last record, treated as a torn write.
- 120 rounds of SIGKILL inside `write(2)` at random bytes on the same directory, with and without
  snapshots: nothing acknowledged is ever missing, recovered state hash always equals the hash an
  uninterrupted run had at that sequence number.
- Same test through the TCP server.
- The reference engine replays the flat engine's journal to the same state hash.

## Phase 6: measurement and optimization

Done. Details in `docs/performance-analysis.md`. Outcomes: index hash replaced (insert 3x, real ITCH
+39%), Robin Hood ordering after a full run exposed a 2 us p99 the hash had introduced, single-probe
cancel/replace, two rejected micro-optimizations, one retracted speedup (thermal), one corrected
baseline (reference FOK check).

`xctrace` needs a full Xcode installation, which this machine does not have. Used `sample` for the
gateway profile instead; no hardware counters were collected.

## Phase 7: CI, documentation, audit

CI: macOS ARM64 (debug, release, ASan+UBSan) and Linux x86-64 (GCC debug, Clang release with native
tuning, ASan+UBSan, TSan), libFuzzer, clang-format, clang-tidy, replay check, benchmark artifacts.

Linux caught what macOS did not: GCC parsing `ByteReader r(std::span(x).first(n))` as a declaration,
and TSan's non-replaceable `operator new`.

Audit of documentation claims found one that was not true: the SSE4.2 CRC path was described as
tested but no job compiled it. The Linux release job now does.

One mutant survived the rewritten index (dropping `dist = theirs` in Robin Hood insertion). It is
equivalent: in a run sorted by home position every later entry is shifted by one either way. Replaced
with two that do change behaviour.

## Open

- Replay a complete ITCH day (needs several GB of download).
- Benchmarks on Linux hardware with pinned cores and perf counters.
- Cancel-on-disconnect, report replay after reconnect, snapshots off the engine thread.
