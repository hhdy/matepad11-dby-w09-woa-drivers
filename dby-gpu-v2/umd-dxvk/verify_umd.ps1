$ErrorActionPreference = 'Continue'
Remove-Item 'C:\Windows\System32\dby_d3d11umd*.old_*','C:\Windows\SysWOW64\dby_d3d11umd*.old_*' -Force -ErrorAction SilentlyContinue
$dwm = Get-Process dwm -ErrorAction SilentlyContinue
Write-Host "DWM PID=$($dwm.Id) WS_MB=$([math]::Round($dwm.WorkingSet64/1MB,1))"
$h = (Get-FileHash 'C:\Windows\System32\dby_d3d11umd.dll' -Algorithm SHA256).Hash
Write-Host "UMD_SHA256=$h"
$tr = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize' -Name EnableTransparency -ErrorAction SilentlyContinue).EnableTransparency
Write-Host "EnableTransparency=$tr"
if (Test-Path 'C:\Users\Public\dby_d3d11_umd.log') {
    Write-Host '=== UMD DBY-FB / DBY-PERF ==='
    Select-String -Path 'C:\Users\Public\dby_d3d11_umd.log' -Pattern 'DBY-FB|DBY-PERF|\[ERR\]' | Select-Object -Last 20 | ForEach-Object { $_.Line }
} else {
    Write-Host 'NO UMD LOG YET'
}
Write-Host '=== KMD HEALTH ==='
Select-String -Path 'C:\Windows\elish-gpu-kmd-b.log' -Pattern 'cp hw fault|BATCH DID NOT|flips \(calls\)' | Select-Object -Last 5 | ForEach-Object { $_.Line }
