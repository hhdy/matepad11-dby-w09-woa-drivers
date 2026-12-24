@echo off
setlocal
net session >nul 2>&1
if errorlevel 1 (
    echo [ERR] Run as Administrator.
    exit /b 1
)
sc stop dby-wltx
sc delete dby-wltx
del /F /Q "%SystemRoot%\System32\drivers\dby-wltx.sys" >nul 2>&1
echo dby-wltx removed.
endlocal
