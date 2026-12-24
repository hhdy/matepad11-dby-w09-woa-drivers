$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$remote = @'
Write-Output "=== DEPLOY RESULT ==="
Get-Content C:\dbygpu\deploy_055f_result.txt -ErrorAction SilentlyContinue
Write-Output "=== KMD LOG HEAD ==="
Get-Content C:\Windows\dby-gpu-kmd.log -TotalCount 6 -ErrorAction SilentlyContinue
Write-Output "=== PTE / SMMU / FAULT CHECK ==="
$log = Get-Content C:\Windows\dby-gpu-kmd.log -ErrorAction SilentlyContinue
$pteBad = $log | Select-String 'pte NOT RESOLVED|PteError|smmu.*fault|tdr'
Write-Output "fault_hits=$(@($pteBad).Count)"
if ($pteBad) { $pteBad | Select-Object -Last 6 }
Write-Output "=== LIVE SHA256 ==="
foreach ($p in @(
    'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys',
    'C:\Windows\System32\vulkan_freedreno.dll',
    'C:\Windows\System32\dby_d3d11umd.dll'
)) {
    if (Test-Path $p) { Write-Output "$p | $((Get-FileHash $p -Algorithm SHA256).Hash)" }
}
Write-Output "=== DISPLAY STATUS ==="
Get-PnpDevice -InstanceId 'ROOT\DISPLAY\0000' -ErrorAction SilentlyContinue | Select-Object Status, FriendlyName | Format-Table -AutoSize
Write-Output "=== ERRORS (last 10 min) ==="
Get-WinEvent -FilterHashtable @{LogName='System';StartTime=(Get-Date).AddMinutes(-10);Level=1,2} -ErrorAction SilentlyContinue | Select-Object -First 6 TimeCreated, Id, ProviderName | Format-Table -AutoSize
Write-Output "=== UPTIME SEC ==="
$up = (Get-Date) - (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
Write-Output ([math]::Round($up.TotalSeconds, 1))
'@
$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $key -o BatchMode=yes -o ConnectTimeout=8 -o StrictHostKeyChecking=no god@192.168.31.102 "powershell -NoProfile -EncodedCommand $b64"
