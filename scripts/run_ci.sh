#!/usr/bin/env bash
# CI runner: runs the integration harness and packages artifacts
set -euo pipefail
./scripts/run_integration.sh
mkdir -p ci_artifacts
timestamp=$(date +%Y%m%d_%H%M%S)
zip -r "ci_artifacts/integration_${timestamp}.zip" artifacts logs || true
echo "Packaged CI artifacts in ci_artifacts/integration_${timestamp}.zip"
