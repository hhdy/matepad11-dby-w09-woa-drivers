@echo off
rem ============================================================
rem  DBY-W09  Stage A1 : install Qualcomm PCIe PEP (qcppx8250)
rem  Must run elevated. Logs everything to C:\dbydiag\qcppx.log
rem ============================================================
setlocal
set LOG=C:\dbydiag\qcppx.log
set SRC=C:\dbydiag\qcppx
if not exist C:\dbydiag mkdir C:\dbydiag
if not exist "%SRC%" (
  echo [E] %SRC% missing  >> "%LOG%"
  exit /b 1
)

echo ===== %DATE% %TIME% ===== >> "%LOG%"
echo [whoami] >> "%LOG%"
whoami >> "%LOG%" 2>&1

echo [1] present files >> "%LOG%"
dir /b "%SRC%" >> "%LOG%" 2>&1

echo [2] pnputil add-driver >> "%LOG%"
pnputil /add-driver "%SRC%\qcppx8250.inf" /install >> "%LOG%" 2>&1
echo     exit=%errorlevel% >> "%LOG%"

echo [3] service state >> "%LOG%"
sc query qcppx >> "%LOG%" 2>&1
sc qc qcppx >> "%LOG%" 2>&1

echo [4] ACPI QCOM devices >> "%LOG%"
pnputil /enum-devices /connected >> "%LOG%" 2>&1

echo [5] rerun device install for QCOM25A2 >> "%LOG%"
pnputil /add-driver "%SRC%\qcppx8250.inf" /scan-devices >> "%LOG%" 2>&1
echo     exit=%errorlevel% >> "%LOG%"

echo done > C:\dbydiag\qcppx_done.txt
echo ===== finished %DATE% %TIME% ===== >> "%LOG%"
endlocal
