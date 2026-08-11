# PowerShell version of rotate logs (Windows)
param(
    [int]$Days = 7
)
$archive = "./logs/archive"
if (-not (Test-Path $archive)) { New-Item -ItemType Directory -Path $archive | Out-Null }
Get-ChildItem -Path ./logs -Filter *.log -File | Where-Object { $_.LastWriteTime -lt (Get-Date).AddDays(-$Days) } | ForEach-Object {
    $dest = Join-Path $archive $_.Name
    Move-Item -Path $_.FullName -Destination $dest -Force
    Compress-Archive -Path $dest -DestinationPath "$dest.zip" -Force
    Remove-Item $dest -Force
}
