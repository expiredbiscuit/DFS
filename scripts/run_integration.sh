#!/usr/bin/env bash
# Very small integration harness: start NS and two SS instances in background,
# run tests, then kill servers and collect logs.
set -euo pipefail
mkdir -p ./logs
# Start name server
./bin/name_server &
NS_PID=$!
sleep 1
# Start two storage servers (server IDs 1 and 2 on ports 8000 and 8001)
./bin/storage_server 8000 1 &
SS1_PID=$!
./bin/storage_server 8001 2 &
SS2_PID=$!
sleep 2
# Run integration tests
mkdir -p artifacts
echo "Running concurrency test..." | tee artifacts/run.log
./bin/test_write_concurrency 2>&1 | tee artifacts/test_write_concurrency.log || true

echo "Running deterministic tests..." | tee -a artifacts/run.log
bash scripts/tests/test_undo.sh 2>&1 | tee artifacts/test_undo.log || true
bash scripts/tests/test_index_edge.sh 2>&1 | tee artifacts/test_index_edge.log || true
bash scripts/tests/test_access_control.sh 2>&1 | tee artifacts/test_access_control.log || true

echo "Running stream-interrupt test (will kill SS1)..." | tee -a artifacts/run.log
bash scripts/tests/test_stream_interrupt.sh $SS1_PID 2>&1 | tee artifacts/test_stream_interrupt.log || true

echo "Running replication/failover test (will kill SS1)..." | tee -a artifacts/run.log
bash scripts/tests/test_replication.sh $SS1_PID 2>&1 | tee artifacts/test_replication.log || true
# Stop servers
kill $SS1_PID $SS2_PID $NS_PID || true
wait $SS1_PID $SS2_PID $NS_PID 2>/dev/null || true
# Collect logs
mkdir -p ./artifacts
cp -r ./logs ./artifacts/ || true
echo "Integration run complete. Artifacts in ./artifacts"
