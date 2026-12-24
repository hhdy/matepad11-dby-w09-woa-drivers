$p = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-055d2b-noguard'
Write-Output '=== trial-055d2b-noguard files ==='
Get-ChildItem $p -Recurse -File | Where-Object { $_.Extension -in '.dll','.sys','.md','.diff','.txt','.c','.h' } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 25 | ForEach-Object {
        $rel = $_.FullName.Substring($p.Length + 1)
        $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash
        Write-Output "$rel | $($_.Length) B | $($_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')) | $h"
    }

Write-Output ''
Write-Output '=== grep 055d2b in docs ==='
Get-ChildItem 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\docs' -Filter '*.md' |
    Select-String -Pattern '055d2b|055D2b|noguard' -SimpleMatch:$false | Select-Object -First 20 | ForEach-Object {
        Write-Output "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())"
    }
