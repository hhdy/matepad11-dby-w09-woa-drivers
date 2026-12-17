@echo off
setlocal
title DBY-W09 Qualcomm PEP rollback (remove qcpep)
echo ============================================================
echo   Remove qcpep8250 driver package from this Windows.
echo   (Does NOT change the DSDT in boot.img - PEP0 node stays.)
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Right-click this file -^> "Run as administrator".
    pause
    exit /b 1
)

echo [1/2] Stopping services (ignore errors if not running)...
sc.exe stop qcpep_8480 >nul 2>&1
sc.exe stop qcABD >nul 2>&1

echo [2/2] Deleting driver packages from DriverStore (PEP + ABD)...
powershell -NoProfile -Command "$d = Get-WindowsDriver -Online -ErrorAction SilentlyContinue | Where-Object { $_.OriginalFileName -like '*qcpep8250.inf*' -or $_.OriginalFileName -like '*qcabd.inf*' }; if (-not $d) { Write-Host '  qcpep8250.inf / qcabd.inf not present in DriverStore - nothing to remove.' } else { foreach ($x in $d) { Write-Host ('  removing ' + $x.Driver + '  <- ' + $x.OriginalFileName); pnputil /delete-driver $x.Driver /uninstall /force } }"
shutdown /a >nul 2>&1

echo.
echo Done. Reboot to unload qcpep completely.
echo If the machine still fails to boot:
echo   - Enter Safe Mode (PEP is BOOT_START, not loaded in Safe Mode)
echo   - Run this script again, then reboot normally.
echo   - Last resort: re-flash Mu-dby_w09.r65-wifibus-audio.img to restore DSDT.
pause
