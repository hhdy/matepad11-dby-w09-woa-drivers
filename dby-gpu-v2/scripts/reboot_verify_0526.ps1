$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$h = 'god@DESKTOP-0M8RNCP'

ssh -i $key -o BatchMode=yes -o ConnectTimeout=8 $h "shutdown /r /t 1 /f"
Write-Output "REBOOT_SENT"
Start-Sleep -Seconds 22

$online = $false
for ($i = 0; $i -lt 30; $i++) {
    $res = ssh -i $key -o BatchMode=yes -o ConnectTimeout=5 $h "echo BACK_ONLINE" 2>$null
    if ($res -match 'BACK_ONLINE') {
        Write-Output "TABLET_BACK_ONLINE_AT_ITER=$i"
        $online = $true
        break
    }
    Start-Sleep -Seconds 4
}
if (-not $online) { throw "Tablet did not come back online in time" }

Start-Sleep -Seconds 6

$chk = @'
$dev = Get-PnpDevice -InstanceId 'ROOT\DISPLAY\0000' | Select-Object Status,FriendlyName,Service
Write-Output ("PNP: Status={0} Name={1} Svc={2}" -f $dev.Status,$dev.FriendlyName,$dev.Service)
$drv = Get-CimInstance Win32_SystemDriver -Filter "Name='elishrgpu'" | Select-Object State,PathName,DisplayName
Write-Output ("DRV: State={0} Path={1} Disp={2}" -f $drv.State,$drv.PathName,$drv.DisplayName)
if (Test-Path 'C:\Windows\dby-gpu-kmd.log') {
    $lines = Get-Content 'C:\Windows\dby-gpu-kmd.log'
    Write-Output ("LOG_LINES=" + $lines.Count)
    $lines | Select-Object -First 10
    Write-Output "===TAIL==="
    $lines | Select-Object -Last 12
} else {
    Write-Output "NO_DBY_LOG_FOUND"
    if (Test-Path 'C:\Windows\elish-gpu-kmd.log') {
        Write-Output "OLD_ELISH_LOG_EXISTS"
        Get-Content 'C:\Windows\elish-gpu-kmd.log' | Select-Object -Last 6
    }
}
'@

$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($chk))
ssh -i $key -o BatchMode=yes -o ConnectTimeout=10 $h "powershell -NoProfile -EncodedCommand $b64"
