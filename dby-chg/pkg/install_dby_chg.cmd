@echo off
setlocal
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and Run as Administrator.
    pause
    exit /b 1
)
set "SRC=%~dp0dby-chg.sys"
set "DST=%SystemRoot%\System32\drivers\dby-chg.sys"
if not exist "%SRC%" (
    echo [ERROR] Missing dby-chg.sys next to this script.
    pause
    exit /b 1
)
echo [1/4] Stopping old dby-chg service if present...
sc stop dby-chg >nul 2>&1
timeout /t 1 /nobreak >nul
sc delete dby-chg >nul 2>&1
timeout /t 1 /nobreak >nul
echo [2/4] Copying dby-chg.sys...
copy /Y "%SRC%" "%DST%" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy dby-chg.sys.
    pause
    exit /b 1
)
echo [3/4] Creating and starting dby-chg service...
sc create dby-chg type= kernel start= auto binPath= "\SystemRoot\System32\drivers\dby-chg.sys" DisplayName= "DBY-W09 PM8150B Fast Charge and PD Driver"
if errorlevel 1 (
    echo [ERROR] sc create failed.
    pause
    exit /b 1
)
sc start dby-chg
if errorlevel 1 (
    echo [ERROR] sc start failed. Check testsigning/cert.
    pause
    exit /b 1
)
echo [4/4] Reading live charging status...
timeout /t 2 /nobreak >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0check_chg_status.ps1"
echo.
pause