@echo off
title Huawei MatePad 11 (DBY-W09) Win11 Zero-Touch Auto-Provisioning
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Win11 PE Auto Installer
echo ============================================================

set "PKG=X:\DBY_Drivers"
if not exist "%PKG%\pe-usb-drivers" (
    echo [WARN] %PKG%\pe-usb-drivers not found, skipping auto provisioning.
    exit /b 0
)

echo.
echo [1/6] Loading SM8250 Kona platform drivers into WinPE...
for /r "%PKG%\pe-usb-drivers" %%i in (*.inf) do (
    echo   Loading %%~nxi
    drvload "%%i" >nul 2>&1
)
ping 127.0.0.1 -n 4 >nul

echo.
echo [2/6] Searching Windows installation partition...
set WINDRIVE=
for %%d in (C D E F G H I J K L M N O P Q R T U V W Y Z) do if not defined WINDRIVE if exist "%%d:\Windows\System32\dism.exe" set WINDRIVE=%%d:
if "%WINDRIVE%"=="" (
    echo [ERROR] Windows partition not found!
    pause
    exit /b 1
)
echo   [OK] Found Windows on %WINDRIVE%

set "LOG=%WINDRIVE%\dby_auto_install.log"
echo === DBY-W09 WinPE Auto Provisioning Log === > "%LOG%"

echo.
echo [3/6] Injecting Test CA Certificates and First-Logon RunOnce...
reg load HKLM\OFFSW "%WINDRIVE%\Windows\System32\config\SOFTWARE" >> "%LOG%" 2>&1
if errorlevel 1 (
    echo [ERROR] Failed to load %WINDRIVE%\Windows\System32\config\SOFTWARE
    pause
    exit /b 1
)
if exist "%PKG%\certs\dby_ca.reg" (
    reg import "%PKG%\certs\dby_ca.reg" >> "%LOG%" 2>&1
    echo   [OK] Imported DBY-W09 Test Driver CA
)
if exist "%PKG%\pe-usb-drivers\elish_ca.reg" (
    reg import "%PKG%\pe-usb-drivers\elish_ca.reg" >> "%LOG%" 2>&1
    echo   [OK] Imported Elish Test Driver CA
)
reg add "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\RunOnce" /v "DBYAutoInstallDrivers" /t REG_SZ /d "cmd /c if exist %%SystemDrive%%\DBY_Drivers\install_all.ps1 powershell.exe -NoProfile -ExecutionPolicy Bypass -File %%SystemDrive%%\DBY_Drivers\install_all.ps1 -AutoRebootSeconds 30 -SkipUsbBase" /f >> "%LOG%" 2>&1
reg unload HKLM\OFFSW >> "%LOG%" 2>&1
echo   [OK] First-logon driver installation task registered.

echo.
echo [4/6] Injecting boot-safe drivers (USB/Platform + Touch + offline dby-otg)...
"%WINDRIVE%\Windows\System32\dism.exe" /Image:%WINDRIVE%\ /Add-Driver /Driver:"%PKG%\pe-usb-drivers" /Recurse /ForceUnsigned >> "%LOG%" 2>&1
if exist "%PKG%\peripheral\dby-touch" (
    "%WINDRIVE%\Windows\System32\dism.exe" /Image:%WINDRIVE%\ /Add-Driver /Driver:"%PKG%\peripheral\dby-touch" /Recurse /ForceUnsigned >> "%LOG%" 2>&1
)
if exist "%PKG%\pe-usb-drivers\otg\dby-otg.sys" (
    copy /Y "%PKG%\pe-usb-drivers\otg\dby-otg.sys" "%WINDRIVE%\Windows\System32\drivers\dby-otg.sys" >> "%LOG%" 2>&1
)
if exist "%PKG%\gpu\venus\dbyvenus.sys" (
    copy /Y "%PKG%\gpu\venus\dbyvenus.sys" "%WINDRIVE%\Windows\System32\drivers\dbyvenus.sys" >> "%LOG%" 2>&1
)
reg load HKLM\OFFSYS "%WINDRIVE%\Windows\System32\config\SYSTEM" >> "%LOG%" 2>&1
if not errorlevel 1 (
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v Type /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v Start /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v ErrorControl /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\dby-otg.sys" /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dby-otg" /v DisplayName /t REG_SZ /d "DBY-W09 USB OTG Driver" /f >> "%LOG%" 2>&1

    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v Type /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v Start /t REG_DWORD /d 2 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v ErrorControl /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\dbyvenus.sys" /f >> "%LOG%" 2>&1
    reg add "HKLM\OFFSYS\ControlSet001\Services\dbyvenus" /v DisplayName /t REG_SZ /d "DBY-W09 Venus Video Decode" /f >> "%LOG%" 2>&1
    reg unload HKLM\OFFSYS >> "%LOG%" 2>&1
    echo   [OK] Registered dby-otg (Start=1) and dbyvenus (Start=2) offline.
)

echo.
echo [5/6] Copying unattend.xml, DBY_Drivers, and patching Specialize.xml...
if exist "%PKG%\pe-auto\unattend.xml" (
    if not exist "%WINDRIVE%\Windows\Panther\" mkdir "%WINDRIVE%\Windows\Panther"
    copy /Y "%PKG%\pe-auto\unattend.xml" "%WINDRIVE%\Windows\Panther\unattend.xml" >> "%LOG%" 2>&1
    echo   [OK] unattend.xml copied.
)
echo   Copying %PKG% to %WINDRIVE%\DBY_Drivers...
xcopy "%PKG%" "%WINDRIVE%\DBY_Drivers\" /E /I /Y /H /R /K >> "%LOG%" 2>&1

set "SPEC_XML=%WINDRIVE%\Windows\System32\Sysprep\ActionFiles\Specialize.xml"
if exist "%SPEC_XML%" (
    takeown /F "%SPEC_XML%" /A >> "%LOG%" 2>&1
    icacls "%SPEC_XML%" /grant Administrators:F >> "%LOG%" 2>&1
    if exist "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" (
        powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "$p='%SPEC_XML%'; [xml]$d=Get-Content $p -Raw -Encoding UTF8; $d.SelectNodes(\"//*[contains(@ComponentName,'SpBcd') or contains(@name,'SpBcd')]\") | ForEach-Object { $null=$_.ParentNode.RemoveChild($_) }; $d.Save($p)" >> "%LOG%" 2>&1
        echo   [OK] Specialize.xml patched (SpBcd removed).
    ) else if exist "%SystemRoot%\System32\cscript.exe" (
        > "%TEMP%\rm_spbcd.vbs" echo Set x = CreateObject("Microsoft.XMLDOM")
        >> "%TEMP%\rm_spbcd.vbs" echo x.async = False
        >> "%TEMP%\rm_spbcd.vbs" echo x.setProperty "SelectionLanguage", "XPath"
        >> "%TEMP%\rm_spbcd.vbs" echo x.load "%SPEC_XML%"
        >> "%TEMP%\rm_spbcd.vbs" echo Set nodes = x.selectNodes("//*[contains(@ComponentName,'SpBcd') or contains(@name,'SpBcd')]")
        >> "%TEMP%\rm_spbcd.vbs" echo For Each n In nodes
        >> "%TEMP%\rm_spbcd.vbs" echo     n.parentNode.removeChild n
        >> "%TEMP%\rm_spbcd.vbs" echo Next
        >> "%TEMP%\rm_spbcd.vbs" echo x.save "%SPEC_XML%"
        cscript.exe //nologo "%TEMP%\rm_spbcd.vbs" >> "%LOG%" 2>&1
        del /f /q "%TEMP%\rm_spbcd.vbs" 2>nul
        echo   [OK] Specialize.xml patched via VBS.
    )
)

echo.
echo [6/6] Rebuilding UEFI BCD on ESP to boot Windows...
mountvol S: /S >> "%LOG%" 2>&1
bcdboot %WINDRIVE%\Windows /s S: /f UEFI >> "%LOG%" 2>&1
if not exist "S:\EFI\Microsoft\Boot\BCD" (
    echo [ERROR] S:\EFI\Microsoft\Boot\BCD not found! Check %LOG%.
    pause
    exit /b 1
)
reg load HKLM\OFFBCD S:\EFI\Microsoft\Boot\BCD >> "%LOG%" 2>&1
reg add "HKLM\OFFBCD\Description" /v System /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
reg unload HKLM\OFFBCD >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} displayorder {default} >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} displaybootmenu no >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /timeout 0 >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} nointegritychecks on >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootlog yes >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootstatuspolicy ignoreallfailures >> "%LOG%" 2>&1
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} recoveryenabled no >> "%LOG%" 2>&1
echo   [OK] BCD configured: timeout=0, testsigning=on, nointegritychecks=on.

echo.
echo ============================================================
echo   All done! Log saved to %LOG%
echo   Rebooting into Windows in 5 seconds (Ctrl+C to cancel)...
echo ============================================================
ping 127.0.0.1 -n 6 >nul
wpeutil reboot
