$ErrorActionPreference = 'Continue'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'

for ($i = 0; $i -lt 15; $i++) {
    $r = & ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=5 $hostAddr 'hostname' 2>$null
    if ($LASTEXITCODE -eq 0) {
        Write-Output "ONLINE: $r"
        break
    }
    Start-Sleep -Seconds 4
}

$check = @'
Get-PnpDevice -Class Display | Select-Object Status,FriendlyName,InstanceId | Format-Table -AutoSize
$m = Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorBrightness -ErrorAction SilentlyContinue
Write-Output ("BRIGHTNESS=" + $m.CurrentBrightness)
$gpu = Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Select-Object Name,DriverVersion,AdapterRAM,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate
$gpu | Format-Table -AutoSize
$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu' -ErrorAction SilentlyContinue).ImagePath
$kmdPath = $svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
Write-Output ("LIVE_KMD_SHA256=" + (Get-FileHash $kmdPath -Algorithm SHA256).Hash)
$logs = Get-ChildItem C:\dbygpu\elishgpu*.log,C:\elishgpu*.log,C:\Windows\Temp\elishgpu*.log -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($logs) {
    Write-Output ("LOG=" + $logs.FullName + " Time=" + $logs.LastWriteTime)
    Get-Content $logs.FullName | Select-String -Pattern 'build|CommitLimit|120|BRIGHTNESS|self-heal|not finished' | Select-Object -First 25
}
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($check))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
