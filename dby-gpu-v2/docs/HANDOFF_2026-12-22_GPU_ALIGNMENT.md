# GPU 全栈对齐交接文档 — dby-a650-sheng（6S Pro sheng → SM8250 / A650）

- 生成时间：2026-12-22 21:10（Asia/Shanghai）
- 交接人：lead（deepseek-v4.1-flash-1214）
- 任务来源：用户要求「把还没有完全对齐 6S Pro 的架构路线全部对齐 6S Pro，并且要做 SM8250 的适配」；用户随后澄清范围是 **GPU 驱动**（KMD、GPU SMMU、GMU/CP、IRQ/4-Ring/Keepalive、DPU/显示翻页同步、Turnip/Vulkan、DXVK/D3D11、D3D12/VKD3D、Venus），**不包含** UEFI、USB、触摸、音频、Wi-Fi 等外围。
- 本文件位置（两处同内容）：
  - `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\docs\HANDOFF_2026-12-22_GPU_ALIGNMENT.md`
  - `D:\workbuddy\2026-11-25-22-04-11\matepad11-dby-w09-woa-drivers\dby-gpu-v2\docs\HANDOFF_2026-12-22_GPU_ALIGNMENT.md`

---

## 0. 一句话状态（先看这个）

**还没完成；而且当前 native 源码处于“改到一半、编译不过”的状态。**

- 最近一次**可构建**的 KMD 是 20:02 的 `6986C8FF…`（326,544 B，8/8 主机测试通过，**未上机**）。
- 20:13 起把 GMU 启动链替换为 `hw_a650/` 的 `gmu_boot / gmu_hfi / gpu_smmu`，但配套的 `src/kona_layout.h` **还没写**；现在 `hw.c` 编译报 `fatal error C1083: 无法打开包括文件: “kona_layout.h”`。
- UMD 全栈（Mesa 27 Turnip、DXVK/D3D11、D3D12/VKD3D、WGL、Venus）**全部没有产物**，只有脚本、隔离构建目录和部分中间对象。
- 平板仍是旧 **055I**（最后核实 18:50），**未部署** Pass 12 或任何新构建；21:02 起 SSH 连接超时，当前不可达。

---

## 1. 项目地址与环境

| 项目 | 路径 |
|---|---|
| git 仓库（Windows 无 git，用 WSL 访问） | `D:\workbuddy\2026-11-25-22-04-11\matepad11-dby-w09-woa-drivers`（WSL：`/mnt/d/workbuddy/2026-11-25-22-04-11/matepad11-dby-w09-woa-drivers`） |
| **实际构建/测试工作区（native，改动都在这里）** | `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng` |
| 文档目录 | `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\docs`（仓库内同步在 `dby-gpu-v2\docs`） |
| 6S Pro KMD 参考 | `...\native_build\dby-gpu-v2\ref\Adreno740-KMD\src`（26 个文件） |
| 6S Pro UMD 参考 | `...\ref\Adreno740-UMD-Mesa`、`...\ref\Adreno740-D3D11-DXVK`、`...\ref\Adreno740-D3D12-VKD3D` |
| 旧 055x 线（已废弃，仅回退/对照） | `...\native_build\dby-gpu-v2\kmd`、`umd-dxvk`、`turnip-overlay` |
| 审计/备份/脚本 | `E:\ai进程\sheng_audit\`（见 §12） |
| 平板 helper | `E:\ai进程\tablet.ps1`（dot-source 后用 `Invoke-Tablet @'…'@`）；平板 `god@192.168.31.102` |
| WSL | `wsl.exe -d Ubuntu-24.04 -u root -e bash <script>`（普通用户对 `/root/mesa-build` 无权限；写文件/跑构建用 root） |
| 工具链 | MSVC `D:\VSBuildTools\VC\Tools\MSVC\14.44.35207` + WDK `C:\Program Files (x86)\Windows Kits\10\10.0.26100.0`；WSL 内 `/opt/llvm-mingw` + meson/ninja |

---

## 2. 用户约束（必须遵守）

1. **旧 055x 线已废弃**；新主线 = `dby-gpu-v2\dby-a650-sheng\`（Pass 12 起）。
2. **「现在不急着上传 GitHub，要等我验证成功了才上传」** → 不 `git commit`、不 `git push`。当前 `HEAD = d369f91` 与 `origin/main` 相同（这次 push 发生在用户该指示之前）。
3. **不自动部署到平板**。任何上机都要用户确认，并保留同版回退包。
4. **范围只做 GPU 驱动栈**；不要扩到 UEFI/USB/触摸。
5. **并发上限 3 个（含 lead 自己）** → 最多 2 个 subagent；上一轮一口气开了 6 个被用户点名，随后两个子代理分别因 `AUTH 403`、`QUOTA 429` 中途死亡。现在所有代理均 inactive。
6. **以实机证据为准**；没实机验证就不能说“完成/彻底 6S Pro”。主机测试通过 ≠ 硬件可用。

---

## 3. 当前目录/文件清单

### 3.1 native 工作区 `native_build\dby-gpu-v2\dby-a650-sheng\`

```
src\                51 个顶层文件 + src\hw_a650\ 20 个文件
tests\              10 个主机测试
out\pkg\            dbygpu.sys（20:02 构建，6986C8FF…）、dbygpu.inf（2,702 B，D76DFB5D…）
out\umd\            仅 d3d\vkd3d-rules.md 与 mesa\inspect\*（无 DLL）
umd\                inputs.json、mesa\build_mesa27.sh、d3d\{build.sh,build_vkd3d.sh,prepare.py}
build_sheng_a650.ps1   （3,196 B，20FE682F…，已含 gmu_run/gpu_boot/gpu_cp）
run_host_tests.ps1
preflight_dby_a650.ps1、patch_sm8250_*.py、audit_step2.py、mdp_scanout.h、a740_pm4.h、Adreno740.inf.ref
```

### 3.2 仓库 `matepad11-dby-w09-woa-drivers\`

- `dby-gpu-v2\dby-a650-sheng\`：**Pass 12 原始快照**（untracked；`out\pkg\dbygpu.sys` = `81830047…` 346,512 B；`src\hw.c` = `6BB52621…` 266,242 B）。**没有**包含本轮 19:41 之后的任何修复。
- `dby-gpu-v2\docs\`：`DESIGN_A650_SHENG_2026-12-22.md`（18,597 B，用户设计书原文）、`PORT_HW_FACTS.txt`、`PORT_SCAN_RAW.txt`；本轮又复制进了 `GPU_FULLSTACK_ALIGNMENT_AUDIT_2026-12-22.md`、`UMD_FULLSTACK_ALIGNMENT_2026-12-22.md`、本文件。
- `packages\dby-gpu-v2\kmd\dbygpu.sys`：M，已改为 Pass 12 `81830047…`（未提交）。
- `README.md`：M；`dby-gpu-v2\kmd\README-DEPRECATED.md`：untracked。
- `git status --short`（5 条）：`M README.md`、`M packages/dby-gpu-v2/kmd/dbygpu.sys`、`?? dby-gpu-v2/dby-a650-sheng/`、`?? dby-gpu-v2/docs/DESIGN_A650_SHENG_2026-12-22.md`、`?? dby-gpu-v2/kmd/README-DEPRECATED.md`（复制 docs 后还会多出 2–3 个 `??`）。

### 3.3 文档

| 文档 | 内容 |
|---|---|
| `DESIGN_A650_SHENG_2026-12-22.md` | 用户设计书（6S Pro sheng → A650 迁移方案、4 暗坑、Phase 3/4） |
| `GPU_FULLSTACK_ALIGNMENT_AUDIT_2026-12-22.md` | 本轮审计结论（已做/未做/风险），基于 20:02 状态 |
| `UMD_FULLSTACK_ALIGNMENT_2026-12-22.md` | UMD 接入计划（Mesa/DXVK/VKD3D/WGL 的构建入口、命名、验收顺序） |
| `PORT_HW_FACTS.txt` / `PORT_SCAN_RAW.txt` | 早前移植扫描的硬件事实原始记录 |

> 之前计划中的 `SM8550_TO_SM8250_MAPPING_2026-12-22.md` **没有生成**（子代理被叫停）。

---

## 4. 时间线与已做工作

### 4.1 18:37 之前：Pass 12 基线 + 逐文件审计

- `dby-a650-sheng` 从 `ref/Adreno740-KMD/src` 移植：26 个参考文件里 9 个逐字节相同、17 个有差异（主要是 SM8550→SM8250/A650/DPU6 参数替换），另有 `hw_a650/` 硬件层、`dp_stub_a650.c`、`dby_dp.c`（未编译）、`smc_arm64.asm`。
- 关键机制在源码里都能找到：`SplitPagetables`/TTBR1、`HwIsr`/`HwDpc`/`HwArmFenceIrq`、`HwPickNextRingDirql`/`HwPreemptReconcileDirql`/`HwTriggerPreempt`、`A740_SCAN_SLOT`/`a740_scan_arm`、`HwKeepaliveRefUpdate`/`HwFencedWriteDirql`、`pwrup_reglist`/`Postamble`。
- 但审计发现 Pass 12 有多处 **SM8250 适配错误 / 与 6S Pro 不一致**，见 §4.2 与 §6。

### 4.2 19:41–20:02：第一轮 KMD 修复（**已构建、8/8 测试通过**）

产物：`out\pkg\dbygpu.sys` 326,544 B，SHA256 `6986C8FFE9C78C65333496436A68F5E80EFA5BAE0BB22469702A0C9DFE1C13B7`。
（签名工具执行成功；`Get-AuthenticodeSignature` 显示 UnknownError 是本机不信任自签根证书 `DBY-W09 Test Driver CA`，不代表已受信。）

改动文件：`src\hw.c`、`src\disp.c`、`src\msm.c`、`build_sheng_a650.ps1`（`pre_integration\src` 就是这份状态；`hw.c` = `4081E8BC…` 267,720 B）。

**build 脚本**
- `$srcFiles` 补入 `hw_a650\gmu_run.c`、`gpu_boot.c`、`gpu_cp.c`（现在共 16 个 .c + `smc_arm64.asm`）；DP 仍是 `dp_stub_a650.c`。

**hw.c**
- GPU SMMU 窗口 `SZ_KGSL_SMMU` 0x40000 → **0x10000**；`CB0_OFF` 0x20000 → **0x8000**，`CB2_OFF` 0x22000 → **0xA000**（按 DBY IDR1=0x20000005 推算）。
- `PA_APPS_RSC_DRV2` 0x17A20000 → **0x18220000**；`RpmhWriteTcs0` 改写为 SM8250 RSC v2 TCS 布局（status +0x18、ctrl +0x14、enable +0x1C、msg +0x30、stride 0x14、done = bit16）；随后把 `g_Rsc` 直接置 NULL（**不直接编程 PEP 的 TCS**，避免所有权冲突）。
- GMU 固件：`GMU_POOL_PAGES` 89 → **100**；`kGmuExtents` 8 → **9**（加入真实存在的 `0x00157000` 块）；新增 `GmuExternalVa()` 按 extent 查找并做越界检查，替代原先线性 `pool + 0x6000 + addr - 0x4000`。
- GMU 启动寄存器：AHB fence `0x80C808A0` → **`0x802800A0`**；`GENERAL_10` `0x07020100` → **`0x06050200`**；新增写 `HFI_SFR_ADDR (0x14608) = 0x06050200`、`PWR_COL_CP_MSG (0x14400) = 0`。
- QTB：`PA_GPU_QTB` 0x03DE8000 → **0**（无 DBY 证据，禁用 ECATS 校验并回退）；映射失败不再当作成功。
- LLCC：`A740_PA_LLCC_BCAST_AND == 0` 时不再 `MapIo(0)`。
- 删除启动/恢复/4-ring 自检/队列 kick 路径上所有 **`CP_THREAD_CONTROL (0x17)`**（A650 不支持）。
- 单 Ring 启动轮询超时改为 `return FALSE`（不再伪造 RPTR）。
- 另：`0x88000031` → `0x80000004`、`0x1F8C3` → `0x1F8C4` 等小修。

**disp.c**
- `DispMpoMakeHwIo()`：先 `RtlZeroMemory`，并设置 `write_fetch_pipe_active = (g_MdpVa != NULL) ? 1u : 0u`（原来未初始化，导致 MPO 提交随机跳过 fetch-pipe MMIO）。
- MDSS SMMU 新建槽位 SMR：`0x80021C00` → **`0x84020820`**（DBY 实测值）。
- 刷新率枚举：去掉 144Hz（`kHz[3] {120,144,60}` → `kHz[2] {120,60}`，两处；一处 `hz==144` 条件同步收敛）。

**msm.c**
- `MSM_PARAM_RAYTRACING` 1 → **0**（A650 无已验证光追路径）。

### 4.3 20:06–20:13：UMD 准备 + 两个子代理中途死亡

- 写入了 `umd\inputs.json`、`umd\mesa\build_mesa27.sh`（5,195 B）、`umd\d3d\{build.sh,build_vkd3d.sh,prepare.py}`、`out\umd\d3d\vkd3d-rules.md`、`out\umd\mesa\inspect\*`。
- `mesa-port` 子代理：从 freedesktop 取得 Mesa 指定提交源码（`git get-tar-commit-id = 3b45ed48e81f5237e66199add1d4aaa25150e270`，归档 SHA-256 `9d6fd398…a3dc58`），在 `/root/mesa-build/sheng-mesa` 配置并开始 `build-arm64`（`ninja` 日志到 23.5 s，约 130 个 `.obj`、9 个 `.a`），随后 **QUOTA 429 死亡**；**没有 DLL**。
- `d3d-port` 子代理：在 `/root/mesa-build/sheng-d3d-*` 用 git archive 导出固定提交（dxvk-umd `086cea5b…`、vkd3d-proton `f5210c14…`、Adreno740-D3D11-DXVK `da6fcef0…`、Adreno740-D3D12-VKD3D `0dcfca59…`），跑了多轮构建尝试；最后一个工作区 `/root/mesa-build/sheng-d3d-20261222T121243Z` 的 `build-arm64` 有 43 个 `.o` + `triton.a`，随后 **AUTH 403 死亡**；**`out\` 为空，没有 DLL**。
- 两个代理都没有提交最终总结；它们对 `umd\`、`out\umd\` 的写入保留如上。无任何 UMD 产物进入仓库或平板。

### 4.4 20:13 之后：第二轮 KMD 启动链重构（**未完成，当前源码编译不过**）

- 用 `E:\ai进程\sheng_audit\port_boot.py` 对 `src\hw.c` 做了一次大改（约 1041 行 ±）：把 GMU 上电/HFI/日志/SMMU 从“sheng 内联 A740 代码”改为调用 `hw_a650/` 的 `gmu_boot.c`、`gmu_hfi.c`、`gpu_smmu.c`（这三个文件已在 20:02 那轮进入构建清单）。
- 当前 `src\hw.c`：236,326 B，SHA256 `3660F6F5B77199D8E5604A2877F966741A3903B026FADF97263F5C8CCD88F75A`。
- 该轮改动**没有构建过、没有测试过**；目前连编译都过不去，原因是缺少 `src\kona_layout.h`（`hw.c` 第 13 行 `#include "kona_layout.h"`）。

**port_boot.py 大致做了什么（接手时请以实际 hw.c 为准）**
- 增加 include：`hw_a650/gmu_hfi.h`、`hw_a650/gpu_smmu.h`、`kona_layout.h`。
- 删除：`PA_GPU_QTB`、`PA_APPS_RSC_DRV2`、`g_Rsc`、`g_CmdDb` 以及 `CmdDb*`/`RpmhWriteTcs0`/`WaitTcs` 整块；`kA740*` 寄存器表（AoHwcg/Gbif 等）；`g_Cb2Active`、`g_HfiSeq`、`g_GmuPoolVa/Pa`、`g_GicGpuSavedPrio`、`HwHealGicSpiDirql()` 的调用（定义可能还在）。
- 新增全局：`GMU_CONTEXT g_KonaGmu; GPU_SMMU_CONTEXT g_GmuBank; PMDL g_GmuPages; PUCHAR g_GmuData; BOOLEAN g_GmuMapped, g_GmuStarted, g_UnsafeDma; ULONG g_GpuStream, g_GpuOldS2cr, g_GmuOldS2cr;`。
- 新增函数：`KonaLog`、`KonaFreeStream(sid,mask,bank,&slot,&saved)`、`KonaGmuStart(fw,size)`、`KonaVerifyCb0(va,pa,&observed)`。
  - `KonaGmuStart`：`KonaFreeStream(5, 0x400, 1, …)` → 分配 0x20000 页表 + `KONA_DATA_BYTES` 的 MDL（`MmAllocatePagesForMdlEx`，`MmNonCached`）→ 映射到 CB1（`GpuSmmuBegin/Map/Commit`）→ 用 `GpuSmmuTranslate`（ATS1PR/PAR）探测若干地址 → 填 `GMU_CONTEXT` → `GmuHfiPrepare` → `GpuSmmuSetStallOnFault` → `GmuBoot` → `GmuHfiStep1Unmask` → `Step2CtrlInit` → `Step3Send` → `StepMessage(4..7)` → `GmuHfiOobGpuSet`。
  - `BootPowerAndGmuLocked`：改为 `KonaGeometry(R32(g_Smmu, 0x24u))` 校验（SIDR1）→ 确认 CB0/CB1 未启用、GMU 在复位态 → 读固件 → `KonaGmuStart`。
  - `HwStopLockedEx`：改为 `GmuStop(&g_KonaGmu)` + `GpuSmmuTeardown(&g_GmuBank)` + 关闭 CB1 并恢复 S2CR + 释放 MDL / 0x20000 页表；失败时置 `g_UnsafeDma`，`HwStartLocked` 遇到它直接失败。
  - CB0：用 `KonaVerifyCb0(A740_TTBR1_BASE + A740_OFF_SQE, g_SqePoolPa, …)` 与 `... + A740_OFF_RING, g_SysPoolPa` 做 ATS 验证替代 QTB/ECATS；GPU 流 `KonaFreeStream(0, 0x401, 0, …)`、SMR `0x84010000`；`g_ActiveRings` 由 `KONA_TEST_RINGS`、preempt 分配结果、自检结果、`g_DxgkSyncValid` 共同决定。
  - CP 初始化补 A650 寄存器（`0x842/0xc01/0xe00/0xf810` 地址模式、GBIF_QSB 0x3c03..、0x11 QoS、0xe05/0xe06/0xe18、0x8c2/0x8c1/0x8c3、UCHE ways=4、client_pf=1 等）。
  - `HwDcvsSendVoteLocked` 改为 `GmuHfiSetPerfLevel`；PRR 路径禁用；`0x88000031`→`0x80000004`、`0x1F8C3`→`0x1F8C4`。

---

## 5. 当前源码状态（接手第一步）

### 5.1 编译状态

- `hw.c` 单独编译：`fatal error C1083: 无法打开包括文件: “kona_layout.h”`（已实测，exit=2）。
- 用一个**临时桩** `E:\ai进程\sheng_audit\stubcheck\kona_layout.h`（只有声明、宏全 0）放在 include 最前，`hw.c` **能编译通过（exit=0，仅 C4819 代码页警告）**。→ 说明当前唯一编译阻断就是 `kona_layout.h` 的实现。
- 8 项主机测试**不编译 hw.c**，21:05 重跑仍 `pass=8 fail=0`；但它们不能覆盖启动链。

### 5.2 `kona_layout.h` 需要提供什么（hw.c 的引用）

宏：
- `KONA_DATA_BYTES`（GMU MDL 总字节数）
- `KONA_EXT_BASE`、`KONA_EXT_SIZE`（GMU 外部数据/固件窗口 IOVA 区间）
- `KONA_HFI_OFF`（HFI 区在数据区里的偏移）
- `KONA_TEST_RINGS`（是否允许 4-Ring 自检；建议先 0 = 单环）

函数（签名按 hw.c 调用推断）：
- `BOOLEAN KonaGeometry(ULONG sidr1)` — hw.c 传入 `R32(g_Smmu, 0x24u)` = SIDR1（现机 `0x20000005` → CB base 0x8000）。
- `BOOLEAN KonaOverlaps(ULONG smr, ULONG sid, ULONG mask)` — 判断已存在 SMR 是否与目标 SID/mask 重叠（`KonaFreeStream` 用）。
- `BOOLEAN KonaValidImage(PUCHAR fw, ULONG size)` — 校验 `a650_gmu.bin`（16 字节头 + 数据块的列表）。
- `ULONG KonaGmuVa(ULONG off)` — 数据区偏移 → GMU IOVA。
- `BOOLEAN KonaParMatches(ULONGLONG par, ULONGLONG pa)` — ATS PAR 是否命中期望 PA（bit0=1 表示 fault）。
- `ULONGLONG KonaCanonicalVa(ULONGLONG va)` — 写 ATS1PR 前的地址规范化（参考 `gpu_smmu.c` 里 `SmmuCbReg` / 旧 `GpuSmmuTranslate` 用法）。

参考数据：
- `hw_a650/gmu_run.c` 的 GMU 地址布局：ICACHE `0x4000..0x1000000`、dummy `0x60000000`、log `0x60001000`（0x4000）、HFI `0x60005000`（0x4000）、页表 `0x20000`。
- `hw_a650/gmu_hfi.c`：HFI 表头 + 2 个队列头，队列数据在 `HfiGmuAddress+0x1000` / `+0x2000`，每队列 0x1000 字节；`GmuHfiPrepare` 会按 `gmu->HfiGmuAddress` 自己算 IOVA。
- `a650_gmu.bin` 实际块（41,548 B，已解析）：ITCM `0x0`(0xC0)、`0x200`(0x140)、`0x400`(0x370C)；外部 `0x4000`(0x55D0)、`0x157000`(0x398)；DTCM `0x10004000`(0xEC0)、`0x10007FDC`(0x18)；描述符：`0x4000` len 0x8000、`0x144000` len 0x13000、`0x157000` len 0x9000、`0x60000000` len 0x1000。
- 新 `KonaGmuStart` 里的 ATS 探测地址：`KonaGmuVa(0)`、`KonaGmuVa(0x157000-KONA_EXT_BASE)`、`KonaGmuVa(KONA_EXT_SIZE-4096)`、`KonaGmuVa(KONA_EXT_SIZE)`、`KonaGmuVa(KONA_EXT_SIZE+4096)`、`KonaGmuVa(KONA_HFI_OFF)`、`KonaGmuVa(KONA_HFI_OFF+8192)` — 这些都必须落在已映射的 MDL 范围内，且 `g->LogGmuAddress = KonaGmuVa(KONA_EXT_SIZE+PAGE_SIZE)`（LogSize 4 页）。设计这个布局时要让 `IcacheGmuAddress=KONA_EXT_BASE`、`IcacheSize=KONA_EXT_SIZE` 与固件块地址（0x4000…0x160000）相容。

### 5.3 两个恢复选项

- **A（继续第二轮）**：写 `src\kona_layout.h`（真实实现）→ `build_sheng_a650.ps1` → `run_host_tests.ps1` → 修编译/告警 → 重新审计（这轮改动风险高，需要逐项核对 gmu_boot/gmu_hfi 的调用约定，例如 `GmuHfiPrepare` 需要在 `GmuBoot` 之前、`GmuHfiOobGpuSet` 之后如何接管 `g_OobHeld` 等）。
- **B（回到可构建基线）**：把 `E:\ai进程\sheng_audit\pre_integration\src\hw.c`（`4081E8BC…`）覆盖回 `native\src\hw.c`，即回到 20:02 的 6986C8FF 状态（其余文件未再改动）。注意 `pre_integration\src` 还包含当时的 disp.c/msm.c 等，整目录覆盖更保险。

---

## 6. KMD 审计遗留项（截至 20:13，尚未修 / 待实机核对）

来自 `audit-kmd-alignment`、`audit-hardware-constants` 的只读审计（细节见 `GPU_FULLSTACK_ALIGNMENT_AUDIT_2026-12-22.md`）：

1. **4-Ring 硬件抢占未启用**：`HwStartLocked` 仍强制单环（`g_ActiveRings` 逻辑受 `KONA_TEST_RINGS` 控制，目前未验证）；`msm.c` 仍报 `MSM_PARAM_PRIORITIES = A740_NR_RINGS (4)`、`ddi.c` 仍宣称抢占能力，需统一或先按单环申报。`HwTriggerPreempt`/`HwPickNextRingDirql`/`HwPreemptReconcileDirql` 代码都在。
2. **DP 仍是 stub**（`dp_stub_a650.c`：`DpIsConnected=FALSE`、`DpGetEdid` 空）；`dby_dp.c` / `dp.c` / `dp_hw_core.c` 不在构建里。`ddi.c` 仍可能报告两个输出（待核对）。
3. **显示**：NT36523 的 60/120Hz DCS 切换（`DispHwSetRefreshHz` 仍无条件 `return FALSE`，此前已把枚举收敛为 120/60）；背光 `DispHwSetDbv` 被 `#if 0` 跳过（仍返回成功）；`disp.c` 的 `g_IntfVtotal`、面板 timing/DCS 目前沿用 UEFI 的；MPO 的 QSEED4/QoS 参数是否适配 DPU6 仍需核对；`mdp_scanout.h` 的 INTF1 偏移 `0x6A000` 与旧 DBY 实测 `0x6A800` 不一致（**尚未改**）。
4. **`ddi.c`**：`TgMigrateLegacyUmdRegistry` 在 `#if 0` 里 `return` 绕过 `ZwClose`（句柄泄漏）；旧 UMD 绑定（`dby_d3d11umd.dll` / `vulkan_freedreno.dll`）保留。
5. **GIC**：20:13 那轮已把 `HwHealGicSpiDirql()`、`HwGicWaitRwpDirql()`、`A740GicPickHealRouter()` 的定义和调用一起删掉（仅 hw.c:4841 剩一行注释提到）；`g_Gicd` 的只读遥测（`HwReadGicSpiState/Detail`）还在。需确认没有遗留引用、并复核不再直接写 GICD。
6. **GMU 启动协议**：第一轮仅做了“能编译”的寄存器替换；20:13 这轮改为调用 `gmu_boot/gmu_hfi/gpu_smmu`，**未验证**；`g_GmuIfpcEnable` 默认 0（IFPC 关）。
7. **SMMU**：CB0/CB2 偏移按 IDR1 硬编码 `0x8000/0xA000`（`KonaGeometry` 应校验）；SID/mask 需按板级核对（GMU 5/0x400、GPU 0/0x401）。
8. 其他小项：`ddi.c` 里 BIOS/GPU 名称仍写 A740；`adreno740.h` 注释/名称残留 3048x2032（多为注释）；`msm.c` 的 `wantWc = TRUE`（第一轮未改）仍覆盖 6S Pro 的 `DispNeedsWcScanout` 逻辑。
9. 包：`out\pkg` 只有 `dbygpu.sys` + `dbygpu.inf`；`dbygpu.inf` 引用 CAT、三架构 UMD、Vulkan DLL、ICD JSON，均未产出。

---

## 7. UMD / Turnip / DXVK / D3D12 / Venus 状态与续跑

### 7.1 状态

| 组件 | 状态 | 证据 |
|---|---|---|
| Mesa 27 Turnip (Vulkan) | 已取源码并开始构建，**无 DLL** | `/root/mesa-build/sheng-mesa`：`mesa-3b45ed48…` 源码、`src-common/src-arm64/build-arm64`、约 130 `.obj`、9 `.a`、0 `.dll` |
| WGL / Freedreno OGL | 未开始（脚本有 `MODE=wgl` 分支） | — |
| DXVK / D3D11 | 隔离工作区已备、部分对象已编，**无 DLL** | `/root/mesa-build/sheng-d3d-20261222T121243Z/build-arm64` 43 `.o` + `triton.a`；`out\` 空 |
| D3D12 / VKD3D | 未开始构建（`build_vkd3d.sh` 未成功跑） | — |
| Venus / dbyvenus | 未开始 | 旧 `dbyvenus.sys` 48,528 B 仍是旧线 |
| 平板 UMD | 旧 055x | 18:50：`dby_d3d11umd.dll` `DB9C15C5…`；`vulkan_freedreno*.dll` `DF49A130…` / `4354F3CF…` |

### 7.2 已有脚本（在 `dby-a650-sheng\umd\`）

- `inputs.json`：目标/参考/产物名/policy（`isolated_output`、`modify_reference_tree=false`、`deploy_automatically=false`、`github_upload_automatically=false`）。
- `mesa\build_mesa27.sh`：`ROOT` 默认 `/root/mesa-build/sheng-mesa`，`SHA=3b45ed48…`，`ARCH=all`，`MODE=turnip|wgl`，`JOBS=1`；流程：tarball 校验 commit → `src-common` 复制 + overlay + `apply_turnip_27.py` → 每架构 `meson setup`（`-Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm`、`-I/root/mesa-build/wdk-inc`）→ `meson compile -j 1` → 收集 `*.dll/*.json` 到 `out\umd\mesa\<arch>\` 并按架构改名（arm64 `vulkan_freedreno.dll`、x64 `_x64`、x86 `_x86`）。
  - 续跑：`wsl.exe -d Ubuntu-24.04 -u root -e bash /mnt/d/.../dby-a650-sheng/umd/mesa/build_mesa27.sh`（会重建 build-arm64；注意脚本 `rm -rf` build/src 目录；tarball 已存在会跳过下载；`src-common` 也会重建）。**注意：子代理在 20:12–20:13 配置后进程被中断，重跑前先确认脚本能幂等。**
- `d3d\prepare.py`：从本地 git 对象库 `git archive` 导出固定提交到 `$WORK`（`WORK=/root/mesa-build/sheng-d3d-<UTC>`）；`PINS` 见文件。
- `d3d\build.sh`：调 `prepare.py`，复制 `adreno740_escape.h` / `msm_drm_k.h` 到 `$WORK/kmd/src`，生成 `dby_d3d11umd*.def`，`make -C Adreno740-D3D11-DXVK -j1 PREFIX=… BUILD_DIR=… DXVK_PATH=…`，产出 `out\<arch>\dby_d3d11umd*.dll` + `.readobj.txt`，最后写 `out\umd\d3d\build.env` 并复制到 `out\umd\d3d\dxvk\`。
- `d3d\build_vkd3d.sh`：接 `build.sh` 的工作区，把 `Adreno740-D3D12-VKD3D` 的 bridge 复制进 `vkd3d-proton/libs/vkd3d`，跑 `apply_vkd3d_wddm.py`，修 x64 ICD 名，三架构构建 `dby_d3d12umd*.dll`。
- `out\umd\d3d\vkd3d-rules.md`：vkd3d 构建规则笔记。
- `out\umd\mesa\inspect\{arm64-mingw.ini,tu.txt,zink.txt}`：交叉文件/特性检查。

### 7.3 参考固定版本

- Mesa 上游 `3b45ed48e81f5237e66199add1d4aaa25150e270`（归档 sha256 `9d6fd398…a3dc58`）；参考 overlay 仓 HEAD `e0a52d6166af`。
- DXVK 侧：`dxvk-umd` `086cea5b0008506d2c0779722f088998b0f00982`、`Adreno740-D3D11-DXVK` `da6fcef09fe2989bf04d7be262a6eae3ad196386`。
- VKD3D 侧：`vkd3d-proton` `f5210c14b390d2d8000f5d234a3e4d97b3e6d415`、`Adreno740-D3D12-VKD3D` `0dcfca59448ad7857b46ae01ac5390ee9d8bb759`。
- 完整清单见 `/root/mesa-build/sheng-d3d-20261222T121243Z/inputs.txt` 与 `umd\mesa\inputs.json`。

### 7.4 UMD 未完成/待确认

- 产物命名按 `UMD_FULLSTACK_ALIGNMENT_2026-12-22.md` 的表格（arm64/x64/x86 三套，D3D11/D3D12/Vulkan 不同名）。
- 新 KMD 仍暴露 `MSM_PARAM_GMEM_BASE = 0x00100000`，而旧 `turnip-overlay/apply_dby_turnip.py` 曾把 `device->gmem_base` 设 0 —— 需以实机回读为准，不要照抄旧脚本。
- `umd\inputs.json` 与 `umd\mesa\inputs.json` 只是清单，没有校验器/打包脚本。
- `dbygpu.inf` 引用 CAT/UMD/ICD，均无产物；`out\pkg` 只有 sys+inf。

---

## 8. 平板与部署状态

- 最后成功核实（18:50）：boot 12:50；**KMD = `AE64A95A801E66E5…`**（旧 055I，`trial-055i-sync\kmd\out\pkg\dbygpu.sys` 329,616 B）；**UMD = `DB9C15C58E8056B8…`**；`vulkan_freedreno` = `DF49A130…` / `4354F3CF…`。
- 21:02 尝试 SSH `192.168.31.102:22` → `Connection timed out`（平板可能休眠/关机/换网）。接手时先用 `tablet.ps1` 确认是否可达。
- **任何新构建都没有部署**；Pass 12（81830047）也没有上机。
- 回退基线：旧 055I 仍在线（`trial-055i-sync` 与仓库 HEAD d369f91 的 packages 是它）；新线原始 Pass 12 包在 `E:\ai进程\sheng_audit\pre_integration\pass12\`（81830047）。

---

## 9. Git / 仓库状态

- `HEAD = d369f91`（"gpu-v2: sync source, docs and packages to 0x055I (build 562, 2026-12-22)"），`origin/main` 相同。**没有新 commit、没有新 push**。
- 本地未提交（`git status --short`）：
  - `M README.md`
  - `M packages/dby-gpu-v2/kmd/dbygpu.sys`（→ Pass 12 `81830047…`）
  - `?? dby-gpu-v2/dby-a650-sheng/`
  - `?? dby-gpu-v2/docs/DESIGN_A650_SHENG_2026-12-22.md`
  - `?? dby-gpu-v2/kmd/README-DEPRECATED.md`
  - （本轮又复制进 docs：`GPU_FULLSTACK_ALIGNMENT_AUDIT_2026-12-22.md`、`UMD_FULLSTACK_ALIGNMENT_2026-12-22.md`、`HANDOFF_2026-12-22_GPU_ALIGNMENT.md` → 3 个新的 `??`）
- 仓库里的 `dby-a650-sheng\` 是 **Pass 12 原始快照**，不是 native 的最新状态；把 native 同步回仓库前先问用户（用户要求验证成功后才上传；本地复制不等于上传，但也别顺手 commit）。
- 注：`README.md` 的 “当前状态” 可能还写着旧 055I 对齐内容，尚未更新。

---

## 10. 建议的下一步（按顺序）

1. **先决定走 A 还是 B（§5.3）**。
   - 建议先 B：恢复 `pre_integration\src\hw.c` → 构建 + 测试确认 6986C8FF 可复现（基线）；再在一个副本上做 A。
   - 或者直接 A：写 `kona_layout.h`，编译修到 0 error，再跑测试。
2. **完成 `kona_layout.h`**（§5.2），把 20:13 的重构编译通过；逐项核对 `gmu_boot.c` / `gmu_hfi.c` / `gpu_smmu.c` 的调用约定（`GmuHfiPrepare` 在 `GmuBoot` 前、`GmuHfiStep1..3` 顺序、`GmuHfiOobGpuSet`、`g_OobHeld` 标志、`GmuStop` 后的清理、CB1 teardown 与 S2CR 恢复）。
3. 修 §6 的遗留项，至少：GIC heal 彻底移除/禁用；`MSM_PARAM_PRIORITIES` 与单环一致（或真正启用 4-ring 并实机验证）；`mdp_scanout.h` INTF1 0x6A800；`ddi.c` 注册表句柄泄漏；DP/背光/刷新率按实际能力收敛申报（宁可先不报，不要假装支持）。
4. 重新跑 `build_sheng_a650.ps1` + `run_host_tests.ps1`；把结果（哈希、大小、测试输出）记到 docs。
5. **UMD 续跑**（先 Mesa，再 DXVK，再 VKD3D；一次一个）：
   - 先检查 `/root/mesa-build/sheng-mesa` 里脚本是否可重入（`build-arm64` 已配置，可直接 `ninja -C build-arm64 -j1` 接着编，或重跑脚本）。
   - `d3d\build.sh` 重跑（新 `WORK` 目录），确认 `out\umd\d3d\dxvk\arm64\dby_d3d11umd.dll` 出现；再跑 `build_vkd3d.sh <WORK>`。
   - 验收：PE machine/导出（`OpenAdapter10_2`/`A740D11SetWsiShell`/`OpenAdapter12`/`vk_icdGetInstanceProcAddr`）、依赖 DLL、不引用 dxgi/d3d12 直连、三架构命名。
6. **静态/主机测试通过后才考虑实机**；实机前做同版备份与回退脚本；实机后记录日志（KMD hash、UMD hash、boot 时间、`SplitPagetables=1`、`ActiveRings`、抢占计数、是否闪屏）。
7. 全部通过 + 用户明确同意后，才 commit/push。

---

## 11. 命令速查

```powershell
# KMD 构建（会编译并签名；当前会因 kona_layout.h 失败）
& 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng\build_sheng_a650.ps1'

# 主机测试（当前仍 8/8，不编译 hw.c）
& 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng\run_host_tests.ps1'

# 仓库状态
wsl.exe -d Ubuntu-24.04 -e bash -c 'cd "/mnt/d/workbuddy/2026-11-25-22-04-11/matepad11-dby-w09-woa-drivers" && git status --short'

# 平板（需可达）
. .\tablet.ps1
Invoke-Tablet @'
"KMD="+(Get-FileHash ((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu).ImagePath -replace '^\\SystemRoot\\','C:\Windows\')).Hash
"UMD="+(Get-FileHash C:\Windows\System32\dby_d3d11umd.dll).Hash
exit 0
'@

# WSL 检查构建残留
wsl.exe -d Ubuntu-24.04 -u root -e bash /mnt/e/ai进程/sheng_audit/state_probe.sh
```

---

## 12. 备份、哈希与审计目录

### 12.1 `E:\ai进程\sheng_audit\`

| 文件/目录 | 说明 |
|---|---|
| `pre_integration\src\` | **第一轮修复后的完整 src**（20:02 构建状态；`hw.c` = `4081E8BC…` 267,720 B） |
| `pre_integration\pass12\` | 原始 Pass 12 `out\pkg`：`dbygpu.sys` 346,512 B `81830047…`、`dbygpu.inf` 2,702 B |
| `stubcheck\kona_layout.h` | 仅为验证编译的桩（宏=0，函数只声明）；**不是实现** |
| `port_boot.py` | 20:13 对 hw.c 做第二轮重构的脚本（可回看它改了什么） |
| `*.diff`（17 个） | `ref` vs Pass 12 逐文件 diff：`hw.c.diff`、`disp.c.diff`、`disp_mpo.c.diff`、`a740_sched.c.diff` 等 |
| `state_probe.sh`、`diff_probe.sh` | 状态/差异探测脚本 |
| `parsefw.py` | 早期解析 GMU 固件用的脚本（未跑通，改用 PowerShell 解析） |

### 12.2 关键哈希

| 文件 | 大小 | SHA256 |
|---|---|---|
| native `src\hw.c`（当前，20:13） | 236,326 | `3660F6F5B77199D8E5604A2877F966741A3903B026FADF97263F5C8CCD88F75A` |
| `pre_integration\src\hw.c`（第一轮，20:02 构建用） | 267,720 | `4081E8BC106AED6CB72680068CA4AEFD3898383D190FA0E6291126E150E7435E` |
| 仓库快照 `src\hw.c`（Pass 12 原始） | 266,242 | `6BB52621AF5DF65E3538848E8FA1D1547199E1BDA06BCF18A860E63B2061113F` |
| native `src\disp.c` | 425,497 | `AE2FA3BD7A019F15EB6F9D08860C98E334EFFF3E776208CD60AC8EAA934E6198` |
| native `src\msm.c` | 224,499 | `3357CB95D8BA4121BA45ECEBE4F8B4A348CEE6478D6C10FD7A374DCB5ECF62B0` |
| `build_sheng_a650.ps1` | 3,196 | `20FE682FE21A6F5698408562FFEDE3EE92DAE3C51BD15459FFF40F27525CE14B` |
| native `out\pkg\dbygpu.sys`（20:02，最近可构建） | 326,544 | `6986C8FFE9C78C65333496436A68F5E80EFA5BAE0BB22469702A0C9DFE1C13B7` |
| 仓库/Pass12 `out\pkg\dbygpu.sys` | 346,512 | `818300474CB441410E7E68E040F883E58CF412580FD49D440FA9E139663577BE` |
| `umd\mesa\build_mesa27.sh` | 5,195 | `98F9AB74C44BD3DB3F1F1F772DA2D50990091D1B3B7FA73E9E9C7B661871E3F3` |

### 12.3 WSL 侧残留目录

- `/root/mesa-build/sheng-mesa`（1.4 GB）：`mesa.tar.gz` 46,794,082 B、`mesa-3b45ed48…`、`src-common`、`src-arm64`、`build-arm64`（已配置、部分编译）、`arm64-mingw.ini`。
- `/root/mesa-build/sheng-d3d-20261222T1207…` 到 `…121243Z`（约 10 个，每个 ~240 MB）：隔离工作区（dxvk-umd、vkd3d-proton、Adreno740-*、build-arm64、out 空）。可只保留最后一个 `121243Z` 续跑，其余可清理。
- `/root/mesa-build/dby-v2/wdk-10.0.26100.0`：WDK 头（构建脚本引用）。

---

## 13. 给接手者的一句话

**先把 `kona_layout.h` 补上让 20:13 的启动链重构能编译（或回退到 `pre_integration\src` 的 6986C8FF 基线），再按 §6 逐项收口 KMD；UMD 从 `/root/mesa-build/sheng-mesa` 续编 Mesa、从 `sheng-d3d-20261222T121243Z` 续 DXVK；全程不 push、不部署，实机证据说话。**
