# DBY-W09 (SM8250 / Adreno 650) GPU 驱动 v2 架构设计框架

> 独立工程目录：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2`（与旧版 `dby-gpu` 完全隔离，旧版作为只读参考与硬件底座来源）。

## 1. 目标设备与实机基线数据
- **设备**：Huawei MatePad 11 2021 (`DBY-W09`，SM8250 Kona，12 GB RAM)
- **GPU**：Qualcomm Adreno 650 (`chip_id = 0x06050001`，GMU + SQE + ZAP 固件已验证)
- **屏幕**：2560×1600 @ 120 Hz（当前 Windows 175% DPI = 168），UEFI 线性帧缓冲已稳定
- **系统**：Windows 11 ARM64 `10.0.26300.9550`
- **参考源码**：
  1. 现有实机跑通驱动：`native_build/dby-gpu/src/`（`elishrgpu.sys` 0x0416）+ WSL `/root/mesa-build/mesa-26.2.7`
  2. Sharky 参考路线：`dby-gpu-v2/ref/{Adreno740-KMD, Adreno740-D3D11-DXVK, Adreno740-UMD-Mesa}`
  3. 原厂 Kona 源码：`native_build/ref_sources/dby-w09-4.0/`（KGSL/Adreno 650/SDE DPU6/DSI）与 `ref_sources/dby-w09-kernel-main/`（主线 Kona DTS/补丁）

## 2. 总体架构对比（v1 旧路线 vs v2 Sharky 路线）

```
[v1 现状]
D3D11 应用 -> elishumd (Mesa d3d10umd/TGSI) -> Zink (NIR/SPIR-V, noreorder) -> Turnip -> elishrgpu.sys (WDDM 2.0, GDI 回读 + UEFI FB)

[v2 目标 (Sharky 路线适配 Adreno 650)]
D3D11 应用 -> dby_d3d11umd.dll (纯 DXVK WDDM 桥接, ARM64X + x64)
                 │ (零拷贝 WDDM 共享表面 BO + drm_syncobj 时间线信号量)
                 ▼
            Turnip Vulkan 1.4 ICD (vulkan_freedreno.dll, 走 MSM Escape ABI)
                 │ (D3DKMTEscape / D3DKMTSubmitCommand)
                 ▼
            dbygpu.sys (WDDM 2.7 KMD: 复用 Kona A650 硬件底座 + Sharky msm/ddi/BO 托管 + 后期 DPU6 直出)
```

## 3. 目录框架（`dby-gpu-v2/`）
- `ref/`：SharkyWoA 三个只读参考仓（`Adreno740-KMD` / `Adreno740-D3D11-DXVK` / `Adreno740-UMD-Mesa`）
- `kmd/`：新版 Adreno 650 WDDM 2.7 内核驱动源码（`dbygpu.sys`）
  - `hw_a650/`：**直接复用自 `dby-gpu/src/`**（`gpu_boot.c`, `gmu_fw.c`, `gmu_boot.c`, `gmu_hfi.c`, `gmu_run.c`, `gpu_cp.c`, `gpu_smmu.c`, `smc.asm`）
  - `wddm/`：**按 Sharky `Adreno740-KMD/src/` 重写**（`ddi.c`, `msm.c`, `eng.c`, `disp.c`, `dby_escape.h`, `msm_drm_k.h`）
- `turnip-overlay/`：Turnip Vulkan 传输层补丁（对接新版 MSM Escape ABI、`drm_syncobj` 与 WDDM 共享 BO 导入导出）
- `umd-dxvk/`：**按 Sharky `Adreno740-D3D11-DXVK` 改造**的纯 DXVK D3D11 UMD（`dby_d3d11umd.dll` ARM64 + x64）
- `docs/`：架构文档（`ARCHITECTURE.md`）、完整实施计划书（`PLAN.md`）与各阶段实机测试记录
- `scripts/`：独立编译、签名、打包与对比测试脚本

## 4. 模块复用与重写边界
| 模块 | 策略 | 来源 / 说明 |
| :--- | :--- | :--- |
| Adreno 650 电源/时钟/GMU/SQE/ZAP/CP/SMMU | **直接复用** | `dby-gpu/src/{gpu_boot,gmu_*,gpu_cp,gpu_smmu}.c` + `smc.asm`；对照 `dby-w09-4.0` KGSL 补齐 DCVS/频率表与异常恢复 |
| WDDM 内核调度、BO 共享与 Escape ABI | **按 Sharky 重写** | 移植 `Adreno740-KMD/src/{ddi.c, msm.c, eng.c, adreno740_escape.h}`，实现 GEM flink/open、per-device TTBR0、`drm_syncobj` 与零拷贝共享表面 |
| Turnip Vulkan WDDM 传输层 | **适配改造** | 基于 `Adreno740-UMD-Mesa` 的 WDDM transport overlay，将芯片目标从 A740 切回 A650 (`0x06050001`) |
| D3D11 UMD | **按 Sharky 重写** | 移植 `Adreno740-D3D11-DXVK`（DXVK 直连 Turnip），彻底淘汰 `d3d10umd + Zink` |
| 屏幕上屏（Display） | **分两阶段** | 阶段 A 先保留 `dby-gpu` 验证过的 UEFI 线性 FB + 零拷贝 DWM 共享表面；阶段 B 再对照 `dby-w09-4.0` SDE/DPU6 源码实现原生 MDP 硬件直出 |

## 5. 来自前几日实机排障的强制红线（必须写入 v2 设计）
1. **D2D1 / Windows 11 快捷设置图标**：必须完整支持双源混合（Dual-Source Blend）、D3D11.1 `LogicOp` 以及 `SV_Coverage`（不开启破坏 LogicOp 的假混合 MSAA），避免快捷设置图标消失或发灰锯齿。
2. **高 DPI 跨进程窗口（如网易云音乐 x64 175% DPI）**：任何回退呈递路径必须显式切至 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`；走 DComp/DXGI 共享表面时必须允许跨进程共享 BO 与 `Flags.Blt && NumDstAllocations == 0` 呈递。
3. **12GB RAM 与 SMMU 隔离**：避免固定大页碎片与 1–4 GB 窄 GPU VA 限制，逐步迁移至 Sharky 的每进程 TTBR0 3 级页表。
4. **安全与可回滚原则**：每次 KMD 迭代保留崩溃保护开关（如 `C:\dbygpu\gpu.disable`）及旧版 `elishrgpu.sys` 一键回滚方案；不在同一版本同时改动 GPU 提交引擎与显示输出管线。