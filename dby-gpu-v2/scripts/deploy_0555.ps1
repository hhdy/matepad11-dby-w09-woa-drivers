$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'
$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$kmd = "$root\kmd\out\pkg\dbygpu.sys"
$umdArm64 = "$root\umd-dxvk\dby_d3d11umd_new.dll"
$umdX64   = "$root\umd-dxvk\dby_d3d11umd_x64_new.dll"
$umdX86   = "$root\umd-dxvk\dby_d3d11umd_x86_new.dll"

$hKmd   = (Get-FileHash $kmd      -Algorithm SHA256).Hash
$hArm64 = (Get-FileHash $umdArm64 -Algorithm SHA256).Hash
$hX64   = (Get-FileHash $umdX64   -Algorithm SHA256).Hash
$hX86   = (Get-FileHash $umdX86   -Algorithm SHA256).Hash

Write-Output "LOCAL_KMD_SHA256=$hKmd"
Write-Output "LOCAL_UMD_ARM64_SHA256=$hArm64"
Write-Output "LOCAL_UMD_X64_SHA256=$hX64"
Write-Output "LOCAL_UMD_X86_SHA256=$hX86"

& ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=8 $hostAddr "if not exist C:\dbygpu\stage_0555 mkdir C:\dbygpu\stage_0555"
if ($LASTEXITCODE -ne 0) { throw "SSH_MKDIR_FAILED" }

& scp -i $key -o StrictHostKeyChecking=no $kmd      "${hostAddr}:C:/dbygpu/stage_0555/dbygpu.sys"
& scp -i $key -o StrictHostKeyChecking=no $umdArm64 "${hostAddr}:C:/dbygpu/stage_0555/dby_d3d11umd.dll"
& scp -i $key -o StrictHostKeyChecking=no $umdX64   "${hostAddr}:C:/dbygpu/stage_0555/dby_d3d11umd_x64.dll"
& scp -i $key -o StrictHostKeyChecking=no $umdX86   "${hostAddr}:C:/dbygpu/stage_0555/dby_d3d11umd_x86.dll"

$remoteScript = @"
`$ErrorActionPreference = 'Stop'
`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'
`$bakDir = "C:\dbygpu\bak_0554_`$ts"
New-Item -ItemType Directory -Force `$bakDir | Out-Null

`$srcKmd = 'C:\dbygpu\stage_0555\dbygpu.sys'
`$sig = (Get-AuthenticodeSignature `$srcKmd).Status
if (`$sig -ne 'Valid') { throw "Invalid KMD signature: `$sig" }
if ((Get-FileHash `$srcKmd -Algorithm SHA256).Hash -ne '$hKmd') { throw "KMD SHA256 mismatch!" }

`$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu' -ErrorAction Stop).ImagePath
`$kmdTarget = `$svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
if (-not (Test-Path `$kmdTarget)) { throw "Missing live KMD: `$kmdTarget" }
Copy-Item `$kmdTarget "`$bakDir\dbygpu.sys" -Force
Move-Item `$kmdTarget "`$kmdTarget.old_`$ts" -Force
Copy-Item `$srcKmd `$kmdTarget -Force
Write-Output ("INSTALLED_KMD=" + (Get-FileHash `$kmdTarget -Algorithm SHA256).Hash)

`$umdPairs = @(
    @('C:\dbygpu\stage_0555\dby_d3d11umd.dll',     'C:\Windows\System32\dby_d3d11umd.dll',     '$hArm64', 'dby_d3d11umd.dll'),
    @('C:\dbygpu\stage_0555\dby_d3d11umd_x64.dll', 'C:\Windows\System32\dby_d3d11umd_x64.dll', '$hX64',   'dby_d3d11umd_x64.dll'),
    @('C:\dbygpu\stage_0555\dby_d3d11umd_x86.dll', 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll', '$hX86',   'dby_d3d11umd_x86.dll')
)
foreach (`$p in `$umdPairs) {
    `$s = `$p[0]; `$d = `$p[1]; `$exp = `$p[2]; `$bn = `$p[3]
    if ((Get-FileHash `$s -Algorithm SHA256).Hash -ne `$exp) { throw "UMD SHA256 mismatch: `$bn" }
    if (Test-Path `$d) {
        Copy-Item `$d "`$bakDir\`$bn" -Force
        Move-Item `$d "`$d.old_`$ts" -Force
    }
    Copy-Item `$s `$d -Force
    Write-Output ("INSTALLED_" + `$bn + "=" + (Get-FileHash `$d -Algorithm SHA256).Hash)
}
Write-Output ("BACKUP_DIR=" + `$bakDir)
shutdown /r /t 2 /f
"@

$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
if ($LASTEXITCODE -ne 0) { throw "REMOTE_INSTALL_FAILED" }
Write-Output "DEPLOY_0555_OK_REBOOTING"
