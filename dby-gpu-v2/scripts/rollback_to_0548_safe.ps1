$ErrorActionPreference = 'Stop'
$Key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$HostTarget = 'god@192.168.31.102'

$remote = @'
$ErrorActionPreference = 'Stop'
$bk = 'C:\Users\god\backup_0548_20261221_023453'
$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu' -ErrorAction Stop).ImagePath
$kmdDst = $svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
$ts = Get-Date -Format 'yyyyMMdd_HHmmss'

function Copy-WriteThrough([string]$Src, [string]$Dst, [switch]$IsKmd) {
    if (-not (Test-Path $Src)) { throw "MISSING_SRC_$Src" }
    $expected = (Get-FileHash $Src -Algorithm SHA256).Hash
    if (Test-Path $Dst) {
        if ($IsKmd) {
            $dir = [IO.Path]::GetDirectoryName($Dst)
            & takeown /f $dir | Out-Null
            & icacls $dir /grant "*S-1-5-32-544:(OI)(CI)F" /Q | Out-Null
            & takeown /f $Dst | Out-Null
            & icacls $dst /grant "*S-1-5-32-544:F" /Q | Out-Null
        }
        $old = "$Dst.old_0549_$ts"
        Move-Item -Force $Dst $old
    }
    $bytes = [IO.File]::ReadAllBytes($Src)
    $fs = New-Object IO.FileStream($Dst, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None, 1048576, [IO.FileOptions]::WriteThrough)
    try {
        $fs.Write($bytes, 0, $bytes.Length)
        $fs.Flush($true)
    } finally {
        $fs.Dispose()
    }
    $actual = (Get-FileHash $Dst -Algorithm SHA256).Hash
    if ($actual -ne $expected) { throw "HASH_MISMATCH_$Dst exp=$expected got=$actual" }
    Write-Output ("ROLLBACK_OK=" + $Dst + " SHA256=" + $actual)
}

Copy-WriteThrough "$bk\elishrgpu.sys"    $kmdDst                               -IsKmd
Copy-WriteThrough "$bk\dby_d3d11umd.dll" 'C:\Windows\System32\dby_d3d11umd.dll'
Write-VolumeCache -DriveLetter C
Write-Output 'CACHE_FLUSHED=C_REBOOTING'
Start-Sleep -Seconds 2
shutdown /r /t 3 /f
'@

$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $Key -o ConnectTimeout=8 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $enc"
if ($LASTEXITCODE -ne 0) { throw "rollback failed" }
