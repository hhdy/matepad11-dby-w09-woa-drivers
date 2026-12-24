@echo off
setlocal
set "SRC=%~dp0dby-pen-agent.exe"
set "DST_DIR=C:\dbydrv"
set "DST=%DST_DIR%\dby-pen-agent.exe"
set "TASK=DBY-M-Pencil-Agent"

if not exist "%SRC%" (
    echo [ERR] Missing %SRC%
    exit /b 1
)
if not exist "%DST_DIR%" mkdir "%DST_DIR%"
taskkill /F /IM dby-pen-agent.exe >nul 2>&1
if /I not "%SRC%"=="%DST%" (
    copy /Y "%SRC%" "%DST%" >nul
    if errorlevel 1 (
        echo [ERR] Copy failed
        exit /b 1
    )
)

rem Register silent interactive-session logon task (no console window, WinRT BLE broker works!)
powershell -NoProfile -Command "$u=[System.Security.Principal.WindowsIdentity]::GetCurrent().Name; $a=New-ScheduledTaskAction -Execute '%DST%'; $t=New-ScheduledTaskTrigger -AtLogOn -User $u; $s=New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1); $p=New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Limited; Register-ScheduledTask -TaskName '%TASK%' -Action $a -Trigger $t -Settings $s -Principal $p -Force | Out-Null; Start-ScheduledTask -TaskName '%TASK%'"
if errorlevel 1 (
    echo [WARN] ScheduledTask failed; adding HKLM Run fallback...
    reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Run" /v "DBY_MPencilAgent" /t REG_SZ /d "\"%DST%\"" /f >nul
    start "" "%DST%"
)
echo [OK] Installed and started %DST%
endlocal
