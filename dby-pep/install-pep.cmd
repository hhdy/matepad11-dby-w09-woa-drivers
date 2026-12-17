@echo off
setlocal enabledelayedexpansion
title DBY-W09 Qualcomm PEP + ABD Installer - Stage B
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09 / SM8250 kona)
echo   Qualcomm Power Engine Plug-in (ACPI\QCOM2519)
echo     + Qualcomm ACPI Bridge Device (ACPI\QCOM2527)
echo.
echo   Order used here: PEP0 (QCOM2519) FIRST, then ABD (QCOM2527).
echo   Reason: in the DSDT, ABD declares  Name(_DEP, {\_SB.PEP0})  - a real
echo           PnP dependency. PEP0 has NO _DEP. So if ABD is installed first
echo           it sits at code 51 (waiting on dependency) and looks broken
echo           until PEP0 arrives. PEP0 only touches \_SB.ABD.ROP1 lazily,
echo           inside methods, so it starts fine on its own.
echo   Note : elish install-all.ps1 looks like it does the reverse (Kona
echo          before PEP) because it batches every package and reboots once;
echo          the end state is identical. Here we install into a live OS, so
echo          ordering matters.
echo.
echo   PREREQ: Mu-dby_w09.r67-pep-full.img MUST already be flashed.
echo           Stage A = flash r67 + boot Windows, confirm BOTH devices show
echo           as Unknown Device (Code 28). Only then run this.
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Right-click this file -^> "Run as administrator".
    pause
    exit /b 1
)
set SRC=%~dp0
set SVC_PEP=qcpep_8480
set SVC_ABD=qcABD

echo.
echo [0/7] Checking ACPI PEP0 (QCOM2519) and ABD (QCOM2527) exist...
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2519" >nul 2>&1
if errorlevel 1 (
    echo [ERROR] ACPI\QCOM2519 not found in this Windows.
    echo         The DSDT does not expose PEP0 yet.
    echo         Flash native_build\entry_diag\Mu-dby_w09.r67-pep-full.img first,
    echo         boot into Windows once, then run this installer again.
    pause
    exit /b 2
)
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2527" >nul 2>&1
if errorlevel 1 (
    echo [WARN] ACPI\QCOM2527 (ABD) not found. PEP0 will still install, but
    echo        Field(\_SB.ABD.ROP1) will be unavailable. Re-check the DSDT.
) else (
    echo       OK - PEP0 and ABD present in ACPI namespace.
)

echo.
echo [1/7] Checking driver test-signing state...
bcdedit /enum {current} | findstr /i "testsigning" | findstr /i "Yes" >nul
if errorlevel 1 (
    echo [WARN] testsigning is OFF. Both catalogs are signed by the DBY test CA,
    echo        so Windows will refuse to load them.
    echo        Enabling testsigning now - you MUST reboot, then run this again.
    bcdedit /set testsigning on
    echo.
    echo   bcdedit /set testsigning on   -^> done
    echo   Reboot now, then re-run install-pep.cmd.
    pause
    exit /b 3
)
echo       OK - testsigning already enabled.

echo.
echo [2/7] Importing DBY-W09 test CA (Root + TrustedPublisher)...
rem  Same CA that already signs dby-wifibus / dby-touch / dby-bt, and that
rem  re-signed qcpep.cat + qcabd.cat in this package (README section 1.5).
certutil -addstore -f ROOT             "%SRC%drv\dby-test-ca.cer" >nul 2>&1
certutil -addstore -f TrustedPublisher "%SRC%drv\dby-test-ca.cer" >nul 2>&1
echo       Thumbprint 235BD4CDD2173AF4109F7F944599755972F2E847

echo.
echo [3/7] Ensuring DEMAND_START on both services (belt-and-braces)
rem  qcabd.inf is StartType=3 already; qcpep8250.inf was edited to 3 and the
rem  catalog re-signed. Pre-writing the keys too, in case Windows cached
rem  an older INF from a previous attempt.
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC_PEP%" /v Start /t REG_DWORD /d 3 /f >nul 2>&1
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC_ABD%" /v Start /t REG_DWORD /d 3 /f >nul 2>&1

echo.
echo [4/7] Installing PEP0 FIRST  (qcpep8250.inf -^> ACPI\QCOM2519)...
pnputil /add-driver "%SRC%drv\qcpep8250.inf" /install
set RCPEP=!errorlevel!
shutdown /a >nul 2>&1
echo       pnputil exit code = !RCPEP!
if !RCPEP! EQU 0    echo       -^> installed / already current
if !RCPEP! EQU 259  echo       -^> WARN: DriverStore already holds this exact package.
if !RCPEP! EQU 259  echo          If the device stays at PC=28, run rollback-pep.cmd
if !RCPEP! EQU 259  echo          first (clears stale oemXX.inf), then re-run this.
if !RCPEP! EQU 3010 echo       -^> SUCCESS, reboot required
if !RCPEP! EQU 1641 echo       -^> SUCCESS, reboot required
pnputil /scan-devices >nul 2>&1
ping 127.0.0.1 -n 4 >nul
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like '*QCOM2519*' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; '      PEP0: {0,-8} PC={1}  {2}' -f $_.Status,$pc,$_.FriendlyName }"

echo.
echo [5/7] Installing ABD SECOND  (qcabd.inf -^> ACPI\QCOM2527)...
rem  ABD depends on PEP0 via _DEP. Now that PEP0 has a driver, ABD can start.
pnputil /add-driver "%SRC%drv\qcabd.inf" /install
set RCABD=!errorlevel!
shutdown /a >nul 2>&1
echo       pnputil exit code = !RCABD!
if !RCABD! EQU 259  echo       -^> WARN: stale qcabd package in DriverStore (see [4/7] note).
pnputil /scan-devices >nul 2>&1
ping 127.0.0.1 -n 4 >nul
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like '*QCOM2527*' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; '      ABD : {0,-8} PC={1}  {2}' -f $_.Status,$pc,$_.FriendlyName }"

echo.
echo [6/7] Re-asserting DEMAND_START on both services...
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC_PEP%" /v Start /t REG_DWORD /d 3 /f >nul
reg add "HKLM\SYSTEM\CurrentControlSet\Services\%SVC_ABD%" /v Start /t REG_DWORD /d 3 /f >nul
sc.exe qc %SVC_ABD% 2>nul | findstr /i "SERVICE_NAME START_TYPE"
sc.exe qc %SVC_PEP% 2>nul | findstr /i "SERVICE_NAME START_TYPE"

echo.
echo [7/7] Final device + service status...
pnputil /scan-devices >nul 2>&1
ping 127.0.0.1 -n 5 >nul
powershell -NoProfile -Command "Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'QCOM2519|QCOM2527' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; $ps=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus -EA SilentlyContinue).Data; '{0,-8} PC={1} PS=0x{2:X8}  {3}' -f $_.Status,$pc,([uint32]$ps),$_.FriendlyName }"
echo --- service states ---
sc.exe query %SVC_ABD% 2>nul | findstr /i "STATE"
sc.exe query %SVC_PEP% 2>nul | findstr /i "STATE"
echo --- recent live kernel reports ---
powershell -NoProfile -Command "if (Test-Path 'C:\Windows\LiveKernelReports') { Get-ChildItem 'C:\Windows\LiveKernelReports' -Recurse -Filter '*.dmp' -EA SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 3 LastWriteTime,Length,Name | Format-Table -AutoSize } else { '  (none)' }"

echo.
echo ============================================================
echo   Expected on success:
echo     - QCOM2519 (PEP0) Status=OK, PC=0
echo     - QCOM2527 (ABD)  Status=OK, PC=0
echo     - both services START_TYPE = DEMAND_START (3)
echo   REBOOT once now, then run verify-pep.cmd.
echo.
echo   Transient states that are NORMAL before the reboot:
echo     - ABD at PC=51 / PC=10  -> it is waiting on PEP0 via _DEP; a reboot
echo       re-resolves the order. Do NOT abort the install over this.
echo.
echo   If PC=10 / 43, or a one-off 0xA0 at load:
echo     run rollback-pep.cmd (or boot Safe Mode and run it there).
echo   If Windows refuses to boot (should NOT happen with Start=3):
echo     re-flash Mu-dby_w09.r65-wifibus-audio.img to restore old DSDT.
echo ============================================================
pause
