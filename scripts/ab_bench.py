#!/usr/bin/env python3
"""Compare two titan_bench binaries by interleaving short runs.

On a fanless laptop the same binary drifts by 10-15% as the chassis heats up, so "run A, then run
B" measures temperature. This alternates A and B, pairs neighbouring runs, and reports the median
of the per-pair ratios with its range. A change is only called real when every pair agrees.

    ab_bench.py A B [--filter engine] [--rounds 10] [--variant flat] [--cooldown 2]
"""
import argparse
import json
import statistics
import subprocess
import time

METRICS = {"ns_per_op": -1, "mops": 1, "mmsg": 1, "rtt_p50": -1}


def run(binary, filt, extra):
    out = subprocess.run([binary, "--quick", "--filter", filt, *extra], check=True,
                         capture_output=True, text=True).stdout
    rows = {}
    for line in out.splitlines():
        d = json.loads(line)
        for m in METRICS:
            if m in d:
                rows[(d["name"], d["variant"], d.get("feed", ""), m)] = d[m]
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--filter", default="engine")
    ap.add_argument("--variant", default="flat")
    ap.add_argument("--rounds", type=int, default=8)
    ap.add_argument("--cooldown", type=float, default=1.0)
    ap.add_argument("--itch")
    args = ap.parse_args()
    extra = ["--itch", args.itch] if args.itch else []
    pairs = []
    for i in range(args.rounds):
        order = [args.a, args.b] if i % 2 == 0 else [args.b, args.a]
        got = {}
        for binary in order:
            got[binary] = run(binary, args.filter, extra)
            time.sleep(args.cooldown)
        pairs.append((got[args.a], got[args.b]))
    print(f"{'benchmark':34} {'A':>9} {'B':>9}  B vs A (median, range), + is faster")
    for key in pairs[0][0]:
        name, variant, feed, metric = key
        if args.variant not in variant:
            continue
        a = [p[0][key] for p in pairs]
        b = [p[1][key] for p in pairs]
        sign = METRICS[metric]
        gain = [(y / x if sign > 0 else x / y) - 1 for x, y in zip(a, b)]
        verdict = "faster" if min(gain) > 0 else "slower" if max(gain) < 0 else "no consistent difference"
        label = f"{name} {feed}".strip()
        print(f"{label:34} {statistics.median(a):9.2f} {statistics.median(b):9.2f}  "
              f"{statistics.median(gain):+6.1%} [{min(gain):+6.1%}, {max(gain):+6.1%}]  {verdict}")


main()
