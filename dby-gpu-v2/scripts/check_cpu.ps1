$code = @'
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
public class CpuBench {
    [DllImport("kernel32.dll")] public static extern IntPtr GetCurrentThread();
    [DllImport("kernel32.dll")] public static extern IntPtr SetThreadAffinityMask(IntPtr hThread, IntPtr mask);
    public static double Run(int core) {
        SetThreadAffinityMask(GetCurrentThread(), (IntPtr)(1L << core));
        var sw = Stopwatch.StartNew();
        long s = 0;
        for (int i = 0; i < 50000000; i++) s += (i ^ (s >> 3));
        sw.Stop();
        if (s == 123456789) Console.Write(s);
        return sw.Elapsed.TotalMilliseconds;
    }
}
'@
Add-Type -TypeDefinition $code
Write-Output ("Core0(Silver)_ms=" + [math]::Round([CpuBench]::Run(0), 1))
Write-Output ("Core4(Gold)_ms="   + [math]::Round([CpuBench]::Run(4), 1))
Write-Output ("Core7(Prime)_ms="  + [math]::Round([CpuBench]::Run(7), 1))
