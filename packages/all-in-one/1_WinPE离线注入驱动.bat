@echo off
chcp 65001 >nul 2>&1
setlocal enabledelayedexpansion
set "ROOT=%~dp0"

echo ================================================================
echo  MatePad 11 (DBY-W09) WoA Offline Driver Injector (WinPE / PC)
echo  华为 MatePad 11 离线注入驱动 (含 USB OTG / 触摸 / 平台 / GPU)
echo ================================================================
echo.
set /p "WINDRV=Enter target Windows drive letter (e.g. D) / 输入目标Windows盘符(如 D): "
set "WINDRV=%WINDRV::=%"
if "%WINDRV%"=="" (
    echo [ERR] No drive letter entered.
    pause
    exit /b 1
)
if not exist "%WINDRV%:\Windows\System32\config\SYSTEM" (
    echo [ERR] %WINDRV%:\Windows\System32\config\SYSTEM not found!
    pause
    exit /b 1
)

set /p "ESPDRV=Enter ESP drive letter for testsigning (e.g. S, or Enter to skip) / 输入ESP盘符(如 S, 回车跳过): "
set "ESPDRV=%ESPDRV::=%"

echo.
echo [1/5] Injecting USB / Type-C / SM8250 platform INF drivers...
if exist "%ROOT%pe-usb-drivers" (
    dism /Image:%WINDRV%:\ /Add-Driver /Driver:"%ROOT%pe-usb-drivers" /Recurse /ForceUnsigned
)

echo.
echo [2/5] Injecting peripheral INF drivers (Touch / BT / WiFi / Audio / Sensors)...
for %%D in (dby-wifibus-fix dby-bt dby-touch dby-sensors dby-audio) do (
    if exist "%ROOT%peripheral\%%D" (
        echo   -^> %%D
        dism /Image:%WINDRV%:\ /Add-Driver /Driver:"%ROOT%peripheral\%%D" /Recurse /ForceUnsigned
    )
)

echo.
echo [3/5] Injecting unified Adreno 650 GPU driver (dbygpu.inf)...
if exist "%ROOT%gpu\dbygpu.inf" (
    dism /Image:%WINDRV%:\ /Add-Driver /Driver:"%ROOT%gpu\dbygpu.inf" /ForceUnsigned
)

echo.
echo [4/5] Offline-registering dby-otg.sys (USB OTG) and dbyvenus.sys...
if exist "%ROOT%pe-usb-drivers\otg\dby-otg.sys" (
    copy /Y "%ROOT%pe-usb-drivers\otg\dby-otg.sys" "%WINDRV%:\Windows\System32\drivers\dby-otg.sys" >nul
)
if exist "%ROOT%gpu\venus\dbyvenus.sys" (
    copy /Y "%ROOT%gpu\venus\dbyvenus.sys" "%WINDRV%:\Windows\System32\drivers\dbyvenus.sys" >nul
)

reg load HKLM\OFFSYS "%WINDRV%:\Windows\System32\config\SYSTEM"
if not errorlevel 1 (
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v Type /t REG_DWORD /d 1 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v Start /t REG_DWORD /d 1 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v ErrorControl /t REG_DWORD /d 1 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\dby-otg.sys" /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v DisplayName /t REG_SZ /d "DBY-W09 USB OTG Driver" /f >nul

    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v Type /t REG_DWORD /d 1 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v Start /t REG_DWORD /d 2 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v ErrorControl /t REG_DWORD /d 1 /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\dbyvenus.sys" /f >nul
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v DisplayName /t REG_SZ /d "DBY-W09 Venus Video Decode" /f >nul

    reg unload HKLM\OFFSYS
    echo   -^> Registered dby-otg (Start=1) and dbyvenus (Start=2) offline.
) else (
    echo [WARN] Failed to load offline SYSTEM hive.
)

echo.
echo [5/5] Offline-importing test CA certificates (DBY-W09 + Elish) and BCD testsigning...
reg load HKLM\OFFSW "%WINDRV%:\Windows\System32\config\SOFTWARE"
if not errorlevel 1 (
    if exist "%ROOT%certs\dby_ca.reg" reg import "%ROOT%certs\dby_ca.reg"
    if exist "%ROOT%pe-usb-drivers\elish_ca.reg" reg import "%ROOT%pe-usb-drivers\elish_ca.reg"
    reg unload HKLM\OFFSW
    echo   -^> Imported test CA certs into offline SOFTWARE hive.
) else (
    echo [WARN] Failed to load offline SOFTWARE hive.
)

if not "%ESPDRV%"=="" (
    if exist "%ESPDRV%:\EFI\Microsoft\Boot\BCD" (
        bcdedit /store "%ESPDRV%:\EFI\Microsoft\Boot\BCD" /set {default} testsigning on
        bcdedit /store "%ESPDRV%:\EFI\Microsoft\Boot\BCD" /set {default} nointegritychecks on
        echo   -^> Enabled testsigning on %ESPDRV%:\EFI\Microsoft\Boot\BCD
    ) else (
        echo [WARN] %ESPDRV%:\EFI\Microsoft\Boot\BCD not found! Remember to enable testsigning on.
    )
)

echo.
echo Copying online installer bundle to %WINDRV%:\DBY_Drivers ...
xcopy "%ROOT%*" "%WINDRV%:\DBY_Drivers\" /E /I /Y /Q >nul

echo.
echo ================================================================
echo  DONE! Touch + USB OTG (dock/mouse) + GPU are pre-injected.
echo  完成！首次开机即可直接使用触摸和 USB 拓展坞/鼠标。
echo  进入桌面后，请以管理员身份运行 C:\DBY_Drivers\2_进系统后一键安装全部驱动(管理员运行).bat
echo  以补齐手写笔服务(dby-pen-agent)与无线充电驱动(dby-wltx)。
echo ================================================================
pause
endlocal
