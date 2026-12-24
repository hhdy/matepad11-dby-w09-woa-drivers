$ErrorActionPreference = 'Stop'
$Key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$HostTarget = 'god@DESKTOP-0M8RNCP'
$Root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'

$KmdLocal = "$Root\kmd\out\pkg\dbygpu.sys"
$UmdArm64 = "$Root\umd-dxvk\dby_d3d11umd_new.dll"
$UmdX64   = "$Root\umd-dxvk\dby_d3d11umd_x64_new.dll"
$UmdX86   = "$Root\umd-dxvk\dby_d3d11umd_x86_new.dll"

$sig = Get-AuthenticodeSignature $KmdLocal
if (-not $sig.SignerCertificate -or $sig.SignerCertificate.Thumbprint -ne '235BD4CDD2173AF4109F7F944599755972F2E847') {
    throw "Local KMD not signed with expected cert: $($sig.Status)"
}

$hKmd   = (Get-FileHash $KmdLocal -Algorithm SHA256).Hash
$hArm64 = (Get-FileHash $UmdArm64 -Algorithm SHA256).Hash
$hX64   = (Get-FileHash $UmdX64   -Algorithm SHA256).Hash
$hX86   = (Get-FileHash $UmdX86   -Algorithm SHA256).Hash
Write-Host "LOCAL_SHA256 KMD=$hKmd ARM64=$hArm64 X64=$hX64 X86=$hX86"

$mkCmd = 'New-Item -ItemType Directory -Force -Path C:\Users\god\stage_0531 | Out-Null; Write-Output STAGE_DIR_OK'
$mkEnc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($mkCmd))
ssh -i $Key -o ConnectTimeout=8 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $mkEnc"
if ($LASTEXITCODE -ne 0) { throw "Failed to create remote stage dir" }

foreach ($f in @($KmdLocal, $UmdArm64, $UmdX64, $UmdX86)) {
    scp -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $f "${HostTarget}:C:/Users/god/stage_0531/"
    if ($LASTEXITCODE -ne 0) { throw "scp failed for $f" }
}

$installScript = @"
`$ErrorActionPreference = 'Stop'
`$s = 'C:\Users\god\stage_0531'
`$pairs = @(
    @("`$s\dbygpu.sys",                'C:\Windows\System32\drivers\dbygpu.sys', '$hKmd',   `$true),
    @("`$s\dby_d3d11umd_new.dll",      'C:\Windows\System32\dby_d3d11umd.dll',   '$hArm64', `$false),
    @("`$s\dby_d3d11umd_x64_new.dll",  'C:\Windows\System32\dby_d3d11umd_x64.dll','$hX64',  `$false),
    @("`$s\dby_d3d11umd_x86_new.dll",  'C:\Windows\SysWOW64\dby_d3d11umd_x86.dll','$hX86',  `$false)
)

foreach (`$p in `$pairs) {
    `$src = `$p[0]; `$expected = `$p[2]; `$checkSig = `$p[3]
    if (-not (Test-Path `$src)) { throw "MISSING_STAGE_`$src" }
    if ((Get-FileHash `$src -Algorithm SHA256).Hash -ne `$expected) { throw "HASH_MISMATCH_`$src" }
    if (`$checkSig) {
        `$sig = Get-AuthenticodeSignature `$src
        if (`$sig.Status -ne 'Valid') { throw "BAD_SIG_`$(`$sig.Status)" }
    }
}

foreach (`$p in `$pairs) {
    `$src = `$p[0]; `$dst = `$p[1]
    `$old = `$dst + '.old_0530'
    if (Test-Path `$old) { Remove-Item -Force `$old -ErrorAction SilentlyContinue }
    if (Test-Path `$dst) { Move-Item -Force `$dst `$old }
    Copy-Item -Force `$src `$dst
    Write-Output ("LIVE_" + [IO.Path]::GetFileName(`$dst) + "=" + (Get-FileHash `$dst -Algorithm SHA256).Hash)
}
Write-Output 'DEPLOY_0531_OK_REBOOTING'
shutdown /r /t 2 /f
"@
$instEnc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($installScript))
ssh -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $instEnc"
if ($LASTEXITCODE -ne 0) { throw "Remote install failed" }
