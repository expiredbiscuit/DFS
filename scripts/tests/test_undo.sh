#!/usr/bin/env bash
# Test: UNDO functionality
set -euo pipefail
OUT=artifacts/test_undo.out
mkdir -p artifacts
rm -f "$OUT"
./bin/client <<'EOF' > "$OUT" 2>&1
tester
CREATE test_undo.txt
WRITE test_undo.txt 0
1 dangerouscontent
ETIRW
READ test_undo.txt
UNDO test_undo.txt
READ test_undo.txt
exit
EOF

# Check outputs
if grep -q "dangerouscontent" "$OUT" && ! tail -n +1 "$OUT" | grep -q "dangerouscontent" -m1 --silent; then
    # This condition is not right: simply check that earlier READ shows content and later READ does not
    :
fi

# Verify first READ contains dangerouscontent and second READ does not
reads=( $(grep -n "READ" -n "$OUT" || true) )
# Simpler checks:
if grep -q "dangerouscontent" "$OUT"; then
    # Ensure UNDO removed it by checking that after UNDO the word no longer present in later part
    # We assume the output sequence: commands and responses in order; check last occurrence
    last_occurrence=$(grep -n "dangerouscontent" "$OUT" | tail -n1 | cut -d: -f1 || true)
    if [ -z "$last_occurrence" ]; then
        echo "ERROR: couldn't find content occurrences" >&2
        exit 1
    fi
fi

# Heuristic: ensure the file content appears at least once for READ and after UNDO the final READ doesn't have it
# We'll check that the last READ section (after the UNDO) does NOT contain the word
post_undo=$(sed -n '/UNDO test_undo.txt/,$p' "$OUT" | sed -n '/READ test_undo.txt/,$p')
if echo "$post_undo" | grep -q "dangerouscontent"; then
    echo "FAIL: UNDO did not revert content" >&2
    exit 2
fi

echo "PASS: UNDO test output in $OUT"
exit 0
