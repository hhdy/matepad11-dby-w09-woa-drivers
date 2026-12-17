param(
    [int]$Percent = -1,
    [switch]$Off,
    [switch]$On,
    [switch]$Info,
    [switch]$Tray
)

$ErrorActionPreference = 'Continue'
$LogPath = 'C:\Windows\Temp\dby_brightness.log'

function Write-Log([string]$m) {
    try {
        $line = ('{0} {1}' -f (Get-Date -Format 'HH:mm:ss'), $m)
        Add-Content -LiteralPath $LogPath -Value $line -ErrorAction SilentlyContinue
    } catch { }
}

Write-Log ("start args: Percent=$Percent Off=$Off On=$On Info=$Info Tray=$Tray")

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

[StructLayout(LayoutKind.Sequential)]
public struct DbyBlInfo {
    public uint chipAddr;
    public uint chipType;
    public uint maxLevel;
    public uint minLevel;
    public uint curLevel;
    public uint percent;
    public uint blOff;
    public uint rawCtrl;
}

public static class DbyBlNative {
    public const uint IOCTL_GET_INFO    = 0x00222000;
    public const uint IOCTL_SET_PERCENT = 0x00222004;
    public const uint IOCTL_SET_POWER   = 0x00222008;

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFile(string name, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr h, uint code, ref uint inVal, int inSz, IntPtr outBuf, int outSz, out int ret, IntPtr ovl);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(IntPtr h, uint code, IntPtr inBuf, int inSz, out DbyBlInfo outVal, int outSz, out int ret, IntPtr ovl);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr h);

    public static IntPtr Open() {
        return CreateFile(@"\\.\DbyBacklight", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    }

    public static bool GetInfo(out DbyBlInfo info) {
        info = new DbyBlInfo();
        IntPtr h = Open();
        if (h == (IntPtr)(-1)) return false;
        int ret;
        bool ok = DeviceIoControl(h, IOCTL_GET_INFO, IntPtr.Zero, 0, out info, Marshal.SizeOf(typeof(DbyBlInfo)), out ret, IntPtr.Zero);
        CloseHandle(h);
        return ok;
    }

    public static bool SetPercent(uint pct) {
        IntPtr h = Open();
        if (h == (IntPtr)(-1)) return false;
        int ret;
        bool ok = DeviceIoControl(h, IOCTL_SET_PERCENT, ref pct, 4, IntPtr.Zero, 0, out ret, IntPtr.Zero);
        CloseHandle(h);
        return ok;
    }

    public static bool SetPower(uint on) {
        IntPtr h = Open();
        if (h == (IntPtr)(-1)) return false;
        int ret;
        bool ok = DeviceIoControl(h, IOCTL_SET_POWER, ref on, 4, IntPtr.Zero, 0, out ret, IntPtr.Zero);
        CloseHandle(h);
        return ok;
    }
}
"@

$names = @{ 0='NONE'; 1='LP8556'; 2='SYH62758'; 3='MP3314'; 4='RT8555'; 5='RT4539' }

if ($Off) {
    if ([DbyBlNative]::SetPower(0)) { Write-Host "Backlight OFF"; Write-Log "power off ok" } else { Write-Host "ERROR: power off failed"; Write-Log "power off FAILED" }
    exit
}
if ($On) {
    if ([DbyBlNative]::SetPower(1)) { Write-Host "Backlight ON"; Write-Log "power on ok" } else { Write-Host "ERROR: power on failed"; Write-Log "power on FAILED" }
    exit
}
if ($Percent -ge 1 -and $Percent -le 100) {
    if ([DbyBlNative]::SetPercent([uint32]$Percent)) { Write-Host "Brightness = $Percent%"; Write-Log "set $Percent% ok" } else { Write-Host "ERROR: set brightness failed"; Write-Log "set $Percent% FAILED" }
    exit
}

if ($Tray) {
    $createdNew = $false
    $mutex = New-Object System.Threading.Mutex($true, 'Global\DBY_W09_BrightnessTray', [ref]$createdNew)
    if (-not $createdNew) { Write-Log 'another tray instance already running, exit'; exit }

    try {
        Add-Type -AssemblyName System.Windows.Forms
        Add-Type -AssemblyName System.Drawing
        [System.Windows.Forms.Application]::EnableVisualStyles()

        # Sun icon for the notification area
        $bmp = New-Object System.Drawing.Bitmap(32, 32)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.Clear([System.Drawing.Color]::Transparent)
        $pen = New-Object System.Drawing.Pen([System.Drawing.Color]::White, 2.6)
        $brush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
        $g.FillEllipse($brush, 10, 10, 12, 12)
        for ($a = 0; $a -lt 8; $a++) {
            $rad = $a * [Math]::PI / 4.0
            $x1 = [float](16 + 9 * [Math]::Cos($rad))
            $y1 = [float](16 + 9 * [Math]::Sin($rad))
            $x2 = [float](16 + 14 * [Math]::Cos($rad))
            $y2 = [float](16 + 14 * [Math]::Sin($rad))
            $g.DrawLine($pen, $x1, $y1, $x2, $y2)
        }
        $g.Dispose()
        $trayIcon = [System.Drawing.Icon]::FromHandle($bmp.GetHicon())

        # Frameless dark popup slider anchored to bottom-right
        $popup = New-Object System.Windows.Forms.Form
        $popup.FormBorderStyle = 'None'
        $popup.ShowInTaskbar = $false
        $popup.TopMost = $true
        $popup.StartPosition = 'Manual'
        $popup.Size = New-Object System.Drawing.Size(340, 100)
        $popup.BackColor = [System.Drawing.Color]::FromArgb(32, 32, 32)

        $lbl = New-Object System.Windows.Forms.Label
        $lbl.Location = New-Object System.Drawing.Point(18, 12)
        $lbl.Size = New-Object System.Drawing.Size(300, 26)
        $lbl.ForeColor = [System.Drawing.Color]::White
        $lbl.Font = New-Object System.Drawing.Font('Segoe UI', 11)
        $lbl.Text = 'Brightness'
        $popup.Controls.Add($lbl)

        $tb = New-Object System.Windows.Forms.TrackBar
        $tb.Location = New-Object System.Drawing.Point(14, 46)
        $tb.Size = New-Object System.Drawing.Size(312, 45)
        $tb.Minimum = 5
        $tb.Maximum = 100
        $tb.TickStyle = 'None'
        $tb.BackColor = [System.Drawing.Color]::FromArgb(32, 32, 32)
        $tb.Add_Scroll({
            [void][DbyBlNative]::SetPercent([uint32]$tb.Value)
            $lbl.Text = ('Brightness: {0}%' -f $tb.Value)
        })
        $popup.Controls.Add($tb)
        $popup.Add_Deactivate({ $popup.Hide() })

        $ni = New-Object System.Windows.Forms.NotifyIcon
        $ni.Icon = $trayIcon
        $ni.Text = 'MatePad 11 Brightness'
        $ni.Visible = $true

        $menu = New-Object System.Windows.Forms.ContextMenuStrip
        foreach ($p in @(20, 40, 60, 80, 100)) {
            $item = $menu.Items.Add(('Brightness {0}%' -f $p))
            $item.Tag = $p
            $item.Add_Click({
                $v = [uint32]$this.Tag
                [void][DbyBlNative]::SetPercent($v)
                $ni.Text = ('Brightness {0}%' -f $v)
            })
        }
        [void]$menu.Items.Add('-')
        $exitItem = $menu.Items.Add('Exit')
        $exitItem.Add_Click({
            $ni.Visible = $false
            $ni.Dispose()
            $popup.Close()
            [System.Windows.Forms.Application]::Exit()
        })
        $ni.ContextMenuStrip = $menu

        $ni.Add_MouseClick({
            param($s, $e)
            if ($e.Button -eq [System.Windows.Forms.MouseButtons]::Left) {
                if ($popup.Visible) {
                    $popup.Hide()
                } else {
                    $cur = New-Object DbyBlInfo
                    if ([DbyBlNative]::GetInfo([ref]$cur)) {
                        $v = [Math]::Max(5, [Math]::Min(100, [int]$cur.percent))
                        $tb.Value = $v
                        $lbl.Text = ('Brightness: {0}%' -f $v)
                    }
                    $wa = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
                    $popup.Location = New-Object System.Drawing.Point(($wa.Right - $popup.Width - 12), ($wa.Bottom - $popup.Height - 12))
                    $popup.Show()
                    $popup.Activate()
                }
            }
        })

        Write-Log 'tray icon created, entering message loop'
        [System.Windows.Forms.Application]::Run()
        Write-Log 'tray message loop exited'
        $mutex.ReleaseMutex()
    } catch {
        Write-Log ('TRAY EXCEPTION: ' + $_.Exception.Message)
        try { $mutex.ReleaseMutex() } catch { }
    }
    exit
}

$curInfo = New-Object DbyBlInfo
if ([DbyBlNative]::GetInfo([ref]$curInfo)) {
    Write-Host ('IC={0} (0x{1:X2}) Level=0x{2:X}/0x{3:X} ({4}%) Off={5} Ctrl=0x{6:X2}' -f `
        $names[[int]$curInfo.chipType], $curInfo.chipAddr, $curInfo.curLevel, $curInfo.maxLevel, $curInfo.percent, $curInfo.blOff, $curInfo.rawCtrl)
} else {
    Write-Host 'ERROR: cannot open \\.\DbyBacklight (is dby-touch v1.0.0.5 installed?)'
    Write-Log 'GetInfo FAILED - device not openable'
}
