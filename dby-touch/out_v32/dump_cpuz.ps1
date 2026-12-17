Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class Win32UI {
  public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr hWndParent, EnumProc lpEnumFunc, IntPtr lParam);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr hWnd, StringBuilder sb, int max);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder sb, int max);
  [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr hWnd);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
  public static List<string> Dump(IntPtr root) {
    var list = new List<string>();
    EnumChildWindows(root, (h, l) => {
      if (!IsWindowVisible(h)) return true;
      var cls = new StringBuilder(128); GetClassName(h, cls, 128);
      var txt = new StringBuilder(256); GetWindowText(h, txt, 256);
      int id = GetDlgCtrlID(h);
      list.Add(string.Format("hwnd={0} id={1} cls={2} txt=[{3}]", h.ToInt64(), id, cls, txt));
      return true;
    }, IntPtr.Zero);
    return list;
  }
}
"@
$p = Get-Process cpuz_arm64 -ErrorAction Stop | Select-Object -First 1
$h = $p.MainWindowHandle
"MAIN_HWND=$h" | Out-File -Encoding UTF8 C:\test\cpuz_ui.txt
[Win32UI]::Dump($h) | Out-File -Append -Encoding UTF8 C:\test\cpuz_ui.txt
