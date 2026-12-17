$ErrorActionPreference = 'Stop'
$stage = 'C:\Users\god\stage_3fb'
$pairs = @(
    @("$stage\vulkan_freedreno.dll",     'C:\Windows\System32\vulkan_freedreno.dll'),
    @("$stage\vulkan_freedreno_x64.dll", 'C:\Windows\System32\vulkan_freedreno_x64.dll'),
    @("$stage\vulkan_freedreno_x86.dll", 'C:\Windows\SysWOW64\vulkan_freedreno_x86.dll')
)
foreach ($p in $pairs) {
    $src = $p[0]; $dst = $p[1]
    $old = "$dst.old_wsi"
    if (Test-Path $old) { Remove-Item -Force $old -ErrorAction SilentlyContinue }
    if (Test-Path $dst) { Move-Item -Force $dst $old }
    Copy-Item -Force $src $dst
    Write-Output ($dst + '=' + (Get-FileHash $dst -Algorithm SHA256).Hash)
}
Write-Output 'TURNIP_WSI_DEPLOYED_LIVE'
