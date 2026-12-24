# 设计书：DBY-W09（Adreno 650）迁移到 6S Pro “sheng” KMD 框架

- **日期**：2026-12-22
- **定位**：`dby-a650-sheng/` 新 KMD 主路线的设计书（旧 0x055x `dbygpu.c` 线已废弃）
- **参考**：`ref\Adreno740-KMD\src\`（小米平板 6S Pro / SM8550 / Adreno 740 “sheng” 框架）
- **目标**：以 6S Pro 源码为唯一主干，把 SM8550/Adreno 740/DPU 9.0 的寄存器偏移、固件引导与面板参数原地替换为 SM8250 / Adreno 650 / DPU 6.0 的硬件实现。

---

## 0. 为什么要换掉旧 `elish` 框架（依据 `REPORT_055I_2026-12-22.md`）

`0x055I` 已把任务书里全部软件指标打穿（`dwm_wait tmo` 从 `+34` 归零、`g_CausalBarrierHits = +150`、Edge `Present iv p99` 从 `51.74 ms` 降到 `32.90 ms`、`FAULT / TDR = 0`），但肉眼依然存在闪屏、左侧半透明和 16 ms 拖手延迟。

两组硬数据说明 `elish` 旧框架走到了收益尽头：

- `dfp mpo def` 仍占 `98.8%`（`dfp imm fail fence = 17,427`），DWM 立即翻页几乎全部卡在 fence 上，DRAG 1-VSync 占比跌回 `6.5%`，p50 锁死在 `16.10 ms`（2 个 VSync）。
- `preempts = 0`、`a650 preempt hw-switches = 0`，`batch wall avg = 5.09 ms / max = 17.34 ms`。在 `dbygpu.c`（13,909 行单文件）+ 单 `EgWorker` 的老壳子里，4-Ring 硬件抢占与跨进程 BO 依赖无法像 6S Pro 那样原生闭环。

6S Pro 的架构切分干净，不需要“从零重写”：已验证的 SM8250 / Adreno 650 / DPU 6.0 / NT36523 底层代码可直接作为硬件后端塞进 6S Pro 框架。

---

## 1. 模块切分：直接复用 vs 替换适配

| 层级 | 6S Pro 参考模块 (`ref\Adreno740-*`) | DBY-W09（SM8250 / A650）迁移策略 |
| --- | --- | --- |
| **KMD 公共框架层** | `ddi.c`、`msm.c`、`msm_present.h`、`msm_validate.h`、`msm_drm_k.h`、`adreno740_escape.h`、`eng.c`、`eng_blt_fast.h`、`log.c` | **整套直接沿用**。保留 WDDM 2.7 VidMm（`dxgmms2`）+ `Escape` DRM 提交通道 + `g_BoTable`/`g_SharedBos` 跨 Ring 依赖 + V2 `g_DwmFlipSnapshot` + 内存 shrinker |
| **KMD GPU 硬件后端** | `hw.c`、`a740_sched.c`、`a740_llcc.h`、`smc_arm64.S` | **按 `adreno740.h` 的 `Hw*()` 契约替换为 A650 实现**：复用 `kmd\hw_a650\`（`gpu_boot.c`、`gpu_cp.c`、`gpu_smmu.c`、`gmu_boot.c`、`gmu_hfi.c`、`gmu_run.c`、`dby_llcc.h`、`dby_tsens.h`、`smc.asm`）与 `kmd\wddm\a650_preempt.c`，参数改为 A650（`chip_id=0x06050002`、GMEM 1 MiB @ `0x00100000`、587 MHz、UBWC 3.0） |
| **KMD 显示后端** | `disp.c`、`disp_mpo.c`、`disp_flip_sync.h`、`disp_rotate.h`、`dp.c` | **保留 `disp_flip_sync.h` / `disp_rotate.h` 同步逻辑**；按 `Disp*()` 契约将寄存器操作替换为 DBY 现成的 **DPU 6.0 + Dual-DSI0/1（NT36523 2560×1600@120Hz）+ `kmd\wddm\dpu6_mpo.c`**；外接 DP（`dp.c` / `dby_dp.c`）留到二期接入 |
| **UMD Vulkan / OpenGL** | `Adreno740-UMD-Mesa`（Mesa 27.0 Turnip 1.4 + 原生 Freedreno WGL + `fd_wddm.c`） | **基本零魔改复用**。上游 Mesa Turnip 原生同时支持 A650 与 A740，只要 KMD `GET_PARAM` 正确上报 A650 芯片 ID 与 UBWC 3.0 参数，Turnip 会自动走 A650 后端 |
| **UMD D3D11 / D3D12** | `Adreno740-D3D11-DXVK`、`Adreno740-D3D12-VKD3D` | **直接采用 6S Pro 原配 DXVK**（无需再维护 `MARK_REDIRECTED` 这类外挂补丁）；D3D12 与视频硬解（`adreno740_dmabuf.h` 对接 `dbyvenus.sys`）待桌面 120 Hz 跑稳后接入 |

---

## 2. 全盘迁移分阶段实施路线

为避免一次性替换整个驱动栈导致卡开机或无法定位问题，严格按五个可独立验证的里程碑推进：

### 阶段 1 · Phase 0 · 架构建仓（新建隔离工程并冻结 KMD 硬件接口契约）

在 `dby-gpu-v2\` 下新建独立目录（如 `dby-a650-sheng\`），完整拷入 `ref\Adreno740-KMD` 作为骨架，保留 `trial-055i-sync\` 与现行可启动驱动不动。逐一对照 `adreno740.h` 中 `Hw*()` 与 `Disp*()` 函数签名，列出需要由 `hw_a650/` 和 `DPU 6.0` 实现的函数映射清单与 A650 硬件常量表。

*Verification:* 形成接口映射文档，确认 `ddi.c` 与 `msm.c` 无需修改核心调度语义即可对接 A650 硬件层。

### 阶段 2 · Phase 1 · KMD 骨架与显示 Bring-up（最小显示 + 硬件初始化，无 3D 降级验证）

先将 `Disp*()` 对接到 DBY 现有的 DPU 6.0 / Dual-DSI0+1 / NT36523 120 Hz 点屏与旋转扫描路径，同时把 `HwStart()`、`HwAs*()`（SMMU TTBR0）、`HwIsr()`/`HwDpc()` 与 GMU HFI 对接到 `kmd\hw_a650\`。先用最小化路径编译通过 ARM64 `/W4 /WX` 并签名，验证系统能正常进桌面、120 Hz VSync 稳定、睡眠唤醒与旋转不蓝屏。

*Verification:* 平板正常进入桌面无黑屏/蓝屏，KMD 日志确认 GMU/CP/SMMU 初始化成功，VSync 稳定在 120 Hz 且无 SMMU 缺页。

### 阶段 3 · Phase 2 · GPU 提交与抢占（打通 4-Ring 硬件抢占与 Escape 3D 提交通道）

实现 `HwSubmitPrioEx()` 与 `HwTriggerPreempt()`，将 `a650_preempt.c` 接入 6S Pro 的 4-Ring 优先级模型（DWM 走高优 Ring 0，App 走 Ring 2），完整启用 `msm.c` 的 `MsmEscape`、`g_BoTable` 跨 Ring 依赖追踪和 `MsmWaitScanoutIdleV2`。

*Verification:* 使用 Turnip 最小测试程序通过 `D3DKMTEscape` 提交 PM4 指令并正确回读渲染结果，同时高优 Ring 0 可在负载下触发硬件抢占（抢占计数大于 0、零 TDR）。

### 阶段 4 · Phase 3 · UMD 替换与全栈联调（编齐 6S Pro 原配 Mesa 27 Turnip + DXVK 三架构 UMD）

基于 `ref\Adreno740-UMD-Mesa` 与 `ref\Adreno740-D3D11-DXVK`，调整 INF/驱动文件名与 UBWC 3.0 共享表面参数，编齐 ARM64 / x64 / x86 三架构 DLL 与 `vulkan_freedreno.dll`，与新 KMD 联合上机跑 Edge 45 秒拖动+缩放 ETW 抓包。

*Verification:* 拖动/缩放全过程肉眼 0 闪屏、0 左侧半透明，DWM `1-VSync%` 显著拉升、立即翻页成功率大幅提高，Edge 长尾延迟受控。

### 阶段 5 · Phase 4 · 完整功能收尾（补齐 MPO3 多平面、D3D12 与 dbyvenus 视频硬解）

在桌面与浏览器完全稳定后，逐步接回 `dpu6_mpo.c` 多平面合成、`Adreno740-D3D12-VKD3D` 以及 `adreno740_dmabuf.h` 到 `dbyvenus.sys` 的 DMA-BUF 零拷贝桥接。

*Verification:* 多平面视频播放、D3D11/D3D12 基准及硬解播放全程无花屏与内存泄漏。

---

## 3. 不能“6S Pro 外壳 + DBY 旧底层”缝合（4 大核心代差）

把现有 `hw_a650/`、`a650_preempt.c`、`dbygpu.c` 显示逻辑整块保留、直接接到 6S Pro 的 `ddi.c` + `msm.c` 上，不仅没法对齐，还会把 6S Pro 最核心的 4 个底层机制阉割掉，并把老问题带进新框架。

| 模块 | 旧实现 (`kmd/`) | 6S Pro 实现 (`ref/Adreno740-KMD/src/`) | 为什么不能原样保留 |
| --- | --- | --- | --- |
| **1. SMMU 页表与隔离** | `gpu_smmu.c` 只管单个 32-bit 风格上下文槽，没有 TTBR0/TTBR1 分离 | `hw.c` + `a740_sched.c` 实现 **Split Pagetables**：`TTBR1`（`0x0001FF80_00000000`）常驻内核/Ring/SQE，每进程独立 39-bit `TTBR0`（64 GiB 私有 VA）+ 按 ASID 精准 `TLBIASID` | `msm.c` 和 `ddi.c` 强依赖 `HwAsCreate`、`HwAsMapMdlSubrangeNoFlush` 和 `HwSplitPagetables()`；不迁这套，跨进程 VA 隔离和 4-Ring 切换都立不住 |
| **2. 4-Ring 硬件抢占** | `a650_preempt.c` 的 `A650PreemptSwitchRing` 在普通线程里 `KeStallExecutionProcessor(5)` 忙等 400 次轮询 `STOP` 位，超时 3 次就彻底禁用；Ring 和 Record 放在低地址 CB0 | `hw.c` 全异步 DIRQL 中断驱动（`HwIsr` 接 `CP_SW` 中断、`HwPickNextRingDirql`、`HwPreemptReconcileDirql`、`HwPreemptTryClearStuckStopDirql` 防 `STOP=1` 死锁与丢边沿），Ring 与 Record 常驻 **TTBR1** | 保留 `a650_preempt.c` 的同步轮询状态机，切 Ring 时会卡死 CPU 且与 `hw.c` 的中断/DPC 调度不兼容 |
| **3. GPU 中断与 Fence 唤醒** | `dbygpu.c` 大量依赖软件 worker 与轮询；`REPORT_055I` 中 `preempts = 0` | `hw.c` 的 `HwIsr` + `HwDpc` + `HwArmFenceIrq` 按需开中断并在 GIC EOI 前即时关屏蔽防中断风暴，DPC 统一唤醒 `MsmWaitFence` 与消费者进度 | 必须整套保留 6S Pro 的中断/DPC 骨架，不能沿用老 `EgWorker` 轮询模型 |
| **4. 显示扫描与翻页同步** | `dbygpu.c` 的 DirectFlip 线程和 VSync 逻辑（`0x055I` 实测仍有 `98.8%` 延后翻页，且存在过早释放风险） | `disp.c` + `disp_flip_sync.h` 用 `A740_SCAN_SLOT`（`active` / `pending` / `superseded[4]`）严格观测 `CTL_FLUSH` 硬件清零，并直接驱动 `MsmNotifyCompositorFlip` / `MsmNotifyScanout` | 老显示线程与 `msm.c` 的 BO 扫描生命周期语义不一致，直接搬过来会复现闪屏和撕裂 |

### 确实可以直接复用的（仅限 SM8250 / A650 硬件积木）

- **GMU 启动与 HFI 电源/调频**：`gmu_boot.c`、`gmu_fw.c`、`gmu_hfi.c`、`gmu_run.c`、`dby_llcc.h`、`dby_tsens.h`、`smc.asm`（SM8250 独有的 GMU 固件加载、587 MHz 调频、LLCC、IFPC）。
- **A650 初始化表与硬件常量**：`gpu_boot.c`、`a650_hw_tables.h`、`gpu_cp.c` 里的 HWCG / `CP_PROTECT` / SQE 启动 / GBIF 复位序列，以及 `a650_preempt.h` 里已核对的 A650 寄存器偏移、Magic（`0xAE399D6E` / `0x241350D5`）和 1 MiB Record 尺寸。
- **SM8250 SMMU 硬件参数**：`gpu_smmu.h` 里的 MMU1 基址（`0x03DA0000`）和 StreamID（GPU=`0`，GMU=`5`）。
- **DPU 6.0 / Dual-DSI 寄存器编程原语**：`dpu6_mpo.h` / `dpu6_mpo.c` 里的物理偏移（`0x0AE01000`、Dual-LM、VIG0/1 + DMA0-3、QSEED3L、CSC10）和 NT36523 2560×1600@120Hz 点屏时序。

### 正确做法

> **以 `ref\Adreno740-KMD\src\` 全部源码（`ddi.c`、`msm.c`、`eng.c`、`hw.c`、`a740_sched.c`、`disp.c`、`disp_flip_sync.h`）作为唯一主干，只把 `hw.c` 和 `disp.c` 中写死 SM8550 / Adreno 740 / DPU 9.0 的寄存器偏移、固件引导和面板参数，原地替换成 SM8250 / Adreno 650 / DPU 6.0 的硬件实现。**

1. **`ddi.c`、`msm.c`、`eng.c`、`disp_flip_sync.h`**：与 6S Pro 逻辑 100% 一致，只改芯片 ID（`0x06050002`）、GMEM（1 MiB）、UBWC 3.0 与驱动名/路径。
2. **`hw.c` + `a740_sched.c`**：保留 6S Pro 原生的 Split-TTBR1/TTBR0、异步 4-Ring 抢占和 `HwIsr`/`HwDpc` 逻辑；只替换底层寄存器偏移（A7xx 改 A6xx）、GMU 启动调用（接入 `gmu_run.c` / `gmu_hfi.c`）和 A650 复位序列。
3. **`disp.c`**：保留 6S Pro 原生的 `A740_SCAN_SLOT`、VSync 中断上报和 `MsmNotify*` 时序；只替换 DPU 寄存器偏移、CTL/SSPP/LM 写寄存器动作和 NT36523 面板参数。
4. **UMD（Mesa 27 Turnip + DXVK）**：直接基于 `ref\Adreno740-UMD-Mesa` 与 `ref\Adreno740-D3D11-DXVK` 编译，核查并清理写死 A740 / UBWC 4.0 的少量分支。

---

## 4. 逐模块对齐审计清单（DBY 现有代码 vs 6S Pro）

| DBY 模块 | 真正已对齐的部分（可直接保留） | 未对齐缺口（不能原样照搬） | 迁移处置 |
| --- | --- | --- | --- |
| **`a650_hw_tables.h`** | 49 项 `g_A650Hwcg[]` 与 39 项 `g_A650Protect[]`（含 slot 47 无限范围），与 Linux 主线 A650 一致 | 需顺手核对 GMU Always-On 侧 `AO_HWCG`（6S Pro 在 `hw.c:1930` 有 `kA740AoHwcg[3]`），避免 A650 在 IFPC 唤醒后时钟门控状态漂移 | **保留常量表**，并入新 `hw.c` |
| **`gpu_cp.c`** | A650 `GBIF`/`UCHE`/1 MiB GMEM/UBWC 3.0（`*_NC_MODE_CNTL`）寄存器值与 `CP_APRIV_CNTL=0x6E`、`CP_SMMU_TABLE_UPDATE` 验证链路 | ① `CP_ME_INIT`（`gpu_cp.c:821`）缺 `pwrup_reglist`（IFPC 与抢占恢复寄存器表）；② 缺 `RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE=1` 和抢占后置 `g_PostambleVa`（`CP_SET_AMBLE`）；③ `RBBM_INT_0_MASK=0`（纯轮询，且启动漏写 `UCHE_CMDQ_CONFIG`）；④ 缺 `MEMPTRS` 4-Ring 内存布局与 `EX_RUNDOWN_REF` 卸载保护 | **只抽 A650 寄存器值**，启动与复位流程按 `hw.c:2020` 全盘重写 |
| **`gmu_boot.c` / `gmu_hfi.c` / `gmu_run.c`** | SM8250 GMU 固件加载、`a650_gmu.bin` 启动、HFI `PERF_TABLE`/`BW_TABLE`（7 档 305–587 MHz）与 20 ms `simple_ondemand` DCVS 算法 | ① `g_GmuIfpcEnable` 默认 `0`（`gmu_hfi.c:26`）；② 缺 DIRQL 同步引用计数 Keepalive（6S Pro `hw.c:3127` 用 `DxgkCbSynchronizeExecution` 管 `g_KeepaliveRef` + `HwFencedWriteDirql` 防读写撞 GX 休眠）；③ 缺按 PID 分账的硬件 Busy-Cycles（6S Pro `hw.c:4190` `HwAccountBusyCyclesLocked` / `HwTakePidBusyUs`）及与 `HwSetPowerFState` 的统一状态机 | **保留 SM8250 GMU 引导与 HFI 报文打包**；Keepalive、F-State 与 Busy 记账全部接入 6S Pro `hw.c` |
| **`gpu_smmu.c` / `gpu_smmu.h`** | 仅 `GPU_SMMU_BASE=0x03DA0000` 和 StreamID（GPU=`0`、GMU=`5`、mask=`0x400`）可保留 | `gpu_smmu.c:57-83` 写死 32-bit `T0SZ=32`、`EPD1=1`（关掉 TTBR1）、`MAIR0=0x44`（全 Non-Cacheable，无 I/O Coherent 属性槽）、无 PRR 稀疏页支持、无 `NoFlush` 批量映射与按 ASID 精准 `TLBIASID` | **丢弃 `gpu_smmu.c` 的 GPU 槽逻辑**（仅留 GMU Bank 0 映射），GPU Bank 全部改用 6S Pro 的 Split-TTBR1/TTBR0 引擎 |
| **`dby_llcc.h`** | SM8250 LLCC v2.0（`0x09200000` / `0x09600000`）XPU-safe 仅激活 Slice 9/11、`GBIF_SCACHE_CNTL0/1` 计算公式与 6S Pro `a740_llcc.h` 一致 | 状态变量与 `MmMapIoSpaceEx`/`MmUnmapIoSpace` 耦合在 `.h` 里，无法做主机单测，且硬复位后缺少统一的 `HwLlcActivateLocked` 状态结构体回读日志 | **按 `a740_llcc.h` 风格重构**（回调解耦 + 完整状态回读 + 主机单测） |
| **`dby_tsens.h`** | SM8250 `TSENS0` ID 15 / `TSENS1` ID 8 物理地址与 85/90°C 滞回降频策略已验证可用 | 在 `.h` 里定义了 `static volatile` 全局变量（多 `.c` 包含会各自产生独立副本导致状态撕裂），且未对接 6S Pro 的 `HwReadTsens()` 统一接口 | **把状态挪进 `hw.c`**，对外提供标准 `HwReadTsens()` |
| **`dpu6_mpo.c` / `dpu6_mpo.h`** | DPU 6.0 寄存器偏移（`0x0AE01000`、Dual-LM、VIG0/1 + DMA0-3、QSEED3L、CSC10）已对齐 Linux 主线 | ① `dpu6_mpo.c:636` 在函数内部直接写死 `CTL_FLUSH`，不与 6S Pro 的 `A740_SCAN_SLOT`（先读 `before` 再写 `written`、追踪 `superseded[4]`）配合，会破坏无撕裂/防过早释放不变量；② 校验/规划与 MMIO 写入耦合，缺 6S Pro `disp_mpo.c` 的纯 C 规划层（`a740_mpo_plan`、`a740_mpo_fit_primary_ex`、UBWC 拒绝策略与主机单测） | **保留 DPU 6.0 寄存器表与写管线原语**；规划校验与 `CTL_FLUSH` 锁存全部并入 `disp_mpo.c` + `disp_flip_sync.h` 体系 |

### 4 个最容易被忽略的“假对齐”暗坑

1. **只搬寄存器值、漏掉 `pwrup_reglist` 和 `Postamble`**：A650 如果开启 4-Ring 硬件抢占或 IFPC，`CP_ME_INIT` 必须把上下文恢复寄存器表（`pwrup_reglist`）和 `RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE=1` 配齐，否则切 Ring 或 GX 休眠唤醒后 UBWC / `NC_MODE_CNTL` 状态会丢失，直接花屏或 GPU 挂死。
2. **用旧 Keepalive 替代 6S Pro 的 DIRQL 引用计数 Keepalive**：6S Pro 所有碰 GPU 寄存器的热路径都通过 `HwKeepaliveRefUpdate`（`DxgkCbSynchronizeExecution`）和 `HwFencedWriteDirql` 与 ISR 互斥。只要有一个地方绕开它直接写寄存器，开 IFPC 后必然偶发总线挂死。
3. **DPU 6.0 抢先自己写 `CTL_FLUSH`**：`disp_flip_sync.h` 的核心保证是任何一次 `CTL_FLUSH` 写入都必须经过 `a740_scan_arm(slot, boId, before, written)`。如果保留 `dpu6_mpo.c` 自己直接写 `CTL_FLUSH`，`disp.c` 里的扫描位状态机就会漏记挂起 BO，重新出现 DWM / App 覆写正在扫描缓冲区的闪屏。
4. **SMMU 的 `MAIR0` 与 `I/O Coherency`**：6S Pro 的 `msm.c` 会区分 `Coherent`（CPU/GPU 硬件一致缓存）和 `WC`（Write-Combined）分配，通过 `HwAsMapMdlSubrangeNoFlush(..., Coherent, ...)` 写入不同的 MAIR 索引；老 `gpu_smmu.c` 的 `MAIR0=0x44` 只有 Non-Cacheable 一档，直接沿用会导致一致性映射语义失效。

---

## 5. 零妥协对齐的施工核对流程

### Step 1 · 差异冻结（逐文件生成《SM8550→SM8250 1:1 替换映射表》）

以 `ref\Adreno740-KMD\src\` 全部源文件为基准，逐行标记出 `hw.c`、`a740_sched.c`、`disp.c`、`disp_mpo.c`、`msm.c`、`ddi.c` 中所有与 SM8550 / Adreno 740 / DPU 9.0 绑定的符号，确保没有任何一条逻辑分支被私自删减或回退成 DBY 旧写法。

*Verification:* 映射表覆盖 `adreno740.h` 中的全部 `Hw*()`、`Msm*()`、`Disp*()` 接口，无“待定”或“先用旧版凑合”项。

### Step 2 · 单测先对齐（先移植并跑通 6S Pro 全套主机单元测试）

6S Pro 的 `a740_sched.h`、`disp_flip_sync.h`、`disp_mpo.c`、`a740_llcc.h`、`msm_validate.h` 均支持无 WDK 主机单测（ASan + UBSan）。重构为 A650 / DPU 6.0 / LLCC v2.0 参数后，先在主机上跑通全部单元测试。

*Verification:* 所有重构后的纯 C 核心模块（页表 TCR、4-Ring 调度状态机、MPO 规划与 `CTL_FLUSH` 锁存、LLCC v2.0 激活）在主机单测中 100% 通过且零告警。

### Step 3 · 逐层合入实机验证（Display → SMMU/CP → 4-Ring/Escape → UMD）

新建隔离工程 `dby-a650-sheng\`，严格保持 `ddi.c` 与 `msm.c` 与 6S Pro 逻辑一致，只替换底层硬件参数；每通过一个阶段（点屏 120 Hz → Split-TTBR1 跑通 → 4-Ring 抢占与 IFPC Keepalive 跑通 → 6S Pro 原配 Turnip + DXVK 跑通）都留存 KMD 日志与回滚备份。

*Verification:* KMD 日志确认 `SplitPagetables=1`、`ActiveRings=4`、LLCC/TSENS/IFPC 正常、抢占计数大于 0、且 Edge 拖动缩放 0 闪屏与 0 左侧半透明。

---

## 6. 与当前 Pass 12 源码（`dby-a650-sheng/src/`）的对照（2026-12-22 核对）

Pass 12 源码里设计书要求的核心机制均在（按关键词出现次数粗查）：

| 机制 | 出现次数 |
| --- | --- |
| `SplitPagetables` / `TTBR1` / `HwAsCreate` | 15 / 34 / 8 |
| `HwIsr` / `HwDpc` / `HwArmFenceIrq` | 9 / 4 / 16 |
| `HwPickNextRingDirql` / `HwPreemptReconcileDirql` / `HwTriggerPreempt` | 3 / 4 / 4 |
| `A740_SCAN_SLOT` / `a740_scan_arm` / `disp_flip_sync` | 5 / 6 / 6 |
| `MsmNotifyCompositorFlip` | 6 |
| `HwKeepaliveRefUpdate` / `HwFencedWriteDirql` | 4 / 22 |
| `pwrup_reglist` / `Postamble` | 2 / 28 |
| `0x06050002`（A650 chip id） / `587`（MHz） | 2 / 12 |
| `gmu_run` | 21 |
| `a650_preempt` | **0**（未沿用旧轮询抢占，符合设计书） |

> 注：此表只是关键词粗查，逐文件 1:1 映射表（Step 1）与逐项 Verification 仍待正式验收。
