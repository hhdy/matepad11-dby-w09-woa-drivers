$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$hostTarget = 'god@DESKTOP-0M8RNCP'
$outDir = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\umd\out_d3d12'

foreach ($f in @('dby_d3d12umd.dll', 'dby_d3d12umd_x64.dll', 'dby_d3d12umd_x86.dll')) {
    $p = Join-Path $outDir $f
    if (!(Test-Path $p)) { throw "Missing $p" }
    $h = (Get-FileHash $p -Algorithm SHA256).Hash
    Write-Host "LOCAL $f SHA256=$h"
}

scp -i $key (Join-Path $outDir 'dby_d3d12umd.dll') "${hostTarget}:C:/Windows/System32/dby_d3d12umd.dll"
scp -i $key (Join-Path $outDir 'dby_d3d12umd_x64.dll') "${hostTarget}:C:/Windows/System32/dby_d3d12umd_x64.dll"
scp -i $key (Join-Path $outDir 'dby_d3d12umd_x86.dll') "${hostTarget}:C:/Windows/SysWOW64/dby_d3d12umd_x86.dll"

$regScript = @'
$p = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000'
Set-ItemProperty -Path $p -Name 'UserModeDriverName' -Type MultiString -Value @('dby_d3d11umd.dll','dby_d3d11umd.dll','dby_d3d11umd.dll','dby_d3d12umd.dll')
Set-ItemProperty -Path $p -Name 'UserModeDriverNameX64' -Type MultiString -Value @('dby_d3d11umd_x64.dll','dby_d3d11umd_x64.dll','dby_d3d11umd_x64.dll','dby_d3d12umd_x64.dll')
Set-ItemProperty -Path $p -Name 'UserModeDriverNameWow' -Type MultiString -Value @('dby_d3d11umd_x86.dll','dby_d3d11umd_x86.dll','dby_d3d11umd_x86.dll','dby_d3d12umd_x86.dll')
Set-ItemProperty -Path $p -Name 'UserModeDriverNameD3D12' -Type String -Value 'dby_d3d12umd.dll'
Set-ItemProperty -Path $p -Name 'UserModeDriverNameD3D12X64' -Type String -Value 'dby_d3d12umd_x64.dll'
Set-ItemProperty -Path $p -Name 'UserModeDriverNameD3D12Wow' -Type String -Value 'dby_d3d12umd_x86.dll'
Write-Host 'REG_D3D12_OK'
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($regScript))
ssh -i $key $hostTarget "powershell -NoProfile -EncodedCommand $enc"
Write-Host 'DEPLOY_D3D12_UMD_OK'
