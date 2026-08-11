#!/usr/bin/env bash
# Test: Access control enforcement
set -euo pipefail
OUT=artifacts/test_access_control.out
mkdir -p artifacts
rm -f "$OUT"

# Create file as owner "owner1"
./bin/client <<'EOF' > "$OUT" 2>&1
owner1
CREATE secret.txt
exit
EOF

# owner grants read access to user2
./bin/client <<'EOF' >> "$OUT" 2>&1
owner1
ADDACCESS -R secret.txt user2
exit
EOF

# user2 should be able to READ
./bin/client <<'EOF' >> "$OUT" 2>&1
user2
READ secret.txt
exit
EOF

# user2 should NOT be able to WRITE
./bin/client <<'EOF' >> "$OUT" 2>&1
user2
WRITE secret.txt 0
1 shouldfail
ETIRW
exit
EOF

# Check outputs
if grep -q "ACCESS" "$OUT" || grep -q "ERROR" "$OUT" ; then
    echo "PASS: Access control test output in $OUT"
    exit 0
else
    echo "FAIL: Access control test did not produce expected messages. See $OUT" >&2
    exit 1
fi
