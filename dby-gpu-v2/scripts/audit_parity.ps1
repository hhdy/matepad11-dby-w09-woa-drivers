$ErrorActionPreference = 'Stop'
$r = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$rf = Get-ChildItem "$r\ref\Adreno740-KMD\src" -File | Sort-Object Name
$df = Get-ChildItem "$r\kmd\wddm","$r\kmd\hw_a650" -File | Where-Object { $_.Extension -in '.c','.h' } | Sort-Object Name

Write-Output '=== REF FILES ==='
$rf | ForEach-Object { '{0,-30} {1,8}' -f $_.Name, $_.Length }
Write-Output '=== DBY FILES ==='
$df | ForEach-Object { '{0,-30} {1,8}' -f $_.Name, $_.Length }

$rt = ($rf | Where-Object { $_.Extension -in '.c','.h' } | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
$dt = ($df | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"

$checks = @(
    @('DDI',         'DxgkDdi[A-Za-z0-9_]+(?=\s*=)'),
    @('QAITYPE',     'case\s+(DXGKQAITYPE_[A-Za-z0-9_]+)'),
    @('TOPAZGPU_NR', 'TOPAZGPU_NR_[A-Za-z0-9_]+'),
    @('DRM_MSM',     'DRM_MSM_[A-Za-z0-9_]+'),
    @('DxgkCb',      'DxgkCb[A-Za-z0-9_]+')
)

foreach ($c in $checks) {
    $name = $c[0]; $pat = $c[1]
    $a = [regex]::Matches($rt, $pat) | ForEach-Object { if ($_.Groups.Count -gt 1) { $_.Groups[1].Value } else { $_.Value } } | Sort-Object -Unique
    $b = [regex]::Matches($dt, $pat) | ForEach-Object { if ($_.Groups.Count -gt 1) { $_.Groups[1].Value } else { $_.Value } } | Sort-Object -Unique
    $diff = @($a | Where-Object { $b -notcontains $_ })
    Write-Output ("=== MISSING $name ($($diff.Count)) ===")
    foreach ($x in $diff) { Write-Output "  $x" }
}
