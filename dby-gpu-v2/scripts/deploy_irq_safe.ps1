$ErrorActionPreference = 'Stop'
$Key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$HostTarget = 'god@192.168.31.102'
$LocalSys = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\irq_bridge\out\dbygpu_irq.sys'

if (-not (Test-Path $LocalSys)) { throw "MISSING_LOCAL_$LocalSys" }
$Expected = (Get-FileHash $LocalSys -Algorithm SHA256).Hash
Write-Host "LOCAL_IRQ_SHA256=$Expected"

$mkCmd = 'New-Item -ItemType Directory -Force -Path C:\Users\god\stage_irq | Out-Null; Write-Output STAGE_IRQ_OK'
$mkEnc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($mkCmd))
ssh -i $Key -o ConnectTimeout=8 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -EncodedCommand $mkEnc"
if ($LASTEXITCODE -ne 0) { throw "Failed to create remote stage dir" }

scp -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $LocalSys "${HostTarget}:C:/Users/god/stage_irq/dbygpu_irq.sys"
if ($LASTEXITCODE -ne 0) { throw "scp failed for dbygpu_irq.sys" }

$remote = @"
`$ErrorActionPreference = 'Stop'
function Copy-WriteThrough([string]`$src, [string]`$dst) {
    `$inFs = [IO.File]::Open(`$src, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        `$outFs = New-Object IO.FileStream(`$dst, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None, 1048576, [IO.FileOptions]::WriteThrough)
        try {
            `$inFs.CopyTo(`$outFs, 1048576)
            `$outFs.Flush(`$true)
        } finally {
            `$outFs.Dispose()
        }
    } finally {
        `$inFs.Dispose()
    }
}

`$svcImg = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\dbygpu_irq' -ErrorAction Stop).ImagePath
`$dst = `$svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
if (-not (Test-Path `$dst)) { throw "MISSING_LIVE_IRQ_`$dst" }

`$src = 'C:\Users\god\stage_irq\dbygpu_irq.sys'
if ((Get-FileHash `$src -Algorithm SHA256).Hash -ne '$Expected') { throw 'STAGE_IRQ_HASH_MISMATCH' }
`$rsig = Get-AuthenticodeSignature `$src
if (`$rsig.Status -ne 'Valid') { throw "BAD_REMOTE_SIG_`$(`$rsig.Status)" }

`$ts = Get-Date -Format 'yyyyMMdd_HHmmss'
`$bk = "C:\Users\god\backup_irq_`$ts"
New-Item -ItemType Directory -Force -Path `$bk | Out-Null
`$bkHash = (Get-FileHash `$dst -Algorithm SHA256).Hash
Copy-WriteThrough `$dst "`$bk\dbygpu_irq.sys"
Write-Output ("BACKUP_IRQ_SHA256=" + `$bkHash + " DIR=" + `$bk)

`$dir = [IO.Path]::GetDirectoryName(`$dst)
& takeown /f `$dir | Out-Null
& icacls `$dir /grant "*S-1-5-32-544:(OI)(CI)F" /Q | Out-Null
& takeown /f `$dst | Out-Null
& icacls `$dst /grant "*S-1-5-32-544:F" /Q | Out-Null
Move-Item -Force `$dst "`$dst.old_`$ts"

Copy-WriteThrough `$src `$dst
`$liveHash = (Get-FileHash `$dst -Algorithm SHA256).Hash
if (`$liveHash -ne '$Expected') { throw 'LIVE_IRQ_HASH_MISMATCH' }
Write-Output ("LIVE_IRQ_SHA256=" + `$liveHash + " MATCH=OK PATH=" + `$dst)

Write-VolumeCache -DriveLetter C
Start-Sleep -Seconds 2
Write-Output 'DEPLOY_IRQ_OK_REBOOTING'
shutdown /r /t 3 /f
"@

$tmp = Join-Path $env:TEMP 'deploy_irq_remote.ps1'
[IO.File]::WriteAllText($tmp, $remote, [Text.UTF8Encoding]::new($false))
scp -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $tmp "${HostTarget}:C:/Users/god/stage_irq/install_irq.ps1"
if ($LASTEXITCODE -ne 0) { throw "scp failed for install_irq.ps1" }
ssh -i $Key -o ConnectTimeout=10 -o StrictHostKeyChecking=no $HostTarget "powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\god\stage_irq\install_irq.ps1"
if ($LASTEXITCODE -ne 0) { throw "Remote IRQ install failed" }
