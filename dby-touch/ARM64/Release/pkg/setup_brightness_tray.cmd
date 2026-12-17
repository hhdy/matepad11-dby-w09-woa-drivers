@echo off
title DBY-W09 Brightness Tray Setup (ASCII build)
net session >nul 2>&1
if errorlevel 1 ( echo [ERROR] Run as administrator! & pause & exit /b 1 )
set SRC=%~dp0
echo [1/5] Cleaning unused dby-blflt filter...
reg delete "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e96e-e325-11ce-bfc1-08002be10318}" /v LowerFilters /f >nul 2>&1
sc stop dby-blflt >nul 2>&1
sc delete dby-blflt >nul 2>&1
del /F /Q "C:\Windows\System32\drivers\dby-blflt.sys" >nul 2>&1

echo [2/5] Killing old tray instances...
powershell -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"Name='powershell.exe'\" | Where-Object { $_.CommandLine -like '*dby-brightness.ps1*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -EA SilentlyContinue }"

echo [3/5] Copying ASCII dby-brightness.ps1...
copy /Y "%SRC%dby-brightness.ps1" "C:\Windows\dby-brightness.ps1" >nul
del /F /Q "C:\Windows\Temp\dby_brightness.log" >nul 2>&1

echo [4/5] Enabling auto-start on logon...
reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Run" /v DBY_BrightnessTray /t REG_SZ /d "powershell.exe -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File C:\Windows\dby-brightness.ps1 -Tray" /f

echo [5/5] Starting tray and verifying...
start "" powershell.exe -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "C:\Windows\dby-brightness.ps1" -Tray
ping 127.0.0.1 -n 4 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\Windows\dby-brightness.ps1" -Info
echo === tray log ===
if exist "C:\Windows\Temp\dby_brightness.log" type "C:\Windows\Temp\dby_brightness.log"
echo ============================================================
echo   Look for the Sun icon in the taskbar tray (may be under ^).
echo ============================================================
pause