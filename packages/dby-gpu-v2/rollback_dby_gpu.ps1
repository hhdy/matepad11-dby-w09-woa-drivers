#Requires -RunAsAdministrator
$ErrorActionPreference = "Stop"
$bak = "C:\dbygpu\backup_pre_install"
$kmd = (Get-ChildItem "C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_*\elishrgpu.sys" | Select-Object -First 1).FullName
if (Test-Path "$bak\kmd\elishrgpu.sys") { Move-Item $kmd ("$kmd.rb." + [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()) -Force; Copy-Item "$bak\kmd\elishrgpu.sys" $kmd -Force }
Get-ChildItem "$bak\system32" -EA SilentlyContinue | ForEach-Object { Copy-Item $_.FullName "C:\Windows\System32\$($_.Name)" -Force }
Get-ChildItem "$bak\syswow64" -EA SilentlyContinue | ForEach-Object { Copy-Item $_.FullName "C:\Windows\SysWOW64\$($_.Name)" -Force }
Write-Host "Rollback complete. Please reboot manually."
