$ErrorActionPreference = "SilentlyContinue"
Write-Output "=== 1. LOADED SSDT IN REGISTRY ==="
Get-ChildItem "HKLM:\HARDWARE\ACPI\SSDT" -Recurse | Where-Object { $_.Property -contains "00000000" } | ForEach-Object {
    $b = (Get-ItemProperty $_.PSPath)."00000000"
    Write-Output ("{0}: {1} bytes" -f $_.PSPath, $b.Length)
}

Write-Output "=== 2. Kernel-Processor-Power EVENTS (LAST 12) ==="
Get-WinEvent -FilterHashtable @{ LogName='System'; ProviderName='Microsoft-Windows-Kernel-Processor-Power' } -MaxEvents 12 | ForEach-Object {
    Write-Output ("[{0}] ID={1} Lvl={2}: {3}" -f $_.TimeCreated.ToString("HH:mm:ss"), $_.Id, $_.LevelDisplayName, ($_.Message -replace "\r?\n", " | "))
}

Write-Output "=== 3. ACPI / FxPPM WARNINGS OR ERRORS (LAST 10) ==="
Get-WinEvent -FilterHashtable @{ LogName='System'; Level=1,2,3 } -MaxEvents 50 | Where-Object { $_.ProviderName -match "ACPI|Processor|Power|Kernel-PnP" } | Select-Object -First 10 | ForEach-Object {
    Write-Output ("[{0}] {1} ID={2}: {3}" -f $_.TimeCreated.ToString("HH:mm:ss"), $_.ProviderName, $_.Id, ($_.Message -replace "\r?\n", " | "))
}

Write-Output "=== 4. CallNtPowerInformation(11) & Win32_Processor ==="
$cs = @"
using System;
using System.Runtime.InteropServices;
public struct PPI { public uint N, MaxMhz, CurMhz, LimMhz, MaxIdle, CurIdle; }
public class PI {
    [DllImport("powrprof.dll")] public static extern uint CallNtPowerInformation(int L, IntPtr a, uint b, IntPtr c, uint d);
    public static PPI[] Get() {
        int sz = Marshal.SizeOf(typeof(PPI));
        IntPtr p = Marshal.AllocHGlobal(sz * 8);
        CallNtPowerInformation(11, IntPtr.Zero, 0, p, (uint)(sz * 8));
        var r = new PPI[8];
        for (int i = 0; i < 8; i++) r[i] = Marshal.PtrToStructure<PPI>(IntPtr.Add(p, i * sz));
        Marshal.FreeHGlobal(p);
        return r;
    }
}
"@
Add-Type -TypeDefinition $cs
[PI]::Get() | ForEach-Object { Write-Output ("CPU{0}: Max={1}, Cur={2}, Lim={3}" -f $_.N, $_.MaxMhz, $_.CurMhz, $_.LimMhz) }
Get-CimInstance Win32_Processor | Select-Object Name, CurrentClockSpeed, MaxClockSpeed | Format-List

Write-Output "=== 5. PERF COUNTERS ==="
(Get-Counter "\Processor Information(*)\Processor Frequency" -MaxSamples 1).CounterSamples | Where-Object { $_.Path -match "0,\d|_total" } | ForEach-Object {
    Write-Output ("{0} = {1:F1}" -f ($_.Path -replace "^\\\\[^\\]+",""), $_.CookedValue)
}

Write-Output "=== 6. DBYG0332 GPU IRQ CHECK ==="
Get-PnpDevice | Where-Object { $_.InstanceId -match "DBYG0332" } | Select-Object Status, FriendlyName, InstanceId | Format-Table -AutoSize
