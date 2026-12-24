Write-Host "=== CentralProcessor ~MHz ==="
0..7 | ForEach-Object {
    $p = Get-ItemProperty "HKLM:\HARDWARE\DESCRIPTION\System\CentralProcessor\$_"
    Write-Host ("CPU$_ : ~MHz=$($p.'~MHz') Name=$($p.ProcessorNameString)")
}
Write-Host "=== Perf Counters ==="
Get-Counter '\Processor Information(*)\% Processor Performance','\Processor Information(*)\Processor Frequency','\Processor Information(*)\% of Maximum Frequency' |
    Select-Object -ExpandProperty CounterSamples |
    ForEach-Object { Write-Host ("$($_.Path) = $([math]::Round($_.CookedValue,1))") }
Write-Host "=== Events (Timestamps) ==="
Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-Processor-Power'} -MaxEvents 12 |
    ForEach-Object { Write-Host ("$($_.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss.fff')) ID=$($_.Id) Task=$($_.Task)") }
Write-Host "=== NtQuerySystemInformation / Registry PPM ==="
Get-ChildItem "HKLM:\SYSTEM\CurrentControlSet\Control\Power\PowerSettings\54533251-82be-4824-96c1-47b60b740d00" -ErrorAction SilentlyContinue | Measure-Object | Select-Object -ExpandProperty Count
