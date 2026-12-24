$candidates = @(
    'C:\platform-tools\adb.exe',
    'D:\platform-tools\adb.exe',
    'E:\platform-tools\adb.exe'
)
$found = @()
foreach ($c in $candidates) { if (Test-Path $c) { $found += $c } }
if ($found.Count -eq 0) {
    $found = @(Get-ChildItem -Path 'D:\workbuddy','E:\' -Filter 'adb.exe' -Recurse -Depth 5 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty FullName -First 10)
}
Write-Output "ADB candidates: $($found -join '; ')"
if ($found.Count -gt 0) {
    $adb = $found[0]
    Write-Output "Using: $adb"
    & $adb devices -l
    Write-Output '--- uname / id ---'
    & $adb shell "id; uname -a"
    Write-Output '--- block devices (win / userdata / esp) ---'
    & $adb shell "ls -la /dev/block/by-name/ 2>/dev/null || ls -la /dev/block/bootdevice/by-name/ 2>/dev/null || ls /dev/block/sd*"
    Write-Output '--- mount ---'
    & $adb shell "mount | grep -iE 'ntfs|win|esp|sd|nvme|mmc'"
}
