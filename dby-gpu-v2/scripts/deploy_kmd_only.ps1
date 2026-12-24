$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostAddr = 'god@DESKTOP-0M8RNCP'
$kmd = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\out\pkg\dbygpu.sys'
$localKmdHash = (Get-FileHash $kmd -Algorithm SHA256).Hash
Write-Output "LOCAL_KMD_SHA256=$localKmdHash"

& scp -i $key -o StrictHostKeyChecking=no $kmd "${hostAddr}:C:/Users/god/stage_0528/dbygpu.sys"

$remoteScript = @"
`$ErrorActionPreference = 'Stop'
`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'
`$sig = (Get-AuthenticodeSignature 'C:\Users\god\stage_0528\dbygpu.sys').Status
`$hash = (Get-FileHash 'C:\Users\god\stage_0528\dbygpu.sys' -Algorithm SHA256).Hash
if (`$sig -ne 'Valid') { throw "Invalid KMD signature: `$sig" }
if (`$hash -ne '$localKmdHash') { throw "KMD SHA256 mismatch!" }
`$kmdTarget = 'C:\Windows\System32\drivers\dbygpu.sys'
Move-Item `$kmdTarget "`$kmdTarget.old_`$ts" -Force
Copy-Item 'C:\Users\god\stage_0528\dbygpu.sys' `$kmdTarget -Force
Write-Output ("INSTALLED_KMD_SHA256=" + (Get-FileHash `$kmdTarget -Algorithm SHA256).Hash)
shutdown /r /t 2 /f
"@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remoteScript))
& ssh -i $key -o StrictHostKeyChecking=no $hostAddr "powershell -NoProfile -EncodedCommand $enc"
