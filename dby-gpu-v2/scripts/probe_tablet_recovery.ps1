Write-Output '=== VOLUMES ==='
Get-Volume | Select-Object DriveLetter, FileSystemLabel, FileSystem, @{N='SizeGB';E={[math]::Round($_.Size/1GB,2)}}, @{N='FreeGB';E={[math]::Round($_.SizeRemaining/1GB,2)}} | Format-Table -AutoSize

Write-Output '=== PING 192.168.31.102 ==='
$ping = Test-Connection -ComputerName 192.168.31.102 -Count 1 -Quiet -ErrorAction SilentlyContinue
Write-Output "ping=$ping"

Write-Output '=== ADB / FASTBOOT ==='
$adb = Get-Command adb -ErrorAction SilentlyContinue
if ($adb) {
    Write-Output "adb=$($adb.Source)"
    & adb devices -l
} else {
    Write-Output 'adb=not in PATH'
}
$fb = Get-Command fastboot -ErrorAction SilentlyContinue
if ($fb) {
    Write-Output "fastboot=$($fb.Source)"
    & fastboot devices
} else {
    Write-Output 'fastboot=not in PATH'
}

Write-Output '=== RELEVANT USB / DEVICE ==='
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
    Where-Object { $_.FriendlyName -match 'Huawei|Mate|Qualcomm|Android|ADB|Fastboot|MTP|DBY|9008|EDL|RNDIS|Recovery|USB Mass' -or $_.Class -in 'AndroidUsbDeviceClass','WPD' } |
    Select-Object Status, Class, FriendlyName, InstanceId |
    Format-Table -AutoSize
