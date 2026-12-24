$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@DESKTOP-0M8RNCP'
$v2 = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$kmd = "$v2\kmd\out\pkg\dbygpu.sys"
$umd = "$v2\umd-dxvk"

$localKmdHash = (Get-FileHash $kmd -Algorithm SHA256).Hash
Write-Output "LOCAL KMD SHA256: $localKmdHash"

# 1. Create staging & backup folders on tablet (cmd.exe shell)
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "if not exist C:\Users\god\stage_0528 mkdir C:\Users\god\stage_0528 & if not exist C:\Users\god\kmd_backup_0527 mkdir C:\Users\god\kmd_backup_0527 & if not exist C:\Users\god\umd_backup_0527 mkdir C:\Users\god\umd_backup_0527"

# 2. SCP new KMD + 3 UMD DLLs
& scp -i $key -o StrictHostKeyChecking=no $kmd "${hostAddr}:C:/Users/god/stage_0528/dbygpu.sys"
& scp -i $key -o StrictHostKeyChecking=no "$umd\dby_d3d11umd_new.dll" "${hostAddr}:C:/Users/god/stage_0528/dby_d3d11umd.dll"
& scp -i $key -o StrictHostKeyChecking=no "$umd\dby_d3d11umd_x64_new.dll" "${hostAddr}:C:/Users/god/stage_0528/dby_d3d11umd_x64.dll"
& scp -i $key -o StrictHostKeyChecking=no "$umd\dby_d3d11umd_x86_new.dll" "${hostAddr}:C:/Users/god/stage_0528/dby_d3d11umd_x86.dll"

# 3. Remote PowerShell: verify sig/hash, backup 0527, rename-before-copy 0528, reboot
$remoteScript = @"
`$ErrorActionPreference = 'Stop'
`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'

# Verify staged KMD signature & SHA256
`$sig = (Get-AuthenticodeSignature 'C:\Users\god\stage_0528\dbygpu.sys').Status
`$hash = (Get-FileHash 'C:\Users\god\stage_0528\dbygpu.sys' -Algorithm SHA256).Hash
Write-Output "REMOTE_KMD_SIG=`$sig"
Write-Output "REMOTE_KMD_SHA256=`$hash"
if (`$sig -ne 'Valid') { throw "Invalid KMD signature: `$sig" }
if (`$hash -ne '$localKmdHash') { throw "KMD SHA256 mismatch!" }

# Locate exact KMD binary path from elishrgpu service
`$svc = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu').ImagePath
Write-Output "SERVICE_IMAGE_PATH=`$svc"
`$kmdTarget = `$svc -replace '^\\SystemRoot\\', 'C:\Windows\'
if (-not (Test-Path `$kmdTarget)) {
    `$kmdTarget = 'C:\Windows\System32\drivers\dbygpu.sys'
}
Write-Output "KMD_TARGET=`$kmdTarget"

# Backup 0x0527 KMD & replace with rename-before-copy
Copy-Item `$kmdTarget 'C:\Users\god\kmd_backup_0527\dbygpu.sys' -Force
Move-Item `$kmdTarget "`$kmdTarget.old_`$ts" -Force
Copy-Item 'C:\Users\god\stage_0528\dbygpu.sys' `$kmdTarget -Force
Write-Output ("INSTALLED_KMD_SHA256=" + (Get-FileHash `$kmdTarget -Algorithm SHA256).Hash)

# Also update C:\Windows\System32\drivers\dbygpu.sys if different from DriverStore target
`$sys32Kmd = 'C:\Windows\System32\drivers\dbygpu.sys'
if ((`$kmdTarget.ToLower() -ne `$sys32Kmd.ToLower()) -and (Test-Path `$sys32Kmd)) {
    Move-Item `$sys32Kmd "`$sys32Kmd.old_`$ts" -Force
    Copy-Item 'C:\Users\god\stage_0528\dbygpu.sys' `$sys32Kmd -Force
}

# Backup & replace 3 UMD DLLs (rename-before-copy in case locked by DWM/Explorer)
`$umdMap = @(
    @{ Src = 'C:\Users\god\stage_0528\dby_d3d11umd.dll';     Dst = 'C:\Windows\System32\dby_d3d11umd.dll';     Bak = 'C:\Users\god\umd_backup_0527\dby_d3d11umd.dll' },
    @{ Src = 'C:\Users\god\stage_0528\dby_d3d11umd_x64.dll'; Dst = 'C:\Windows\System32\dby_d3d11umd_x64.dll'; Bak = 'C:\Users\god\umd_backup_0527\dby_d3d11umd_x64.dll' },
    @{ Src = 'C:\Users\god\stage_0528\dby_d3d11umd_x86.dll'; Dst = 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll'; Bak = 'C:\Users\god\umd_backup_0527\dby_d3d11umd_x86.dll' }
)
foreach (`$m in `$umdMap) {
    if (Test-Path `$m.Dst) {
        Copy-Item `$m.Dst `$m.Bak -Force
        Move-Item `$m.Dst ("`$(`$m.Dst).old_`$ts") -Force
    }
    Copy-Item `$m.Src `$m.Dst -Force
    Write-Output ("INSTALLED_UMD=" + `$m.Dst + " SHA256=" + (Get-FileHash `$m.Dst -Algorithm SHA256).Hash)
}

Write-Output "DEPLOY_0528_OK_REBOOTING"
shutdown /r /t 2 /f
"@

$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
