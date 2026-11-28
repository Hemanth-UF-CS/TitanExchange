# Limitations

This is a simulator and a study in measurement. It has never carried real orders.

## Exchange

- One matching thread for all instruments. No sharding.
- No auctions, pegged, hidden, iceberg, stop or post-only orders.
- Risk limits are fixed at startup. A kill switch exists; changing a limit at run time does not.
- Orders stay on the book when a client disconnects. There is no cancel-on-disconnect.
- A client that reconnects does not get the reports it missed.
- No authentication or encryption, and everything binds to loopback. Do not expose it to a network.
- Snapshots are written on the engine thread and stall it, in proportion to open orders.
- Old journal segments are never deleted.

## Market data

- Publication is unicast UDP to one port. A real feed would be multicast with A/B lines.
- A recovery connection gets one reply at a time; large snapshots are built in memory.
- Subscribers detect impossible messages and resynchronize, but packets are not authenticated. A
  forged packet with the right session and sequence number will be applied.

## ITCH

- Displayed book only, as the feed provides. Hidden liquidity appears only as trades.
- Broken trades are counted, not subtracted from volume.
- Checked on the first 5.4 million messages of one day, pre-market. No complete day has been
  replayed, and no part of it covers the opening or closing cross.
- Default capacity is 2 million simultaneous orders. A busy day may need more (`--max-orders`).

## Platforms

- Developed and measured on one machine: MacBook Air M3, 8 GB, fanless. Every number in this
  repository comes from it.
- Linux x86-64 is built and tested in CI only. The epoll poller and SSE4.2 CRC path are exercised
  there; nothing has been benchmarked on Linux hardware worth quoting.
- `F_FULLFSYNC`, core pinning, huge pages, hardware timestamps and kernel bypass: the first is
  macOS-only and used there, the rest are not used at all. DPDK, AF_XDP and io_uring are not
  implemented.
- ThreadSanitizer does not model fences. The doorbell's use of them is argued in
  [memory-ordering.md](memory-ordering.md), not machine-checked.

## Measurement

- macOS offers no core pinning and no isolation. Threads can be moved to efficiency cores; tail
  latencies include the scheduler.
- The timer ticks every 41.7 ns. Anything shorter is only known as an average over a batch.
- No hardware counters were collected. Statements about cache behaviour are inferences from A/B
  measurements and are worded that way.
