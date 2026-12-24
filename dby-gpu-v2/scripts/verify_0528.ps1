$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@DESKTOP-0M8RNCP'

Start-Sleep -Seconds 20
$up = $false
for ($i = 0; $i -lt 24; $i++) {
    $out = & ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=4 $hostAddr "echo ONLINE" 2>$null
    if ($out -match 'ONLINE') {
        $up = $true
        break
    }
    Start-Sleep -Seconds 5
}
if (-not $up) {
    Write-Output "TABLET_TIMEOUT"
    exit 1
}
Write-Output "TABLET_BACK_ONLINE"
Start-Sleep -Seconds 10

$remoteCheck = @'
Write-Output "=== SERVICE ==="
sc.exe query elishrgpu
Write-Output "=== KEY LOG LINES ==="
if (Test-Path 'C:\Windows\dby-gpu-kmd.log') {
    Select-String -Path 'C:\Windows\dby-gpu-kmd.log' -Pattern 'build|DxgkInitialize|preempt|dpu6|mpo3|STAGE1|hz120|TRUE 120Hz|attach|self-test|perf:' | ForEach-Object { $_.Line } | Select-Object -Last 60
} else {
    Write-Output "NO_LOG_YET"
}
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteCheck))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
