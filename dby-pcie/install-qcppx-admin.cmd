@echo off
rem ============================================================
rem  DBY-W09  Stage A1 : install Qualcomm PCIe PEP (qcppx8250)
rem  Double-click it: it re-launches itself elevated (UAC prompt).
rem  Log: C:\dbydiag\qcppx.log  (and next to this script)
rem ============================================================
setlocal
net session >nul 2>&1
if errorlevel 1 (
    echo Requesting administrator rights...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

set SRC=%~dp0
set LOG=C:\dbydiag\qcppx.log
if not exist C:\dbydiag mkdir C:\dbydiag

echo ===== %DATE% %TIME% ===== > "%LOG%"
echo [identity] >> "%LOG%"
whoami >> "%LOG%" 2>&1

echo [1] HackFlags = 0x400 (MS KB942959 bridge-window workaround) >> "%LOG%"
reg add "HKLM\SYSTEM\CurrentControlSet\Control\PnP\Pci" /v HackFlags /t REG_DWORD /d 0x400 /f >> "%LOG%" 2>&1
echo     exit=%errorlevel% >> "%LOG%"

echo [2] files >> "%LOG%"
dir /b "%SRC%qcppx8250.*" >> "%LOG%" 2>&1

echo [3] pnputil add-driver /install >> "%LOG%"
pnputil /add-driver "%SRC%qcppx8250.inf" /install >> "%LOG%" 2>&1
echo     exit=%errorlevel% >> "%LOG%"

echo [4] service >> "%LOG%"
sc qc qcppx >> "%LOG%" 2>&1
sc query qcppx >> "%LOG%" 2>&1

echo [5] ACPI QCOM devices >> "%LOG%"
pnputil /enum-devices /connected >> "%LOG%" 2>&1

echo done > C:\dbydiag\qcppx_done.txt
copy /Y "%LOG%" "%SRC%qcppx.log" >nul 2>&1
echo ===== finished %DATE% %TIME% ===== >> "%LOG%"

echo.
echo ============================================================
echo  Done. Log written to C:\dbydiag\qcppx.log
echo  Please reboot Windows once, then come back to recovery.
echo ============================================================
pause
endlocal
