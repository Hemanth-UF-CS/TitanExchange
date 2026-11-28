#!/usr/bin/env bash
# Downloads the first N megabytes (default 64) of a public NASDAQ TotalView-ITCH 5.0 sample and
# decompresses that prefix. Full days are 3-18 GB compressed; this uses an HTTP range request
# instead. A truncated gzip stream is expected, and so is a truncated last message.
#
# The data belongs to Nasdaq. It is fetched from their public sample server for local use and is
# git-ignored; do not redistribute it.
#
#   scripts/fetch_itch_sample.sh [MEGABYTES] [REMOTE_FILE]
set -euo pipefail

mb="${1:-64}"
file="${2:-12302019.NASDAQ_ITCH50.gz}"
url="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/${file}"
dir="$(cd "$(dirname "$0")/.." && pwd)/data/downloads"

if ! [[ "$mb" =~ ^[0-9]+$ ]] || ((mb < 1 || mb > 512)); then
  echo "size must be 1..512 MB" >&2
  exit 2
fi
mkdir -p "$dir"
out="$dir/${file%.gz}.${mb}mb.itch"
bytes=$((mb * 1024 * 1024))

echo "fetching first ${mb} MB of ${file}"
curl --fail --location --max-time 1800 --range "0-$((bytes - 1))" --output "$out.gz" "$url"
gzip -dc "$out.gz" >"$out" 2>/dev/null || true
rm -f "$out.gz"
echo "$out: $(wc -c <"$out" | tr -d ' ') bytes"
