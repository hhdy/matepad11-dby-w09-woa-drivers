$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$outRoot = Join-Path $root 'export_gpu_drivers'

if (Test-Path $outRoot) {
    Remove-Item -Path $outRoot -Recurse -Force
}
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null

function Invoke-RobocopyClean {
    param(
        [string]$Src,
        [string]$Dst,
        [string[]]$ExcludeDirs = @('.git'),
        [string[]]$ExcludeFiles = @()
    )
    if (-not (Test-Path $Src)) {
        Write-Warning "Missing source directory: $Src"
        return
    }
    New-Item -ItemType Directory -Path $Dst -Force | Out-Null
    $argsList = @($Src, $Dst, '/E', '/R:1', '/W:1', '/NFL', '/NDL', '/NJH', '/NJS', '/NP')
    if ($ExcludeDirs.Count -gt 0) {
        $argsList += '/XD'
        $argsList += $ExcludeDirs
    }
    if ($ExcludeFiles.Count -gt 0) {
        $argsList += '/XF'
        $argsList += $ExcludeFiles
    }
    & robocopy @argsList | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed ($LASTEXITCODE): $Src -> $Dst"
    }
}

function Get-DirStats {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return [PSCustomObject]@{ Files = 0; Bytes = 0 } }
    $items = Get-ChildItem -Path $Path -Recurse -File -Force
    $sum = ($items | Measure-Object -Property Length -Sum).Sum
    if ($null -eq $sum) { $sum = 0 }
    return [PSCustomObject]@{ Files = $items.Count; Bytes = [int64]$sum }
}

# 1. MatePad 11 (DBY-W09, SM8250 / Adreno 650 rev2) GPU Driver 0x0556
$mpName = 'MatePad11_DBY-W09_GPU_0x0556'
$mpDir = Join-Path $outRoot $mpName
$mpBin = Join-Path $mpDir 'bin'
$mpSrc = Join-Path $mpDir 'src'
New-Item -ItemType Directory -Path $mpBin -Force | Out-Null
New-Item -ItemType Directory -Path $mpSrc -Force | Out-Null

$binCopies = @(
    @{ Src = (Join-Path $root 'kmd\out\pkg\dbygpu.sys'); Dst = (Join-Path $mpBin 'dbygpu.sys') },
    @{ Src = (Join-Path $root 'kmd\out\pkg\dbygpu.inf'); Dst = (Join-Path $mpBin 'dbygpu.inf') },
    @{ Src = (Join-Path $root 'umd-dxvk\dby_d3d11umd_new.dll'); Dst = (Join-Path $mpBin 'dby_d3d11umd.dll') },
    @{ Src = (Join-Path $root 'umd-dxvk\dby_d3d11umd_x64_new.dll'); Dst = (Join-Path $mpBin 'dby_d3d11umd_x64.dll') },
    @{ Src = (Join-Path $root 'umd-dxvk\dby_d3d11umd_x86_new.dll'); Dst = (Join-Path $mpBin 'dby_d3d11umd_x86.dll') }
)

$mpManifest = New-Object System.Collections.Generic.List[string]
$mpManifest.Add('=== MatePad 11 (DBY-W09, SM8250 / Adreno 650 rev2) GPU Driver 0x0556 ===')
$mpManifest.Add("Exported: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')")
$mpManifest.Add('')
$mpManifest.Add('--- Binaries (bin/) ---')

foreach ($item in $binCopies) {
    if (Test-Path $item.Src) {
        Copy-Item -Path $item.Src -Destination $item.Dst -Force
        $fi = Get-Item $item.Dst
        $hash = (Get-FileHash -Path $item.Dst -Algorithm SHA256).Hash
        $mpManifest.Add("$($fi.Name) | $($fi.Length) bytes | SHA256: $hash")
    } else {
        Write-Warning "Missing binary: $($item.Src)"
        $mpManifest.Add("MISSING: $($item.Src)")
    }
}

# Clean source copies
Invoke-RobocopyClean -Src (Join-Path $root 'kmd\wddm') -Dst (Join-Path $mpSrc 'kmd\wddm') `
    -ExcludeDirs @('.git', 'out', 'obj', 'build') `
    -ExcludeFiles @('*.bak*', '*.orig', '*.tmp', '*.log', '*.obj', '*.pdb', '*.sys')
Invoke-RobocopyClean -Src (Join-Path $root 'kmd\hw_a650') -Dst (Join-Path $mpSrc 'kmd\hw_a650') `
    -ExcludeDirs @('.git', 'out', 'obj', 'build') `
    -ExcludeFiles @('*.bak*', '*.orig', '*.tmp', '*.log', '*.obj', '*.pdb')
Invoke-RobocopyClean -Src (Join-Path $root 'umd-dxvk') -Dst (Join-Path $mpSrc 'umd-dxvk') `
    -ExcludeDirs @('.git', 'out', 'dist_3fb', 'obj', 'build', 'build_arm64', 'build_x64', 'build_x86') `
    -ExcludeFiles @('*.bak*', '*.orig', '*.tmp', '*.log', '*.dll', '*.pdb', '*.zip', '*.tar*', '*.o', '*.a', '*.lib')

$mpManifest.Add('')
$mpManifest.Add('--- Sources (src/) ---')
foreach ($sub in @('kmd\wddm', 'kmd\hw_a650', 'umd-dxvk')) {
    $st = Get-DirStats (Join-Path $mpSrc $sub)
    $mb = [math]::Round($st.Bytes / 1MB, 2)
    $mpManifest.Add("$sub | $($st.Files) files | $mb MB ($($st.Bytes) bytes)")
}
Set-Content -Path (Join-Path $mpDir 'MANIFEST.txt') -Value ($mpManifest -join "`r`n") -Encoding UTF8

# 2. Xiaomi Pad 6S Pro Reference GPU Driver
$xmName = 'XiaomiPad6SPro_Ref_GPU'
$xmDir = Join-Path $outRoot $xmName
New-Item -ItemType Directory -Path $xmDir -Force | Out-Null

$xmRepos = @('Adreno740-KMD', 'Adreno740-D3D11-DXVK', 'Adreno740-D3D12-VKD3D', 'Adreno740-UMD-Mesa')
$xmManifest = New-Object System.Collections.Generic.List[string]
$xmManifest.Add('=== Xiaomi Pad 6S Pro Reference GPU Driver (Adreno740) ===')
$xmManifest.Add("Exported: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')")
$xmManifest.Add('')
$xmManifest.Add('--- Reference Repositories ---')

foreach ($repo in $xmRepos) {
    $srcRepo = Join-Path $root "ref\$repo"
    $dstRepo = Join-Path $xmDir $repo
    Invoke-RobocopyClean -Src $srcRepo -Dst $dstRepo -ExcludeDirs @('.git')
    $st = Get-DirStats $dstRepo
    $mb = [math]::Round($st.Bytes / 1MB, 2)
    $xmManifest.Add("$repo | $($st.Files) files | $mb MB ($($st.Bytes) bytes)")
}
Set-Content -Path (Join-Path $xmDir 'MANIFEST.txt') -Value ($xmManifest -join "`r`n") -Encoding UTF8

# 3. Create ZIP archives
$mpZip = Join-Path $outRoot "$mpName.zip"
$xmZip = Join-Path $outRoot "$xmName.zip"
[System.IO.Compression.ZipFile]::CreateFromDirectory($mpDir, $mpZip, [System.IO.Compression.CompressionLevel]::Optimal, $true)
[System.IO.Compression.ZipFile]::CreateFromDirectory($xmDir, $xmZip, [System.IO.Compression.CompressionLevel]::Optimal, $true)

# 4. Print summary
Write-Output '=== EXPORT COMPLETE ==='
Write-Output ($mpManifest -join "`r`n")
Write-Output ''
Write-Output ($xmManifest -join "`r`n")
Write-Output ''
Write-Output '--- ZIP Archives ---'
foreach ($z in @($mpZip, $xmZip)) {
    $fi = Get-Item $z
    $mb = [math]::Round($fi.Length / 1MB, 2)
    $hash = (Get-FileHash -Path $z -Algorithm SHA256).Hash
    Write-Output "$($fi.FullName) | $mb MB ($($fi.Length) bytes) | SHA256: $hash"
}
