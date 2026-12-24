$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$h = 'god@DESKTOP-0M8RNCP'

$rs = @'
$ErrorActionPreference = 'Stop'
$ts = Get-Date -Format 'yyyyMMddHHmmss'
if (Test-Path 'C:\Windows\System32\drivers\dbygpu.sys') {
    Copy-Item 'C:\Windows\System32\drivers\dbygpu.sys' 'C:\Users\god\kmd_backup_0526\dbygpu_0526.sys' -Force
    Move-Item 'C:\Windows\System32\drivers\dbygpu.sys' "C:\Windows\System32\drivers\dbygpu.sys.old_$ts" -Force
}
Copy-Item 'C:\Users\god\staging_0527\dbygpu.sys' 'C:\Windows\System32\drivers\dbygpu.sys' -Force
$rsig = Get-AuthenticodeSignature 'C:\Windows\System32\drivers\dbygpu.sys'
Write-Output "REMOTE_SIG=$($rsig.Status) KMD_SHA256=$((Get-FileHash 'C:\Windows\System32\drivers\dbygpu.sys' -Algorithm SHA256).Hash)"

$pairs = @(
    @('dby_d3d11umd_new.dll', 'C:\Windows\System32\dby_d3d11umd.dll'),
    @('dby_d3d11umd_x64_new.dll', 'C:\Windows\System32\dby_d3d11umd_x64.dll'),
    @('dby_d3d11umd_x86_new.dll', 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll')
)
foreach ($pair in $pairs) {
    $s = "C:\Users\god\staging_0527\$($pair[0])"
    $d = $pair[1]
    if (Test-Path $d) { Move-Item $d "$d.old_$ts" -Force }
    Copy-Item $s $d -Force
    Write-Output "DEPLOYED $d $((Get-FileHash $d -Algorithm SHA256).Hash)"
}
Get-ChildItem 'C:\Windows\System32\dby_d3d11umd*.old_*','C:\Windows\SysWOW64\dby_d3d11umd*.old_*','C:\Windows\System32\drivers\dbygpu.sys.old_*' -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
}
Write-Output 'DEPLOY_0527_OK'
'@

$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($rs))
ssh -i $key -o BatchMode=yes $h "powershell -NoProfile -EncodedCommand $b64"
if ($LASTEXITCODE -ne 0) { throw "Remote deploy failed" }

ssh -i $key -o BatchMode=yes -o ConnectTimeout=8 $h "shutdown /r /t 1 /f"
Write-Output "REBOOT_TRIGGERED"
