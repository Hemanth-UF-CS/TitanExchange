#!/usr/bin/env bash
# Builds the tuned configuration, runs every benchmark and renders docs/benchmark-results.md.
#   scripts/run_benchmarks.sh [extra titan_bench options]
set -euo pipefail
cd "$(dirname "$0")/.."

cmake --preset bench >/dev/null
cmake --build --preset bench --target titan_bench

power="unknown"
if command -v pmset >/dev/null; then
  power="$(pmset -g batt | head -1 | sed "s/.*'\(.*\)'.*/\1/")"
fi
itch=()
sample="$(ls data/downloads/*.itch 2>/dev/null | head -1 || true)"
[[ -n "$sample" ]] && itch=(--itch "$sample")

mkdir -p benchmarks/results
out="benchmarks/results/$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m).jsonl"
build/bench/benchmarks/titan_bench ${itch[@]+"${itch[@]}"} --json "$out" "$@"
python3 scripts/render_benchmarks.py "$out" "$power" "$(uptime | sed 's/.*averages*: //')" >docs/benchmark-results.md
echo "wrote $out and docs/benchmark-results.md"
