@echo off
title DBY-W09 QCA6391 Bluetooth Driver Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Bluetooth Driver Installer
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and "Run as administrator"!
    pause
    exit /b 1
)
set SRC=%~dp0

echo [1/4] Copying QCA6390/6391 Bluetooth firmware (htbtfw20.tlv + htnv20.bin)...
copy /Y "%SRC%htbtfw20.tlv" "C:\Windows\System32\drivers\htbtfw20.tlv"
if errorlevel 1 ( echo [ERROR] htbtfw20.tlv copy failed! & pause & exit /b 1 )
copy /Y "%SRC%htnv20.bin" "C:\Windows\System32\drivers\htnv20.bin"
if errorlevel 1 ( echo [ERROR] htnv20.bin copy failed! & pause & exit /b 1 )

echo [2/4] Ensuring DBY-W09 test signing certificate is installed...
certutil -addstore ROOT "%SRC%dby-test-ca.cer" >nul
certutil -addstore TrustedPublisher "%SRC%dby-test-ca.cer" >nul

echo [3/4] Installing dby-bt.inf via pnputil...
pnputil /add-driver "%SRC%dby-bt.inf" /install

echo [4/4] Waiting 5s for BT firmware download and printing log...
ping 127.0.0.1 -n 6 >nul
if exist "C:\Windows\Temp\dby_bt_diag.txt" (
    echo === C:\Windows\Temp\dby_bt_diag.txt ===
    type "C:\Windows\Temp\dby_bt_diag.txt"
) else (
    echo (no dby_bt_diag.txt yet; check Device Manager for ACPI\DBY6391)
)
echo ============================================================
echo   Done! Open Settings -> Bluetooth to pair your keyboard.
echo ============================================================
pause
