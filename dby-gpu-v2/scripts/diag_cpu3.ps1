$ErrorActionPreference = "SilentlyContinue"
$cs = @"
using System;
using System.Runtime.InteropServices;
public struct PROCESSOR_POWER_INFORMATION {
    public uint Number;
    public uint MaxMhz;
    public uint CurrentMhz;
    public uint MhzLimit;
    public uint MaxIdleState;
    public uint CurrentIdleState;
}
public class PwrInfo {
    [DllImport("powrprof.dll", SetLastError=true)]
    public static extern uint CallNtPowerInformation(
        int InformationLevel, IntPtr lpInputBuffer, uint nInputBufferSize,
        IntPtr lpOutputBuffer, uint nOutputBufferSize);
    public static PROCESSOR_POWER_INFORMATION[] Get(int count) {
        int sz = Marshal.SizeOf(typeof(PROCESSOR_POWER_INFORMATION));
        IntPtr buf = Marshal.AllocHGlobal(sz * count);
        uint st = CallNtPowerInformation(11, IntPtr.Zero, 0, buf, (uint)(sz * count));
        var res = new PROCESSOR_POWER_INFORMATION[count];
        for (int i = 0; i < count; i++) {
            res[i] = Marshal.PtrToStructure<PROCESSOR_POWER_INFORMATION>(IntPtr.Add(buf, i * sz));
        }
        Marshal.FreeHGlobal(buf);
        return res;
    }
}
"@
Add-Type -TypeDefinition $cs
Write-Output "=== CallNtPowerInformation(ProcessorInformation=11) ==="
[PwrInfo]::Get(8) | ForEach-Object {
    Write-Output ("CPU{0}: MaxMhz={1}, CurrentMhz={2}, MhzLimit={3}, MaxIdle={4}, CurIdle={5}" -f $_.Number, $_.MaxMhz, $_.CurrentMhz, $_.MhzLimit, $_.MaxIdleState, $_.CurrentIdleState)
}

Write-Output "=== ACPI TABLES IN REGISTRY (SSD1, SSDT) ==="
foreach ($t in @("SSD1","SSDT")) {
    Get-ChildItem "HKLM:\HARDWARE\ACPI\$t" -Recurse | Where-Object { $_.Property -contains "00000000" } | ForEach-Object {
        $b = (Get-ItemProperty $_.PSPath)."00000000"
        Write-Output ("{0}: {1} bytes" -f $_.PSPath, $b.Length)
    }
}
