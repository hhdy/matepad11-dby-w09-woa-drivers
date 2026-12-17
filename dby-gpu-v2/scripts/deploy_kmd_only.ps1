$ErrorActionPreference = 'Stop'
$src = 'C:\Users\god\stage_3fb\dbygpu.sys'
$targets = @(
    'C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys',
    'C:\Windows\System32\drivers\elishrgpu.sys'
)
foreach ($dst in $targets) {
    $old = "$dst.old_deploy"
    if (Test-Path $old) { Remove-Item -Force $old -ErrorAction SilentlyContinue }
    if (Test-Path $dst) { Move-Item -Force $dst $old }
    Copy-Item -Force $src $dst
    Write-Output ($dst + '=' + (Get-FileHash $dst -Algorithm SHA256).Hash)
}
Remove-Item -Force 'C:\Users\Public\dby_d3d11_log.enable' -ErrorAction SilentlyContinue
Remove-Item -Force 'C:\Users\Public\dby_d3d11_umd.log' -ErrorAction SilentlyContinue
Write-Output 'KMD_DEPLOYED_AND_LOG_DISABLED'
