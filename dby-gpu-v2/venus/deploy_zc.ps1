$ErrorActionPreference = 'Stop'
$k = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$h = 'god@192.168.31.102'

& scp -i $k -o StrictHostKeyChecking=no `
    venus\out\pkg\dbyvenus.sys `
    venus\out\pkg\test_venus_dec.exe `
    venus\out\pkg\test_d3d11va.exe `
    umd-dxvk\dby_d3d11umd_new.dll `
    umd-dxvk\dby_d3d11umd_x64_new.dll `
    umd-dxvk\dby_d3d11umd_x86_new.dll `
    "${h}:C:/Users/god/"
if ($LASTEXITCODE -ne 0) { throw 'scp failed' }

$remote = @'
$ErrorActionPreference = 'Stop'
$ts = Get-Date -Format 'HHmmss'
$pairs = @(
    @{ Src = 'C:\Users\god\dby_d3d11umd_new.dll';     Dst = 'C:\Windows\System32\dby_d3d11umd.dll' },
    @{ Src = 'C:\Users\god\dby_d3d11umd_x64_new.dll'; Dst = 'C:\Windows\System32\dby_d3d11umd_x64.dll' },
    @{ Src = 'C:\Users\god\dby_d3d11umd_x86_new.dll'; Dst = 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll' }
)
foreach ($p in $pairs) {
    if (Test-Path $p.Dst) { Move-Item $p.Dst ($p.Dst + '.old_' + $ts) -Force }
    Copy-Item $p.Src $p.Dst -Force
}
sc.exe stop dbyvenus | Out-Null
Start-Sleep -Milliseconds 600
Copy-Item 'C:\Users\god\dbyvenus.sys' 'C:\Windows\System32\drivers\dbyvenus.sys' -Force
Remove-Item 'C:\Windows\dby-venus.log' -ErrorAction SilentlyContinue
sc.exe start dbyvenus | Out-Null
Start-Sleep -Milliseconds 800
Write-Output '=== test_venus_dec ==='
& 'C:\Users\god\test_venus_dec.exe'
Write-Output '=== test_d3d11va ==='
& 'C:\Users\god\test_d3d11va.exe'
Write-Output '=== dby-venus.log tail ==='
Get-Content 'C:\Windows\dby-venus.log' -Tail 45
'@
$enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($remote))
& ssh -i $k -o StrictHostKeyChecking=no $h "powershell -NoProfile -EncodedCommand $enc"
