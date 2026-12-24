$ErrorActionPreference = 'Stop'
$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$src = Join-Path $root 'trial-055e-nodesplit'
$dst = Join-Path $root 'trial-055f-paging'

if (-not (Test-Path $dst)) {
    & robocopy $src $dst /E /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed: $LASTEXITCODE" }
    Write-Output "Created $dst"
} else {
    Write-Output "$dst already exists"
}

$c = Join-Path $dst 'kmd\wddm\dbygpu.c'
$lines = [System.IO.File]::ReadAllLines($c)
foreach ($rng in @(@(10100,10188), @(11196,11216), @(11268,11288))) {
    Write-Output "=== dbygpu.c L$($rng[0])-L$($rng[1]) ==="
    for ($i = $rng[0]; $i -le $rng[1] -and $i -le $lines.Length; $i++) {
        Write-Output "$i`: $($lines[$i-1])"
    }
    Write-Output ''
}
