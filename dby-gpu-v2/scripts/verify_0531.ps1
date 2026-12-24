$ErrorActionPreference = 'Stop'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$h = 'god@DESKTOP-0M8RNCP'

$up = $false
for ($i = 0; $i -lt 10; $i++) {
    $o = ssh -i $key -o ConnectTimeout=3 -o BatchMode=yes -o StrictHostKeyChecking=no $h 'sc query elishrgpu' 2>$null
    if ($LASTEXITCODE -eq 0 -and ($o -join '') -match 'RUNNING') {
        Write-Output 'SERVICE_RUNNING'
        $up = $true
        break
    }
    Start-Sleep -Seconds 3
}
if (-not $up) { throw 'NOT_UP_YET' }

scp -i $key -o ConnectTimeout=8 -o StrictHostKeyChecking=no "${h}:C:/Windows/dby-gpu-kmd.log" 'kmd\out\kmd_0531_live.log'
if ($LASTEXITCODE -ne 0) { throw 'SCP_LOG_FAILED' }

Get-Content 'kmd\out\kmd_0531_live.log' |
    Select-String -Pattern 'build =|hz120|dpu6_mpo|mpo|gpu busy|vbif|uche|dflp|fault|fail|err' |
    Select-Object -Last 50
