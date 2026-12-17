$ErrorActionPreference = 'Stop'
$bk = 'C:\Users\god\backup_pre_3fb'
New-Item -ItemType Directory -Force -Path $bk | Out-Null

$kmdStore = 'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys'
$kmdSys   = 'C:\Windows\System32\drivers\elishrgpu.sys'
$stage    = 'C:\Users\god\stage_3fb'

# Backup current binaries
Copy-Item -Force $kmdStore "$bk\elishrgpu.sys"
Copy-Item -Force 'C:\Windows\System32\dby_d3d11umd.dll' "$bk\dby_d3d11umd.dll"
if (Test-Path 'C:\Windows\System32\dby_d3d11umd_x64.dll') { Copy-Item -Force 'C:\Windows\System32\dby_d3d11umd_x64.dll' "$bk\dby_d3d11umd_x64.dll" }
if (Test-Path 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll') { Copy-Item -Force 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll' "$bk\dby_d3d11umd_x86.dll" }

$sig = '[DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] public static extern bool MoveFileEx(string s, string d, int f);'
$mf = Add-Type -MemberDefinition $sig -Name MFDeploy3FB -Namespace DbyStage3FB -PassThru

function Replace-LockedFile($src, $dst) {
    $old = "$dst.old_deploy"
    if (Test-Path $old) { Remove-Item -Force $old -ErrorAction SilentlyContinue }
    if (Test-Path $dst) {
        try {
            Move-Item -Force $dst $old
            Copy-Item -Force $src $dst
            return "REPLACED_LIVE"
        } catch {
            $tmp = "$src.reboot_$([System.IO.Path]::GetRandomFileName())"
            Copy-Item -Force $src $tmp
            $r = $mf::MoveFileEx($tmp, $dst, 5)
            return "STAGED_REBOOT_$r"
        }
    } else {
        Copy-Item -Force $src $dst
        return "COPIED_NEW"
    }
}

Write-Output ("KMD_STORE=" + (Replace-LockedFile "$stage\dbygpu.sys" $kmdStore))
Write-Output ("KMD_SYS="   + (Replace-LockedFile "$stage\dbygpu.sys" $kmdSys))
Write-Output ("UMD_ARM64=" + (Replace-LockedFile "$stage\dby_d3d11umd.dll" 'C:\Windows\System32\dby_d3d11umd.dll'))
Write-Output ("UMD_X64="   + (Replace-LockedFile "$stage\dby_d3d11umd_x64.dll" 'C:\Windows\System32\dby_d3d11umd_x64.dll'))
Write-Output ("UMD_X86="   + (Replace-LockedFile "$stage\dby_d3d11umd_x86.dll" 'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll'))

Remove-Item -Force 'C:\Users\Public\dby_d3d11_*.log' -ErrorAction SilentlyContinue
Write-Output 'DEPLOY_3FB_OK_REBOOTING'
shutdown /r /t 2 /f
