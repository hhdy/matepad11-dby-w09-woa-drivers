$ErrorActionPreference = 'Stop'
$v2 = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$h = 'god@DESKTOP-0M8RNCP'
$files = @(
    "$v2\kmd\out\pkg\dbygpu.sys",
    "$v2\umd-dxvk\dby_d3d11umd_new.dll",
    "$v2\umd-dxvk\dby_d3d11umd_x64_new.dll",
    "$v2\umd-dxvk\dby_d3d11umd_x86_new.dll"
)

$sig = Get-AuthenticodeSignature $files[0]
Write-Output "LOCAL_SIG=$($sig.Status) THUMB=$($sig.SignerCertificate.Thumbprint)"
foreach ($f in $files) {
    Write-Output "LOCAL $(Split-Path $f -Leaf) $((Get-FileHash $f -Algorithm SHA256).Hash)"
}

$mk = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes("New-Item -ItemType Directory -Force C:\Users\god\staging_0526,C:\Users\god\kmd_backup_0525,C:\Users\god\umd_backup_pre_0526 | Out-Null"))
ssh -i $key -o BatchMode=yes -o ConnectTimeout=10 $h "powershell -NoProfile -EncodedCommand $mk"
if ($LASTEXITCODE -ne 0) { throw "SSH mkdir failed" }

scp -i $key -o BatchMode=yes $files "${h}:C:/Users/god/staging_0526/"
if ($LASTEXITCODE -ne 0) { throw "SCP failed" }

$rs = @'
$ErrorActionPreference = 'Stop'
$cur = 'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys'
if (Test-Path $cur) { Copy-Item $cur 'C:\Users\god\kmd_backup_0525\elishrgpu_driverstore.sys' -Force }
if (Test-Path 'C:\Windows\System32\drivers\elishrgpu.sys') { Copy-Item 'C:\Windows\System32\drivers\elishrgpu.sys' 'C:\Users\god\kmd_backup_0525\elishrgpu_drivers.sys' -Force }
foreach ($p in @('C:\Windows\System32\dby_d3d11umd.dll','C:\Windows\System32\dby_d3d11umd_x64.dll','C:\Windows\SysWOW64\dby_d3d11umd_x86.dll')) {
    if (Test-Path $p) { Copy-Item $p 'C:\Users\god\umd_backup_pre_0526\' -Force }
}
Remove-Item 'C:\Windows\Temp\etw_v3.etl' -Force -ErrorAction SilentlyContinue

Copy-Item 'C:\Users\god\staging_0526\dbygpu.sys' 'C:\Windows\System32\drivers\dbygpu.sys' -Force
$rsig = Get-AuthenticodeSignature 'C:\Windows\System32\drivers\dbygpu.sys'
Write-Output "REMOTE_SIG=$($rsig.Status) KMD_SHA256=$((Get-FileHash 'C:\Windows\System32\drivers\dbygpu.sys' -Algorithm SHA256).Hash)"

$sk = 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu'
Set-ItemProperty -Path $sk -Name 'ImagePath' -Value '\SystemRoot\System32\drivers\dbygpu.sys' -Type ExpandString
Set-ItemProperty -Path $sk -Name 'DisplayName' -Value 'Qualcomm Adreno 650 (DBY-W09)' -Type String
$dk = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\0000'
Set-ItemProperty -Path $dk -Name 'FriendlyName' -Value 'Qualcomm Adreno 650 (DBY-W09)' -Type String -ErrorAction SilentlyContinue

$ts = Get-Date -Format 'yyyyMMddHHmmss'
$pairs = @(
    @('dby_d3d11umd_new.dll', 'C:\Windows\System32\dby_d3d11umd.dll'),
    @('dby_d3d11umd_x64_new.dll', 'C:\Windows\System32\dby_d3d11umd_x64.dll'),
    @('dby_d3d11umd_x86_new.dll', 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll')
)
foreach ($pair in $pairs) {
    $s = "C:\Users\god\staging_0526\$($pair[0])"
    $d = $pair[1]
    if (Test-Path $d) { Move-Item $d "$d.old_$ts" -Force }
    Copy-Item $s $d -Force
    Write-Output "DEPLOYED $d $((Get-FileHash $d -Algorithm SHA256).Hash)"
}
Get-ChildItem 'C:\Windows\System32\dby_d3d11umd*.old_*','C:\Windows\SysWOW64\dby_d3d11umd*.old_*' -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
}

$sv = Get-ItemProperty $sk
$dv = Get-ItemProperty $dk
Write-Output "SVC_IMG=$($sv.ImagePath) | SVC_DISP=$($sv.DisplayName) | DEV_NAME=$($dv.FriendlyName)"
Write-Output 'DEPLOY_0526_OK'
'@

$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($rs))
ssh -i $key -o BatchMode=yes $h "powershell -NoProfile -EncodedCommand $b64"
if ($LASTEXITCODE -ne 0) { throw "Remote deploy failed" }
