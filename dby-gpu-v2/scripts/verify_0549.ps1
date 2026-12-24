$ErrorActionPreference = 'Continue'
$Key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$HostTarget = 'god@192.168.31.102'

$ok = $false
for ($i = 0; $i -lt 35; $i++) {
    $r = & ssh -i $Key -o ConnectTimeout=3 -o StrictHostKeyChecking=no $HostTarget 'echo SSH_BACK_UP' 2>&1
    if (($r -join "`n") -match 'SSH_BACK_UP') {
        $ok = $true
        break
    }
    Start-Sleep -Seconds 3
}
if (-not $ok) { throw 'TIMEOUT_WAITING_FOR_TABLET' }

$ErrorActionPreference = 'Stop'
$chk = @'
Write-Output ("UPTIME_BOOT=" + (Get-CimInstance Win32_OperatingSystem).LastBootUpTime)
Get-PnpDevice -Class Display | Select-Object Status,Problem,FriendlyName,InstanceId | Format-Table -AutoSize | Out-String
$dwm = Get-Process dwm -ErrorAction SilentlyContinue
if ($dwm) {
    Write-Output ("DWM_PID=" + $dwm.Id + " START=" + $dwm.StartTime + " WS_MB=" + [math]::Round($dwm.WorkingSet64/1MB,1))
    $dwm.Modules | Where-Object { $_.ModuleName -like '*dby*' -or $_.ModuleName -like '*freedreno*' } | Select-Object ModuleName,FileName | Format-Table -AutoSize | Out-String
} else {
    Write-Output 'DWM_NOT_RUNNING'
}
$kmdPath = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu').ImagePath -replace '^\\SystemRoot\\','C:\Windows\'
Write-Output ("LIVE_KMD=" + (Get-FileHash $kmdPath -Algorithm SHA256).Hash)
Write-Output ("LIVE_UMD_ARM64=" + (Get-FileHash 'C:\Windows\System32\dby_d3d11umd.dll' -Algorithm SHA256).Hash)
Write-Output ("LIVE_UMD_X64=" + (Get-FileHash 'C:\Windows\System32\dby_d3d11umd_x64.dll' -Algorithm SHA256).Hash)
Write-Output ("LIVE_UMD_X86=" + (Get-FileHash 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll' -Algorithm SHA256).Hash)

try {
    $engs = (Get-Counter -ListSet 'GPU Engine' -ErrorAction Stop).PathsWithInstances |
        ForEach-Object { if ($_ -match '(eng_\d+_engtype_[^)]+)') { $Matches[1] } } |
        Sort-Object -Unique
    Write-Output ("GPU_ENGINES=" + ($engs -join ', '))
} catch {
    Write-Output ("GPU_ENGINES_ERR=" + $_.Exception.Message)
}

Write-Output '--- RECENT_SYS_ERRORS ---'
Get-WinEvent -FilterHashtable @{LogName='System'; Level=1,2; StartTime=(Get-Date).AddMinutes(-5)} -MaxEvents 10 -ErrorAction SilentlyContinue |
    Select-Object TimeCreated,ProviderName,Id,Message | Format-Table -Wrap | Out-String
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($chk))
& ssh -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $enc"
