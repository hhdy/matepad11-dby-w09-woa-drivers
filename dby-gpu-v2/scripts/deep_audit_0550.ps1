$ErrorActionPreference = 'Stop'
$refDir = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\ref\Adreno740-KMD\src'
$dbyDir = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\wddm'

$refAll = (Get-ChildItem $refDir -Include *.c,*.h,*.S -Recurse | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
$dbyAll = (Get-ChildItem $dbyDir -Include *.c,*.h,*.S -Recurse | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"

Write-Output "=== 1. REF vs DBY DDI / IOCTL / ENUM CHECKS ==="
$patterns = @(
    'DXGK_POWER_', 'DXGKQAITYPE_', 'D3DKMDT_VPPR_', 'D3DKMDT_VPPS_', 'D3DDDI_GAMMARAMP_',
    'D3DDDIFMT_', 'DXGK_MULTIPLANE_OVERLAY_', 'DXGK_PRESENT_', 'DXGK_FLIP_',
    'DRM_MSM_', 'MSM_PARAM_', 'MSM_SUBMIT_', 'MSM_BO_', 'MSM_PREP_', 'MSM_SUBMITQUEUE_',
    'TOPAZGPU_', 'DP_DPCD_', 'DP_LINK_', 'DP_TRAINING_', 'DP_AUX_', 'SMC_', 'SCM_'
)
foreach ($p in $patterns) {
    $rm = [regex]::Matches($refAll, "\b${p}[A-Z0-9_]+\b") | ForEach-Object { $_.Value } | Sort-Object -Unique
    $dm = [regex]::Matches($dbyAll, "\b${p}[A-Z0-9_]+\b") | ForEach-Object { $_.Value } | Sort-Object -Unique
    $miss = $rm | Where-Object { $dm -notcontains $_ }
    if ($miss.Count -gt 0) {
        Write-Output "--- Missing ${p}* ($($miss.Count) / $($rm.Count)) ---"
        $miss | Select-Object -First 40 | ForEach-Object { Write-Output "  $_" }
    }
}

Write-Output "`n=== 2. DBY STUBS / EOPNOTSUPP / NOT_IMPLEMENTED / TODO ==="
Get-ChildItem $dbyDir -Include *.c,*.h | ForEach-Object {
    $fn = $_.Name
    $lines = Get-Content $_.FullName
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match 'STATUS_NOT_IMPLEMENTED|STATUS_NOT_SUPPORTED|EOPNOTSUPP|stub|TODO|FIXME|placeholder') {
            Write-Output ("  {0}:{1}: {2}" -f $fn, ($i+1), $lines[$i].Trim())
        }
    }
}

Write-Output "`n=== 3. REF KEY FEATURE FUNCTIONS ==="
$refKeyFiles = @('disp.c','disp_mpo.c','disp_rotate.h','disp_flip_sync.h','dp.c','dp_hw_core.c','hw.c','a740_sched.c','a740_llcc.h','ddi.c','msm.c','msm_present.h','msm_validate.h','adreno740_dmabuf.h','smc_arm64.S')
foreach ($f in $refKeyFiles) {
    $fp = Join-Path $refDir $f
    if (Test-Path $fp) {
        $txt = Get-Content $fp -Raw
        $funcs = [regex]::Matches($txt, '(?m)^(?:static\s+)?(?:NTSTATUS|VOID|BOOLEAN|ULONG|UINT32|INT|LONG|int|void|bool|uint32_t|uint64_t)\s+(?:APIENTRY\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\(') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
        Write-Output ("FILE {0} ({1} funcs): {2}" -f $f, $funcs.Count, (($funcs | Select-Object -First 40) -join ', '))
        if ($funcs.Count -gt 40) {
            Write-Output ("   ... +" + ($funcs.Count - 40) + " more: " + (($funcs | Select-Object -Skip 40 -First 40) -join ', '))
        }
        if ($funcs.Count -gt 80) {
            Write-Output ("   ... +" + ($funcs.Count - 80) + " more: " + (($funcs | Select-Object -Skip 80 -First 40) -join ', '))
        }
    }
}
