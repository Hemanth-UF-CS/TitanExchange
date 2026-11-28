# Memory ordering

Only the queues are lock-free. The exchange as a whole is not, and does not claim to be: the admin
path takes a mutex, idle threads sleep in the kernel, and the engine thread waits for a consumer when
an output ring is full.

## SpscRing

State: `slots[capacity]`, `tail` written only by the producer, `head` written only by the consumer.
Both are free-running counters, so `tail - head` is the fill level, correct across wraparound because
unsigned arithmetic is modular and the capacity divides 2^64.

Push:

```
t = tail.load(relaxed)                 // own variable
if t - head_cache == capacity:
    head_cache = head.load(acquire)    // (A)
    if t - head_cache == capacity: return full
slots[t & mask] = v                    // (B)
tail.store(t + 1, release)             // (C)
```

Pop:

```
h = head.load(relaxed)                 // own variable
if h == tail_cache:
    tail_cache = tail.load(acquire)    // (D)
    if h == tail_cache: return empty
out = slots[h & mask]                  // (E)
head.store(h + 1, release)             // (F)
```

### Why it is correct

**The consumer sees what was written.** (E) reads slot `h` only if `tail > h` was observed at (D), now
or earlier through the cache. That acquire load read a value stored by some (C) with `t + 1 > h`, so
that (C) synchronizes with (D). The write (B) to slot `h` is sequenced before it. Hence (B)
happens-before (E).

**The producer does not overwrite what is being read.** (B) reuses slot `t & mask`, last holding item
`t - capacity`, only if `head > t - capacity` was observed at (A). That value came from an (F) that
follows the (E) reading that item, so (E) happens-before (B).

**The caches are safe because they are stale in one direction only.** `head_cache <= head`, so the
producer can only underestimate free space. `tail_cache <= tail`, so the consumer can only
underestimate what is ready. Being wrong causes a reload or a spurious full/empty, never a bad access.

**What would break it.** With (C) relaxed, the consumer may see the new `tail` before the payload. On
x86 that is hidden, since stores are not reordered with stores; on ARM it is real.
`tests/negative_tsan.cpp` is exactly that bug. The test suite requires ThreadSanitizer to report it,
so that a clean TSan run of the real ring carries information.

### Progress

Every call is a bounded number of steps with no loops over shared state, so both sides are wait-free
for single operations. A batch call is O(batch). A full or empty queue is reported to the caller, and
a *caller* that loops until it succeeds is of course waiting on the other thread.

### Layout

`tail` and its `head_cache` share a cache line, as do `head` and `tail_cache`; the two lines are
separate and aligned to 128 bytes on Apple Silicon, 64 elsewhere. The cached copy matters more than
the padding: without it every push loads the line the consumer is writing. Measured in
[performance-analysis.md](performance-analysis.md#queues).

`slots` elements are not padded. Padding each would stop false sharing between neighbouring slots but
quadruple the footprint, and batching already keeps the two threads apart when the queue is not nearly
empty.

## Doorbell

A consumer that finds its ring empty sleeps. The wakeup must not be lost and must not cost the
producer a system call while the consumer is awake.

```
producer                              consumer
push to ring            (P1)          sleeping = 1            (C1)
fence(seq_cst)                        fence(seq_cst)
if sleeping: wake       (P2)          if ring still empty: sleep   (C2)
```

This is the store-buffer pattern: each side writes one location and reads the other. Acquire/release
permits both reads to return the old value, in which case the consumer sleeps on a non-empty ring and
the producer sees nobody to wake. The two sequentially consistent fences rule that out: whichever
fence comes first in the total order, the other side's later read sees the earlier write. This is the
only place that needs more than acquire/release.

The exchange in `must_ring` resets the flag, so a burst of pushes issues one wakeup.

The fences order only atomics. The payload still travels under the ring's own acquire/release pair,
which is why ThreadSanitizer, which does not model fences, has nothing to complain about.

## No MPMC queue

Nothing here needs one. Every queue has one producer and one consumer by construction, and a
multi-producer queue would need an argument at least as careful as the one above to earn its place.
