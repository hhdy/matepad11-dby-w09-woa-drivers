@echo off
title DBY-W09 Bluetooth Keyboard Diagnostic
echo ================= BLUETOOTH DEVICES =================
powershell -NoProfile -Command "Get-PnpDevice -PresentOnly -EA SilentlyContinue | Where-Object { $_.Class -in @('Bluetooth','HIDClass','Keyboard','Mouse') } | Sort-Object Class,Status | Format-Table Status,Problem,Class,InstanceId,FriendlyName -AutoSize | Out-String -Width 200"
echo ================= SERVICES =================
sc query bthserv
sc query BthEnum
sc query BthMini
sc query bthhfenum
sc query bthA2dp
echo ================= PAIRED DEVICES (BTHPORT) =================
reg query "HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices" /s 2>nul
echo ================= BTHPORT PARAMETERS =================
reg query "HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters" /v RadioAddress 2>nul
reg query "HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters" /v Version 2>nul
echo ================= DBY-BT TAIL (40) =================
powershell -NoProfile -Command "if (Test-Path C:\Windows\Temp\dby_bt_diag.txt) { Get-Content C:\Windows\Temp\dby_bt_diag.txt -Tail 40 } else { 'no dby_bt_diag.txt' }"
echo ============================================================
pause