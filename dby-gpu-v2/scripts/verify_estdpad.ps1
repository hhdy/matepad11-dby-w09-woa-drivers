$klog = 'C:\Windows\elish-gpu-kmd.log'
Select-String -Path $klog -Pattern 'smmu|fault|DID NOT FINISH|broken|tdr' | ForEach-Object { $_.Line }
