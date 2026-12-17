@echo off
title DBY-W09 Virtual PCIe Wi-Fi Bus v1.0.0.2 (QCA6391) Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Wi-Fi Bus v1.0.0.2 Installer
echo   (Does NOT touch dby-bt / dby-touch / dby-otg)
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and "Run as administrator"!
    pause
    exit /b 1
)
set SRC=%~dp0

echo [1/4] Ensuring DBY-W09 test signing certificate is installed...
certutil -addstore ROOT "%SRC%dby-test-ca.cer" >nul 2>&1
certutil -addstore TrustedPublisher "%SRC%dby-test-ca.cer" >nul 2>&1

echo [2/4] Ensuring QCA6390/6391 WLAN firmware files are in System32\drivers...
if exist "%SRC%..\wifi\wlanfw20.mbn" (
    copy /Y "%SRC%..\wifi\wlanfw20.mbn" "C:\Windows\System32\drivers\wlanfw20.mbn" >nul
    copy /Y "%SRC%..\wifi\m3.bin"       "C:\Windows\System32\drivers\m3.bin"       >nul
    copy /Y "%SRC%..\wifi\bdwlan.elf"   "C:\Windows\System32\drivers\bdwlan.elf"   >nul
    copy /Y "%SRC%..\wifi\bdwlan.e*"    "C:\Windows\System32\drivers\"             >nul
)
dir /b "C:\Windows\System32\drivers\wlanfw20.mbn" "C:\Windows\System32\drivers\m3.bin" "C:\Windows\System32\drivers\bdwlan.elf"

echo [3/4] Installing dby-wifibus v1.0.0.3 (6s BT stagger + D0Exit quiesce)...
del /F /Q "C:\Windows\Temp\dby_wifibus_diag.txt" >nul 2>&1
pnputil /add-driver "%SRC%dby-wifibus.inf" /install
pnputil /restart-device "ACPI\DBYP0001\0" >nul 2>&1
pnputil /scan-devices

echo [4/4] Waiting 9s for 6s stagger + QCA6391 bring-up...
ping 127.0.0.1 -n 10 >nul
if exist "C:\Windows\Temp\dby_wifibus_diag.txt" (
    echo === C:\Windows\Temp\dby_wifibus_diag.txt ===
    type "C:\Windows\Temp\dby_wifibus_diag.txt"
)
echo === WLAN Device Status + ProblemCode ===
powershell -NoProfile -Command "Get-PnpDevice | Where-Object { $_.InstanceId -match 'DBYP0001|DEV_1101' } | ForEach-Object { $pc=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemCode -EA SilentlyContinue).Data; $ps=(Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_ProblemStatus -EA SilentlyContinue).Data; '{0,-6} PC={1} PS=0x{2:X8}  {3}  [{4}]' -f $_.Status,$pc,([uint32]$ps),$_.FriendlyName,$_.InstanceId }"
echo === Recent System Log (qcwlan / NDIS) ===
powershell -NoProfile -Command "Get-WinEvent -LogName System -MaxEvents 40 | Where-Object { $_.ProviderName -match 'qcwlan|NDIS|Netwtw|Wdi' -or $_.Message -match 'QCA639|qcwlan|1101' } | Select-Object -First 6 TimeCreated,ProviderName,Id,Message | Format-List"
echo ============================================================
echo   Done! If PC=0, check Wi-Fi in taskbar! (If reboot requested, reboot once)
echo ============================================================
pause
