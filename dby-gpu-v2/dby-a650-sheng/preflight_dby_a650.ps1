# Read-only pre-flight check for DBY-W09 (192.168.31.102) before deploying dby-a650-sheng
$ErrorActionPreference = 'Continue'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'

$remote = @'
$ErrorActionPreference = "Continue"
Write-Host "=== 1. a650 firmware files ==="
foreach ($dir in @("C:\Windows\System32\drivers\a650", "C:\Users\Public")) {
    Write-Host "-- $dir"
    foreach ($fn in @("a650_gmu.bin", "a650_zap.mbn", "a650_sqe.fw")) {
        $p = Join-Path $dir $fn
        if (Test-Path $p) {
            $fi = Get-Item $p
            $h = (Get-FileHash $p -Algorithm SHA256).Hash
            Write-Host "  OK  $fn size=$($fi.Length) sha256=$h"
        } else {
            Write-Host "  MISS $fn"
        }
    }
}
Write-Host "=== 2. Test Root CA (235BD4CDD2173AF4109F7F944599755972F2E847) ==="
$cert = Get-ChildItem Cert:\LocalMachine\Root | Where-Object { $_.Thumbprint -eq "235BD4CDD2173AF4109F7F944599755972F2E847" }
if ($cert) {
    Write-Host "  OK  Root CA trusted: $($cert.Subject)"
} else {
    Write-Host "  MISS Root CA not in LocalMachine\Root"
}
Write-Host "=== 3. Active Display driver / service ==="
Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -match "elish|dbygpu" } | Format-Table Name,State,StartMode,PathName -AutoSize
Write-Host "=== 4. Current testsigning ==="
bcdedit /enum "{current}" | Select-String "testsigning|nointegritychecks"
'@

$remote | ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=10 $hostAddr "powershell -NoProfile -Command -" 2>&1
