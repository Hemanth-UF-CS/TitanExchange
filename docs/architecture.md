# Architecture

Two independent halves share low-level containers and nothing else.

```mermaid
flowchart LR
  subgraph exchange[Synthetic exchange]
    C[TCP clients] -->|frames| G[gateway thread]
    G -->|SPSC Command| E[engine thread]
    E -->|append, commit| J[(journal + snapshots)]
    E -->|SPSC Event| G
    E -->|SPSC Event| P[publisher thread]
    P -->|UDP incrementals| S[subscribers]
    S <-->|TCP retransmit / snapshot| P
  end
  subgraph history[Historical reconstruction]
    F[ITCH 5.0 file or pipe] --> R[FrameReader] --> D[decode] --> B[BookBuilder]
  end
  O[OrderPool, OrderIndex, PriceLadder] -.-> E
  O -.-> B
```

## Why ITCH does not go through the matching engine

An ITCH feed reports outcomes. Order 123 was executed for 100 shares because Nasdaq's engine, which
also knows about hidden orders, routing and auctions, decided so. Feeding adds into a matching engine
and letting it match would reproduce something else. `BookBuilder` therefore applies messages and
never compares a bid with an ask. Its book may even be crossed, and in real data it is (halted
instruments).

## Determinism

The engine is a function from (configuration, command sequence) to (event sequence, state).

- It never reads a clock. Timestamps are a field of the command, set once by the sequencer, and are
  journaled with it.
- Order ids and event numbers come from counters.
- No output is produced by iterating a hash table.
- Ladder geometry (which levels are dense, when the window moved) is invisible: the state hash walks
  books in price-time order, so `FlatEngine` and `ReferenceEngine` hash alike.
- The workload generator uses its own RNG and no standard-library distributions, whose output differs
  between libc++ and libstdc++.

Two digests are pinned in `tests/test_differential.cpp`. CI checks them with Apple Clang, Clang and
GCC on ARM64 and x86-64.

## Threads

| Thread | Owns | Blocks on |
|--------|------|-----------|
| gateway | sessions, framing, client routing | kqueue/epoll |
| engine | engine, journal, sequencing | doorbell when the inbound ring is empty |
| publisher | market data sequence, history, mirror books, recovery sockets | kqueue/epoll |

Each structure has one owner; the rings are the only shared memory on the hot path. Admin commands
(halt, kill switch) go through a mutex-protected list that the gateway drains, so the inbound ring
keeps a single producer and admin commands are sequenced and journaled like any other.

## Backpressure

Every queue is bounded and every full queue has a defined outcome.

| Full | Outcome |
|------|---------|
| inbound ring | gateway leaves the bytes in that connection's buffer and stops reading the socket; TCP flow control reaches the client |
| outbound ring | engine waits (counted). The gateway never waits for the engine, so this resolves |
| market data ring | engine waits (counted). The publisher never waits for a subscriber |
| a connection's send buffer | client is disconnected (counted) |
| UDP socket | packet counts as lost; subscribers recover |
| order pool | new day orders are rejected with `BookFull`; IOC, FOK and cancels still work |
| subscriber reorder buffer | subscriber gives up on the gap and asks for a snapshot |

The wait graph is engine -> gateway, engine -> publisher, with no edges back, so there is no cycle to
deadlock on.

## Acknowledgement and durability

The engine thread takes a batch of up to 64 commands, journals and applies each, commits the journal
once, and only then publishes the events. A report can therefore never describe a command that is not
committed to the level the configured durability promises. Group commit comes for free: the batch is
whatever arrived during the previous commit. See [failure-recovery.md](failure-recovery.md).

## Error handling

- Bad input from outside (frames, packets, files) is a status value, never an exception or an assert.
- Resource acquisition at startup (bind, listen) throws `std::system_error`.
- Broken internal preconditions are asserts; they are on in debug and sanitizer builds.
- A journal write or sync failure stops order processing. Continuing would acknowledge commands that
  may not exist after a restart.
