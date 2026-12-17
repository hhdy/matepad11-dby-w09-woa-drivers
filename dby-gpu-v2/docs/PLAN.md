# DBY-W09 (SM8250 / Adreno 650) Sharky 路线 GPU 驱动完整适配计划书

> 工程根目录：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2`
> 原则：**先跑通、再提速、每步可回滚、每步有实机量化指标**。

---

## Phase 0：独立工程搭建与硬件基线核对（顺序 1）
1. **剥离并复制现有已验证的 Adreno 650 硬件底座**
   - 从 `dby-gpu/src/` 拷贝 `gpu_boot.c/.h`、`gmu_fw.c/.h`、`gmu_boot.c/.h`、`gmu_hfi.c/.h`、`gmu_run.c/.h`、`gpu_cp.c/.h`、`gpu_smmu.c/.h`、`smc.asm` 至 `dby-gpu-v2/kmd/hw_a650/`。
   - 保持 `dby-gpu/` 与旧版 `elishrgpu.sys` 原封不动作为应急回滚基线。
2. **核对原厂 Kona 源码（`ref_sources/dby-w09-4.0/`）硬件参数**
   - 对照 `drivers/gpu/msm/adreno_a6xx*`、`kgsl_gmu*` 与 Kona DTS，整理一份 `docs/kona_hw_table.md`：
     - Adreno 650 `chip_id=0x06050001`、GMEM 大小、UBWC 3.0（A650 与 A740 的 UBWC 4.0 差异！）、OPP 频率档位、GMU HFI 队列/DCVS 表。
     - SMMU GPU Context Bank 基址与 TTBR0/TTBR1 寄存器偏移。
     - SDE/DPU 6.0 与 DSI 面板（2560×1600 @ 120Hz）物理地址与时钟树（留作 Phase 5）。
3. **建立实机性能基线档案**
   - 在当前 v1 驱动上采集一组对照数据（网易云音乐滚动 CPU 占用与帧间隔、DWM `fb` 耗时、快捷设置图标像素对比），作为后续各阶段验收基准。

---

## Phase 1：KMD 内核升级——移植 Sharky WDDM 2.7 调度与 MSM Escape ABI（顺序 2）
- **目标**：在复用 `hw_a650/` 的前提下，将 KMD 上层从极简 WDDM 2.0 升级为 Sharky 的 WDDM 2.7 + MSM Escape 协议，**显示层暂保持现有 UEFI 线性帧缓冲不变**（降低首版点亮风险）。
- **步骤**：
  1. **定义统一 Escape ABI（`kmd/wddm/dby_escape.h`）**：兼容 Sharky `adreno740_escape.h` 的魔数与核心操作码（`GEM_CLOSE/FLINK/OPEN`、`GET_CAP`、`SYNCOBJ_*` 时间线信号量、`MMAP/MUNMAP`、`GEM_BY_IOVA`、`GET_MEM_STATS`），并补充 `chip_id=0x06050001` 与 A650 GMEM/UBWC 3.0 能力字。
  2. **实现 `kmd/wddm/msm.c` 与 BO 托管**：移植 Sharky 的 GEM BO 生命周期管理、WDDM 跨进程共享 Allocation 导入导出（`flink/open` + KMT shared handle 绑定）、以及 `drm_syncobj` 连续时间线围栏回收。
  3. **升级 `kmd/wddm/ddi.c` 与 `eng.c`**：
     - 放行 DComp/DXGI 合成呈递（包含 `RedirectedFlip` 及 `Flags.Blt && NumDstAllocations == 0`）。
     - 将每进程 `gpu_smmu.c` 从固定 1–4 GB 区间升级为每设备独立 TTBR0 3 级页表（参考 `Adreno740-KMD/src/hw.c` 与 `dby-w09-4.0` KGSL SMMU 代码）。
     - 内置崩溃熔断开关（检测到 `C:\dbygpu\gpu.disable` 自动退回基本显示，防止蓝屏锁死）。
  4. **独立编译与单元测试**：移植 `Adreno740-KMD/tests/` 中的 host 单元测试（围栏顺序、present 校验），在 PC 上先通过编译和单测，再打测试签名生成 `dbygpu.sys`。
- **实机验收标准**：平板开机正常进桌面，日志确认 GMU/CP/TTBR0 正常初始化，旧版或新版 Vulkan 探针通过 Escape 完成提交无 TDR。

---

## Phase 2：Turnip Vulkan ICD 适配新 MSM Escape ABI（顺序 3）
- **目标**：编译同时支持 ARM64 与 x64 的新版 `vulkan_freedreno.dll`，走 Phase 1 的 MSM Escape ABI，开启 A650 硬件原生能力（GMEM、LRZ、UBWC 3.0、时间线信号量与 Win32 外部显存共享）。
- **步骤**：
  1. 参考 `ref/Adreno740-UMD-Mesa/apply_turnip_27.py` 与 WDDM transport overlay，在 WSL 中基于 Mesa 源码创建独立构建目录（不动原有 `build-turnip-*`）。
  2. 将 Turnip WDDM winsys 从旧 `elish_abi.h` 切换到 `dby_escape.h`，接入 `drm_syncobj` 与 `VK_KHR_external_memory_win32`（共享 BO 导入导出）。
  3. 对照实机排障记录验证：**移除 v1 强制注入的 `TU_DEBUG=sysmem,noubwc,nolrz` 降速开关**，先在 A650 上开启 GMEM 与 LRZ，再逐项验证 UBWC 3.0（注意 A650 为 UBWC 3.0，不能照搬 A740 的 UBWC 4.0 参数）。
- **实机验收标准**：`vulkaninfo` 正确识别 Adreno 650，Vulkan 立方体/离屏压测稳定运行无花屏，共享显存跨进程导入导出测试通过。
---

## Phase 3：纯 DXVK D3D11 UMD 移植（`dby_d3d11umd.dll`，核心提速）（顺序 4）
- **目标**：移植 `ref/Adreno740-D3D11-DXVK`，彻底替换 `d3d10umd (TGSI) + Zink`，消除多层 IR 翻译与 `ZINK_DEBUG=noreorder` 瓶颈。
- **步骤**：
  1. 拷贝并清理 `Adreno740-D3D11-DXVK` 核心文件至 `dby-gpu-v2/umd-dxvk/`（`a740_adapter.c` / `a740_device.c` / `a740_dxgi.c` / `a740_resource.c` / `a740_dxvk.cpp` / `a740_vk_bootstrap.c` / `thirdparty/triton/`），先裁剪与 SM8550 `QcomIris` 强绑定的视频解码代码（保留接口桩，后期视需要对接 SM8250 Venus VPU）。
  2. 将 `a740_*` 适配为 Adreno 650：
     - 对齐 `dby_escape.h` 共享表面协议与 UBWC 3.0 布局参数。
     - 启用 DXVK 持久化着色器磁盘缓存（解决 v1 每次启动重新编译 Shader 的卡顿）。
     - **注入实机排障红线校验**：
       - 确认 DXVK 在 A650 上完整支持 D3D11.1 `LogicOp`、Dual-Source Blend 与 `SV_Coverage`（确保 Windows 11 快捷设置 6 个图标锐利完整，不发灰不丢失）。
       - 确认 DXVK 检查 16-bit 跨阶段 IO 能力（规避社区发现的 DXVK Direct2D 花屏坑）。
       - 在任何 GDI 回退呈递分支保留 Per-Monitor V2 DPI 切换（确保 175% DPI 下的网易云音乐等 x64 应用绝不缩在左上角）。
  3. 编译 ARM64 与 x64 双版本 `dby_d3d11umd.dll`（先通过 `tests/test_d3d11_dxvk_host.c` 宿主单测）。
- **实机验收标准**：
  - DWM 桌面、开始菜单、Windows 11 快捷设置 6 按钮图标清晰无锯齿。
  - 网易云音乐（x64 转译）窗口完整铺满，页面滑动流畅度显著提升、CPU 占用明显下降。
  - Edge / Chrome `chrome://gpu` 硬件加速正常，无闪烁与设备丢失。

---

## Phase 4：零拷贝 DWM / DirectComposition 全链路闭环与 GMU DCVS 调优（顺序 5）
- **目标**：消除残留的 CPU 像素搬运，并根据原厂 Kona 频率表解锁 Adreno 650 完整算力与功耗平衡。
- **步骤**：
  1. 验证 DWM 与应用（含 `WS_EX_NOREDIRECTIONBITMAP`、Chromium/Electron 跨进程窗口）全走 WDDM 共享 BO 零拷贝呈递，彻底停用 GDI 回读热路径。
  2. 对照 `ref_sources/dby-w09-4.0/` 中 Kona Adreno 650 OPP 频率表与 GMU HFI DCVS 代码，在 `kmd/hw_a650/gmu_hfi.c` 实现负载动态升频与空闲降频（IFPC/DCVS），避免 GPU 锁死低频或待机过热。
  3. 跑满载/切屏/休眠唤醒稳定性压测，验证无环形死锁、无内存泄漏。

---

## Phase 5（进阶）：原生 SDE / DPU 6.0 硬件直出（替代 UEFI 线性帧缓冲）（顺序 6）
- **目标**：参考 `Adreno740-KMD/src/disp.c`、`disp_mpo.c` 与原厂 `dby-w09-4.0` 的 Kona SDE/DPU 6.0 + DSI 驱动，实现 2560×1600 @ 120Hz 零拷贝硬件扫描输出（Scanout）与硬件 VSync。
- **前提**：仅在 Phase 1–4 完全稳定后启动，且保留注册表开关可一键切回 UEFI 线性 FB 兜底。
- **步骤**：
  1. 从 `dby-w09-4.0` 与 `dby-w09-kernel-main` 提取 MatePad 11 面板的 DPU 6.0 SSPP/VIG/LM/INTF 物理地址、SMMU Display Context Bank 编号与 TE/VSync 中断号。
  2. 实现单层主平面零拷贝 Scanout（直接把 DWM 主表面 BO IOVA 交给 DPU 扫描，彻底干掉 `fb: map+escape` 的 ~13ms/帧 CPU 拷贝）。
  3. 视稳定性逐步补齐 120Hz 动态刷新率、屏幕旋转与 MPO 多平面合成。

---

## Phase 6（可选扩展）：D3D12（vkd3d-proton）与 OpenGL 4.6 WGL ICD（顺序 7）
- 参考 `SharkyWoA/Adreno740-D3D12-VKD3D` 与 `Adreno740-UMD-Mesa` 的 `wgl-icd.patch`，在稳定的 `dbygpu.sys` + `Turnip` 底座上补齐 D3D12 与 OpenGL 支持。

---

## 执行顺序与状态追踪
- [x] **Phase 0**：复制 `hw_a650/` 底座 + 提取 Kona 源码硬件参数表（`kona_hw_table.md`）+ 记录 v1 实机基线
- [x] **Phase 1**：`dbygpu.sys`（WDDM 2.7 + MSM Escape ABI + 共享 BO + TTBR0 + 崩溃熔断）
- [x] **Phase 2**：Turnip Vulkan ICD 适配新 Escape ABI 与 A650 GMEM/LRZ/UBWC 3.0
- [x] **Phase 3**：`dby_d3d11umd.dll`（纯 DXVK 替换 `d3d10umd + Zink`，ARM64 + x64）
- [ ] **Phase 4**：零拷贝 DWM/DComp 闭环 + Kona GMU DCVS 调频与稳定性压测
- [ ] **Phase 5**：Kona DPU 6.0 零拷贝硬件直出（消除 UEFI FB CPU 拷贝）
- [ ] **Phase 6**：D3D12 (`vkd3d-proton`) 与 OpenGL WGL ICD