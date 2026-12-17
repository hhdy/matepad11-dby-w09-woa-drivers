param([switch]$Reneg)

$code = @"
using System;
using System.Runtime.InteropServices;
public static class DbyChgApi {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFile(string name, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr h, uint code, IntPtr inBuf, uint inSz, byte[] outBuf, uint outSz, out uint ret, IntPtr ov);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr h);
}
"@
Add-Type -TypeDefinition $code -ErrorAction SilentlyContinue

$h = [DbyChgApi]::CreateFile("\\.\DbyChg", [uint32]3221225472, 3, [IntPtr]::Zero, 3, 0, [IntPtr]::Zero)
if ($h -eq [IntPtr](-1)) {
    Write-Host "[ERROR] Cannot open \\.\DbyChg. Is dby-chg service running?" -ForegroundColor Red
    exit 1
}

try {
    [uint32]$ret = 0
    if ($Reneg) {
        [void][DbyChgApi]::DeviceIoControl($h, 0x00222044, [IntPtr]::Zero, 0, $null, 0, [ref]$ret, [IntPtr]::Zero)
        Write-Host "Triggered PD renegotiation, waiting 2s..."
        Start-Sleep -Seconds 2
    }
    $buf = New-Object byte[] 40
    $ok = [DbyChgApi]::DeviceIoControl($h, 0x00222040, [IntPtr]::Zero, 0, $buf, 40, [ref]$ret, [IntPtr]::Zero)
    if (-not $ok -or $ret -lt 40) {
        Write-Host "[ERROR] IOCTL_DBY_CHG_STATUS failed (ret=$ret)" -ForegroundColor Red
        exit 1
    }

    $usbinSts   = $buf[0]
    $snkSts     = $buf[1]
    $miscSts    = $buf[2]
    $apsdSts    = $buf[3]
    $apsdRes    = $buf[4]
    $chgrSts1   = $buf[5]
    $allowCfg   = $buf[6]
    $iclOpt     = $buf[7]
    $iclCfgMa   = [int]$buf[8] * 50
    $fccCfgMa   = [int]$buf[9] * 50
    $aiclIclMa  = [int]$buf[10] * 50
    $fvMv       = 3600 + [int]$buf[11] * 10
    $pdRw       = $buf[12]
    $chgrRw     = $buf[13]
    $pdState    = $buf[14]
    $pdPdos     = $buf[15]
    $pdMv       = [BitConverter]::ToUInt32($buf, 16)
    $pdMa       = [BitConverter]::ToUInt32($buf, 20)
    $vbatMv     = [BitConverter]::ToUInt32($buf, 24)
    $ibatMa     = [BitConverter]::ToInt32($buf, 28)
    $tempC      = [BitConverter]::ToInt32($buf, 32)
    $socPct     = [BitConverter]::ToUInt32($buf, 36)

    $pdNames = @("idle", "listening", "requested", "contracted", "no_pd")
    $pdName = if ($pdState -lt $pdNames.Length) { $pdNames[$pdState] } else { "unknown($pdState)" }
    $powerW = [Math]::Round(([double]$vbatMv * [Math]::Abs($ibatMa)) / 1000000.0, 2)
    $dirStr = if ($ibatMa -lt 0) { "CHARGING" } elseif ($ibatMa -gt 0) { "DISCHARGING" } else { "IDLE" }

    Write-Host "=== DBY-W09 PM8150B Charger & PD Status ==="
    Write-Host ("Battery   : {0}% | Vbat={1} mV | Ibat={2} mA ({3}, {4} W) | Temp={5} C" -f $socPct, $vbatMv, $ibatMa, $dirStr, $powerW, $tempC)
    Write-Host ("SPMI RW   : CHGR/USBIN={0} | PDPHY(0x1700)={1}" -f $chgrRw, $pdRw)
    Write-Host ("USB-PD    : state={0} | PDOs={1} | contract={2} mV / {3} mA" -f $pdName, $pdPdos, $pdMv, $pdMa)
    Write-Host ("SMB5      : USBIN=0x{0:X2} (plug={1}) | TypeC_SNK=0x{2:X2} | MISC=0x{3:X2} | APSD=0x{4:X2}/0x{5:X2}" -f $usbinSts, (($usbinSts -band 0x10) -ne 0), $snkSts, $miscSts, $apsdSts, $apsdRes)
    Write-Host ("Limits    : Allow=0x{0:X2} | ICL_OPT=0x{1:X2} | ICL_CFG={2} mA | AICL_STS={3} mA | FCC_CFG={4} mA | FV={5} mV" -f $allowCfg, $iclOpt, $iclCfgMa, $aiclIclMa, $fccCfgMa, $fvMv)
    Write-Host ("ChgrSts1  : 0x{0:X2}" -f $chgrSts1)

    $logPath = "$env:SystemRoot\Temp\dby_chg_diag.txt"
    if (Test-Path $logPath) {
        Write-Host "`n--- Recent dby_chg_diag.txt ---"
        Get-Content $logPath -Tail 12
    }
} finally {
    [void][DbyChgApi]::CloseHandle($h)
}
