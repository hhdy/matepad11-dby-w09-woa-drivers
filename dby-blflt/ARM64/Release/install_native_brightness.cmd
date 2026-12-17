@echo off
title DBY-W09 Windows 11 Native Brightness Slider Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Native Brightness Slider
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and Run as administrator!
    pause
    exit /b 1
)
set SRC=%~dp0

echo [1/4] Copying dby-blflt.sys...
copy /Y "%SRC%dby-blflt.sys" "C:\Windows\System32\drivers\dby-blflt.sys" >nul

echo [2/4] Ensuring dby-blflt service (Start=3 DEMAND_START)...
sc query dby-blflt >nul 2>&1
if errorlevel 1 (
    sc create dby-blflt type= kernel start= demand binPath= System32\drivers\dby-blflt.sys DisplayName= "DBY-W09 Monitor Brightness Filter"
) else (
    sc config dby-blflt start= demand binPath= System32\drivers\dby-blflt.sys
)

echo [3/4] Writing LowerFilters=dby-blflt to Monitor class...
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e96e-e325-11ce-bfc1-08002be10318}" /v LowerFilters /t REG_MULTI_SZ /d "dby-blflt" /f
reg query "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e96e-e325-11ce-bfc1-08002be10318}" /v LowerFilters

echo [4/4] Restarting Monitor device...
for /f "usebackq delims=" %%I in (`powershell -NoProfile -Command "(Get-PnpDevice -Class Monitor -PresentOnly).InstanceId"`) do (
    echo Restarting %%I
    pnputil /restart-device "%%I"
)
ping 127.0.0.1 -n 3 >nul

echo === Diagnostics ===
if exist "C:\Windows\Temp\dby_blflt_diag.txt" type "C:\Windows\Temp\dby_blflt_diag.txt"
powershell -NoProfile -Command "Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness -EA SilentlyContinue | Format-List CurrentBrightness,Levels"
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\Windows\dby-brightness.ps1" -Info
echo ============================================================
echo   Done! Click Bottom-Right Quick Settings to test slider!
echo ============================================================
pause