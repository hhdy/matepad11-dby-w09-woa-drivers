@echo off
title DBY-W09 Qualcomm PEP0 (QCOM2519) + ABD (QCOM2527) Safe Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Qualcomm PEP0 + ABD Installer
echo   (StartType=3 DEMAND_START, signed with DBY-W09 Test CA)
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and "Run as administrator"!
    pause
    exit /b 1
)
set SRC=%~dp0

echo [1/5] Removing old 12-07 qcpep8250.inf / qcabd.inf packages (StartType=0)...
powershell -NoProfile -Command "$out = pnputil /enum-drivers; $pub = $null; foreach($l in $out){ if($l -match '(oem\d+\.inf)'){ $pub=$matches[1] } elseif($l -match 'qcpep8250\.inf|qcabd\.inf' -and $pub){ Write-Host ('Deleting old ' + $pub); pnputil /delete-driver $pub /uninstall /force; $pub=$null } }"

echo [2/5] Installing StartType=3 dby-test-ca signed qcpep8250.inf (PEP0)...
pnputil /add-driver "%SRC%qcpep8250.inf" /install
sc config qcpep_8480 start= demand >nul 2>&1

echo [3/5] Installing StartType=3 dby-test-ca signed qcabd.inf (ABD)...
pnputil /add-driver "%SRC%qcabd.inf" /install
sc config qcABD start= demand >nul 2>&1

echo [4/5] Rescanning and restarting PEP0 device...
pnputil /scan-devices
pnputil /restart-device "ACPI\QCOM2519\2&DABA3FF&0"
ping 127.0.0.1 -n 4 >nul

echo [5/5] Verification Results:
echo === PnP Devices (PEP0 / ABD / Wi-Fi / Audio) ===
powershell -NoProfile -Command "Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match 'QCOM2519|QCOM2527|DBYP0001|DBYA0001' } | ForEach-Object { '{0,-6} Prob={1,-28} Svc={2,-12} {3} [{4}]' -f $_.Status,$_.Problem,$_.Service,$_.FriendlyName,$_.InstanceId }"
echo === Services ===
sc qc qcpep_8480 | findstr /I "SERVICE_NAME START_TYPE BINARY_PATH_NAME"
sc qc qcABD | findstr /I "SERVICE_NAME START_TYPE BINARY_PATH_NAME"
echo === Power States (powercfg /a) ===
powercfg /a
echo ============================================================
echo   If PEP0 is Status=OK, check if QCOM2527 (ABD) appeared!
echo   If Problem=10/43 or ABD missing, send this output back.
echo ============================================================
pause
