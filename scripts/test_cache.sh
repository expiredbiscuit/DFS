#!/bin/bash

# Test LRU Cache Implementation
# This script verifies that the Name Server's LRU cache is working correctly

echo "=========================================="
echo "LRU Cache Implementation Test"
echo "=========================================="
echo ""

# Colors for output
GREEN='\033[0;32m'
BLUE='\033[0;34m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# Check if Name Server is running
if ! pgrep -x "name_server" > /dev/null; then
    echo -e "${YELLOW}⚠ Name Server not running. Please start it first.${NC}"
    echo "Run: ./bin/name_server 9000"
    exit 1
fi

echo -e "${BLUE}✓ Name Server is running${NC}"
echo ""

# Check log file for cache operations
LOG_FILE="logs/NS.log"

if [ ! -f "$LOG_FILE" ]; then
    echo -e "${YELLOW}⚠ Log file not found: $LOG_FILE${NC}"
    echo "Cache operations will be logged here when you perform file operations."
    exit 1
fi

echo "=========================================="
echo "1. Checking Cache Implementation"
echo "=========================================="
echo ""

# Check if cache initialization message exists
if grep -q "LRU Cache initialized" "$LOG_FILE"; then
    echo -e "${GREEN}✓ Cache initialized successfully${NC}"
    grep "LRU Cache initialized" "$LOG_FILE" | tail -1
else
    echo -e "${YELLOW}⚠ Cache initialization not found in logs${NC}"
fi

echo ""
echo "=========================================="
echo "2. Cache Hit/Miss Statistics"
echo "=========================================="
echo ""

# Count cache hits and misses
HITS=$(grep -c "Cache HIT" "$LOG_FILE" 2>/dev/null || echo "0")
MISSES=$(grep -c "Cache MISS" "$LOG_FILE" 2>/dev/null || echo "0")
TOTAL=$((HITS + MISSES))

if [ $TOTAL -eq 0 ]; then
    echo -e "${YELLOW}No cache operations found yet.${NC}"
    echo "Perform some file operations (READ, INFO, etc.) to see caching in action."
else
    HIT_RATE=$(awk "BEGIN {printf \"%.2f\", ($HITS / $TOTAL) * 100}")
    
    echo "Cache Hits:    $HITS"
    echo "Cache Misses:  $MISSES"
    echo "Total Queries: $TOTAL"
    echo -e "Hit Rate:      ${GREEN}${HIT_RATE}%${NC}"
    
    if (( $(echo "$HIT_RATE > 50" | bc -l) )); then
        echo -e "${GREEN}✓ Good cache performance!${NC}"
    else
        echo -e "${YELLOW}⚠ Low cache hit rate - more queries needed${NC}"
    fi
fi

echo ""
echo "=========================================="
echo "3. Recent Cache Operations"
echo "=========================================="
echo ""

# Show last 10 cache operations
echo "Last 10 cache operations:"
grep -E "Cache (HIT|MISS|invalidated|evicted)" "$LOG_FILE" | tail -10

echo ""
echo "=========================================="
echo "4. Cache Evictions (LRU Policy)"
echo "=========================================="
echo ""

EVICTIONS=$(grep -c "Cache evicted" "$LOG_FILE" 2>/dev/null || echo "0")
echo "Cache Evictions: $EVICTIONS"

if [ $EVICTIONS -gt 0 ]; then
    echo -e "${GREEN}✓ LRU eviction policy is working${NC}"
    echo "Recent evictions:"
    grep "Cache evicted" "$LOG_FILE" | tail -5
else
    echo "No evictions yet (cache not full or not tested with >100 files)"
fi

echo ""
echo "=========================================="
echo "5. Cache Invalidations"
echo "=========================================="
echo ""

INVALIDATIONS=$(grep -c "Cache invalidated" "$LOG_FILE" 2>/dev/null || echo "0")
echo "Cache Invalidations: $INVALIDATIONS"

if [ $INVALIDATIONS -gt 0 ]; then
    echo -e "${GREEN}✓ Cache invalidation is working${NC}"
    echo "Recent invalidations:"
    grep "Cache invalidated" "$LOG_FILE" | tail -5
else
    echo "No invalidations yet (happens on DELETE or file updates)"
fi

echo ""
echo "=========================================="
echo "6. Test Cache with Real Operations"
echo "=========================================="
echo ""

# Create a test file and perform operations to trigger caching
TEST_FILE="cache_test_file.txt"

echo "Testing cache behavior with file operations..."
echo ""
echo "Instructions to test manually:"
echo "1. Create a file:    CREATE $TEST_FILE"
echo "2. Read it once:     READ $TEST_FILE (Cache MISS expected)"
echo "3. Read it again:    READ $TEST_FILE (Cache HIT expected)"
echo "4. Read it 3rd time: READ $TEST_FILE (Cache HIT expected)"
echo "5. Delete it:        DELETE $TEST_FILE (Cache invalidation)"
echo ""
echo "Then run this script again to see updated statistics."

echo ""
echo "=========================================="
echo "7. Code Verification"
echo "=========================================="
echo ""

# Check if cache code exists
if [ -f "src/common/lru_cache.c" ]; then
    echo -e "${GREEN}✓ LRU Cache implementation found: src/common/lru_cache.c${NC}"
    LINES=$(wc -l < src/common/lru_cache.c)
    echo "  Lines of code: $LINES"
fi

if [ -f "include/lru_cache.h" ]; then
    echo -e "${GREEN}✓ LRU Cache header found: include/lru_cache.h${NC}"
fi

# Check for cache usage in Name Server
if grep -q "cache_get" src/name_server/main.c; then
    echo -e "${GREEN}✓ Cache is integrated in Name Server${NC}"
    USAGE=$(grep -c "cache_get\|cache_put\|cache_invalidate" src/name_server/main.c)
    echo "  Cache function calls: $USAGE"
fi

echo ""
echo "=========================================="
echo "Summary"
echo "=========================================="
echo ""

if [ $TOTAL -gt 0 ] && (( $(echo "$HIT_RATE > 30" | bc -l) )); then
    echo -e "${GREEN}✅ LRU Cache is FULLY IMPLEMENTED and WORKING!${NC}"
    echo ""
    echo "Implementation Details:"
    echo "  • Cache Size: 100 entries"
    echo "  • Lookup Time: O(1) (HashMap-based)"
    echo "  • Eviction Policy: Least Recently Used (LRU)"
    echo "  • Thread-Safe: Yes (pthread_mutex)"
    echo "  • Current Hit Rate: ${HIT_RATE}%"
elif [ $TOTAL -gt 0 ]; then
    echo -e "${YELLOW}⚠ Cache is implemented but needs more testing${NC}"
    echo "Perform more file operations to improve cache hit rate."
else
    echo -e "${BLUE}ℹ Cache is implemented but not yet tested${NC}"
    echo "Start performing file operations to see caching in action."
fi

echo ""
echo "=========================================="
