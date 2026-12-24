$ErrorActionPreference = 'Stop'
$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$src = Join-Path $root 'trial-055f-paging'
$dst = Join-Path $root 'trial-055g-asyncdwm'

if (-not (Test-Path $dst)) {
    & robocopy $src $dst /E /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed: $LASTEXITCODE" }
    Write-Output "Created $dst"
} else {
    Write-Output "$dst already exists"
}

$dxgi = Join-Path $dst 'umd-dxvk\a740_dxgi.c'
Write-Output '=== a740_dxgi.c matches ==='
Select-String -Path $dxgi -Pattern 'a740_dwm_fullsync_override|a740_sync_gpu_paced|dby_gpu_present_primary|LockSubmissionQueue|ReleaseSubmissionQueue|DBY_DWM_FORCE_FULLSYNC' |
    ForEach-Object { Write-Output "$($_.LineNumber): $($_.Line)" }

Write-Output ''
Write-Output '=== interop headers/symbols in umd-dxvk ==='
Get-ChildItem (Join-Path $dst 'umd-dxvk') -File | Select-String -Pattern 'LockSubmissionQueue|ReleaseSubmissionQueue|FlushRenderingCommands|WaitForSubmit|interop' |
    Select-Object -First 25 | ForEach-Object { Write-Output "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output ''
Write-Output '=== build scripts in trial-055g-asyncdwm/scripts ==='
Get-ChildItem (Join-Path $dst 'scripts') -File -Filter '*umd*' | Select-Object Name
