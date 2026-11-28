# ITCH 5.0

Implemented from *Nasdaq TotalView-ITCH 5.0*, revision of 28 April 2023:
<https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf>

## Coverage

All 23 message types are decoded and validated. They differ in what the book builder does with them.

| Type | Message | Size | Effect |
|------|---------|-----:|--------|
| S | System event | 12 | recorded |
| R | Stock directory | 39 | locate -> symbol |
| H | Stock trading action | 25 | trading state |
| h | Operational halt | 21 | recorded for market Q |
| A | Add order | 36 | book |
| F | Add order, MPID | 40 | book (attribution not kept) |
| E | Order executed | 31 | book, volume |
| C | Order executed with price | 36 | book, volume if printable |
| X | Order cancel (partial) | 23 | book |
| D | Order delete | 19 | book |
| U | Order replace | 35 | book; loses priority, new reference |
| P | Trade, non-cross | 44 | volume only |
| Q | Cross trade | 40 | cross volume |
| B | Broken trade | 19 | counted; volume is *not* reversed |
| Y | Reg SHO restriction | 20 | decoded only |
| L | Market participant position | 26 | decoded only |
| V | MWCB decline levels | 35 | decoded only |
| W | MWCB status | 12 | decoded only |
| K | IPO quoting period | 28 | decoded only |
| J | LULD auction collar | 35 | decoded only |
| I | Net order imbalance | 50 | decoded only |
| N | Retail interest | 20 | decoded only |
| O | Direct listing price discovery | 48 | decoded only |

Not supported: MoldUDP64 and SoupBinTCP transport, GLIMPSE snapshots, and ITCH versions other than 5.0.
Input is the BinaryFILE framing used by Nasdaq's public samples: a 2-byte big-endian length before each
message.

## Encoding

- Integers are big-endian and unaligned. Loads go through `memcpy` and a byte swap.
- Timestamps are 48-bit nanoseconds since midnight, read as 2 + 4 bytes so that the load never touches
  a byte outside the field.
- Prices are unsigned with four implied decimals. `0x77359400` (200,000.0000) is the maximum.
- Alpha fields are kept as fixed `char` arrays, space padded.

Each message declares its fields once, with the offsets from the specification's tables:

```cpp
struct OrderExecuted {
    ...
    template <class V> void visit(V&& v) {
        v(11, ref);
        v(19, shares);
        v(23, match);
    }
};
```

The same list drives decoding and encoding, which means a round-trip test cannot detect a wrong offset.
Three other things can: byte strings assembled by hand from the specification, a test that the fields
of every message tile it exactly (random bytes must survive decode and encode), and the Python
reconstruction, whose layouts were written separately.

## Validation

`decode` rejects, without calling the handler:

- an empty payload or unknown type;
- a length that is not exactly the specified one. A longer message would mean a protocol revision this
  code has not been checked against;
- a timestamp of 24 hours or more, a side other than `B`/`S`, or a price above the maximum.

The builder then refuses messages that are well formed but impossible: unknown or duplicate reference,
zero shares or price, reducing an order by more than remains, an order belonging to another
instrument. Each kind has its own counter. A refused message changes nothing, so one bad message
cannot damage other orders. Time running backwards is counted but the message is applied.

If the order store fills up, adds are dropped and counted under `capacity`; from then on the books are
incomplete and later messages for those orders show up as `unknown_order`.

## Data

- `tools/itch_gen` writes a synthetic day covering every type. Output is a function of its arguments.
  Symbols start with `ZQ` and are flagged as test instruments.
- `scripts/fetch_itch_sample.sh [MB]` downloads the first part of a public sample with an HTTP range
  request. Full days are 3 to 18 GB compressed. The files are Nasdaq's; they are git-ignored and must
  not be redistributed.
- A full day can be streamed without storing it:
  `curl -s URL | gunzip -c | build/release/tools/itch_replay --max-orders 4000000 -`.
  This has not been run here for a complete day.

## Cross-check

`scripts/itch_crosscheck.py` rebuilds the books in pure Python and prints the same digest as
`itch_replay`. On the first 64 MB of the 30 December 2019 file:

```
messages 5403420   undecodable 0   anomalies 0   open orders 265625
digest 55a586c17f15bf1e   (C++ flat, C++ reference, Python)
```

Two books are crossed at that point (MKD and PNRL). Both are in state `H`, halted, where orders are
accepted but not matched.
