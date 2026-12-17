@echo off
setlocal
title DBY-W09 PEP status
echo === QCOM2519 (PEP) / QCOM2527 (ABD) devices ===
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'QCOM2519|QCOM2527' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; $ps=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus -EA SilentlyContinue).Data; '{0,-8} PC={1} PS=0x{2:X8}  {3}' -f $_.Status,$pc,([uint32]$ps),$_.FriendlyName; '  ' + $_.InstanceId }"
echo.
echo === qcpep_8480 + qcABD services ===
sc.exe qc qcpep_8480 2>nul | findstr /i "SERVICE_NAME TYPE START_TYPE BINARY_PATH"
sc.exe query qcpep_8480 2>nul | findstr /i "STATE"
sc.exe qc qcABD 2>nul | findstr /i "SERVICE_NAME TYPE START_TYPE BINARY_PATH"
sc.exe query qcABD 2>nul | findstr /i "STATE"
echo.
echo === DriverStore entries (PEP + ABD) ===
powershell -NoProfile -Command "Get-WindowsDriver -Online -EA SilentlyContinue | Where-Object { $_.OriginalFileName -like '*qcpep8250.inf*' -or $_.OriginalFileName -like '*qcabd.inf*' } | Select-Object Driver,OriginalFileName,Version | Format-List"
echo.
echo === Kernel-PnP / qcpep events (last 8) ===
powershell -NoProfile -Command "Get-WinEvent -LogName System -MaxEvents 300 -EA SilentlyContinue | Where-Object { $_.ProviderName -match 'Kernel-PnP|Service Control Manager' -and $_.Message -match 'qcpep|qcabd|QCOM2519|QCOM2527' } | Select-Object -First 8 TimeCreated,ProviderName,Id,@{n='Msg';e={($_.Message -split \"`n\")[0]}} | Format-List"
echo.
echo === LiveKernelReports (0xA0 / WATCHDOG) ===
powershell -NoProfile -Command "if (Test-Path 'C:\Windows\LiveKernelReports') { Get-ChildItem 'C:\Windows\LiveKernelReports' -Recurse -Filter '*.dmp' -EA SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 5 LastWriteTime,Length,FullName | Format-List } else { '  (none)' }"
echo.
echo === WPP / ETW traces touching qcpep ===
powershell -NoProfile -Command "$p='C:\Windows\System32\LogFiles\WMI'; if (Test-Path $p) { Get-ChildItem $p -Recurse -Include *.etl -EA SilentlyContinue | Where-Object { $_.Name -match 'pep|Wpp' } | Select-Object -First 5 LastWriteTime,Length,Name | Format-Table -AutoSize } else { '  (no WMI log dir)' }; Get-ChildItem 'C:\Windows\Temp' -Filter '*pep*' -EA SilentlyContinue | Select-Object -First 5 LastWriteTime,Length,Name | Format-Table -AutoSize"
echo.
echo === Current boot mode (safe mode? testsigning?) ===
powershell -NoProfile -Command "(Get-CimInstance Win32_ComputerSystem).BootupState; bcdedit /enum {current} | Select-String -Pattern 'testsigning|safeboot'"
pause
