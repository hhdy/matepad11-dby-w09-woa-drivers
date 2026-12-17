@echo off
title DBY-W09 BT v1.0.0.4 + Wi-Fi + OTG v1.0.0.2 Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) BT v1.0.0.4 + Wi-Fi + OTG Fix
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and "Run as administrator"!
    pause
    exit /b 1
)
set ROOT=%~dp0

echo [1/4] Updating dby-bt to v1.0.0.4 (CCCD shim + HID ReportMap validator/patcher)...
certutil -addstore ROOT "%ROOT%..\bt\dby-test-ca.cer" >nul 2>&1
certutil -addstore TrustedPublisher "%ROOT%..\bt\dby-test-ca.cer" >nul 2>&1
pnputil /add-driver "%ROOT%..\bt\dby-bt.inf" /install

echo [2/4] Updating dby-otg to v1.0.0.2 (1.5A VBUS limit for wired keyboards)...
sc stop dby-otg >nul 2>&1
ping 127.0.0.1 -n 2 >nul
copy /Y "%ROOT%..\touch\dby-otg.sys" "C:\Windows\System32\drivers\dby-otg.sys" >nul
sc start dby-otg >nul 2>&1

echo [3/4] Copying QCA6390/6391 WLAN firmware and installing qcwlan6800sc8180.inf...
copy /Y "%ROOT%wlanfw20.mbn" "C:\Windows\System32\drivers\wlanfw20.mbn" >nul
copy /Y "%ROOT%m3.bin"       "C:\Windows\System32\drivers\m3.bin"       >nul
copy /Y "%ROOT%bdwlan.elf"   "C:\Windows\System32\drivers\bdwlan.elf"   >nul
copy /Y "%ROOT%bdwlan.e*"    "C:\Windows\System32\drivers\"             >nul
pnputil /add-driver "%ROOT%qcwlan6800sc8180.inf" /install

echo [4/4] Done! Reboot Windows once to activate dby-bt v1.0.0.4 cleanly,
echo       then check Wi-Fi and re-pair HUAWEI MatePad Keyboard!
pause
