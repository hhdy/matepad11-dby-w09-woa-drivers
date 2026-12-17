# DBY-W09 (SM8250 Kona / Adreno 650) 硬件参数核对表

> 数据来源交叉核对：`dby-gpu-v2/kmd/hw_a650/`（实机跑通代码） + `ref_sources/dby-w09-4.0/`（华为原厂 Kona 内核与 DTS） + `ref_sources/dby-w09-kernel-main/`（主线 Kona DTS）。

## 1. GPU 与 GMU 硬件参数（Adreno 650 vs Sharky Adreno 740 差异重点）
| 参数项 | DBY-W09 (SM8250 / Adreno 650) | Sharky (SM8550 / Adreno 740) | 备注 / 移植注意点 |
| :--- | :--- | :--- | :--- |
| `chip_id` | `0x06050001` (A650 v1; DTS 基准 `0x06050000`) | GEN7_2_1 (A740) | `dby_escape.h` 与 Turnip 必须上报 `0x06050001` |
| UBWC 模式 | **UBWC 3.0** (`qcom,ubwc-mode = <4>`) | UBWC 4.0 | **不可照搬 A740 的 UBWC 4.0 布局参数** |
| `highest_bank_bit` | `16` (`kona-gpu.dtsi`) | 依 DDR 配置 | 12 GB LPDDR5 配置为 16 |
| `min_access_length` | `32` (`kona-gpu.dtsi`) | 64 | 对齐 Turnip A650 配置 |
| GMU 物理基址 | `0x03D6A000` (size `0x30000`) | SM8550 GMU 基址 | 复用 `hw_a650/gmu_regs.h` |
| GMU RSCC 基址 | `0x03DE0000` (size `0x10000`) | - | 复用 `hw_a650/gmu_regs.h` |
| GMU PDC 基址 | `0x0B290000` (size `0x10000`) | - | 复用 `hw_a650/gmu_regs.h` |
| GPU SMMU 基址 | `0x03DA0000` (size `0x10000`) | SM8550 SMMU | `SID_GPU=0`, `SID_GMU=5`, `SID_MASK=0x400` |
| GPUCC 关键偏移 | `GX_GDSCR=0x100C`, `CX_GDSCR=0x106C`, `SMMU_VOTE=0x5000` | - | 复用 `hw_a650/gpu_boot.c` |
| 固件文件 | `a650_gmu.bin`, `a650_sqe.fw`, `a650_zap.elf` | a740 固件 | 已有实机验证过的固件 |
| LLCC | 主线 DTS 标注默认 disabled（避免显示冲突） | 启用 LLCC | 初期保持 disabled |
| OPP 频率参考 | `kona-gpu.dtsi` 含 290/381/480 MHz 等档位（高档至 587 MHz） | SM8550 OPP | Phase 4 对照 `gmu_hfi.c` 补齐完整 DCVS 表 |

## 2. 显示与面板参数（Phase 5 原生 DPU 6.0 直出备用）
| 参数项 | 数值 / 来源 |
| :--- | :--- |
| 面板型号 | `huawei,dby-w09-nt36523` (Novatek NT36523, 双 DSI `master-dsi`) |
| 分辨率 / 刷新率 | 2560×1600 @ 120 Hz（当前 Windows 175% DPI = 168） |
| MDSS / DPU 6.0 基址 | `0x0AE00000` (size `0x84208` / `0xAC000`), `GIC_SPI 83` (`kona-sde.dtsi`) |
| Display SMMU (`apps_smmu`) | `0x820/0x402`, `0x821/0x400`, `0x215C/0x0400` |
| DSI0 / DSI1 Ctrl 基址 | `0x0AE94000` (PHY `0x0AE94400`), `0x0AE96000` (PHY `0x0AE96400`) |
| 面板供电 / GPIO | `LDO14` (`1.8V`), `reset=TLMM 38`, `esd=TLMM 135,136` |