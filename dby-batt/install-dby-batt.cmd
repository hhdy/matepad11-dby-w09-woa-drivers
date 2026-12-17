@echo off
setlocal enabledelayedexpansion
title DBY-W09 Battery (PM8150B FG) Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09 / SM8250)
echo   Battery: PM8150B FG gen4 via SPMI observer channel
echo   Device : ACPI\DBYB0001  ->  dby-batt.sys (battc miniport)
echo.
echo   PREREQ: Mu-dby_w09.r68-batt.img MUST already be flashed and
echo           booted once, so ACPI\DBYB0001 exists.
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Right-click this file -^> "Run as administrator".
    pause
    exit /b 1
)
set SRC=%~dp0
set SVC=dbybatt
rem progress breadcrumb: if the window vanishes, this file tells you where
set "PROG=%~dp0last-run.log"
>"%PROG%" echo ==== start %DATE% %TIME% ====

echo.
echo [0/7] Prerequisites (battc.sys + KMDF version + device node)...
if not exist "%SystemRoot%\System32\drivers\battc.sys" (
    echo [FATAL] battc.sys is MISSING from %SystemRoot%\System32\drivers.
    echo         dby-batt.sys statically imports BATTC.SYS, so it cannot load.
    echo         This Windows image looks trimmed. Copy the ARM64 battc.sys
    echo         from a matching Windows build before continuing.
    pause
    exit /b 4
)
echo       OK - battc.sys present.
powershell -NoProfile -Command "$f='%SystemRoot%\System32\drivers\Wdf01000.sys'; $v=(Get-Item $f).VersionInfo; $mj=[int]$v.FileMajorPart; $mn=[int]$v.FileMinorPart; '      Wdf01000 {0}.{1} (KMDF)  need 1.31 or newer' -f $mj,$mn; if ($mj -lt 1 -or ($mj -eq 1 -and $mn -lt 31)) { Write-Host '      [FATAL] KMDF too old for the KMDF 1.31 build of dby-batt.sys.'; exit 5 }"
if errorlevel 5 (
    echo.
    echo [FATAL] This Windows build has KMDF ^< 1.31.
    echo         dby-batt.sys was linked against KMDF 1.31.
    echo         Options: ^(a^) rebuild the driver against KMDF 1.15, or
    echo                  ^(b^) install on a newer Windows build.
    pause
    exit /b 5
)
echo       OK - KMDF new enough.

echo.
echo [0b/7] Checking ACPI\DBYB0001 exists...
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\DBYB0001" >nul 2>&1
if errorlevel 1 (
    echo [ERROR] ACPI\DBYB0001 not found.
    echo         Flash native_build\entry_diag\Mu-dby_w09.r68-batt.img first,
    echo         boot into Windows once, then run this again.
    pause
    exit /b 2
)
echo       OK - battery device present in ACPI namespace.

echo.
echo [1/7] Checking test-signing state...
>>"%PROG%" echo reached [1/7] testsigning check
rem ------------------------------------------------------------------
rem v1.0.0.2 FIX: the old test was
rem     bcdedit ... | findstr /i "Yes"
rem which NEVER matches on a Chinese Windows build, because bcdedit
rem localises the VALUE:  "testsigning   是"  (not "Yes").  The script
rem then believed test-signing was off, ran "bcdedit /set testsigning on"
rem and exited with code 3 on every run -> the window vanished right
rem after [1/7] and [4/7] was never reached (pnputil never ran, so
rem setupapi.dev.log stayed empty).  Now we accept Yes / 是 / On.
rem ------------------------------------------------------------------
set "TSRAW=%TEMP%\dby_bcd.txt"
bcdedit /enum {current} >"%TSRAW%" 2>&1
findstr /i /c:"testsigning" "%TSRAW%" >nul 2>&1
if errorlevel 1 (
    echo [FATAL] Could not read "testsigning" from "bcdedit /enum {current}".
    echo         Run "bcdedit /enum {current}" yourself and look for the line.
    echo         This script cannot safely decide without it.
    pause
    exit /b 6
)
set TSSTATE=OFF
findstr /i /c:"testsigning" "%TSRAW%" | findstr /i /c:"Yes" /c:"是" /c:"On" >nul 2>&1
if not errorlevel 1 set TSSTATE=ON
if /i "!TSSTATE!"=="ON" goto TS_OK
set SBON=unknown
for /f "tokens=3" %%A in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\SecureBoot\State" /v UEFISecureBootEnabled 2^>nul ^| findstr /i UEFISecureBootEnabled') do set SBON=%%A
echo [WARN] testsigning is OFF; dby-batt.cat is signed by the DBY test CA.
bcdedit /set testsigning on >nul 2>&1
if errorlevel 1 (
    echo.
    echo [FATAL] bcdedit /set testsigning on FAILED  ^(SecureBootEnabled=!SBON!^).
    if "!SBON!"=="0x1" echo         Secure Boot is ENABLED - it blocks test-signing outright.
    echo         Fix one of these, then re-run:
    echo           a^) UEFI setup -^> disable Secure Boot -^> save -^> reboot;
    echo           b^) or resign dby-batt with a cert the firmware trusts
    echo              ^(needs an EV cert - not available in this project^).
    echo         Until then this driver CANNOT load ^(you would only see Code 52^).
    pause
    exit /b 3
)
echo        Enabled. You MUST reboot, then run this script again.
>>"%PROG%" echo testsigning was OFF -> turned on, reboot required
pause
exit /b 3

:TS_OK
echo       OK - testsigning enabled.

echo.
echo [2/7] Importing DBY-W09 test CA (Root + TrustedPublisher)...
certutil -addstore -f ROOT             "%SRC%pkg\dby-test-ca.cer" >nul 2>&1
certutil -addstore -f TrustedPublisher "%SRC%pkg\dby-test-ca.cer" >nul 2>&1
echo       Thumbprint 235BD4CDD2173AF4109F7F944599755972F2E847

echo.
echo [3/7] Presetting DEMAND_START on %SVC%...
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC%" /v Start /t REG_DWORD /d 3 /f >nul 2>&1

echo.
echo [4/7] Installing dby-batt  (ACPI\DBYB0001)...
>>"%PROG%" echo reached [4/7] pnputil /add-driver
pnputil /add-driver "%SRC%pkg\dby-batt.inf" /install >"%TEMP%\dby_pnp.txt" 2>&1
set RC=!errorlevel!
type "%TEMP%\dby_pnp.txt"
type "%TEMP%\dby_pnp.txt" >>"%PROG%"
shutdown /a >nul 2>&1
echo       pnputil exit code = !RC!
>>"%PROG%" echo pnputil exit code = !RC!
if !RC! EQU 0    echo       -^> installed / already current
if !RC! EQU 259  echo       -^> WARN: exact package already in DriverStore.
if !RC! EQU 3010 echo       -^> SUCCESS, reboot required
if !RC! EQU 1641 echo       -^> SUCCESS, reboot required

echo.
echo [5/7] Re-asserting DEMAND_START and scanning...
>>"%PROG%" echo reached [5/7] rescan
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC%" /v Start /t REG_DWORD /d 3 /f >nul
pnputil /scan-devices >nul 2>&1
ping 127.0.0.1 -n 5 >nul

echo.
echo [6/7] Battery state...
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like '*DBYB0001*' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; 'Device : {0,-8} PC={1}  {2}' -f $_.Status,$pc,$_.FriendlyName }"
sc.exe query %SVC% 2>nul | findstr /i "STATE"
powershell -NoProfile -Command "try { Get-CimInstance Win32_Battery -EA Stop | ForEach-Object { $c=$_.EstimatedChargeRemaining; if ($c -eq 255) { $n='255-UNKNOWN(gauge not readable,see README 6)' } else { $n=([string]$c) }; 'WMI    : Status={0} Charge={1} Voltage={2}mV Name={3}' -f $_.BatteryStatus,$n,$_.DesignVoltage,$_.Name } } catch { 'WMI    : no Win32_Battery instance (battc has not reported yet)' }"

echo.
echo ============================================================
echo   How to read the result - three DIFFERENT outcomes:
echo.
echo   A^) Device OK PC=0  AND  Charge=[real number]
echo      FULL SUCCESS - gauge readable, SPMI works on DBY.
echo.
echo   B^) Device OK PC=0  BUT  Charge=255-UNKNOWN
echo      SILENT FAILURE MODE. The driver loaded and battc accepted it,
echo      but every SPMI register read failed. QueryStatus still returns
echo      STATUS_SUCCESS with BATTERY_UNKNOWN_CAPACITY, so the device
echo      looks healthy while reporting nothing.
echo      Try rebooting WITH the charger plugged in (UEFI then primes the
echo      gauge), then re-run verify-batt.cmd. See README 6.
echo.
echo   C^) Device Status=Error  PC=10 / 39 / 52
echo      DEAD AT LOAD. 39=battc.sys missing, 52=signature, 10=init failed.
echo.
echo   Cosmetic only in this build ^(v1.0.0.1^):
echo     - design capacity 34.3 Wh (elish profile; DBY is ~27.5 Wh)
echo     - BatteryDeviceName = "elish Battery", manufacturer = "Xiaomi"
echo   SOC, voltage, current and temperature are DBY-accurate.
echo   REBOOT once, then run verify-batt.cmd.
>>"%PROG%" echo ==== finished, all 7 steps reached ====
echo ============================================================
pause
