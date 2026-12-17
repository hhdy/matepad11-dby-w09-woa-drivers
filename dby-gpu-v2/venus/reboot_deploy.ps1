$ErrorActionPreference = "Continue"
$key = "D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad"
$hostName = "god@DESKTOP-0M8RNCP"

Write-Host "=== Rebooting MatePad 11 ==="
ssh -i $key -o ConnectTimeout=5 -o StrictHostKeyChecking=no $hostName "shutdown /r /t 0" 2>&1 | Out-Null

Start-Sleep -Seconds 15
$ok = $false
for ($i = 0; $i -lt 50; $i++) {
    $r = ssh -i $key -o ConnectTimeout=3 -o BatchMode=yes -o StrictHostKeyChecking=no $hostName "echo ONLINE" 2>$null
    if ($r -match "ONLINE") {
        $ok = $true
        Write-Host ("Online after ~" + (15 + $i * 3) + "s")
        break
    }
    Start-Sleep -Seconds 3
}
if (-not $ok) {
    Write-Host "TIMEOUT waiting for MatePad 11 SSH"
    exit 1
}
Start-Sleep -Seconds 3
& "$PSScriptRoot\deploy_venus.ps1"
