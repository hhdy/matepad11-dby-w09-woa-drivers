@echo off
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and Run as Administrator.
    pause
    exit /b 1
)
sc stop dby-chg
sc delete dby-chg
del /F /Q "%SystemRoot%\System32\drivers\dby-chg.sys" >nul 2>&1
echo dby-chg uninstalled.
pause