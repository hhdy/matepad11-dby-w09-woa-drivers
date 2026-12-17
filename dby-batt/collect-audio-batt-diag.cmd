@echo off
setlocal enabledelayedexpansion
title DBY-W09 Diag Collector (battery + audio + PEP)
rem ==================================================================
rem  Run as Administrator on the tablet.  Produces ONE text file next
rem  to this script:  diag-YYYYMMDD-HHMM.txt
rem  Copy that file back to the PC (adb pull, or Windows share/USB).
rem  Nothing is changed by this script: it only reads.
rem ==================================================================
for /f %%T in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd-HHmm"') do set "TS=%%T"
set "OUT=%~dp0diag-%TS%.txt"
echo Collecting to "%OUT%"

> "%OUT%" echo ==== DBY-W09 diag  %DATE% %TIME% ====
>> "%OUT%" echo.

>> "%OUT%" echo ==== 1. OS / boot ====
>> "%OUT%" echo [bcdedit]
bcdedit /enum {current} >> "%OUT%" 2>&1
>> "%OUT%" echo.
>> "%OUT%" echo [SecureBoot state]
reg query "HKLM\SYSTEM\CurrentControlSet\Control\SecureBoot\State" >> "%OUT%" 2>&1
>> "%OUT%" echo.
>> "%OUT%" echo [kernel build]
ver >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 2. All DBY / QCOM devices ====
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'DBY|QCOM2519|QCOM2527' } | Sort-Object InstanceId | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; $st=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus -EA SilentlyContinue).Data; '{0,-9} PC={1,-4} PS=0x{2:X8}  {3}  [{4}]' -f $_.Status,$pc,([uint32]$st),$_.FriendlyName,$_.InstanceId }" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 3. Audio devices (this is where the speaker lives) ====
>> "%OUT%" echo [PnP: MEDIA class]
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-PnpDevice -Class MEDIA -ErrorAction SilentlyContinue | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; '{0,-9} PC={1,-4} {2}' -f $_.Status,$pc,$_.FriendlyName }" >> "%OUT%" 2>&1
>> "%OUT%" echo.
>> "%OUT%" echo [PnP: DBYA0001 detail]
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'DBYA0001' } | Format-List InstanceId,Status,Class,FriendlyName,Problem,ProblemDescription" >> "%OUT%" 2>&1
>> "%OUT%" echo.
>> "%OUT%" echo [services: audio + dsp]
for %%S in (Audiosrv AudioEndpointBuilder dbyaudio dby_audio dbyadsp) do (
    >> "%OUT%" echo --- %%S
    sc.exe qc %%S >> "%OUT%" 2>&1
    sc.exe query %%S >> "%OUT%" 2>&1
)
>> "%OUT%" echo.
>> "%OUT%" echo [audio endpoints in registry]
powershell -NoProfile -ExecutionPolicy Bypass -Command "$r='HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render'; if (Test-Path $r) { Get-ChildItem $r | ForEach-Object { $p=Join-Path $_.PSPath 'Properties'; $n=(Get-ItemProperty -Path $p -EA SilentlyContinue).'{a45c254e-df1c-4efd-8020-67d146a850e0},2'; $s=(Get-ItemProperty -Path $_.PSPath -EA SilentlyContinue).DeviceState; '{0}  state={1}  {2}' -f $_.PSChildName,$s,$n } } else { 'no MMDevices Render key' }" >> "%OUT%" 2>&1
>> "%OUT%" echo.
>> "%OUT%" echo [MMDevice state of DBY endpoints]
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render' -EA SilentlyContinue | ForEach-Object { $props=Get-ItemProperty (Join-Path $_.PSPath 'Properties') -EA SilentlyContinue; $name=$props.'{b3f8fa53-0004-438e-9003-51a46e139bfc},6'; $drv=$props.'{b3f8fa53-0004-438e-9003-51a46e139bfc},2'; if ($drv -match 'dby' -or $name -match 'DBY|Speaker|扬声器') { 'FOUND name={0} driver={1} dir={2}' -f $name,$drv,$_.PSChildName } }" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 4. Battery ====
>> "%OUT%" echo [battc.sys on disk]
dir "%SystemRoot%\System32\drivers\battc.sys" >> "%OUT%" 2>&1
>> "%OUT%" echo [dby-batt.sys in DriverStore]
dir "%SystemRoot%\System32\DriverStore\FileRepository\dby-batt.inf_*" >> "%OUT%" 2>&1
>> "%OUT%" echo [Win32_Battery]
powershell -NoProfile -ExecutionPolicy Bypass -Command "try { $b=Get-CimInstance Win32_Battery -EA Stop; if (-not $b) { 'no Win32_Battery' } else { $b | Format-List Name,DeviceID,Status,EstimatedChargeRemaining,DesignVoltage,BatteryStatus,EstimatedRunTime } } catch { 'WMI error: ' + $_.Exception.Message }" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 5. PEP ====
for %%S in (qcpep_8480 qcpep qcabd) do (
    >> "%OUT%" echo --- %%S
    sc.exe qc %%S >> "%OUT%" 2>&1
    sc.exe query %%S >> "%OUT%" 2>&1
)
>> "%OUT%" echo.

>> "%OUT%" echo ==== 6. setupapi.dev.log  (last 120 lines) ====
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-Content 'C:\Windows\INF\setupapi.dev.log' -Tail 120 -EA SilentlyContinue" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 7. Recent audio / PnP / battery errors ====
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-WinEvent -FilterHashtable @{LogName='System'; StartTime=(Get-Date).AddDays(-2)} -EA SilentlyContinue | Where-Object { $_.LevelDisplayName -in @('错误','Error','警告','Warning') -and $_.ProviderName -match 'Audio|Kernel-PnP|Battery|Wudf|Kernel-Power|BugCheck' } | Select-Object -First 40 TimeCreated,ProviderName,Id,LevelDisplayName,@{n='Msg';e={($_.Message -split \"`n\")[0]}} | Format-Table -AutoSize -Wrap" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 8. AudioSrv / ADSP related driver files ====
powershell -NoProfile -ExecutionPolicy Bypass -Command "'--- dby*.sys in System32\drivers'; Get-ChildItem 'C:\Windows\System32\drivers' -Filter 'dby*' -EA SilentlyContinue | Select-Object Name,Length,LastWriteTime | Format-Table -AutoSize; '--- ADSP firmware/objects'; Get-ChildItem 'C:\Windows\System32\drivers' -Filter '*adsp*' -EA SilentlyContinue | Select-Object Name,Length | Format-Table -AutoSize" >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== 9. LiveKernelReports ====
>> "%OUT%" echo [none means no WATCHDOG dumps]
dir "%SystemRoot%\LiveKernelReports" /s /b >> "%OUT%" 2>&1
>> "%OUT%" echo.

>> "%OUT%" echo ==== END ====
echo.
echo Done. File: "%OUT%"
echo Copy it back to the PC, e.g.:
echo    adb pull "%OUT%" D:\workbuddy\2026-11-25-22-04-11\native_build\dby-batt\
pause
