$ErrorActionPreference = 'Stop'
$d = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\wddm'
$files = Get-ChildItem "$d\*" -Include *.c,*.h

$checks = [ordered]@{
    'SetPowerState_backlight' = 'EgBlSetPower'
    'CloneMode_handling'      = 'Clone|CLONE|IsClone|Target0Clone'
    'RGBA_swap_copy'          = 'A8B8G8R8|X8B8G8R8|RgbaToBgra|SwapRb|swap_rb'
    'MPO_P010_or_CSC'         = 'P010|BT2020|BT709|csc10|CSC_'
    'MPO_RGB_QSEED'           = 'QSEED|qseed|upscale|UPSCALE'
    'DDR_BW_BCM_vote'         = 'BCM|Bcm|DdrBw|ddr_bw|BW_VOTE|HFI_H2F_MSG_BW_TABLE'
    'Thermal_throttle'        = 'Thermal|thermal|TSENS|Tsens|tsens'
    'DCVS_wakeboost'          = 'Dcvs|DCVS|dcvs|WakeBoost|wake_boost'
    'GIC_SPI_heal'            = 'Gic|GIC|IROUTER|HealGic'
    'DP_pixel_MND_clk'        = 'PIXEL_M|PIXEL_N|PIXEL_D|CalcPixelMnd|pixel_mnd|DISP_CC_MDSS_DP_PIXEL'
    'DP_multi_mode_list'      = 'SupportedModes|ModeCount|Modes\['
    'DP_power_D3_suspend'     = 'DbyDpStop|DbyDpSuspend|DbyDpDisable'
    'Preempt_multi_ring'      = 'Preempt|PREEMPT|RingCount|NR_RINGS'
    'SMMU_ASID_tlbi'          = 'TLBIASID|TLBIALL|TlbiAsid|Asid'
    'Hardware_Cursor'         = 'SetPointerPosition|SetPointerShape|Cursor'
}

foreach ($k in $checks.Keys) {
    $m = $files | Select-String -Pattern $checks[$k]
    $byFile = ($m | Group-Object Filename | ForEach-Object { "$($_.Name):$($_.Count)" }) -join ', '
    Write-Output ("{0,-25} = {1,3}  ({2})" -f $k, $m.Count, $byFile)
}
