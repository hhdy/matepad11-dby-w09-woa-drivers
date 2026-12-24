$ErrorActionPreference = "SilentlyContinue"
$cs = @"
using System;
using System.Runtime.InteropServices;
public class AcpiDump {
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern uint EnumSystemFirmwareTables(uint provider, IntPtr buf, uint size);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern uint GetSystemFirmwareTable(uint provider, uint tableId, IntPtr buf, uint size);

    public static string[] ListTables() {
        uint prov = 0x41435049; // 'ACPI'
        uint sz = EnumSystemFirmwareTables(prov, IntPtr.Zero, 0);
        IntPtr p = Marshal.AllocHGlobal((int)sz);
        EnumSystemFirmwareTables(prov, p, sz);
        int n = (int)(sz / 4);
        string[] res = new string[n];
        for (int i = 0; i < n; i++) {
            byte[] b = new byte[4];
            Marshal.Copy(IntPtr.Add(p, i * 4), b, 0, 4);
            res[i] = System.Text.Encoding.ASCII.GetString(b);
        }
        Marshal.FreeHGlobal(p);
        return res;
    }

    public static byte[] GetTable(string sig) {
        uint prov = 0x41435049;
        byte[] sb = System.Text.Encoding.ASCII.GetBytes(sig);
        uint id = BitConverter.ToUInt32(sb, 0);
        uint sz = GetSystemFirmwareTable(prov, id, IntPtr.Zero, 0);
        if (sz == 0) return new byte[0];
        IntPtr p = Marshal.AllocHGlobal((int)sz);
        GetSystemFirmwareTable(prov, id, p, sz);
        byte[] data = new byte[sz];
        Marshal.Copy(p, data, 0, (int)sz);
        Marshal.FreeHGlobal(p);
        return data;
    }
}
"@
Add-Type -TypeDefinition $cs
Write-Output ("ACPI Tables: " + ([AcpiDump]::ListTables() -join ", "))
$gtdt = [AcpiDump]::GetTable("GTDT")
Write-Output ("GTDT length: " + $gtdt.Length)
if ($gtdt.Length -ge 96) {
    $cntCtrl = [BitConverter]::ToUInt64($gtdt, 36)
    $cntRead = [BitConverter]::ToUInt64($gtdt, 48)
    $platCount = [BitConverter]::ToUInt32($gtdt, 88)
    $platOff = [BitConverter]::ToUInt32($gtdt, 92)
    Write-Output ("GTDT CntControlBase=0x{0:X}, CntReadBase=0x{1:X}, PlatTimerCount={2}, PlatTimerOff={3}" -f $cntCtrl, $cntRead, $platCount, $platOff)
    if ($platCount -gt 0 -and $platOff -lt $gtdt.Length - 20) {
        $gtType = $gtdt[$platOff]
        $gtLen = [BitConverter]::ToUInt16($gtdt, $platOff + 1)
        $gtBase = [BitConverter]::ToUInt64($gtdt, $platOff + 4)
        $gtCount = [BitConverter]::ToUInt32($gtdt, $platOff + 12)
        $gtOff = [BitConverter]::ToUInt32($gtdt, $platOff + 16)
        Write-Output ("GT Block: type={0}, len={1}, CntCtlBase=0x{2:X}, TimerCount={3}, TimerOff={4}" -f $gtType, $gtLen, $gtBase, $gtCount, $gtOff)
        for ($k = 0; $k -lt $gtCount; $k++) {
            $to = $platOff + $gtOff + $k * 40
            if ($to + 24 -le $gtdt.Length) {
                $frame = $gtdt[$to]
                $cntBase = [BitConverter]::ToUInt64($gtdt, $to + 4)
                $cntEl0 = [BitConverter]::ToUInt64($gtdt, $to + 12)
                Write-Output ("  GT Frame {0}: CntBase=0x{1:X}, CntEL0Base=0x{2:X}" -f $frame, $cntBase, $cntEl0)
            }
        }
    }
}
