# DBY-W09 GPU v2 交接与进度日志（HANDOFF_STATUS）

> 供任意后续 Agent 无缝接续使用：每次完成一个阶段均同步更新本文件与 `PLAN.md`。

## 当前阶段
- **已完成**：**Phase 0–3**、**Phase 4**（全系统纯 DXVK DWM + GPU 直出旋转 Blit + MDP 硬件双缓冲）、**Phase 5 提速与 Win11 Shell 修复（2026-12-16）**：
  1. **KMD `2.0.3`（build `0x0503`）实机生效**：`kmd/hw_a650/gpu_cp.c` 编程 1 MiB GMEM 窗口（`UCHE_GMEM_RANGE_MIN=0x00100000`, `MAX=0x001FFFFF`）及 UBWC 3.0 寄存器（`RBBM_NC_MODE_CNTL=0x1`, `RB_NC_MODE_CNTL=0x816`, `TPL1_NC_MODE_CNTL=0x6`, `SP_NC_MODE_CNTL=0x26`, `UCHE_MODE_CNTL=0x600000`）；`dby_escape.h` 同步 `DBY_A650_GMEM_BASE=0x00100000`。原 `2.0.2` 备份于 `C:\dbygpu\backup_v2_0_2\elishrgpu.sys`。
  2. **修复 Win11 任务栏显示不全、开始菜单与控制中心空白**：`umd-dxvk/thirdparty/triton/tritonDDI.c`（`tritonGetCaps`）此前沿用 Adreno 740 配置，误报 `TiledResourcesSupportFlags = TIER_1|TIER_2` 与 `ConservativeRasterizationTier = TIER_2`，但 A650 Turnip 无 Sparse 队列且未启用 `VK_EXT_conservative_rasterization`，导致 WinUI/DirectComposition/D2D1 渲染失败。两项均归零并热部署 ARM64+x64 `dby_d3d11umd*.dll` 后，任务栏、开始菜单、控制中心立即恢复正常（用户已实机确认）。
  3. **Turnip 默认启用 GMEM + UBWC 3.0**：`turnip-overlay/apply_dby_turnip.py` 在检测到 KMD `>= 2.0.3` 时默认开启 GMEM 与 UBWC 3.0（保留 `DBY_TU_SAFE=1` / `DBY_TU_NO_GMEM=1` / `DBY_TU_NO_UBWC=1` 回退开关），ARM64+x64 `vulkan_freedreno*.dll` 已重编并热部署至 `C:\Windows\System32\`，重启 `dwm` 与 Shell 进程后零 fault 稳定运行；已清理 `C:\Users\Public\dby_diag\`。
- **下一步**：请用户实机确认开启 GMEM + UBWC 3.0 后的桌面显示无花屏且拖拽流畅度提升；如一切正常，视需要清理 `C:\dbygpu\old_*` 备份文件。

## Phase 1 已完成清单（2026-12-15）
1. **核对修正关键实机参数**：
   - 交叉对照 `dby-gpu/src/elishgpu.c:3316` 与 `kona-gpu.dtsi`，确认实机 Adreno 650 参数为：`chip_id = 0x06050002u`（A650 rev2）、`gmem_size = 0x100000ull`（1 MiB）、`highest_bank_bit = 16`、`UBWC 3.0`（`ubwc-mode=4`, `swizzle=0x6`, `macrotile=1`）、`max_freq = 587 MHz`。
2. **新增 WDDM 2.7 / Sharky 兼容核心模块（`kmd/wddm/`）**：
   - `dby_escape.h` + `msm_drm_k.h`：与 Sharky `TOPAZGPU_ESC_MAGIC ('TGPU')` 线级兼容的 Escape 协议与 A650 硬件常量。
   - `msm_bo_sync.h` + `msm_bo_sync.c`：实现 GEM BO 生命周期（`GEM_NEW/INFO/CLOSE/FLINK/OPEN/GEM_BY_IOVA`）、内存统计（`GET_MEM_STATS`）、SubmitQueue 管理、`drm_syncobj` 二值/时间线信号量（`CREATE/DESTROY/HANDLE_TO_FD/FD_TO_HANDLE/TRANSFER`）、DComp 零拷贝 Present 放行谓词（`DbyPresentShouldAccept`）及内核崩溃熔断检查（`C:\dbygpu\gpu.disable`）。
   - `dbygpu.c`：基于已实机验证的 A650 底座（`hw_a650/`）接入上述模块，版本号升级至 `0x0501`，同时**完整保留旧版 `ELISH_ESCAPE_*` 与 UEFI 线性帧缓冲向后兼容**。
3. **验证与构建产出**：
   - **宿主机单测全绿**：`kmd/tests/test_phase1_host.c` 通过 `gcc -std=c99 -Wall -Wextra -Werror` 编译并全部断言 PASS。
   - **ARM64 KMD 构建与测试签名成功**：`scripts/build_kmd.ps1` 以 MSVC ARM64 `/W4 /WX` 零警告编出并签名 `kmd/out/pkg/dbygpu.sys`（155,536 bytes，SHA256 证书 `235BD4CDD2173AF4109F7F944599755972F2E847`）。

## 接下来该完成什么（Phase 2 精确执行清单）
1. **建立独立 Turnip 构建环境**：在 WSL 中基于 `/root/mesa-build/mesa-26.2.7` 创建独立 overlay 目录（不动旧 `build-turnip-*`），参考 `ref/Adreno740-UMD-Mesa/apply_turnip_27.py`。
2. **切换 Turnip WDDM winsys 至 `dby_escape.h`**：
   - 将 `tu_knl_wddm` 对接 `TOPAZGPU_ESC_MAGIC`（`GET_PARAM`、`GEM_NEW/INFO/FLINK/OPEN/CLOSE`、`SYNCOBJ_*`、`SUBMITQUEUE_*`）。
   - 接入 `VK_KHR_external_memory_win32`（共享 BO 导入导出），为 Phase 3 的纯 DXVK UMD 铺路。
   - 去掉旧版强制降速的 `TU_DEBUG=sysmem,noubwc,nolrz`，开启 A650 GMEM/LRZ，并按 `kona-gpu.dtsi` 配置 UBWC 3.0（`highest_bank_bit=16`）。
3. **编译产出**：ARM64 与 x64 双版本新版 `vulkan_freedreno.dll` 放至 `dby-gpu-v2/turnip-overlay/out/`。
## Phase 1 实机验收记录（2026-12-15 23:07 PASSED）
- **实机验证状态**: `PHASE 1 ON-DEVICE VERIFICATION PASSED!`（0 失败，所有 20+ 项 WDDM Escape 接口全绿）
- **部署产物**: `C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`（155,536 字节，SHA256 `9f88e71cea956fae1d903a5890f74ae00f9b2522f30f96efc0f6f476047154a6`，原 v1 备份在 `C:\dbygpu\backup_v1\elishrgpu.sys`）
- **实机探测关键输出 (`C:\dbygpu\stage_phase1\test_phase1_device.exe`)**:
  - `Adapter[0] sources=1 -> TOPAZGPU_NR_VERSION nt=0x00000000 ret=0 ver=2.0.1 name="dbygpu-a650"`
  - `DRM_MSM_GET_PARAM`: `GPU_ID=650`, `CHIP_ID=0x06050002`, `GMEM_SIZE=0x100000`, `GMEM_BASE=0x01000000`, `MAX_FREQ=587000000`, `HIGHEST_BANK_BIT=16`, `UBWC_SWIZZLE=0x6`, `MACROTILE_MODE=1`, `VA_START=0x40000000`, `VA_SIZE=0xC0000000`, `TIMESTAMP=0x94A37C5B`
  - `TOPAZGPU_NR_GET_CAP`: `PRIME=3`, `SYNCOBJ=1`, `SYNCOBJ_TIMELINE=1`
  - `GEM BO`: `NEW/INFO(GET_IOVA=0x41000000)/BY_IOVA/FLINK/OPEN/CLOSE refcount (0->1->0)` 全部通过且零泄漏
  - `SubmitQueue` (`NEW/CLOSE`), `Syncobj` (`CREATE/H2FD/FD2H/TRANSFER/DESTROY`), `WAIT_SCANOUT_IDLE_V2` 全部通过
  - 旧版 v1 桌面 / DWM / 触控 / 显示 100% 兼容无异常
- **后续 Agent 必读部署铁律（实机踩坑总结）**:
  1. **严禁使用 `pnputil /disable-device "ROOT\DISPLAY\0000"` 后重启**：禁用该设备会将 `SYSTEM\ControlSet001\Enum\ROOT\DISPLAY\0000\ConfigFlags` 置为 `0x1`，导致开机卡在 Windows 徽章转圈。
  2. **推荐安全替换方式**：在保持设备启用状态下，使用同盘 `MoveFileEx(tmp, dst, 5)`（`MOVEFILE_REPLACE_EXISTING | MOVEFILE_DELAY_UNTIL_REBOOT`）并正常重启（如首次重启因早期映射未生效，再正常重启一次即可激活），或在 TWRP Recovery 下直接覆盖 `elishrgpu.sys`。
  3. **NTFS 脏位急救法**：若非正常关机触发 `autochk` 卡死，可在 TWRP 用 `ntfs-3g` 回放日志后清除 `$MFT`（块 7）与 `$MFTMirr`（块 11817216）中 `$Volume` 记录偏移 `0x15a` 的 `VOLUME_IS_DIRTY` 位（`0x0301 -> 0x0300`）。

## 下一步入口（Phase 2：Turnip Vulkan ICD）
- 在独立 WSL 目录编译 ARM64 + x64 `vulkan_freedreno.dll`，对接已实机验证通过的 `dby_escape.h`（`TOPAZGPU_ESC_MAGIC`）、`drm_syncobj` 与 `VK_KHR_external_memory_win32`，去掉旧版 `TU_DEBUG=sysmem,noubwc,nolrz` 限制并按 A650 实机参数启用 GMEM / LRZ / UBWC 3.0。

## Phase 2 构建进度（2026-12-15 23:19 本地构建与符号校验完成，待实机免重启烟测）
- **独立源码与构建目录**：WSL `/root/mesa-build/dby-v2/{mesa-26.2.7, build-turnip-arm64, build-turnip-x64}`（完全隔离，未改动 v1 `mesa-26.2.7` 与 `build-turnip-*`）。
- **核心改动 (`turnip-overlay\apply_dby_turnip.py`)**：
  1. 对接 Phase 1 已验收的 `dby_escape.h` / `msm_drm_k.h`，在 `tu_knl_wddm_load()` 中通过 `TOPAZGPU_ESC_MAGIC` 动态读取 `GPU_ID / CHIP_ID / GMEM_SIZE / HIGHEST_BANK_BIT / UBWC_SWIZZLE / MACROTILE_MODE`（兼容旧 KMD 回退）。
  2. 移植 SharkyWoA 的 **Windows 持久化原子 CRC32 磁盘着色器缓存**（`-Dshader-cache=enabled`，缓存路径 `%LOCALAPPDATA%\DbyGpu\shader_cache`），替代 v1 的 `shader-cache=disabled`。
  3. 核查 `kmd/hw_a650/gpu_cp.c` 确认当前仅编程了 `UCHE_TRAP_BASE` 与 `UCHE_MODE_CNTL=0x00600000`（尚未编程 `UCHE_GMEM_RANGE` 与 `NC_MODE_CNTL`），因此保留 LRZ 开启 + 默认安全 `SYSMEM/NOUBWC`，同时新增细粒度运行时开关 `DBY_TU_GMEM=1` / `DBY_TU_UBWC=1` / `ELISH_TU_FULL=1`。
  4. 保留 `VK_KHR_external_memory_win32`（`OPAQUE_WIN32_BIT` & `OPAQUE_WIN32_KMT_BIT`）与 `VK_KHR_timeline_semaphore`，以 `-Dbuildtype=release` 编译双架构。
- **本地产物与自检**：
  - `turnip-overlay\out\arm64\vulkan_freedreno.dll`（17 MB Release）+ `test_phase2_vk.exe`（55 KB）
  - `turnip-overlay\out\x64\vulkan_freedreno.dll`（17 MB Release）+ `test_phase2_vk.exe`（59 KB）
  - COFF 导出符号 `vk_icdGetInstanceProcAddr / vk_icdGetPhysicalDeviceProcAddr / vk_icdNegotiateLoaderICDInterfaceVersion` 双架构核验通过。
- **下一步**：平板管理员 PowerShell 开启 `sshd` 后，免重启推送 `stage_phase2` 并实机运行 ARM64 + x64 `test_phase2_vk.exe` 验证通过即正式关闭 Phase 2，进入 Phase 3（Pure DXVK D3D11 UMD）。

### Phase 2 实机验收通过（2026-12-16 00:25 免重启双架构全绿）
- **修复依赖**：首次实机加载报 `err=126`（动态依赖 `libz-1.dll`），改用 `-Dzlib:default_library=static` 静态链接后，双架构 DLL 仅依赖系统 `GDI32.dll / KERNEL32.dll / UCRT`。
- **ARM64 实机验证 (`C:\dbygpu\stage_phase2\arm64\test_phase2_vk.exe`)**：
  - `Device: Turnip Adreno (TM) 650`, `API=1.3.354`, `Vendor=0x5143`, `Device=0x06050002`
  - `tu_wddm: load: dbygpu v2 escape active: 2.0.1 (dbygpu-a650)`
  - `Extensions=165`（`VK_KHR_external_memory_win32=1`, `VK_KHR_timeline_semaphore=1`）
  - `vkCreateDevice OK`, `QueueSubmit=0`, `QueueWaitIdle=0`, `ExternalMemoryWin32 KMT export handle=0x400014C2` -> `PHASE 2 TURNIP VULKAN ON-DEVICE VERIFICATION PASSED!`
- **x64 实机验证 (`C:\dbygpu\stage_phase2\x64\test_phase2_vk.exe`)**：
  - 全项 `[PASS]`，`ExternalMemoryWin32 KMT export handle=0x40001502` -> `PHASE 2 TURNIP VULKAN ON-DEVICE VERIFICATION PASSED!`
- **下一步入口（Phase 3：纯 DXVK D3D11 UMD `dby_d3d11umd.dll`）**：
  - 移植 `ref\Adreno740-D3D11-DXVK` 至 `dby-gpu-v2\umd-dxvk\`，适配 Adreno 650 与已验收的 `dbygpu.sys` + `vulkan_freedreno.dll`（双架构），裁剪 SM8550 `QcomIris` 视频解码强依赖，启用持久化 Shader Cache，并逐项核验 D3D11.1 LogicOp / Dual-Source Blend / `SV_Coverage` / 16-bit IO / Per-Monitor V2 DPI。

## Phase 3 实机验收通过（2026-12-16 免重启 ARM64 + x64 全绿）
- **源码与构建环境**：
  - 本地适配目录：`dby-gpu-v2\umd-dxvk\`（`build_dxvk_umd.sh` 一键编出双架构 + COFF 导入导出核验）。
  - WSL 隔离源码：`/root/mesa-build/dby-v2/dxvk-umd`（上游 `anonymix007/dxvk` `umd` 分支，依次应用 `apply_dxvk_adreno740.py` 与新增的 `apply_dxvk_adreno650.py`）。
- **核心 A650 / DBY-W09 适配与实机排障发现**：
  1. **Escape ABI 与缓存隔离**：`a740_d11_abi.h` 指向 `../kmd/wddm/dby_escape.h`，DXVK IR 缓存统一落盘至 `%LOCALAPPDATA%\DbyGpu\shader_cache\dxvk`（与 Phase 2 Turnip 的 `\vulkan` 匹配）；移除 `a740_vk_bootstrap.c` 中 A7xx 专用的 `TU_DEBUG=nocb` 覆盖。
  2. **SM8550 `QcomIris` 安全探测**：`a740_d11_video.cpp` 的 `a740_video_decode_enabled()` 改为探测 `\\.\QcomIris` 存在性，在 SM8250 DBY-W09 上干净返回 `0` 个硬件解码 Profile（避免 Edge/Chromium 报错），同时完整保留 DXVK GPU `VideoProcessor`（NV12/P010 -> BGRA8 加速）。
  3. **Adreno 650 特性实机排障（`apply_dxvk_adreno650.py`）**：
     - Adreno 650（A6xx gen3）硬件不支持 `storageBuffer8BitAccess`（`props.storage_8bit = false`），核查 DXVK 与 `dxbc-spirv` 确认从未生成 8-bit SSBO 指令，将其改为可选（`false`）。
     - `DXVK_BUILD_UMD` 模式下由 WDDM DXGI 负责呈递、不创建 `VkSwapchainKHR`，将 `VK_KHR_swapchain` 改为可选，从而完美兼容 Phase 2 无 WSI 的 WDDM Turnip ICD。
- **验证产出**：
  - **宿主机单测全绿**：`tests/test_d3d11_dxvk_host.c` 12 组断言全部 PASS。
  - **双架构零非系统 DLL 依赖**：`umd-dxvk\out\arm64\dby_d3d11umd.dll`（5.9 MB）与 `umd-dxvk\out\x64\dby_d3d11umd_x64.dll`（6.4 MB），仅依赖 `KERNEL32 / GDI32 / VERSION / ADVAPI32 / UCRT`，导出 `OpenAdapter10_2` 与 `A740D11SetWsiShell`。
  - **实机双架构验证 (`C:\dbygpu\stage_phase3\{arm64,x64}\test_phase3_d3d11umd.exe`)**：
    - ARM64 与 x64 均完整通过 `OpenAdapter10_2` -> `GetSupportedVersions(7)` -> `CreateDevice(D3D_FEATURE_LEVEL_11_1)`（实机拉起 Phase 2 Turnip Adreno 650，分配全局/管线/描述符/命令流 BO）-> `CheckFormatSupport(BGRA8=0x002267df, NV12=0x000070e7, RGBA16F=0x002267df)` -> `Video SubObject(IrisDecodeProfiles=0, VideoProcessor=READY)` -> `pfnFlush` -> `pfnDestroyDevice` -> `pfnCloseAdapter`，均打印 `PHASE 3 PURE-DXVK D3D11 UMD ON-DEVICE VERIFICATION PASSED`。
- **Phase 4 关键前置发现（切全局 DWM 前必做）**：
  - 已核查 `kmd/wddm/dbygpu.c:3673` 的 `EgCreateAllocation` 当前仅解析 v1 格式（前 8 字节为 `kmd_size`），尚未识别 `struct topazgpu_alloc`（`magic == TOPAZGPU_ALLOC_MAGIC 'TPGA'`）。
  - 因此 **Phase 4 第一步**需在 `dbygpu.c` 的 `EgCreateAllocation` / `EgDescribeAllocation` / `EgPresent` 中兼容解析 `TOPAZGPU_ALLOC_MAGIC`（将 `alloc->bo` 映射至对应共享 BO 与显示几何），经宿主机单测与实机探针验证后再切 INF/注册表启用全系统纯 DXVK DWM 桌面，随后接入 Kona GMU DCVS 调频。

## Phase 4 Step 1-2 实机验收通过（2026-12-16 `dbygpu.sys` build `0x0502` / `2.0.2` 全绿）
- **已部署实机 KMD**：`C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`（157,072 字节，SHA256 `17d4bd7d97dcf1c5446391c7dfd1b278ff54730898c7c7a2b3b7c8d2bc0e6c45`），宿主机 GCC ASan+UBSan 与 MSVC ARM64 `/W4 /WX` 零警告通过。
- **核心改动**：
  1. `kmd/wddm/msm_bo_sync.{h,c}` + `dbygpu.c`：新增 `DbyParseTopazAlloc()`，在 `EgCreateAllocation` / `EgDescribeAllocation` 完整支持 `TOPAZGPU_ALLOC_MAGIC ('TPGA')`（UMD 紧凑 VidMm shell、`PRIMARY + Rotation`、`SYSMEM`、`GDI`、溢出校验），同时 100% 保留 v1 `elishumd.dll` 兼容；补齐 `TOPAZGPU_NR_SCANOUT_HINT` 与 `WAIT_SCANOUT_IDLE`；修正 `EgPresent` 中 `DbyPresentShouldAccept()` 位置并递增 `present_serial`。
  2. `kmd/hw_a650/gmu_hfi.{h,c}`：新增 `GmuHfiSetPerfLevel()`（305–525 MHz 全速档安全表）与 `DbyDcvsSelectPerfIndex()`。
- **实机全链路回归结果（`DESKTOP-0M8RNCP`）**：
  - `test_phase4_device.exe`：`2.0.2 (dbygpu-a650)`、`SCANOUT_HINT` & `WAIT_SCANOUT_IDLE`、`TOPAZGPU_ALLOC_UMD` (`0x400000c0`)、`TOPAZGPU_ALLOC_F_PRIMARY 2560x1600 rot=2` (`0x40000100`)、溢出拒绝 (`0xc000000d`)、v1 兼容 (`0x40000180`) -> **PASSED**。
  - `test_phase2_vk.exe`（Turnip `2.0.2`）、`test_phase3_d3d11umd.exe`（ARM64 + x64）三项回归全部 **PASSED**。
- **Phase 4 Step 3（切全系统 DWM 前最后一步）**：
  - 核查确认 `dbygpu.sys` 通过 UEFI GOP 线性帧缓冲（`ad->Fb` @ `0x9C000000`）上屏，而 `a740_dxgi_present_common` 目前只调 `pfnPresentCb` 尚未推送 `ELISH_ESCAPE_PRESENT_MAGIC`。切 `UserModeDriverName` 前需先在 `umd-dxvk/a740_dxgi.c` 补齐主表面 `ELISH_ESCAPE_PRESENT_MAGIC` 桥接并重新编出双架构 DLL，确保切全局 DWM 首次亮屏无黑屏。

## Phase 4 Step 3 实机切换、问题排查与修复记录（2026-12-16）
1. **切全系统纯 DXVK DWM 桌面（已切换，保留 v1 一键回退脚本 `C:\dbygpu\stage_phase4\rollback_to_v1_elishumd.ps1`）**：
   - `HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000`：`UserModeDriverName` 切为 `dby_d3d11umd.dll`，`UserModeDriverNameX64` 切为 `dby_d3d11umd_x64.dll`（32 位 WoW64 仍保留 `elishumd.dll`）。
2. **出现的问题与已完成的修复**：
   - **问题 1 — 开机有声音但黑屏 / DWM 每 0.5 秒崩溃重启**：dxgkrnl/win32k 为主表面/影子/GDI 表面传入 32 字节 `EG_STDALLOC ('ESTD')` 私有数据，`a740_open_resource` 原只认 `TOPAZGPU_ALLOC_MAGIC` 导致报错。**修复**：在 `umd-dxvk/a740_resource.c` 解析 `ESTD` 并创建对应 `ID3D11Texture2D`，桌面成功亮屏。
   - **问题 2 — 任务栏时间/开始菜单/控制中心缺失、桌面壁纸黑屏**：`ESTD` 中的 `GDISURFACE`（`std_type == 4`）由 win32k/GDI 持续写入但 UMD 仅首次加载未同步。**修复**：新增 `a740_sync_estd_gdi_resource()` + `estd_shadow` 逐行 `memcmp` 脏行区段上传，任务栏、开始菜单、控制中心、壁纸全部恢复正常。
   - **问题 3 — 拖动/关闭哔哩哔哩等应用时桌面频繁黑屏重置或卡死（DWM `0xc0000409` `__fastfail` 循环）**：应用缩放/退出销毁共享表面时，DWM 仍持有外层 WDDM 句柄并调 `OpenResource`，Turnip `tu_knl_wddm` (`D3DKMTQueryResourceInfo`) 返回 `VK_ERROR_INVALID_EXTERNAL_HANDLE` -> `E_INVALIDARG`，触发 `dwmcore.dll` 崩溃循环（30 秒内崩溃 30 次）。**修复**：`a740_open_resource` 遇到 `E_INVALIDARG` 失效 BO 时回退创建同尺寸/同格式本地 DXVK 纹理并打印 `[WARN]`，彻底消除 DWM 崩溃重启循环（Dwminit 崩溃降为 0）。
   - **问题 4 — 全局帧率低、CPU 偏高（CPU 旋转拷贝 `EgRotCopy` 约 100–200 ms/帧）**：KMD `EPRS` 路径下 CPU 以 10,240 字节跨距逐像素从不可缓存内存读取并软件旋转 90°/270° 写入 GOP。**修复**：在 `a740_dxgi.c` 实现 `dby_gpu_present_primary()`，通过 `ELISH_ESCAPE_FBINFO` + `ELISH_ESCAPE_FLIP` 查询双缓冲 VA（`0x30000000` / `0x31000000`），用 `elish_ext_register` 导入为线性 `VkImage`，直接调用 `a740_dxgi_blt_stretch`（`pBlitPSRot` 硬件着色器旋转）输出到后台缓冲并执行 MDP 硬件翻转（`flip: active ctls = 1`）。
   - **问题 5 — 实测拖动依然卡顿 + 尝试 `ESTD-ZC` 零拷贝直采触发 SMMU 页表故障**：
     - 实测切到 GPU 直出后，`dwm.exe` 仍占约 42.2% 单核 CPU 而 GPU 仅 4%~7%，怀疑 `a740_sync_estd_gdi_resource` 每帧 CPU 读 Write-Combined 内存拖慢；
     - 尝试在 `a740_open_resource` 用 `pfnMapGpuVirtualAddressCb` + `elish_ext_register` 实现 `ESTD-ZC` 后，DWM CPU 降至 6.3%，但因未将 `hAlloc` 挂载到 Turnip 提交的 `AllocationList`，切换/释放窗口时触发 SMMU 页表缺页（`0003fce3`, `fsr=0x40000402`, `far=0x51e88080`），KMD 触发 `BATCH DID NOT FINISH, hardware path off` 并置位 `hw->Broken = TRUE`，导致微信/弹窗抽搐且触控无响应。
     - **修复**：已立即回退 `ESTD-ZC` 映射代码，保留安全的旋转方向缓存（每 128 帧或分辨率变化时查询一次 `EROT`）及每 120 帧 `DBY-PERF` 耗时打点，编译并部署最新安全版 `dby_d3d11umd.dll`（6,194,688 B）与 `dby_d3d11umd_x64.dll`（6,643,712 B）至 `C:\Windows\System32\`。
3. **下一步计划**：
   1. 用户**手动重启平板**清零内核 `hw->Broken` 恢复 GPU 硬件路径；
   2. 临时开启日志抓取 `DBY-PERF`（`blit / sync / flip / estd_cpu` 微秒分布）与 KMD 性能计数，精准定位拖动卡顿的真实瓶颈（如同步等帧、GDI WC 读、Turnip `SYSMEM+NOUBWC` 或 DWM 脏矩形优化）；
   3. 流畅度与稳定性确认后，用 `MoveFileEx(..., MOVEFILE_DELAY_UNTIL_REBOOT)` 清理 `System32` 下旧 `.old_*` 备份文件，并补跑 Phase 2 / Phase 3 / Phase 4 完整回归。
