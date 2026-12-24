$ErrorActionPreference = 'Stop'

$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$exp  = Join-Path $root 'export_gpu_drivers'
$hasGit = $null -ne (Get-Command git -ErrorAction SilentlyContinue)

function Get-RepoInfo($path, $label) {
    if (-not (Test-Path $path)) { return "$label | MISSING" }
    $isGit = Test-Path (Join-Path $path '.git')
    $files = Get-ChildItem -Path $path -Recurse -File -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\\.git\\' }
    $cnt = ($files | Measure-Object).Count
    $sum = ($files | Measure-Object -Property Length -Sum).Sum
    if ($null -eq $sum) { $sum = 0 }
    $mb = [math]::Round($sum / 1MB, 2)
    $latest = ($files | Sort-Object LastWriteTime -Descending | Select-Object -First 1).LastWriteTime
    $latestStr = if ($latest) { $latest.ToString('yyyy-MM-dd HH:mm:ss') } else { 'N/A' }
    if ($isGit -and $hasGit) {
        $head = (git -C $path rev-parse --short HEAD 2>$null)
        $branch = (git -C $path rev-parse --abbrev-ref HEAD 2>$null)
        $date = (git -C $path log -1 --format=%ci 2>$null)
        $dirty = (git -C $path status --porcelain 2>$null | Measure-Object).Count
        return "$label | $cnt files | $mb MB | latest=$latestStr | git=$branch@$head ($date) dirty=$dirty"
    }
    return "$label | $cnt files | $mb MB | latest=$latestStr | git=$isGit"
}

Write-Output '=== REF REPOS ==='
Get-ChildItem -Path (Join-Path $root 'ref') -Directory | Sort-Object Name | ForEach-Object {
    Write-Output (Get-RepoInfo $_.FullName "ref\$($_.Name)")
}

Write-Output ''
Write-Output '=== EXPORTED FILES ==='
if (Test-Path $exp) {
    Get-ChildItem -Path $exp -File | Sort-Object Name | ForEach-Object {
        $mb = [math]::Round($_.Length / 1MB, 2)
        $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash
        Write-Output "$($_.Name) | $mb MB ($($_.Length) B) | mtime=$($_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')) | SHA256=$h"
    }
}

Write-Output ''
Write-Output '=== SOURCE vs EXPORT DIFF CHECK ==='
function Compare-Tree($src, $dst, $label) {
    if (-not (Test-Path $dst)) { Write-Output "$label | EXPORT MISSING"; return }
    $srcMap = @{}
    Get-ChildItem -Path $src -Recurse -File | Where-Object {
        $_.FullName -notmatch '\\\.git\\' -and $_.FullName -notmatch '\\(out|obj|dist_3fb|build|build_arm64|build_x64|build_x86)\\' -and
        $_.Name -notmatch '\.bak|\.orig$|\.tmp$|\.log$|\.dll$|\.pdb$|\.zip$|\.tar|\.o$|\.a$|\.lib$|\.sys$'
    } | ForEach-Object {
        $rel = $_.FullName.Substring($src.Length).TrimStart('\')
        $srcMap[$rel] = $_
    }
    $dstMap = @{}
    Get-ChildItem -Path $dst -Recurse -File | Where-Object { $_.Name -ne 'MANIFEST.txt' } | ForEach-Object {
        $rel = $_.FullName.Substring($dst.Length).TrimStart('\')
        $dstMap[$rel] = $_
    }
    $missing = @()
    $changed = @()
    foreach ($k in $srcMap.Keys) {
        if (-not $dstMap.ContainsKey($k)) { $missing += $k }
        elseif ($srcMap[$k].Length -ne $dstMap[$k].Length -or (Get-FileHash $srcMap[$k].FullName -Algorithm SHA256).Hash -ne (Get-FileHash $dstMap[$k].FullName -Algorithm SHA256).Hash) {
            $changed += $k
        }
    }
    $extra = @($dstMap.Keys | Where-Object { -not $srcMap.ContainsKey($_) })
    Write-Output "$label | src=$($srcMap.Count) dst=$($dstMap.Count) | missing=$($missing.Count) changed=$($changed.Count) extra=$($extra.Count)"
    if ($missing.Count -gt 0) { Write-Output "  missing: $($missing -join ', ')" }
    if ($changed.Count -gt 0) { Write-Output "  changed: $($changed -join ', ')" }
    if ($extra.Count -gt 0)   { Write-Output "  extra:   $($extra -join ', ')" }
}

Compare-Tree (Join-Path $root 'kmd\wddm')    (Join-Path $exp 'MatePad11_DBY-W09_GPU_0x0556\src\kmd\wddm')    'kmd\wddm'
Compare-Tree (Join-Path $root 'kmd\hw_a650') (Join-Path $exp 'MatePad11_DBY-W09_GPU_0x0556\src\kmd\hw_a650') 'kmd\hw_a650'
Compare-Tree (Join-Path $root 'umd-dxvk')    (Join-Path $exp 'MatePad11_DBY-W09_GPU_0x0556\src\umd-dxvk')    'umd-dxvk'
foreach ($r in @('Adreno740-KMD', 'Adreno740-D3D11-DXVK', 'Adreno740-D3D12-VKD3D', 'Adreno740-UMD-Mesa')) {
    Compare-Tree (Join-Path $root "ref\$r") (Join-Path $exp "XiaomiPad6SPro_Ref_GPU\$r") "ref\$r"
}

Write-Output ''
Write-Output '=== RECENT DOCS (top 8 by mtime) ==='
Get-ChildItem -Path (Join-Path $root 'docs') -File | Sort-Object LastWriteTime -Descending | Select-Object -First 8 | ForEach-Object {
    Write-Output "$($_.Name) | $($_.Length) B | $($_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))"
}
