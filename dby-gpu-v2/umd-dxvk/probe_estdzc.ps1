$ErrorActionPreference = 'Continue'
$dst = 'C:\Windows\System32\dby_d3d11umd.dll'
Move-Item $dst "$dst.old_$(Get-Date -Format 'HHmmss')" -Force
Copy-Item 'C:\Users\god\dby_d3d11umd_dbg.dll' $dst -Force
Remove-Item 'C:\Users\Public\dby_d3d11_umd.log' -Force -ErrorAction SilentlyContinue
Stop-Process -Name dwm -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 4
$dwm = Get-Process dwm -ErrorAction SilentlyContinue
Write-Host "NEW_DWM PID=$($dwm.Id)"
if (Test-Path 'C:\Users\Public\dby_d3d11_umd.log') {
    Select-String -Path 'C:\Users\Public\dby_d3d11_umd.log' -Pattern 'ESTD-ZC|DBY-FB|DBY-PERF' | Select-Object -Last 25 | ForEach-Object { $_.Line }
} else {
    Write-Host 'NO_LOG_YET'
}
