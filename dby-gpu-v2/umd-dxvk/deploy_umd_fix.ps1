$ErrorActionPreference = 'Stop'
$bk = 'C:\Users\god\umd_backup_pre_trimfix'
New-Item -ItemType Directory -Path $bk -Force | Out-Null

$pairs = @(
    @{ Src = 'C:\Users\god\dby_d3d11umd_new.dll';     Dst = 'C:\Windows\System32\dby_d3d11umd.dll';     Bk = "$bk\dby_d3d11umd.dll" },
    @{ Src = 'C:\Users\god\dby_d3d11umd_x64_new.dll'; Dst = 'C:\Windows\System32\dby_d3d11umd_x64.dll'; Bk = "$bk\dby_d3d11umd_x64.dll" },
    @{ Src = 'C:\Users\god\dby_d3d11umd_x86_new.dll'; Dst = 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll'; Bk = "$bk\dby_d3d11umd_x86.dll" }
)

foreach ($p in $pairs) {
    if (-not (Test-Path $p.Src)) { throw "Missing staged file: $($p.Src)" }
    if ((Test-Path $p.Dst) -and -not (Test-Path $p.Bk)) {
        Copy-Item $p.Dst $p.Bk -Force
    }
    if (Test-Path $p.Dst) {
        $old = "$($p.Dst).old_$(Get-Date -Format 'HHmmss')"
        Move-Item $p.Dst $old -Force
    }
    Copy-Item $p.Src $p.Dst -Force
    $h = (Get-FileHash $p.Dst -Algorithm SHA256).Hash
    Write-Host "DEPLOYED $($p.Dst) SHA256=$h"
}

Remove-Item 'C:\Users\Public\dby_d3d11_umd.log' -ErrorAction SilentlyContinue
Write-Host 'REBOOTING_NOW'
shutdown /r /t 2 /f
