#!/usr/bin/env bash
# Usage: test_replication.sh <primary_pid>
# This test writes a file to primary, waits for replication, kills primary, then reads from replica
set -euo pipefail
if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <primary_pid>" >&2
  exit 2
fi
PRIMARY_PID=$1
OUT=artifacts/test_replication.out
mkdir -p artifacts
rm -f "$OUT"

# Create and write file (owner1)
./bin/client <<'EOF' > /dev/null 2>&1
owner1
CREATE rep_test.txt
WRITE rep_test.txt 0
1 replicated content
ETIRW
exit
EOF

# Wait a bit for replication worker to pick up
sleep 3

# Kill primary
kill -9 "$PRIMARY_PID" || true
sleep 1

# Try to read as another user (should read from replica)
./bin/client <<'EOF' > "$OUT" 2>&1
reader
READ rep_test.txt
exit
EOF

if grep -q "replicated content" "$OUT"; then
  echo "PASS: Replication read succeeded after primary killed (see $OUT)"
  exit 0
else
  echo "FAIL: Replication read failed after primary killed; see $OUT" >&2
  exit 1
fi
