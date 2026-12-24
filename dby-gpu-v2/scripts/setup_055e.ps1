$ErrorActionPreference = 'Stop'
$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$base = Join-Path $root 'trial-055d2b-noguard'
$dst  = Join-Path $root 'trial-055e-nodesplit'

if (-not (Test-Path $dst)) {
    & robocopy $base $dst /E /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed: $LASTEXITCODE" }
    Write-Output "Created $dst from $base"
} else {
    Write-Output "$dst already exists"
}

Write-Output '=== CHECK KMD dbygpu.c target lines ==='
$c = Join-Path $dst 'kmd\wddm\dbygpu.c'
Select-String -Path $c -Pattern 'PagingBurst|kRenderOrder|EgCompleteOnce|build = |0x055A|0x055a' | Select-Object -First 40 | ForEach-Object {
    Write-Output "$($_.LineNumber): $($_.Line)"
}

Write-Output ''
Write-Output '=== CHECK turnip-overlay ==='
Get-ChildItem (Join-Path $root 'turnip-overlay') -File | Select-Object Name, Length, @{N='MTime';E={$_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')}} | Format-Table -AutoSize

Write-Output ''
Write-Output '=== CHECK E:\ai进程\active-wddm.cc ==='
if (Test-Path 'E:\ai进程\active-wddm.cc') {
    $w = Get-Item 'E:\ai进程\active-wddm.cc'
    Write-Output "active-wddm.cc: $($w.Length) B | $($w.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))"
    Select-String -Path 'E:\ai进程\active-wddm.cc' -Pattern 'NodeOrdinal|wddm_device_init|CreateContextVirtual|wddm_bo_setup' | Select-Object -First 20 | ForEach-Object {
        Write-Output "$($_.LineNumber): $($_.Line)"
    }
} else {
    Write-Output 'E:\ai进程\active-wddm.cc NOT FOUND'
}
