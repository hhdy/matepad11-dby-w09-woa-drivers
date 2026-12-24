$ErrorActionPreference = 'Stop'
$d = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\kmd\wddm'
$files = Get-ChildItem "$d\*" -Include *.c,*.h

Write-Output "=== 1. Thermal / TSENS ==="
$files | Select-String -Pattern 'tsens|TSENS|Thermal|thermal' | Select-Object -First 20 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output "`n=== 2. GIC SPI Heal (case-sensitive) ==="
$files | Select-String -CaseSensitive -Pattern 'GIC|Gic|IROUTER|HealGic' | Select-Object -First 15 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output "`n=== 3. GMU BW_TABLE / BCM / DDR BW ==="
$files | Select-String -Pattern 'BW_TABLE|BW_VOTE|BCM|Bcm|ddr_bw|DdrBw|CMD_DB|cmd_db' | Select-Object -First 20 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output "`n=== 4. Clone Mode ==="
$files | Select-String -Pattern 'Clone|CLONE' | Select-Object -First 15 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output "`n=== 5. DP DISP_CC / Pixel Clk / Modes ==="
Select-String -Path "$d\dby_dp.c","$d\dby_dp.h" -Pattern 'DISP_CC|PIXEL|LINK_CLK|AUX_CLK|Edid|Mode|MND|MVID|NVID|DbyDpGet' | Select-Object -First 35 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }

Write-Output "`n=== 6. SetPowerState & DP suspend ==="
Select-String -Path "$d\dbygpu.c" -Pattern 'EgSetPowerState|EgBlSetPower|DbyDp' | Select-Object -First 30 | ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }
