@echo off
setlocal
title DBY-W09 Battery Verification
echo === 1. Device node ===
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'DBYB0001' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; $ps=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus -EA SilentlyContinue).Data; '{0,-8} PC={1} PS=0x{2:X8}  {3}' -f $_.Status,$pc,([uint32]$ps),$_.FriendlyName; '  ' + $_.InstanceId }"

echo.
echo === 2. Service ===
sc.exe qc dbybatt 2>nul | findstr /i "SERVICE_NAME TYPE START_TYPE BINARY_PATH"
sc.exe query dbybatt 2>nul | findstr /i "STATE"

echo.
echo === 3. battc / battery class interfaces ===
powershell -NoProfile -Command "$k='HKLM:\SYSTEM\CurrentControlSet\Services\battc'; if (Test-Path $k) { 'battc.sys present in registry' } else { 'battc.sys NOT registered' }; $d='C:\Windows\System32\drivers\battc.sys'; if (Test-Path $d) { 'battc.sys file: ' + (Get-Item $d).Length + ' bytes' } else { 'battc.sys file MISSING' }"

echo.
echo === 4. WMI battery (this is what the shell reads) ===
powershell -NoProfile -Command "try { $b = Get-CimInstance Win32_Battery -EA Stop; if (-not $b) { 'no Win32_Battery instance' } else { $b | Format-List Name,DeviceID,Status,EstimatedChargeRemaining,DesignVoltage,Chemistry,BatteryStatus; foreach ($x in $b) { $c=$x.EstimatedChargeRemaining; if ($c -eq 255) { 'VERDICT: driver loaded but SPMI reads FAILED (Charge=UNKNOWN) - not a success, see README 8.0d' } else { 'VERDICT: gauge readable, Charge=' + $c } } } } catch { 'Win32_Battery error: ' + $_.Exception.Message }"

echo.
echo === 5. Power API view ===
powershell -NoProfile -Command "try { Add-Type -AssemblyName System.Windows.Forms -EA Stop; $p=[System.Windows.Forms.SystemInformation]::PowerStatus; 'PowerLineStatus    = ' + $p.PowerLineStatus; 'BatteryChargeStatus= ' + $p.BatteryChargeStatus; 'BatteryLifePercent = ' + $p.BatteryLifePercent + '%'; 'BatteryLifeRemaining= ' + $p.BatteryLifeRemaining } catch { 'Power API unavailable: ' + $_.Exception.Message }"

echo.
echo === 6. DriverStore ===
powershell -NoProfile -Command "Get-WindowsDriver -Online -EA SilentlyContinue | Where-Object { $_.OriginalFileName -like '*dby-batt.inf*' } | Select-Object Driver,OriginalFileName,Version | Format-List"

echo.
echo === 7. Recent Kernel-PnP events for DBYB0001 ===
powershell -NoProfile -Command "Get-WinEvent -LogName System -MaxEvents 200 -EA SilentlyContinue | Where-Object { $_.Message -match 'DBYB0001|dbybatt' } | Select-Object -First 6 TimeCreated,Id,@{n='Msg';e={($_.Message -split \"`n\")[0]}} | Format-List"

echo.
echo === 8. LiveKernelReports (crash check) ===
powershell -NoProfile -Command "if (Test-Path 'C:\Windows\LiveKernelReports') { Get-ChildItem 'C:\Windows\LiveKernelReports' -Recurse -Filter '*.dmp' -EA SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 3 LastWriteTime,Length,Name | Format-Table -AutoSize } else { '  (none)' }"

echo.
pause
