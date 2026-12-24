$ErrorActionPreference = 'Stop'
$root    = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng'
$out     = "$root\out"
$pkgFull = "$out\pkg-full"
$kit     = 'C:\Program Files (x86)\Windows Kits\10'
$ver     = '10.0.26100.0'
$inf2cat = "$kit\bin\$ver\x86\inf2cat.exe"
$sign    = "$kit\bin\$ver\x64\signtool.exe"
$cert    = '235BD4CDD2173AF4109F7F944599755972F2E847'

Write-Host '[1/5] Running static verify_stack.py --arch all in WSL...'
wsl.exe -u root bash -lc "python3 /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/umd/verify_stack.py --arch all"
if ($LASTEXITCODE -ne 0) { throw 'verify_stack.py --arch all failed' }

Write-Host '[2/5] Rebuilding clean out\pkg-full from latest build outputs...'
if (Test-Path $pkgFull) { Remove-Item $pkgFull -Recurse -Force }
New-Item -ItemType Directory -Force $pkgFull | Out-Null

$copyMap = [ordered]@{
    "$out\pkg\dbygpu.sys"                                 = 'dbygpu.sys'
    "$out\umd\d3d\dxvk\arm64\dby_d3d11umd.dll"            = 'dby_d3d11umd.dll'
    "$out\umd\d3d\dxvk\x64\dby_d3d11umd_x64.dll"          = 'dby_d3d11umd_x64.dll'
    "$out\umd\d3d\dxvk\x86\dby_d3d11umd_x86.dll"          = 'dby_d3d11umd_x86.dll'
    "$out\umd\d3d\vkd3d\dby_d3d12umd.dll"                 = 'dby_d3d12umd.dll'
    "$out\umd\d3d\vkd3d\dby_d3d12umd_x64.dll"             = 'dby_d3d12umd_x64.dll'
    "$out\umd\d3d\vkd3d\dby_d3d12umd_x86.dll"             = 'dby_d3d12umd_x86.dll'
    "$out\umd\mesa\arm64\vulkan_freedreno.dll"            = 'vulkan_freedreno.dll'
    "$out\umd\mesa\x64\vulkan_freedreno_x64.dll"          = 'vulkan_freedreno_x64.dll'
    "$out\umd\mesa\x86\vulkan_freedreno_x86.dll"          = 'vulkan_freedreno_x86.dll'
    "$out\umd\mesa\arm64\vulkan_freedreno_icd.json"       = 'freedreno_icd.aarch64.json'
    "$out\umd\mesa\x64\vulkan_freedreno_x64_icd.json"     = 'freedreno_icd.x64.json'
    "$out\umd\mesa\x86\vulkan_freedreno_x86_icd.json"     = 'freedreno_icd.x86.json'
    "$out\umd\mesa\dby_ogl.dll"                           = 'dby_ogl.dll'
    "$out\umd\mesa\arm64\dby_ogl_freedreno.dll"           = 'dby_ogl_freedreno.dll'
    "$out\umd\mesa\x64\dby_ogl_freedreno_x64.dll"         = 'dby_ogl_freedreno_x64.dll'
    "$out\umd\mesa\arm64\dby_ogl_zink.dll"                = 'dby_ogl_zink.dll'
    "$out\umd\mesa\x64\dby_ogl_zink_x64.dll"              = 'dby_ogl_zink_x64.dll'
    "$out\umd\mesa\x86\dby_ogl_x86.dll"                   = 'dby_ogl_x86.dll'
    "$out\umd\mesa\x86\dby_ogl_freedreno_x86.dll"         = 'dby_ogl_freedreno_x86.dll'
    "$out\umd\mesa\x86\dby_ogl_zink_x86.dll"              = 'dby_ogl_zink_x86.dll'
    "$root\src\dbygpu.inf"                                = 'dbygpu.inf'
}

foreach ($srcFile in $copyMap.Keys) {
    if (-not (Test-Path $srcFile)) { throw "Missing source artifact: $srcFile" }
    Copy-Item $srcFile (Join-Path $pkgFull $copyMap[$srcFile]) -Force
}

Write-Host '[3/5] Verifying 1:1 INF vs pkg-full file set...'
wsl.exe -u root bash -lc "python3 /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/umd/verify_stack.py --arch all --check-pkg-full"
if ($LASTEXITCODE -ne 0) { throw 'verify_stack.py --check-pkg-full failed' }

Write-Host '[4/5] Generating and signing dbygpu.cat...'
& $inf2cat "/driver:$pkgFull" /os:10_VB_ARM64 /verbose
if ($LASTEXITCODE -ne 0) {
    Write-Warning 'Inf2Cat 10_VB_ARM64 failed, retrying with 10_RS5_ARM64...'
    & $inf2cat "/driver:$pkgFull" /os:10_RS5_ARM64 /verbose
    if ($LASTEXITCODE -ne 0) { throw 'Inf2Cat failed' }
}

& $sign sign /fd SHA256 /sha1 $cert /v "$pkgFull\dbygpu.cat"
if ($LASTEXITCODE -ne 0) { throw 'signtool failed on dbygpu.cat' }

Write-Host '[5/5] Writing out\pkg-full\MANIFEST.json...'
$entries = @()
Get-ChildItem $pkgFull -File | Sort-Object Name | ForEach-Object {
    if ($_.Name -ne 'MANIFEST.json') {
        $entries += [ordered]@{
            name   = $_.Name
            bytes  = $_.Length
            sha256 = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
}
$manifest = [ordered]@{
    generated_at = (Get-Date).ToString('o')
    cert_sha1    = $cert
    file_count   = $entries.Count
    files        = $entries
}
$manifest | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $pkgFull 'MANIFEST.json') -Encoding UTF8
Write-Host "PACKAGE_FULL_DBY_OK: files=$($entries.Count) cat=$pkgFull\dbygpu.cat"
