$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$remote = @'
Write-Output "=== KMD ==="
$img = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu").ImagePath
Write-Output "ImagePath=$img"
$sys = $img -replace '^\\SystemRoot\\', 'C:\Windows\'
if (Test-Path $sys) { Write-Output "$sys | $((Get-Item $sys).Length) B | $((Get-FileHash $sys -Algorithm SHA256).Hash)" }
Write-Output "=== TURNIP ==="
foreach ($p in @(
    'C:\Windows\System32\vulkan_freedreno.dll',
    'C:\Windows\System32\vulkan_freedreno_x64.dll',
    'C:\Windows\SysWOW64\vulkan_freedreno.dll',
    'C:\Windows\SysWOW64\vulkan_freedreno_x86.dll'
)) {
    if (Test-Path $p) { Write-Output "$p | $((Get-Item $p).Length) B | $((Get-FileHash $p -Algorithm SHA256).Hash)" }
    else { Write-Output "MISSING: $p" }
}
Write-Output "=== UMD ==="
foreach ($p in @(
    'C:\Windows\System32\dby_d3d11umd.dll',
    'C:\Windows\System32\dby_d3d11umd_x64.dll',
    'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll'
)) {
    if (Test-Path $p) { Write-Output "$p | $((Get-Item $p).Length) B | $((Get-FileHash $p -Algorithm SHA256).Hash)" }
}
Write-Output "=== VULKAN ICD REG ==="
Get-ItemProperty 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers' -ErrorAction SilentlyContinue
Get-ChildItem 'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_*' -Filter '*freedreno*' -Recurse -ErrorAction SilentlyContinue | Select-Object FullName, Length
'@
$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $key -o BatchMode=yes -o ConnectTimeout=8 -o StrictHostKeyChecking=no god@192.168.31.102 "powershell -NoProfile -EncodedCommand $b64"
