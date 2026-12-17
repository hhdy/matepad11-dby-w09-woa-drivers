@echo off
rem ============================================================
rem  DBY-W09  SYSTEM-level agent (runs from Local Group Policy
rem  startup scripts, i.e. as LocalSystem before logon).
rem  One-shot: delete C:\dbydiag\system_done.txt to run again.
rem ============================================================
set LOG=C:\dbydiag\system.log
if not exist C:\dbydiag mkdir C:\dbydiag
if exist C:\dbydiag\system_done.txt goto :eof

echo ===== %DATE% %TIME% ===== >> "%LOG%"
echo [identity] >> "%LOG%"
whoami >> "%LOG%" 2>&1

echo [1] HackFlags=0x400 >> "%LOG%"
reg add "HKLM\SYSTEM\CurrentControlSet\Control\PnP\Pci" /v HackFlags /t REG_DWORD /d 0x400 /f >> "%LOG%" 2>&1
echo     exit=%errorlevel% >> "%LOG%"

echo [2] install qcppx8250 >> "%LOG%"
if exist C:\dbydiag\qcppx\qcppx8250.inf (
  pnputil /add-driver C:\dbydiag\qcppx\qcppx8250.inf /install >> "%LOG%" 2>&1
  echo     exit=%errorlevel% >> "%LOG%"
) else (
  echo     inf missing >> "%LOG%"
)

echo [3] service qcppx >> "%LOG%"
sc query qcppx >> "%LOG%" 2>&1
sc qc qcppx >> "%LOG%" 2>&1

echo [4] ACPI devices >> "%LOG%"
pnputil /enum-devices /connected >> "%LOG%" 2>&1

echo done > C:\dbydiag\system_done.txt
echo ===== finished %DATE% %TIME% ===== >> "%LOG%"
