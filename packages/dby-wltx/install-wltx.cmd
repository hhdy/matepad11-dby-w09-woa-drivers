@echo off
setlocal
net session >nul 2>&1
if errorlevel 1 (
    echo [ERR] Run as Administrator.
    exit /b 1
)
set "SRC=%~dp0dby-wltx.sys"
set "DST=%SystemRoot%\System32\drivers\dby-wltx.sys"
set "STARTMODE=demand"
if /I "%~1"=="auto" set "STARTMODE=auto"

sc query dby-wltx >nul 2>&1
if not errorlevel 1 (
    sc stop dby-wltx >nul 2>&1
    timeout /t 1 /nobreak >nul
    sc delete dby-wltx >nul 2>&1
    timeout /t 1 /nobreak >nul
)
if /I not "%SRC%"=="%DST%" copy /Y "%SRC%" "%DST%" >nul
if errorlevel 1 (
    echo [ERR] Copy failed. Reboot if old dby-wltx is still loaded.
    exit /b 1
)
if /I not "%~dp0dby-wltx-ctl.exe"=="C:\dbydrv\dby-wltx-ctl.exe" copy /Y "%~dp0dby-wltx-ctl.exe" "C:\dbydrv\dby-wltx-ctl.exe" >nul
sc create dby-wltx type= kernel start= %STARTMODE% binPath= "\SystemRoot\System32\drivers\dby-wltx.sys" DisplayName= "DBY-W09 MT5727 Wireless TX (Pen & KB)"
if errorlevel 1 (
    echo [ERR] sc create failed.
    exit /b 1
)
sc start dby-wltx
if errorlevel 1 (
    echo [ERR] sc start failed.
    exit /b 1
)
timeout /t 2 /nobreak >nul
if exist "C:\Windows\Temp\dby_wltx_diag.txt" type "C:\Windows\Temp\dby_wltx_diag.txt"
C:\dbydrv\dby-wltx-ctl.exe gpios
endlocal
