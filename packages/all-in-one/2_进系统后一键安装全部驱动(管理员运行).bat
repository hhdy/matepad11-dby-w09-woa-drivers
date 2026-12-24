@echo off
chcp 65001 >nul 2>&1
net session >nul 2>&1
if errorlevel 1 (
    echo [ERR] Please right-click and "Run as administrator" / 请右键“以管理员身份运行”！
    pause
    exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_all.ps1"
pause
