@echo off
chcp 65001 >nul 2>&1
setlocal
net session >nul 2>&1
if errorlevel 1 (
    echo [ERR] Please right-click and "Run as administrator" / 请右键“以管理员身份运行”！
    pause
    exit /b 1
)

set "ROOT=%~dp0"
echo ================================================================
echo  MatePad 11 (DBY-W09) Zero-Touch Auto-PE Builder (PC Side)
echo  电脑端一键制作全自动装机 WinPE (无需触摸/无需鼠标自动装完驱动)
echo ================================================================
echo.
set /p "WIM=Drag or enter boot.wim path / 拖入或输入 boot.wim 路径: "
set "WIM=%WIM:"=%"
if not exist "%WIM%" (
    echo [ERR] File not found: %WIM%
    pause
    exit /b 1
)

set "MNT=%TEMP%\dby_pe_mount"
if exist "%MNT%" rmdir /s /q "%MNT%" 2>nul
mkdir "%MNT%"

echo.
echo [1/3] Mounting boot.wim (index 1)...
dism /Mount-Wim /WimFile:"%WIM%" /Index:1 /MountDir:"%MNT%"
if errorlevel 1 (
    echo [ERR] Mount failed. Make sure boot.wim is not read-only.
    pause
    exit /b 1
)

echo.
echo [2/3] Injecting startnet.cmd, auto_dby.cmd, and DBY_Drivers bundle...
copy /Y "%ROOT%pe-auto\startnet.cmd" "%MNT%\Windows\System32\startnet.cmd" >nul
copy /Y "%ROOT%pe-auto\auto_dby.cmd" "%MNT%\Windows\System32\auto_dby.cmd" >nul
if exist "%MNT%\DBY_Drivers" rmdir /s /q "%MNT%\DBY_Drivers" 2>nul
xcopy "%ROOT%*" "%MNT%\DBY_Drivers\" /E /I /Y /Q >nul

echo.
echo [3/3] Committing and unmounting boot.wim...
dism /Unmount-Wim /MountDir:"%MNT%" /Commit
if errorlevel 1 (
    echo [ERR] Commit failed! Trying discard...
    dism /Unmount-Wim /MountDir:"%MNT%" /Discard >nul 2>&1
    pause
    exit /b 1
)
rmdir /s /q "%MNT%" 2>nul

echo.
echo ================================================================
echo  DONE! Copy this boot.wim to ESP:\sources\boot.wim on the tablet.
echo  完成！把改好的 boot.wim 放到平板 ESP 分区 /sources/boot.wim，
echo  配合 DVD 版 BCD + boot.sdi 开机即可全程零点击自动注入驱动并进桌面！
echo ================================================================
pause
endlocal
