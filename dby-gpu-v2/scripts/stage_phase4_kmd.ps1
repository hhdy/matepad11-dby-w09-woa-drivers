$ErrorActionPreference = 'Stop'
$dst = 'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys'
$src = 'C:\dbygpu\stage_phase4\dbygpu.sys'
$tmp = 'C:\dbygpu\stage_phase4\elishrgpu_0502.sys'
Copy-Item $src $tmp -Force
$sig = '[DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] public static extern bool MoveFileEx(string s, string d, int f);'
$t = Add-Type -MemberDefinition $sig -Name MF0502 -Namespace DbyStage -PassThru
$ok = $t::MoveFileEx($tmp, $dst, 5)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Host ("MoveFileEx(DELAY_UNTIL_REBOOT|REPLACE_EXISTING)=" + $ok + " err=" + $err)
if (-not $ok) { exit 1 }
Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager' -Name PendingFileRenameOperations | Select-Object -ExpandProperty PendingFileRenameOperations
