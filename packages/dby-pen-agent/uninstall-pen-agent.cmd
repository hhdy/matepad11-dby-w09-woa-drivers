@echo off
setlocal
schtasks /End /TN "DBY-M-Pencil-Agent" >nul 2>&1
schtasks /Delete /TN "DBY-M-Pencil-Agent" /F >nul 2>&1
reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Run" /v "DBY_MPencilAgent" /f >nul 2>&1
taskkill /F /IM dby-pen-agent.exe >nul 2>&1
echo [OK] Removed DBY-M-Pencil-Agent autostart and stopped process
endlocal
