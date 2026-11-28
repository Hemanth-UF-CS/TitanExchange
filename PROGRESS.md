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
