# 0x055D2（DWM 自身 MPO present 全同步，UMD-only）— 关键突破

- 抓取 01:03:37–01:04:25（47.6 s）；用户操作段 ≈ 01:03:49–01:04:24（~36 s，x40 resize 事件 72 次 / x41 53 次——这一轮用户大量缩放）。
- 线上：KMD 055A `6218408B…`（build 55a，未动）；UMD **055D2**：ARM64 `6E3775EE25FEF4FA2A9142B7155A452AADFA72DDCC4F10C4C0E3919EE48881D2`（6,203,392 B）、x64 `40700FFC47A667079D19C435A5D59FEC45EC10170AE08C542A2191D19DEAE588`、x86 `CBC18A0B365DC35DF9254A49D6E40A3B32629C388260E34B5FC06F9DEFA8BBBD`。
- 部署：`deploy_055d2.ps1`（UMD-only；写入前强制校验 KMD==055A 055A；Write-VolumeCache→5s→二次校验→result→Write-VolumeCache→`/r /t 15`）；`deploy_055d2_result.txt` = ok=True flush=1；备份 `bak_055d2_20261222_010007`；boot ≈01:00:30（RTC 显示 16:45:57），DWM PID 1304，Edge GPU PID 8336。
- **用户体感：「这次没有闪屏了；但拖动窗口还是有点掉帧；缩放窗口延迟不跟手还是有」**。

## 改动（`trial-055d2-dwmfullsync/umd-dxvk/a740_dxgi.c`，基于 trial-055a-nc）
- 新增 `a740_dwm_fullsync_override(run_ahead)`：`run_ahead != 0` 且 `GetTickCount64() >= 120000`（**开机 120 s 后才生效**）→ 返回 0；`DBY_DWM_FORCE_FULLSYNC=0` 可关。
- 在 `a740_dxgi_present_mpo`（1 处）、`a740_dxgi_present_mpo1`（2 处：pfnPresentMultiplaneOverlay1Cb 分支 + fallback）`a740_sync_gpu_paced(device, run_ahead)` 之前调用该 override → DWM 的 MPO present 变成 `a740_sync_gpu_paced(device, 0)`（等本帧信号完成）。
- 不碰 App 的 `present_common`；KMD 未改。作用：DWM 在 `pfnPresentMultiplaneOverlayCb` / DPIN 时本帧 GPU 工作已真正完成。

## KMD perf（每 30 s 窗口 delta）
| tick | subs | preempts | dwmSub | imm | def | **failF** | job | mark ok | dwm_wait calls/waited/tmo | wcaller dwm/nondwm | scanAllocs/ncPtes |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x285d | 3626 | 865 | 1297 | 1274 | 15 | **0** | 15 | 1200 | 130/130/2 | 1290/1199 | 10 / 12360 |
| 0x2fdd | 5195 | 1450 | 1999 | 1729 | 103 | **1** | 102 | 1825 | 634/633/10 | 1831/1826 | 8 / 8192 |
| **0x375d** | 6091 | 961 | 2781 | 1696 | 81 | **0** | 81 | 1700 | 887/887/14 | 1777/1697 | 20 / 42641 |
| **0x3edd** | 5135 | 1324 | 1822 | 1731 | 43 | **0** | 43 | 1702 | 431/431/3 | 1774/1697 | 16 / 51448 |

- **`dfp imm fail fence` = 0/1/0/0**（055A 是 410→888）；**immediate 94–98%**（055A ~56–69%）→ fenceDone 几乎恒真（DWM 本帧已完成），immediate 真走。
- `dwm_wait` tmo 10/14/3；`prod_wait=0`；无 TDR/错误。
- preempts 865/1450/961/1324（仍高——与 055A 同档）。

## ETW（operation 13.0–47.0 s，34 s；含大量 resize，x40=72）
| 指标 | 055A（31.5 s，x40=6） | **055D2**（34 s，x40=72） |
|---|---|---|
| DWM present 速率 | 73.3/s | 58.2/s |
| DWM interval p50 / p90 | 13.91 / 18.51 | 16.52 / 24.16 |
| frame chg / 1-VSync% | 73.3/s / 44.4% | 58.2/s / 18.7% |
| present→frame p50 / p90 / p95 | 7.45 / 12.96 / 14.02 | **11.24 / 16.53 / 19.76** |
| Edge present 速率 | 58.0/s | 56.9/s |
| Edge Present cost p50 / p95 / max | 1.35 / 4.14 / 29.94 | 1.01 / 4.01 / 28.30 |
| Edge GPU 包 p50 / p95 ms | 4.90 / 10.84 | 4.32 / 11.60 |
| DWM GPU 包 p50 / p95 ms | 2.68 / 6.62 | 3.81 / 7.59 |
| page-in (71) | 1560（6 resize） | 1100（72 x40） |

- 闪屏消失，但 DWM 节拍/phot→frame 变差（因 DWM 现在每帧等完整 GPU 完成再 present；且此轮 resize 更频繁）→ 与用户「不闪了，但拖动有点掉帧、缩放延迟不跟手还在」一致。
- **判定：闪屏源 = 055D 之前怀疑的「DWM 合成未完成就锁存」→ 证实**。见主报告 §5 机理。
