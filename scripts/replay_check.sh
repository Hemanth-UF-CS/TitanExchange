#!/usr/bin/env bash
# End-to-end determinism check on small generated data:
#   - a synthetic ITCH day gives one digest from the fast builder, the reference builder and the
#     Python reconstruction
#   - a server run, killed with SIGKILL and restarted, replays to the same state in both engines
set -euo pipefail
cd "$(dirname "$0")/.."
build="${1:-build/release}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

"$build/tools/itch_gen" --seed 7 --messages 200000 --symbols 24 --out "$work/day.itch"
a="$("$build/tools/itch_replay" "$work/day.itch" | awk '/^digest/{print $2}')"
b="$("$build/tools/itch_replay" --reference "$work/day.itch" | awk '/^digest/{print $2}')"
c="$(python3 scripts/itch_crosscheck.py "$work/day.itch" | awk '/^digest/{print $2}')"
echo "itch digests: $a $b $c"
[[ -n "$a" && "$a" == "$b" && "$b" == "$c" ]]

start_server() {
  "$build/tools/titan_server" --dir "$work/journal" --snapshot-every 3 >"$work/log" &
  pid=$!
  for _ in $(seq 100); do
    grep -q '^orders' "$work/log" && break
    sleep 0.05
  done
  port="$(sed -n 's/^orders 127.0.0.1:\([0-9]*\).*/\1/p' "$work/log")"
}
start_server
"$build/examples/tcp_client" "$port" 0 >/dev/null
"$build/examples/tcp_client" "$port" 1 >/dev/null
kill -9 "$pid"
wait "$pid" 2>/dev/null || true
start_server
head -1 "$work/log"
"$build/examples/tcp_client" "$port" 2 >/dev/null
kill -TERM "$pid"
wait "$pid"
tail -1 "$work/log"
"$build/tools/journal_replay" "$work/journal"
