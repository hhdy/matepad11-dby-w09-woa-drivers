$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'
$kmd = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\out\pkg\dbygpu.sys'
$localKmdHash = (Get-FileHash $kmd -Algorithm SHA256).Hash
Write-Output "LOCAL_KMD_0556_SHA256=$localKmdHash"

& ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=8 $hostAddr "if not exist C:\dbygpu\stage_0556 mkdir C:\dbygpu\stage_0556"
if ($LASTEXITCODE -ne 0) { throw "SSH_MKDIR_FAILED" }

& scp -i $key -o StrictHostKeyChecking=no $kmd "${hostAddr}:C:/dbygpu/stage_0556/dbygpu.sys"

$remoteScript = @"
`$ErrorActionPreference = 'Stop'
`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'
`$bakDir = "C:\dbygpu\bak_0555_`$ts"
New-Item -ItemType Directory -Force `$bakDir | Out-Null

`$srcKmd = 'C:\dbygpu\stage_0556\dbygpu.sys'
`$sig = (Get-AuthenticodeSignature `$srcKmd).Status
if (`$sig -ne 'Valid') { throw "Invalid KMD signature: `$sig" }
if ((Get-FileHash `$srcKmd -Algorithm SHA256).Hash -ne '$localKmdHash') { throw "KMD SHA256 mismatch!" }

`$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu' -ErrorAction Stop).ImagePath
`$kmdTarget = `$svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
if (-not (Test-Path `$kmdTarget)) { throw "Missing live KMD: `$kmdTarget" }
Copy-Item `$kmdTarget "`$bakDir\dbygpu.sys" -Force
Move-Item `$kmdTarget "`$kmdTarget.old_`$ts" -Force
Copy-Item `$srcKmd `$kmdTarget -Force
Write-Output ("INSTALLED_KMD_0556=" + (Get-FileHash `$kmdTarget -Algorithm SHA256).Hash)
Write-Output ("BACKUP_DIR=" + `$bakDir)
shutdown /r /t 2 /f
"@

$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
if ($LASTEXITCODE -ne 0) { throw "REMOTE_INSTALL_FAILED" }
Write-Output "DEPLOY_0556_OK_REBOOTING"
