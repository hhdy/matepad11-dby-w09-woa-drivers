$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'

$remote = @'
$ErrorActionPreference = 'Continue'
Write-Output '=== RECENT BUGCHECK / KERNEL-POWER ==='
Get-WinEvent -FilterHashtable @{LogName='System'; Id=1001,41; StartTime=(Get-Date).AddMinutes(-90)} -ErrorAction SilentlyContinue |
    Select-Object -First 6 TimeCreated, Id, Message | Format-List

Write-Output '=== UMD FILES IN SYSTEM32 / SYSWOW64 ==='
Get-Item 'C:\Windows\System32\dby_d3d11umd*', 'C:\Windows\SysWOW64\dby_d3d11umd*' -ErrorAction SilentlyContinue |
    Select-Object FullName, Length, LastWriteTime | Format-Table -AutoSize

Write-Output '=== BACKUP DIRS ==='
Get-ChildItem 'C:\dbygpu\bak_*' -ErrorAction SilentlyContinue | Select-Object FullName, LastWriteTime | Format-Table -AutoSize
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
