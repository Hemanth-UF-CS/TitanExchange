#!/usr/bin/env python3
"""Independent ITCH 5.0 book reconstruction, used to cross-check the C++ builder.

Shares no code or tables with the C++ side: field layouts are struct format strings written from
the specification. Prints the same digest as `itch_replay`. Slow (about 300k messages/s).

    itch_crosscheck.py FILE [--limit N]
"""
import struct
import sys

M64 = (1 << 64) - 1


class Hash:
    def __init__(self):
        self.h = 0x7A1C9D3B5E2F4860

    def add(self, x):
        h = ((self.h ^ (x & M64)) + 0x9E3779B97F4A7C15) & M64
        h = ((h ^ (h >> 30)) * 0xBF58476D1CE4E5B9) & M64
        h = ((h ^ (h >> 27)) * 0x94D049BB133111EB) & M64
        self.h = h ^ (h >> 31)


# type: (length, struct of the fields after the 11-byte header)
LAYOUT = {
    b"S": ">c", b"R": ">8sccIcc2scccccIc", b"H": ">8scc4s", b"Y": ">8sc", b"L": ">4s8sccc",
    b"V": ">QQQ", b"W": ">c", b"K": ">8sIcI", b"J": ">8sIIII", b"h": ">8scc",
    b"A": ">QcI8sI", b"F": ">QcI8sI4s", b"E": ">QIQ", b"C": ">QIQcI", b"X": ">QI", b"D": ">Q",
    b"U": ">QQII", b"P": ">QcI8sIQ", b"Q": ">Q8sIQc", b"B": ">Q", b"I": ">QQc8sIIIcc",
    b"N": ">8sc", b"O": ">8scIIIQII",
}
LAYOUT = {k[0]: struct.Struct(v) for k, v in LAYOUT.items()}


def main():
    path = sys.argv[1]
    limit = int(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[2] == "--limit" else 1 << 62
    orders = {}  # ref -> [locate, side, price, shares]
    queues = {}  # (locate, side) -> {price: {ref: None}}, dicts keep insertion order
    books = set()
    stats = {}  # locate -> [stock, state, executions, volume, cross, last]
    anomalies = broken = messages = undecodable = last_ts = 0
    event = b" "

    def st(loc):
        return stats.setdefault(loc, [b" " * 8, b" ", 0, 0, 0, 0])

    def insert(loc, side, price, ref, shares):
        orders[ref] = [loc, side, price, shares]
        queues.setdefault((loc, side), {}).setdefault(price, {})[ref] = None
        books.add(loc)

    def remove(ref):
        loc, side, price, _ = orders.pop(ref)
        q = queues[(loc, side)][price]
        del q[ref]
        if not q:
            del queues[(loc, side)][price]

    f = open(path, "rb", buffering=1 << 20)
    while messages < limit:
        head = f.read(2)
        if len(head) < 2:
            break
        n = (head[0] << 8) | head[1]
        if n == 0:
            break
        m = f.read(n)
        if len(m) < n:
            break
        messages += 1
        t = m[0]
        layout = LAYOUT.get(t)
        if layout is None or n != 11 + layout.size:
            undecodable += 1
            continue
        loc = (m[1] << 8) | m[2]
        ts = int.from_bytes(m[5:11], "big")
        v = layout.unpack_from(m, 11)
        if ts >= 86_400_000_000_000:
            undecodable += 1
            continue
        c = chr(t)
        if c in "AFP" and (v[1] not in (b"B", b"S") or v[4] > 2_000_000_000):
            undecodable += 1
            continue
        if (c == "U" and v[3] > 2_000_000_000) or (c == "C" and v[4] > 2_000_000_000):
            undecodable += 1
            continue
        if ts < last_ts:
            anomalies += 1
        last_ts = ts

        if c in "AF":
            ref, side, shares, stock, price = v[:5]
            if shares == 0 or price == 0 or ref in orders:
                anomalies += 1
                continue
            st(loc)[0] = stock
            insert(loc, side, price, ref, shares)
        elif c in "ECX":
            o = orders.get(v[0])
            if o is None or o[0] != loc or v[1] == 0 or v[1] > o[3]:
                anomalies += 1
                continue
            price = o[2]
            o[3] -= v[1]
            if o[3] == 0:
                remove(v[0])
            if c == "E" or (c == "C" and v[3] == b"Y"):
                s = st(loc)
                s[2] += 1
                s[3] += v[1]
                s[5] = price if c == "E" else v[4]
        elif c == "D":
            o = orders.get(v[0])
            if o is None or o[0] != loc:
                anomalies += 1
                continue
            remove(v[0])
        elif c == "U":
            o = orders.get(v[0])
            if o is None or o[0] != loc or v[2] == 0 or v[3] == 0 or v[1] in orders:
                anomalies += 1
                continue
            side = o[1]
            remove(v[0])
            insert(loc, side, v[3], v[1], v[2])
        elif c == "P":
            s = st(loc)
            s[3] += v[2]
            s[5] = v[4]
        elif c == "Q":
            s = st(loc)
            s[4] += v[0]
            if v[0]:
                s[5] = v[2]
        elif c == "B":
            broken += 1
        elif c == "R":
            st(loc)[0] = v[0]
        elif c == "H":
            st(loc)[1] = v[1]
        elif c == "S":
            event = v[0]

    h = Hash()
    for loc in sorted(stats):
        stock, state, execs, vol, cross, last = stats[loc]
        if loc not in books and stock[0:1] == b" " and vol == 0 and cross == 0:
            continue
        for x in (loc, state[0], execs, vol, cross, last):
            h.add(x)
        if loc not in books:
            continue
        for side in (b"B", b"S"):
            h.add(0xB00C)
            levels = queues.get((loc, side), {})
            for price in sorted(levels, reverse=side == b"B"):
                for ref in levels[price]:
                    h.add(ref)
                    h.add(price)
                    h.add(orders[ref][3])
    h.add(broken)
    h.add(event[0])
    h.add(anomalies)
    print(f"messages {messages} undecodable {undecodable} anomalies {anomalies} open {len(orders)}")
    print(f"digest {h.h:016x}")


main()
