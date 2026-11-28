# Order book design

## Two implementations

`ReferenceBook` is `std::map<Price, std::list<Order>>` plus `unordered_map` from id to list iterator.
It is written to be checked by eye and is the oracle for everything else. `FlatBook` is the fast one.
They have separate matching loops on purpose. If the loop were shared and parameterized over
containers, the differential test would compare a bug with itself.

## FlatBook

```
OrderIndex            OrderPool                         PriceLadder (one per side)
id -> slot            32-byte nodes, slot-addressed     price -> Level

[ id | slot ]         +--------------------------+      dense window      sparse
[ id | slot ] ------> | id price qty prev next   | <--- head/tail         sorted vector
[    ...    ]         | client symbol side live  |      qty, orders       of levels
                      +--------------------------+      + 3-level bitmap
```

| Operation | ReferenceBook | FlatBook |
|-----------|---------------|----------|
| add at an existing level | O(log L) | O(1) |
| add at a new level | O(log L), 2 allocations | O(1) in the window, O(S) outside |
| cancel by id | O(log L) | O(1) expected |
| best price | O(1) | O(1) |
| best level consumed, find next | O(1) amortized | at most 5 word loads |
| match, per fill | O(1) amortized | O(1) |

L is the number of levels and S the number outside the window.

### Nodes

`OrderNode` is 32 bytes and 32-byte aligned: four per Apple cache line, two per x86 line, never
straddling. Links are 32-bit slots instead of pointers, which is what makes it fit. `client` is in the
node because self-trade prevention needs it on every fill. Anything the matching loop does not touch,
such as the client's token, is not stored at all; it is echoed once in the acknowledgement.

The free list is LIFO and threaded through `next`, so the node handed out is the one most recently
freed and most likely still cached.

### Levels

A side is a dense array of `window` ticks (power of two, up to 262,144) indexed directly by price,
with a 64-ary bitmap on top. Anything else goes to a vector sorted by price: prices far from the
touch, and prices off the tick grid (ITCH has sub-penny orders in penny instruments).

Prices are folded into a key that grows towards the touch (price for bids, negated for asks), so one
code path serves both sides and the best level is always the highest key.

When the touch leaves the window, the ladder re-centres: it merges both stores and deals the levels
out again around the new touch. That costs O(levels). It happens only after more than
`32 + levels/4` creations have missed the window since the last one, and only if the touch is
actually off-centre, so the cost per operation is bounded by a constant on average. Misses caused by
deep or off-grid orders do not count as a reason to move.

Alternatives considered:

- One array over the whole price range. With ITCH prices up to 200,000.0000 that is 2 * 10^9 entries.
- A hash table from price to level. O(1) lookup, but "next best level" needs an ordered structure
  beside it anyway.
- A sorted vector only. Good while there are few levels and activity is at the end; measured books
  have hundreds of levels and cancels in the middle.

### Id index

Open addressing, linear probing, at most 50% full, backward-shift deletion. Tombstones were rejected
because lookup cost would creep up over a session. The hash is the interesting part; three were tried
and the numbers are in [performance-analysis.md](performance-analysis.md#the-index-hash).

## Memory bounds

| Structure | Bound |
|-----------|-------|
| pool | `max_orders` * 32 B |
| index | smallest power of two >= 2 * `max_orders` + 16, * 16 B |
| ladder window | 2 * `window` * 24 B per instrument, plus bitmap |
| sparse levels | one per resting order at worst, so also bounded by the pool |

The engine checks pool capacity before matching, so a book never has to undo a partially executed
order because its remainder cannot rest.

Nothing allocates after construction as long as sparse levels stay within `sparse_reserve`. Past that
a `std::vector` grows. The test that counts `operator new` sets the reserve for its workload and
asserts exactly zero; it also counts the reference book's allocations, to show the hook works.

## Order semantics

| Case | Behaviour |
|------|-----------|
| trade price | resting order's price |
| market order | IOC limit at the collar (reference price +/- band). Without a band, unlimited |
| IOC | remainder cancelled, reason `IocRemainder` |
| FOK | all or nothing, checked before anything trades |
| replace, same price, qty <= open | in place, keeps queue position |
| any other replace | loses position, keeps its id, may trade |
| rejected replace | original order untouched |
| cancel while halted | allowed. Only `Closed` refuses it |
| reference price | last trade; the configured value until then |

`qty` in a replace is the new open quantity, not the new total.

### Self-trade prevention

Set per instrument. An incoming order that reaches a resting order of the same client:

| Policy | Incoming | Resting |
|--------|----------|---------|
| `CancelNewest` (default) | remainder cancelled | untouched |
| `CancelOldest` | keeps matching | cancelled |
| `CancelBoth` | remainder cancelled | cancelled |
| `None` | trades | trades |

Fills that happened before the encounter stand. For FOK, a client's own orders never count as
available quantity, and under `CancelNewest` and `CancelBoth` neither does anything queued behind the
first of them, because matching would stop there.

### Risk

Checked before an order reaches the book: order quantity, notional, open order count, and worst-case
position, where every open order on that side counts as if filled. The invariant
`|net| <= max_position` is asserted in the differential test for every client and instrument.
