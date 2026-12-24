$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@192.168.31.102'
$kmd = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\out\pkg\dbygpu.sys'
$localKmdHash = (Get-FileHash $kmd -Algorithm SHA256).Hash
Write-Output "LOCAL_KMD_SHA256=$localKmdHash"

& ssh -i $key -o StrictHostKeyChecking=no -o ConnectTimeout=8 $hostAddr "if not exist C:\dbygpu\stage_0554 mkdir C:\dbygpu\stage_0554"
& scp -i $key -o StrictHostKeyChecking=no $kmd "${hostAddr}:C:/dbygpu/stage_0554/dbygpu.sys"

$remoteScript = @"
`$ErrorActionPreference = 'Stop'
`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'
`$src = 'C:\dbygpu\stage_0554\dbygpu.sys'
`$sig = (Get-AuthenticodeSignature `$src).Status
`$hash = (Get-FileHash `$src -Algorithm SHA256).Hash
if (`$sig -ne 'Valid') { throw "Invalid KMD signature: `$sig" }
if (`$hash -ne '$localKmdHash') { throw "KMD SHA256 mismatch!" }
`$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu' -ErrorAction Stop).ImagePath
`$kmdTarget = `$svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
if (-not (Test-Path `$kmdTarget)) { throw "Missing live KMD: `$kmdTarget" }
Copy-Item `$kmdTarget "C:\dbygpu\dbygpu.sys.bak_0553_`$ts" -Force
Move-Item `$kmdTarget "`$kmdTarget.old_`$ts" -Force
Copy-Item `$src `$kmdTarget -Force
Write-Output ("TARGET_PATH=" + `$kmdTarget)
Write-Output ("INSTALLED_KMD_SHA256=" + (Get-FileHash `$kmdTarget -Algorithm SHA256).Hash)
shutdown /r /t 2 /f
"@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
