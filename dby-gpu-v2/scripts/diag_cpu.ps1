$ErrorActionPreference = "SilentlyContinue"
Write-Output "=== 1. PER-CORE THROUGHPUT (CPU0 Silver / CPU4 Gold / CPU7 Prime) ==="
$code = @"
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
public class CpuProbe {
    [DllImport("kernel32.dll")] public static extern IntPtr GetCurrentThread();
    [DllImport("kernel32.dll")] public static extern UIntPtr SetThreadAffinityMask(IntPtr hThread, UIntPtr dwThreadAffinityMask);
    public static double BenchCore(int coreId, int ms) {
        SetThreadAffinityMask(GetCurrentThread(), (UIntPtr)(1UL << coreId));
        var sw = Stopwatch.StartNew();
        long ops = 0;
        ulong x = 0x123456789ABCDEF0UL;
        while (sw.ElapsedMilliseconds < ms) {
            for (int i = 0; i < 10000; i++) {
                x = x * 6364136223846793005UL + 1442695040888963407UL;
                x ^= (x >> 17);
            }
            ops += 10000;
        }
        return (double)ops / sw.Elapsed.TotalSeconds / 1e6;
    }
}
"@
Add-Type -TypeDefinition $code
foreach ($c in @(0, 4, 7)) {
    $mops = [CpuProbe]::BenchCore($c, 700)
    Write-Output ("Core {0} throughput: {1:F2} Mops/s" -f $c, $mops)
}

Write-Output "=== 2. ALL-CORE LOAD + PERF COUNTERS ==="
$jobs = @()
0..7 | ForEach-Object {
    $cid = $_
    $ps = [PowerShell]::Create().AddScript({
        param($codeStr, $id)
        Add-Type -TypeDefinition $codeStr
        [CpuProbe]::BenchCore($id, 3000) | Out-Null
    }).AddArgument($code).AddArgument($cid)
    $jobs += @{ PS = $ps; Handle = $ps.BeginInvoke() }
}
Start-Sleep -Milliseconds 1000
$paths = @(
    "\Processor Information(*)\Processor Frequency",
    "\Processor Information(*)\% Processor Performance",
    "\Processor Information(*)\% of Maximum Frequency",
    "\Processor Information(*)\% Performance Limit"
)
$samples = (Get-Counter -Counter $paths -SampleInterval 1 -MaxSamples 1).CounterSamples
foreach ($s in $samples) {
    if ($s.Path -match "0,\d|_total") {
        Write-Output ("{0} = {1:F1}" -f ($s.Path -replace "^\\\\[^\\]+",""), $s.CookedValue)
    }
}
foreach ($j in $jobs) { $j.PS.EndInvoke($j.Handle) | Out-Null; $j.PS.Dispose() }

Write-Output "=== 3. SMBIOS TYPE 4 (PROCESSOR) ==="
$raw = (Get-CimInstance -Namespace root\wmi -ClassName MSSmBios_RawSMBiosTables).SMBiosData
$i = 0
while ($i -lt $raw.Length - 4) {
    $type = $raw[$i]
    $len = $raw[$i+1]
    if ($type -eq 4 -and $len -ge 26) {
        $maxSpd = [BitConverter]::ToUInt16($raw, $i + 0x14)
        $curSpd = [BitConverter]::ToUInt16($raw, $i + 0x16)
        $extClk = [BitConverter]::ToUInt16($raw, $i + 0x12)
        Write-Output ("SMBIOS Type4 len={0}: ExtClk={1} MHz, MaxSpeed={2} MHz, CurrentSpeed={3} MHz" -f $len, $extClk, $maxSpd, $curSpd)
    }
    if ($type -eq 127) { break }
    $j = $i + $len
    while ($j -lt $raw.Length - 1 -and !($raw[$j] -eq 0 -and $raw[$j+1] -eq 0)) { $j++ }
    $i = $j + 2
}

Write-Output "=== 4. POWERCFG SUB_PROCESSOR ==="
powercfg /q SCHEME_CURRENT SUB_PROCESSOR | Select-String -Pattern "GUID:|AC|DC|0x" | Select-Object -First 80 | ForEach-Object { $_.Line }

Write-Output "=== 5. PEP / PPM / THERMAL DRIVERS ==="
Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\qcppep*" -ErrorAction SilentlyContinue | Select-Object PSChildName, ImagePath, Start | Format-List
Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\qcadc*" -ErrorAction SilentlyContinue | Select-Object PSChildName, ImagePath, Start | Format-List
Get-PnpDevice | Where-Object { $_.FriendlyName -match "Thermal|PEP|Power|Processor|Clock|OSM|CPR|RPM|PMIC|TSENS" -or $_.InstanceId -match "QCOM2519|QCOM25A2|ACPI0007|ACPI0010" } | Select-Object Status, Class, FriendlyName, InstanceId | Format-Table -AutoSize
