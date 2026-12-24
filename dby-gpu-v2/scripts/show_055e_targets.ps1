$c = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-055e-nodesplit\kmd\wddm\dbygpu.c'
$lines = [System.IO.File]::ReadAllLines($c)
foreach ($rng in @(@(380,400), @(6240,6300), @(12655,12685), @(13598,13612))) {
    Write-Output "=== dbygpu.c L$($rng[0])-L$($rng[1]) ==="
    for ($i = $rng[0]; $i -le $rng[1] -and $i -le $lines.Length; $i++) {
        Write-Output "$i`: $($lines[$i-1])"
    }
    Write-Output ''
}
$w = 'E:\ai进程\active-wddm.cc'
$wlines = [System.IO.File]::ReadAllLines($w)
Write-Output "=== active-wddm.cc L405-L450 ==="
for ($i = 405; $i -le 450 -and $i -le $wlines.Length; $i++) {
    Write-Output "$i`: $($wlines[$i-1])"
}
