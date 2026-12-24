$ErrorActionPreference = 'Stop'
$Key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$HostTarget = 'god@192.168.31.102'
$Root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'

$UmdX64 = "$Root\umd-dxvk\out\x64\dby_d3d11umd_x64.dll"
$UmdX86 = "$Root\umd-dxvk\out\x86\dby_d3d11umd_x86.dll"

$hX64 = (Get-FileHash $UmdX64 -Algorithm SHA256).Hash
$hX86 = (Get-FileHash $UmdX86 -Algorithm SHA256).Hash
Write-Host "LOCAL_X64=$hX64"
Write-Host "LOCAL_X86=$hX86"

$remote = @"
`$ErrorActionPreference = 'Stop'
function Copy-WriteThrough([string]`$Src, [string]`$Dst, [string]`$ExpectedHash) {
    if (-not (Test-Path `$Src)) { throw "MISSING_SRC_`$Src" }
    `$sh = (Get-FileHash `$Src -Algorithm SHA256).Hash
    if (`$sh -ne `$ExpectedHash) { throw "STAGE_HASH_MISMATCH_`$Src got=`$sh" }
    `$bytes = [IO.File]::ReadAllBytes(`$Src)
    `$fs = New-Object IO.FileStream(`$Dst, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None, 1048576, [IO.FileOptions]::WriteThrough)
    try {
        `$fs.Write(`$bytes, 0, `$bytes.Length)
        `$fs.Flush(`$true)
    } finally {
        `$fs.Dispose()
    }
    `$dh = (Get-FileHash `$Dst -Algorithm SHA256).Hash
    if (`$dh -ne `$ExpectedHash) { throw "DEST_HASH_MISMATCH_`$Dst got=`$dh" }
    Write-Output ("FIXED_OK=" + `$Dst + " LEN=" + `$bytes.Length + " SHA256=" + `$dh)
}
Copy-WriteThrough 'C:\Users\god\stage_0549\dby_d3d11umd_x64.dll' 'C:\Windows\System32\dby_d3d11umd_x64.dll' '$hX64'
Copy-WriteThrough 'C:\Users\god\stage_0549\dby_d3d11umd_x86.dll' 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll' '$hX86'
Write-VolumeCache -DriveLetter C
Write-Output 'CACHE_FLUSHED=C'
"@

$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $Key -o ConnectTimeout=8 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $enc"
if ($LASTEXITCODE -ne 0) { throw "fix failed" }
