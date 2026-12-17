$ErrorActionPreference = 'Stop'
$regPath = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000'
$bkDir   = 'C:\dbygpu\backup_v1'
$stDir   = 'C:\dbygpu\stage_phase4'
$sys32   = 'C:\Windows\System32'

New-Item -ItemType Directory -Path $bkDir -Force | Out-Null
if (-not (Test-Path "$bkDir\display_0000.reg")) {
    reg export "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000" "$bkDir\display_0000.reg" /y | Out-Null
}
if ((Test-Path "$sys32\vulkan_freedreno.dll") -and -not (Test-Path "$bkDir\vulkan_freedreno_v1.dll")) {
    Copy-Item "$sys32\vulkan_freedreno.dll" "$bkDir\vulkan_freedreno_v1.dll" -Force
}

# Copy ARM64 & x64 Pure-DXVK UMD + Turnip Vulkan ICD into System32
Copy-Item "$stDir\dby_d3d11umd.dll"         "$sys32\dby_d3d11umd.dll"         -Force
Copy-Item "$stDir\vulkan_freedreno.dll"     "$sys32\vulkan_freedreno.dll"     -Force
Copy-Item "$stDir\dby_d3d11umd_x64.dll"     "$sys32\dby_d3d11umd_x64.dll"     -Force
Copy-Item "$stDir\vulkan_freedreno_x64.dll" "$sys32\vulkan_freedreno_x64.dll" -Force

# Write Vulkan ICD JSON manifests
$icdArm64 = '{"file_format_version":"1.0.0","ICD":{"library_path":"C:\\Windows\\System32\\vulkan_freedreno.dll","api_version":"1.3.354"}}'
$icdX64   = '{"file_format_version":"1.0.0","ICD":{"library_path":"C:\\Windows\\System32\\vulkan_freedreno_x64.dll","api_version":"1.3.354"}}'
Set-Content -Path "$sys32\dby_turnip_icd_arm64.json" -Value $icdArm64 -Encoding Ascii -Force
Set-Content -Path "$sys32\dby_turnip_icd_x64.json"   -Value $icdX64   -Encoding Ascii -Force

New-Item -Path 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers' -Force | Out-Null
Set-ItemProperty -Path 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers' -Name "$sys32\dby_turnip_icd_arm64.json" -Value 0 -Type DWord
Set-ItemProperty -Path 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers' -Name "$sys32\dby_turnip_icd_x64.json"   -Value 0 -Type DWord

# Switch display adapter 0000 UMD to Pure DXVK (ARM64 + x64)
Set-ItemProperty -Path $regPath -Name 'UserModeDriverName'    -Value @('dby_d3d11umd.dll','dby_d3d11umd.dll','dby_d3d11umd.dll','dby_d3d11umd.dll') -Type MultiString
Set-ItemProperty -Path $regPath -Name 'UserModeDriverNameX64' -Value @('dby_d3d11umd_x64.dll','dby_d3d11umd_x64.dll','dby_d3d11umd_x64.dll','dby_d3d11umd_x64.dll') -Type MultiString

Write-Host '=== SWITCHED TO DBY-GPU v2 PURE-DXVK D3D11 UMD (NO AUTO-REBOOT) ==='
Get-ItemProperty -Path $regPath -Name UserModeDriverName,UserModeDriverNameX64 | Format-List UserModeDriverName,UserModeDriverNameX64
Get-ChildItem "$sys32\dby_d3d11umd*.dll","$sys32\vulkan_freedreno*.dll" | Select-Object Name,Length,LastWriteTime | Format-Table -AutoSize
