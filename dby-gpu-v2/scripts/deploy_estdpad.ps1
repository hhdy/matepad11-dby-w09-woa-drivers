$ErrorActionPreference = 'Stop'
$bk = 'C:\Users\god\backup_pre_estdpad'
New-Item -ItemType Directory -Force -Path $bk | Out-Null

$kmdDst = 'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys'
$kmdSrc = 'C:\Users\god\stage_estdpad\dbygpu.sys'
$kmdTmp = 'C:\Users\god\stage_estdpad\elishrgpu_next.sys'

# Backup current binaries
Copy-Item -Force $kmdDst "$bk\elishrgpu.sys"
Copy-Item -Force 'C:\Windows\System32\dby_d3d11umd.dll' "$bk\dby_d3d11umd.dll"
if (Test-Path 'C:\Windows\System32\dby_d3d11umd_x64.dll') { Copy-Item -Force 'C:\Windows\System32\dby_d3d11umd_x64.dll' "$bk\dby_d3d11umd_x64.dll" }
if (Test-Path 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll') { Copy-Item -Force 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll' "$bk\dby_d3d11umd_x86.dll" }

$sig = '[DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] public static extern bool MoveFileEx(string s, string d, int f);'
$mf = Add-Type -MemberDefinition $sig -Name MFDeploy -Namespace DbyStage -PassThru

# Stage KMD for reboot replace
Copy-Item -Force $kmdSrc $kmdTmp
$ok = $mf::MoveFileEx($kmdTmp, $kmdDst, 5)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Output ("KMD_STAGE_OK=" + $ok + " err=" + $err)
if (-not $ok) { exit 1 }

function Replace-LockedFile($src, $dst) {
    $old = "$dst.old_deploy"
    if (Test-Path $old) { Remove-Item -Force $old -ErrorAction SilentlyContinue }
    if (Test-Path $dst) {
        try {
            Move-Item -Force $dst $old
            Copy-Item -Force $src $dst
            return "REPLACED_LIVE"
        } catch {
            $tmp = "$src.reboot_tmp"
            Copy-Item -Force $src $tmp
            $r = $mf::MoveFileEx($tmp, $dst, 5)
            return "STAGED_REBOOT_$r"
        }
    } else {
        Copy-Item -Force $src $dst
        return "COPIED_NEW"
    }
}

Write-Output ("UMD_ARM64=" + (Replace-LockedFile 'C:\Users\god\stage_estdpad\dby_d3d11umd.dll' 'C:\Windows\System32\dby_d3d11umd.dll'))
Write-Output ("UMD_X64=" + (Replace-LockedFile 'C:\Users\god\stage_estdpad\dby_d3d11umd_x64.dll' 'C:\Windows\System32\dby_d3d11umd_x64.dll'))
Write-Output ("UMD_X86=" + (Replace-LockedFile 'C:\Users\god\stage_estdpad\dby_d3d11umd_x86.dll' 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll'))

Remove-Item -Force 'C:\Users\Public\dby_d3d11_*.log' -ErrorAction SilentlyContinue
Write-Output 'DEPLOY_OK_REBOOTING'
shutdown /r /t 2 /f
