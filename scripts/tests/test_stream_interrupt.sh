#!/usr/bin/env bash
# Usage: test_stream_interrupt.sh <ss_pid>
set -euo pipefail
if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <ss_pid>" >&2
  exit 2
fi
SS_PID=$1
OUT=artifacts/test_stream_interrupt.out
mkdir -p artifacts
rm -f "$OUT"

# Prepare a file to stream
./bin/client <<'EOF' > /dev/null 2>&1
streamer
CREATE stream_me.txt
WRITE stream_me.txt 0
1 hello world from stream test.
ETIRW
exit
EOF

# Start streaming in background
( ./bin/client <<'EOF'
streamer
STREAM stream_me.txt
exit
EOF
) > "$OUT" 2>&1 &
CLIENT_BG_PID=$!

# Wait a bit for streaming to start
sleep 1
# Kill the storage server to simulate mid-stream failure
kill -9 "$SS_PID" || true
sleep 1
# Wait for client to exit
wait "$CLIENT_BG_PID" || true

if grep -q "Stream interrupted" "$OUT" || grep -q "Stream failed" "$OUT"; then
  echo "PASS: Stream interruption detected (see $OUT)"
  exit 0
else
  echo "FAIL: Stream interruption not detected; see $OUT" >&2
  exit 1
fi
