# PowerShell integration harness (Windows)
param()
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Path ./logs -Force | Out-Null
# Start name server
$ns = Start-Process -FilePath .\bin\name_server -PassThru
Start-Sleep -Seconds 1
$ss1 = Start-Process -FilePath .\bin\storage_server -ArgumentList "8000", "1" -PassThru
$ss2 = Start-Process -FilePath .\bin\storage_server -ArgumentList "8001", "2" -PassThru
Start-Sleep -Seconds 2
New-Item -ItemType Directory -Path ./artifacts -Force | Out-Null
# Run tests
.\bin\test_write_concurrency 2>&1 | Tee-Object artifacts\test_write_concurrency.log
& .\scripts\tests\test_undo.sh 2>&1 | Tee-Object artifacts\test_undo.log
& .\scripts\tests\test_index_edge.sh 2>&1 | Tee-Object artifacts\test_index_edge.log
& .\scripts\tests\test_access_control.sh 2>&1 | Tee-Object artifacts\test_access_control.log
# Stop servers
Stop-Process -Id $ss1.Id -Force -ErrorAction SilentlyContinue
Stop-Process -Id $ss2.Id -Force -ErrorAction SilentlyContinue
Stop-Process -Id $ns.Id -Force -ErrorAction SilentlyContinue
Write-Output "Integration run complete. Artifacts in ./artifacts"
