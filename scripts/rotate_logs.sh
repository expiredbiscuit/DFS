#!/usr/bin/env bash
# rotate_logs.sh - simple rotation: move logs older than 7 days to logs/archive/
set -euo pipefail
mkdir -p ./logs/archive
find ./logs -maxdepth 1 -type f -name "*.log" -mtime +7 -print0 | xargs -0 -I{} sh -c 'mv "$1" ./logs/archive/"$(basename "$1")"' -- {}
# Optionally compress moved logs
for f in ./logs/archive/*.log; do
    [ -f "$f" ] || continue
    gzip -f "$f"
done
