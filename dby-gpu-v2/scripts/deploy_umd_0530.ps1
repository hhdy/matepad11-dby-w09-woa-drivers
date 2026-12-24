$ErrorActionPreference = "Stop"
$key = "D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad"
$h = "god@DESKTOP-0M8RNCP"

# Wait for SSH up to 35s
$ok = $false
for ($i = 0; $i -lt 12; $i++) {
    $out = ssh -o ConnectTimeout=3 -o BatchMode=yes -o StrictHostKeyChecking=no -i $key $h "echo UP" 2>$null
    if ($LASTEXITCODE -eq 0 -and $out -match "UP") { $ok = $true; break }
    Start-Sleep -Seconds 3
}
if (-not $ok) { throw "SSH_NOT_READY" }

ssh -o StrictHostKeyChecking=no -i $key $h "if not exist C:\Users\god\stage_0530 mkdir C:\Users\god\stage_0530"
if ($LASTEXITCODE -ne 0) { throw "MKDIR_FAILED" }

scp -o StrictHostKeyChecking=no -i $key umd-dxvk\dby_d3d11umd_new.dll "${h}:C:/Users/god/stage_0530/dby_d3d11umd.dll"
if ($LASTEXITCODE -ne 0) { throw "SCP_ARM64_FAILED" }
scp -o StrictHostKeyChecking=no -i $key umd-dxvk\dby_d3d11umd_x64_new.dll "${h}:C:/Users/god/stage_0530/dby_d3d11umd_x64.dll"
if ($LASTEXITCODE -ne 0) { throw "SCP_X64_FAILED" }
scp -o StrictHostKeyChecking=no -i $key umd-dxvk\dby_d3d11umd_x86_new.dll "${h}:C:/Users/god/stage_0530/dby_d3d11umd_x86.dll"
if ($LASTEXITCODE -ne 0) { throw "SCP_X86_FAILED" }

$remote = @'
$ErrorActionPreference = "Stop"
$pairs = @(
    @("C:\Users\god\stage_0530\dby_d3d11umd.dll",     "C:\Windows\System32\dby_d3d11umd.dll"),
    @("C:\Users\god\stage_0530\dby_d3d11umd_x64.dll", "C:\Windows\System32\dby_d3d11umd_x64.dll"),
    @("C:\Users\god\stage_0530\dby_d3d11umd_x86.dll", "C:\Windows\SysWOW64\dby_d3d11umd_x86.dll")
)
foreach ($p in $pairs) {
    $s = $p[0]; $d = $p[1]
    if (-not (Test-Path $s)) { throw "MISSING_STAGE_$s" }
    if (Test-Path ($d + ".old_0529")) { Remove-Item -Force ($d + ".old_0529") -ErrorAction SilentlyContinue }
    if (Test-Path $d) { Move-Item -Force $d ($d + ".old_0529") }
    Copy-Item -Force $s $d
    Write-Host ($d + "=" + (Get-FileHash $d -Algorithm SHA256).Hash)
}
shutdown /r /t 2 /f
'@
$b64 = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
ssh -o StrictHostKeyChecking=no -i $key $h "powershell -NoProfile -EncodedCommand $b64"
if ($LASTEXITCODE -ne 0) { throw "REMOTE_INSTALL_FAILED" }
Write-Host "UMD_0530_DEPLOYED_AND_REBOOTING"
