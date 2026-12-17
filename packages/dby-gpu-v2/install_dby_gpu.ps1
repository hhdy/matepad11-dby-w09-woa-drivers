#Requires -RunAsAdministrator
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$bak = "C:\dbygpu\backup_pre_install"
New-Item -ItemType Directory -Path "$bak\kmd","$bak\system32","$bak\syswow64" -Force | Out-Null
function Safe-Copy($src, $dst, $b) {
  if (Test-Path $dst) {
    Copy-Item $dst (Join-Path $b (Split-Path -Leaf $dst)) -Force
    try { Copy-Item $src $dst -Force } catch { Move-Item $dst ("$dst.old." + [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()) -Force; Copy-Item $src $dst -Force }
  } else { Copy-Item $src $dst -Force }
}
$kmd = (Get-ChildItem "C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_*\elishrgpu.sys" | Select-Object -First 1).FullName
if (-not $kmd) { throw "elishrgpu.sys not found" }
Safe-Copy "$here\kmd\dbygpu.sys" $kmd "$bak\kmd"
Get-ChildItem "$here\system32" | ForEach-Object { Safe-Copy $_.FullName "C:\Windows\System32\$($_.Name)" "$bak\system32" }
Get-ChildItem "$here\syswow64" | ForEach-Object { Safe-Copy $_.FullName "C:\Windows\SysWOW64\$($_.Name)" "$bak\syswow64" }
$reg = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000"
Set-ItemProperty $reg UserModeDriverName    -Type MultiString -Value @("dby_d3d11umd.dll","dby_d3d11umd.dll","dby_d3d11umd.dll","dby_d3d11umd.dll")
Set-ItemProperty $reg UserModeDriverNameX64 -Type MultiString -Value @("dby_d3d11umd_x64.dll","dby_d3d11umd_x64.dll","dby_d3d11umd_x64.dll","dby_d3d11umd_x64.dll")
Set-ItemProperty $reg UserModeDriverNameWow -Type MultiString -Value @("dby_d3d11umd_x86.dll","dby_d3d11umd_x86.dll","dby_d3d11umd_x86.dll","dby_d3d11umd_x86.dll")
Set-ItemProperty $reg OpenGLDriverName      -Type MultiString -Value @("dby_ogl.dll")
Set-ItemProperty $reg OpenGLDriverNameWoW   -Type MultiString -Value @("dby_ogl_x86.dll")
Set-ItemProperty $reg OpenGLFlags           -Type DWord -Value 3
Set-ItemProperty $reg OpenGLFlagsWoW        -Type DWord -Value 3
Set-ItemProperty $reg OpenGLVersion         -Type DWord -Value 0x1000
Set-ItemProperty $reg OpenGLVersionWoW      -Type DWord -Value 0x1000
foreach ($p in @("HKLM:\SOFTWARE\Khronos\Vulkan\Drivers","HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers")) { if (-not (Test-Path $p)) { New-Item $p -Force | Out-Null } }
New-ItemProperty "HKLM:\SOFTWARE\Khronos\Vulkan\Drivers" -Name "C:\Windows\System32\freedreno_icd.aarch64.json" -PropertyType DWord -Value 0 -Force | Out-Null
New-ItemProperty "HKLM:\SOFTWARE\Khronos\Vulkan\Drivers" -Name "C:\Windows\System32\freedreno_icd.x64.json" -PropertyType DWord -Value 0 -Force | Out-Null
New-ItemProperty "HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers" -Name "C:\Windows\SysWOW64\freedreno_icd.x86.json" -PropertyType DWord -Value 0 -Force | Out-Null
Write-Host "Install complete. Backup saved to $bak. Please reboot manually."
