$dwm = Get-Process dwm -ErrorAction SilentlyContinue
Write-Host "DWM PID=$($dwm.Id)"
Select-String -Path 'C:\Users\Public\dby_d3d11_umd.log' -Pattern "pid=$($dwm.Id).*ESTD-ZC|pid=$($dwm.Id).*DBY-PERF" | Select-Object -Last 30 | ForEach-Object { $_.Line }
