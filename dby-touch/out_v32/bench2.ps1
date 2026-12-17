Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @"
using System;using System.Text;using System.Collections.Generic;using System.Runtime.InteropServices;using System.Drawing;
public class B{
 public delegate bool EP(IntPtr h,IntPtr l);
 [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p,EP f,IntPtr l);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h,StringBuilder s,int m);
 [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr h);
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
 [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h,out R r);
 [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h,IntPtr d,uint f);
 [StructLayout(LayoutKind.Sequential)] public struct R{public int L,T,R1,B;}
 public static Dictionary<int,IntPtr> Find(IntPtr r){var d=new Dictionary<int,IntPtr>();EnumChildWindows(r,(h,l)=>{if(IsWindowVisible(h)){int id=GetDlgCtrlID(h);if(id>0&&!d.ContainsKey(id))d[id]=h;}return true;},IntPtr.Zero);return d;}
 public static string Txt(IntPtr h){var s=new StringBuilder(64);GetWindowText(h,s,64);return s.ToString();}
 public static void Snap(IntPtr h,string p){R r;GetWindowRect(h,out r);using(var b=new Bitmap(r.R1-r.L,r.B-r.T)){using(var g=Graphics.FromImage(b)){IntPtr d=g.GetHdc();PrintWindow(h,d,2);g.ReleaseHdc(d);}b.Save(p);}}
}
"@
$p=Get-Process cpuz_arm64|Where-Object{$_.MainWindowHandle -ne 0}|Select -First 1
$h=$p.MainWindowHandle;$c=[B]::Find($h);$hB=$c[1038]
function RunB([int]$m,$png){
 $p.ProcessorAffinity=[IntPtr]$m;Start-Sleep -m 300
 [B]::PostMessage($hB,0x00F5,[IntPtr]::Zero,[IntPtr]::Zero)|Out-Null;Start-Sleep 3
 for($t=0;$t -lt 35;$t++){if([B]::Txt($hB) -eq 'Bench CPU'){break};Start-Sleep 1}
 Start-Sleep -m 400;[B]::Snap($h,$png)
}
RunB 0x80 "C:\test\c7.png"
RunB 0x10 "C:\test\c4.png"
$p.ProcessorAffinity=[IntPtr]0xFF
"DONE"|Out-File C:\test\b2.txt
