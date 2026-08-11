#!/usr/bin/env bash
# Test: index edge cases (sentence and word bounds)
set -euo pipefail
OUT=artifacts/test_index_edge.out
mkdir -p artifacts
rm -f "$OUT"
./bin/client <<'EOF' > "$OUT" 2>&1
indexer
CREATE test_index.txt
WRITE test_index.txt 0
1 first
ETIRW
WRITE test_index.txt 0
2 second
ETIRW
READ test_index.txt
# Attempt invalid sentence index
WRITE test_index.txt 5
1 invalid
ETIRW
# Attempt invalid word index
WRITE test_index.txt 0
100 outofrange
ETIRW
# Append by using sentence index equal to count
WRITE test_index.txt 2
1 appended
ETIRW
READ test_index.txt
exit
EOF

# We expect errors for invalid indices and successful appends; check for known error messages
if grep -q "ERROR" "$OUT" && grep -q "appended" "$OUT"; then
    echo "PASS: Index edge test (errors and append detected) -> $OUT"
    exit 0
else
    echo "FAIL: Index edge test did not show expected behavior. See $OUT" >&2
    exit 1
fi
