$ErrorActionPreference = 'Stop'

$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\export_gpu_drivers'
$textExts = @(
    '.c', '.h', '.cpp', '.cc', '.cxx', '.hpp', '.hh',
    '.inf', '.def', '.rc', '.in', '.asm', '.s', '.inc', '.patch', '.rst',
    '.md', '.txt', '.sh', '.ps1', '.bat', '.cmd', '.py',
    '.cmake', '.mk', '.json', '.toml', '.yml', '.yaml', '.ini', '.xml', '.cfg',
    '.glsl', '.hlsl', '.vert', '.frag', '.comp'
)
$textNames = @('Makefile', 'CMakeLists.txt', 'meson.build', 'meson_options.txt', 'LICENSE', 'README', '.gitignore')

function Export-TreeToTxt {
    param(
        [string]$SrcDir,
        [string]$OutFile,
        [string]$Title
    )
    $allFiles = Get-ChildItem -Path $SrcDir -Recurse -File | Sort-Object FullName
    $included = New-Object System.Collections.Generic.List[System.IO.FileInfo]
    $skipped = New-Object System.Collections.Generic.List[string]

    foreach ($f in $allFiles) {
        if ($f.Name -eq 'MANIFEST.txt') { continue }
        $ext = $f.Extension.ToLowerInvariant()
        $isText = ($textExts -contains $ext) -or ($textNames -contains $f.Name)
        if (-not $isText) {
            $skipped.Add($f.FullName.Substring($SrcDir.Length).TrimStart('\'))
            continue
        }
        $bytes = [System.IO.File]::ReadAllBytes($f.FullName)
        $hasNull = $false
        $checkLen = [Math]::Min($bytes.Length, 8192)
        for ($i = 0; $i -lt $checkLen; $i++) {
            if ($bytes[$i] -eq 0) { $hasNull = $true; break }
        }
        if ($hasNull) {
            $skipped.Add($f.FullName.Substring($SrcDir.Length).TrimStart('\'))
            continue
        }
        $included.Add($f)
    }

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $sw = New-Object System.IO.StreamWriter($OutFile, $false, $utf8NoBom)
    try {
        $sw.WriteLine('################################################################################')
        $sw.WriteLine("# $Title")
        $sw.WriteLine("# Exported: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')")
        $sw.WriteLine("# Total Included Files: $($included.Count) | Skipped Non-Text: $($skipped.Count)")
        $sw.WriteLine('################################################################################')
        $sw.WriteLine('')
        $sw.WriteLine('=== TABLE OF CONTENTS ===')
        foreach ($f in $included) {
            $rel = $f.FullName.Substring($SrcDir.Length).TrimStart('\')
            $sw.WriteLine("- $rel ($($f.Length) bytes)")
        }
        if ($skipped.Count -gt 0) {
            $sw.WriteLine('')
            $sw.WriteLine('=== SKIPPED NON-TEXT FILES ===')
            foreach ($s in $skipped) {
                $sw.WriteLine("- $s")
            }
        }
        $sw.WriteLine('')

        foreach ($f in $included) {
            $rel = $f.FullName.Substring($SrcDir.Length).TrimStart('\')
            $sw.WriteLine('================================================================================')
            $sw.WriteLine("FILE: $rel ($($f.Length) bytes)")
            $sw.WriteLine('================================================================================')
            $content = [System.IO.File]::ReadAllText($f.FullName, [System.Text.Encoding]::UTF8)
            $sw.WriteLine($content)
            if (-not $content.EndsWith("`n")) {
                $sw.WriteLine('')
            }
            $sw.WriteLine('')
        }
    } finally {
        $sw.Dispose()
    }

    $fi = Get-Item $OutFile
    $mb = [math]::Round($fi.Length / 1MB, 2)
    $lines = (Get-Content -Path $OutFile).Count
    $hash = (Get-FileHash -Path $OutFile -Algorithm SHA256).Hash
    Write-Output "$($fi.FullName) | $mb MB ($($fi.Length) bytes) | $lines lines | $($included.Count) files included, $($skipped.Count) skipped | SHA256: $hash"
    if ($skipped.Count -gt 0) {
        Write-Output "  Skipped: $($skipped -join ', ')"
    }
}

Export-TreeToTxt `
    -SrcDir (Join-Path $root 'MatePad11_DBY-W09_GPU_0x0556\src') `
    -OutFile (Join-Path $root 'MatePad11_DBY-W09_GPU_0x0556_ALL_SRC.txt') `
    -Title 'MatePad 11 (DBY-W09, SM8250 / Adreno 650 rev2) GPU Driver 0x0556 - Full Source'

Export-TreeToTxt `
    -SrcDir (Join-Path $root 'XiaomiPad6SPro_Ref_GPU') `
    -OutFile (Join-Path $root 'XiaomiPad6SPro_Ref_GPU_ALL_SRC.txt') `
    -Title 'Xiaomi Pad 6S Pro Reference GPU Driver (Adreno740) - Full Source'
