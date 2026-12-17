$ErrorActionPreference = "Continue"
$k = "D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad"
Write-Host "=== Rebooting MatePad 11 ==="
ssh -i $k -o StrictHostKeyChecking=no -o ConnectTimeout=5 god@DESKTOP-0M8RNCP "shutdown /r /t 0" 2>$null
Start-Sleep -Seconds 18
for ($i = 0; $i -lt 25; $i++) {
    $r = ssh -i $k -o StrictHostKeyChecking=no -o ConnectTimeout=3 god@DESKTOP-0M8RNCP "echo UP" 2>$null
    if ($r -match "UP") {
        Write-Host ("ONLINE after ~{0}s" -f ($i * 2 + 18))
        exit 0
    }
    Start-Sleep -Seconds 2
}
Write-Error "MatePad did not come back online"
exit 1
