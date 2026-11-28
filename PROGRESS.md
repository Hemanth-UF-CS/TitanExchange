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
