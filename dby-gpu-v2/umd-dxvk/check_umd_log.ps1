$klog = 'C:\Windows\elish-gpu-kmd-b.log'
Write-Host '=== STD ALLOC ==='
Select-String -Path $klog -Pattern 'std allocation|width x height|pitch|bytes|flip: buffer|flip:   waited' | Select-Object -First 40 | ForEach-Object { $_.Line }
