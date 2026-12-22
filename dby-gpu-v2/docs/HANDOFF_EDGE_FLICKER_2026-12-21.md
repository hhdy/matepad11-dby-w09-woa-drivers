# 交接文档：DBY-W09（华为 MatePad 11 / Adreno 650）Windows 驱动 —— Edge 拖动闪屏 + 缩放延迟

> 写于 2026-12-21 20:20（Asia/Shanghai）。面向"另一个 AI"接手排查：包含当前问题、已做过的改动与排除项、全部本地数据路径、代码位置、假设与建议下一步。
> 配套主文档：`docs\EDGE_DRAG_RESIZE_2026-12-21.md`（更细的时间线/表格/推导，建议一并读）。

---

## 0. 一句话现状

Windows on Arm 的 DBY-W09 平板上，使用我们自研的 Adreno 650 WDDM 驱动（KMD `dbygpu.sys` + D3D11 UMD `dby_d3d11umd*.dll` + Turnip Vulkan WDDM 后端）。**拖动窗口时窗口左侧局部会"变成半透明/不显示"（用户慢动作录像确认），其他软件也闪；调整 Edge 窗口大小严重延迟、不跟手。** 已试过两个针对性修复（DPC 唤醒、`WAIT_SCANOUT_IDLE`），实测均未触发/无效果。当前驱动版本 **0x0557**（= 0x0556 + 两个惰性试验改动）。

---

## 1. 设备、系统、访问方式

| 项 | 值 |
|---|---|
| 设备 | HUAWEI DBY-W09（MatePad 11），SoC Snapdragon 865（SM8250 Kona），Adreno 650，12 GB RAM，8 核 |
| 系统 | Windows 10 Pro for Workstations，build **26300.9550**，DisplayVersion **26H2**（Windows on Arm） |
| 显示 | 面板 1600×2560 @ **120 Hz**；桌面横屏 2560×1600，DPI 175%（逻辑 1463×914） |
| 主机名 | DESKTOP-FRRFLQO |
| SSH | `ssh -i D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad god@192.168.31.102`（DHCP，地址可能变） |
| 本地 helper | `E:\ai进程\tablet.ps1`（dot-source 后有 `$o` scp/ssh 参数、`$t`、`$d`、`Invoke-Tablet`、`Get-TabletState`） |

**SSH 在 session 0**：只能做文件/服务/日志操作，看不到 session 1 的桌面窗口。要跑前台窗口/Edge/截图，需要**交互式计划任务**（`New-ScheduledTaskPrincipal -UserId god -LogonType Interactive`）；PowerShell 计划任务会弹出控制台窗口挡前台，所以前台测试程序要用无控制台 GUI exe（`-mwindows -municode`）。本会话曾用这种方式成功跑了 Edge + CDP + ETW。

---

## 2. 当前驱动状态（20:14 仍为此状态）

| 组件 | 当前值 |
|---|---|
| KMD `elishrgpu.sys` | **0x0557 试验版**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-0557-scanwait\kmd\out\pkg\dbygpu.sys`，313,232 B，SHA256 `5D2A3ECF35F3AF9D266E9CE8F5B760DA7F23D9DDD63F11A22CB9C564DCF0992E`（19:56 部署） |
| ARM64 UMD `C:\Windows\System32\dby_d3d11umd.dll` | 6,202,880 B，SHA256 `8DBF4919F0032CC96F09287B2BA6902C483DA405E93095833ED915B7B554AB79`（同 trial-0557-scanwait\umd\out\arm64\） |
| x64 UMD `dby_d3d11umd_x64.dll` | 0x0555 版：`83A594EA…`（**没更新**，仍是旧 UMD，会走旧回退路径） |
| x86 UMD `dby_d3d11umd_x86.dll` | 0x0555 版：`51BD483B…` |
| Vulkan ICD | `C:\Windows\System32\vulkan_freedreno.dll` `BBAF9698A9EAFC29…`（ARM64） |
| KMD 参数 | `HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters`：`LogEnable=1`、`RefreshHz=120`、`DfpsEnable=1`、`SelfBringup=2`、`DisplayEnable=1`、`PofxEnable=0`、`HwPreemptEnable=0` |
| KMD 日志 | `C:\Windows\dby-gpu-kmd.log`（+ `-b.log`），7.5 s 一个 perf 窗口 |

**备份（回退用）**
- `C:\dbygpu\bak_0557_20261221_195655\`：`dbygpu.sys`（= 0x0556 + DPC 改动 `75C0322F…`）、`dby_d3d11umd.dll`（0x0555 版 `6DB22619…`）
- `C:\dbygpu\bak_trial0556_20261221_183045\dbygpu.sys`：原版 0x0556 `9A6D12BF…`
- 更早的 `C:\dbygpu\bak_*` 还有 0x0555 之前各版本
- 本地部署脚本：`E:\ai进程\deploy_0557.ps1`；历史 `native_build\dby-gpu-v2\scripts\deploy_0555.ps1`、`trial-0556-edge\deploy_trial.ps1`

**回退方法**（需要 SYSTEM 权限写 DriverStore；之前都是用 SYSTEM 计划任务做）：把 `C:\dbygpu\bak_0557_20261221_195655\dbygpu.sys` 复制回服务 ImagePath（`HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu` 的 `ImagePath`，`\SystemRoot\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`），`dby_d3d11umd.dll` 复制回 `C:\Windows\System32\`，然后重启。

---

## 3. 用户看到的问题（原话）

1. 「拖动浏览器窗口时会闪屏，有些网站也会轻微闪屏，然后调整 Edge 浏览器窗口大小时会有严重的延迟感，不跟手感」
2. 尝试两个修复后：「问题依然存在没有任何缓解」
3. **最新（20:14）关键观察**：
   - 「**关闭图形加速后闪的少了，而且延迟也小了一些**」
   - 「**其他软件也闪屏**」
   - 「**闪屏基本上只出现在窗口的左侧**」
   - 「通过慢动作录像看到，所谓闪屏就是**闪的那一块变成半透明不显示了**」

**解读（待验证）**：关掉 Edge 硬件加速只是"少一些"、其他软件也闪 → 不只是 Edge 的 D3D11 路径，更像**系统合成/显示平面（DWM/MPO/DPU）**层面。半透明/不显示 → 该区域在这一帧"没画出来"（alpha=0/旧内容缺失），或被某个带 alpha 的 overlay 平面盖掉。左侧局部 → 像是窗口的一部分区域（damage/plane/clip）没被正确合成。

---

## 4. 已确认的客观数据

### 4.1 18:38 现场采集（用户手动拖动/缩放 Edge，20.8 s；当前 0x0556+DPC，UMD 0x0555）

数据：`frame-lab\2026-12-21-edge\live1838.etl`（21.6 MB）、`live1838.csv`（80.6 MB，tracerpt 转出）、`live1838.cpu`（每秒 dwm/msedge CPU）；同时段 KMD 日志 `frame-lab\2026-12-21-edge\dby-gpu-kmd.log`（18:38–18:39）。分析脚本在 `E:\ai进程\`（`frames.py`、`latched.py`、`windowstats.py`）。

- **VSync**（DxgKrnl 273）：2501 次 → **120.0/s**，间隔 p50 8.32 ms、p95 8.93 ms、>12.5 ms 28 次。
- **Edge GPU 进程（PID 10020）Present**：1265 次 → **60.8/s**；调用耗时 p50 **0.72 ms**、p95 2.23、max 9.22。
- **DWM 呈现**：全部走 **MPO3**（`DdiSetVidPnMultiPlaneOverlay3` 1316、`MMIOFlipMultiPlaneOverlay3` 1316、`PresentMultiplaneOverlay` 1316）；调用耗时 p50 **0.64 ms**、p95 1.22、max 3.58。
- **实际换帧**：`VSyncDPCMultiPlane.FrameNumber` 1316 个不同值 = DWM 呈现 1316 次 → **每帧都显示了一次，没有丢帧**；每帧停留 2 个 VSync 1100 次、1 个 175 次、3 个 39 次。
- **DWM 呈现间隔**：p10 10.2 ms、p50 15.8 ms、p90 20.1 ms、max 62 ms；**Edge 自己的 Present 间隔** p10 13.1、p50 16.3、p90 19.3 → 抖动来自 Edge/Chromium 的 60 Hz 节奏，DWM 在其后 1.8–6.4 ms 跟随。
- **呈现→换帧**：中位 5.97 ms（p10 4.15、p90 9.27），下一个 VSync 锁存，没有多等一整帧。
- **Edge GPU 上下文**：2191 个 DMA 包，p50 **3.85 ms**、p95 7.95、max 18.13 ms，79 个 >8.33 ms；合计 9.88 s / 20.8 s。
- **DWM GPU 上下文**：两个上下文 p50 1.07 / 1.32 ms。
- **交换链重建**：20.087 s 与 20.109 s 连续 2 次；DXGI create 各 **17.0 ms**，destroy 2.5 ms；旧链最后一次 Present 20.0776 → 新链第一次 20.1063，**间隔 28.7 ms**。
- **重建时分页**：20.088–20.111 s，Edge 进程 26 次 `AllocationFault(NOT_RESIDENT)` + 26 次 `PageInAllocation`、22 次 `ReserveResource`、15 次 `PagingPreparation`、13 次 `PagingQueuePacket` → 新交换链缓冲 page-in 占了 17 ms 的大头。
- **重建后**：Edge Present 间隔变成 25–32 ms（~30–40/s），持续到采集结束。
- **KMD 计数**：fence/latch 超时 0；`dflp ok/fail = 1/0`；`dfp mpo imm/def/async/sup = 0xb9/0xafe/0xafe/0`（superseded 0）。
- 全程 DWM 只走**单平面** MPO3（未见多平面）。

**结论**：拖动期间无丢帧；"延迟/不跟手"是 60 Hz 节奏 + 抖动 + resize 时 17 ms 交换链重建/分页 + 重建后 30–40 fps。Present 调用本身不慢。

### 4.2 12-20 的窗口 / 滚动基准（0x053E 时期）

数据：`frame-lab\2026-12-20-pm\`（索引 `README.md`，91 文件 676.7 MB）。

- 窗口 `win-aarch64/x86_64/i686`（`window.cpp`）：移动窗口 ~120/s；**逐帧 `ResizeBuffers`** 应用 93/90/83 fps（ARM64/x64/x86）；**复用交换链只改窗口宽度** 应用 120/s。
- 带 ETW 的 ARM64（`win03/win04`，`latched.py` 用 FrameNumber 统计显示端实际换帧）：移动 119/s；**逐帧重建缩放 65–76/s**；**复用交换链缩放仍只有 69–80/s**；**DirectComposition `ScaleTransform`（窗口大小不变）119/s**。
- 浏览器滚动 `scroll-auto.html`（Edge ARM64）：页面 rAF 120/s、Edge Present 120/s，**DWM MPO present 110–113/s**，5 s 内 >12.5 ms 长间隔 33–49 次（0x053E 时期）。

### 4.3 三架构 D3D11 微基准（`frame-lab\probe.cpp`）

- `D3D11CreateDevice`：ARM64 39–47 ms；x64 83–90；x86 86–92。
- 共享纹理创建 ~1.3–1.5 ms，分步归因：`vkAllocateMemory` 0.64 ms（Turnip WDDM 分配），其余各 <0.06 ms。6S Pro 参考同路径。
- 稳态（Clear+Copy+event）0.085–0.26 ms，远低于 8.33 ms。

### 4.4 微信输入法（另一个问题，已单独定位，**与闪屏无关**）

- 设置页 `wetype_update.exe` 是 x64（Prism `xtajit64se`）+ Flutter 自绘；用户滚动 12 s 时其自身 CPU **+15.5 s ≈ 1.29 核**、DWM +6.2 s、WebView2 全 0；**无任何 DXGI/DxgKrnl 提交，不加载我们的 UMD**；候选窗 `wetype_renderer` 走 D2D/WARP。→ 应用层 CPU 软件渲染问题，非 GPU 驱动。详见 `docs\WETYPE_BLACKSCREEN_2026-12-20.md` §A。

### 4.5 12-20 黑屏（另一件事）

- 18:25:29 退出新型待机 → 18:25:31 ScreenOffTimeout + Sleep Button → 进入新型待机 → 18:26:43 强制重启；**无** TDR/BugCheck/转储/Kernel-Power 41。疑似现代待机/息屏唤醒显示链路。详见 `docs\WETYPE_BLACKSCREEN_2026-12-20.md` §B。测试期间建议关闭自动息屏（避免混入）。

---

## 5. 已做过的改动与排除结论

| 时间 | 改动 | 结果 / 结论 |
|---|---|---|
| 12-20 | （上一阶段）0x053E 同步等 GPU、单平面重复 sync 等 | 12-21 另一条线已推进到 0x0555/0x0556，实现了 6S Pro 风格：per-allocation `RenderSeq` fence、`CTL_FLUSH` latch 确认、pending/armed/latched PresentId 分离、persistent MPO3 layers、deferred direct-flip worker、DIRQL 安全锁、superseded 释放 |
| 18:31 | **trial-0556-edge**：DFP worker 的 DIRQL→DPC 唤醒（`g_DfpWakeDpc`、`EgDfpKickPublishedJob`） | **无效果**。部署后日志 `edge trial DPC queued / delivered` 逐窗口相等（如 0x38d/0x38d、0x5cb4/0x5cb4），`dfp tmo fence/latch/sup = 0`。→ 唤醒延迟不是根因 |
| 19:56 | **trial-0557-scanwait**：修 `WAIT_SCANOUT_IDLE`（UMD 传 `hKMAllocation`；KMD `DxgkCbAcquireHandleData` 解析 `EG_ALLOCATION`，按该 BO 自身 `DirectFence`/`DirectSlot` 保护/`DirectIova==VIG SRC0_ADDR` 判 busy） | **没触发**。用户测试后计数 `wait_scan calls/alloc/waited/tmo = 0x11c7/0x11c7/0/0`（4551 次调用、4551 次解析成功、**0 次等待**）→ Edge 的 back buffer 不是被 DPU 直接扫描的 BO（是给 DWM 合成读的），判据不成立。→ 这条路径不是根因 |

**已被数据排除的方向**
- 不是丢帧（18:38 采集：DWM 每帧都显示，FrameNumber 一一对应）。
- 不是 Present 调用慢（0.72/0.64 ms 中位）。
- 不是 VSync/锁存超时（120.0/s，fence/latch timeout 0）。
- 不是 DFP 唤醒延迟（DPC 全送达）。
- 不是 `WAIT_SCANOUT_IDLE`（0 次等待）。
- 不是 GPU 饱和（拖动时 Edge GPU 上下文中位 3.85 ms，GPU busy 约 0x1e2‰–0x38b‰）。
- 不是微信输入法那种 CPU 软渲染（那是另一件事）。

**尚未排除 / 未验证**
- **DWM 合成读取冲突**：6S Pro 的 `WAIT_SCANOUT_IDLE` 还有另一半 `MsmWaitDwmComposeIdle()`（`ref\Adreno740-KMD\src\msm.c` L172–272、L4195–4430）：对 `sharedWithDwm` 的非关键 BO，等 DWM 完成一次新 flip、无更新 DWM submit 在飞、并等 DWM ring0 fence（80–100 ms 上限）。DBY **完全没有**这套 DWM submit/flip 序号跟踪。但 0557 的 `waited=0` 说明我们的判据根本没走到"等 DWM"。
- **MPO3 / overlay 平面问题**（现在最像）："其他软件也闪"+"左侧局部半透明/不显示" 更像 DWM 合成平面（overlay/alpha）出错。注意 KMD 注释里有「0x054D/0x0555: WDDM MPO3 LayerIndex==0 is TOP-MOST (DWM overlay with alpha punch-through)」——0x0555 把 MPO3 硬件提交移到 KMD 并改成了 persistent layers + async 多平面提交队列。若层序/alpha/clip/rect 处理不对，局部会被带 alpha 的层盖掉→半透明。
- **交换链重建窗口**（resize 时 17 ms 创建 + page-in）：可以解释 resize 的"延迟"，但不能解释拖动/其他软件的"半透明"闪。
- **窗口移动时 DWM 的特殊合成路径**（move loop 里 DWM 可能用 overlay / 直接翻转）——未验证。

---

## 6. 代码结构与关键路径

**KMD（当前源码 = `trial-0557-scanwait\kmd\wddm\dbygpu.c`，12,720 行；基线 0x0556 在 `trial-0556-edge\kmd\wddm\dbygpu.c`）**

| 行号（0557 文件） | 内容 |
|---|---|
| L12196 | `EgSetVidPnSourceAddressWithMultiPlaneOverlay3` —— 0x0555 起唯一写 DPU 的 MPO3 DDI；单平面走 DPIN 的 DirectSlot/DirectIova/DirectGen/DirectFence，排队 deferred DFP job；多平面走 `snapLayers`/`g_MpoLayers` + `EgCommitMpoLayersLocked` |
| L2610 | `EgDirectFlipThreadProc` —— deferred DFP worker（等 RenderSeq → `EgFlipWait(20000)` → `EgDirectFlipArmLocked`） |
| L2525 | `EgDirectFlipArmLocked` —— 写 VIG0/VIG1 `SRC0_ADDR` + `CTL_FLUSH`，记录 armed 地址/flushMask/frame |
| L2479 | `EgDpuIsFlipLatched` —— 以 `CTL_FLUSH` 清零为唯一锁存证据（flushMask==0 时回退 INTF_1 frame 计数） |
| L2496 | `EgPromoteArmedPresentIds` —— 锁存后才推进 `MpoLatchedPresentIds` |
| L6206 | `EgVsyncLatchedAddress` —— VSync 时确认锁存并上报 PresentId（pending→armed→latched 状态机） |
| L3269 | `EgMdssDirectPinUser` —— DPIN escape：按 `km_alloc`（WDDM allocation 句柄）解析 `EG_ALLOCATION`，在 2 个 CB7 slot（IOVA 0x40000000 / 0x42000000）里选/抢一个，重写 L3 PTE + TLBI，设 `al->DirectSlot/DirectIova/DirectFence/DirectGen` |
| L2987 | `EgMdssDirectFlipUser` —— 旧版同步 direct flip escape（0x0555 之后 UMD 基本不用；`dflp ok=1` 说明只用过 1 次） |
| L2345 | `EgCommitMpoLayersLocked` —— 多平面 MPO3 的层提交 |
| L10925 / L10963 | 0557 新增 `EgAllocScanoutBusy` / `EgWaitScanoutAllocIdle`（实测 waited=0） |
| L11197 | `EgEscape` —— escape 分发；`WAIT_SCANOUT_IDLE` 分支约 L11244 起、0557 新增块约 L11294 起；`perf:` 日志块约 L5080–5140 |

**UMD（`trial-0557-scanwait\umd-dxvk\`；原目录 `umd-dxvk\` 未被改）**

| 文件:行 | 内容 |
|---|---|
| `a740_dxgi.c:2329` | `a740_dxgi_present_mpo` —— DWM 的单/多平面 MPO 呈现入口；单平面且 `dby_can_direct_flip_async()` 时走 DPIN（`dby_gpu_present_primary(..., async_dflp)`） |
| `a740_dxgi.c:789` | `dby_gpu_present_primary` —— 发 DPIN escape（`elish_escape_direct_pin`）或旧 DFLP escape；另有 fb 拷贝/翻转回退路径 |
| `a740_dxgi.c:1925` | `a740_dxgi_rotate_resource_identities` —— flip 链轮换；置 `needs_scanout_wait` |
| `a740_dxgi.c:1900` | `a740_wait_scanout_idle`（0557 起第二参数语义 = `hKMAllocation`） |
| `a740_device.c:637` | `a740_consume_scanout_wait`（在 SetRenderTargets/Clear/Copy 前调用，timeout 25 ms） |
| `a740_resource.c:55/504` | `a740_make_resident`；`gem_bo` 来自 `vkGetMemoryWin32HandleKHR(OPAQUE_WIN32_KMT)`（KMT 全局共享句柄） |
| `a740_dxgi.c:1235` | `a740_dxgi_present` |

**Turnip / Vulkan**
- `E:\ai进程\active-wddm.cc` = WSL `/root/mesa-build/dby-v2/mesa-26.2.7/src/freedreno/vulkan/tu_knl_wddm.cc` 快照（sha256 `8eac4e7a…`）。`wddm_bo_init` → `D3DKMTCreateAllocation2`；`wddm_bo_setup` → `MakeResident` → `MapGpuVirtualAddress` → wait paging；`wddm_bo_export_win32`（KMT 时返回 `wddm_global_share`）。
- `umd-dxvk` 的 UMD 源码在 WSL 里构建：见 `umd-dxvk\build_dxvk_umd.sh`（`PREFIX=aarch64-w64-mingw32`，`BUILD_DIR=/root/mesa-build/dby-v2/build-dxvk-arm64`，`DXVK_PATH=/root/mesa-build/dby-v2/dxvk-umd`，`WDK_INC=/root/mesa-build/dby-v2/wdk-10.0.26100.0`）；0557 试验的构建脚本 `trial-0557-scanwait\scripts\build_umd_0557.sh`（新 BUILD_DIR `build-dxvk-arm64-scanwait`）。
- KMD 构建：`scripts\build_kmd.ps1`（VC 14.44 ARM64 + WDK 10.0.26100.0 + signtool 证书 thumbprint `235BD4CDD2173AF4109F7F944599755972F2E847`，测试证书 `CN=DBY-W09 Test Driver CA`；本机 `signtool verify /pa` 报根不受信任属预期）。试验目录用 `trial-*\scripts\build_kmd.ps1`（`$v2 = Split-Path -Parent $PSScriptRoot`）。

**6S Pro 参考源码（SharkyWoA，四仓）**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\ref\`
- `Adreno740-KMD\src\disp.c`（DPU9/MPO3、DispRunScanout、DispWaitBoNotScanning、PresentId 处理；`KeInsertQueueDpc(&g_ScanDpc,...)` 在 L9254）、`disp_flip_sync.h`、`msm.c`（`MsmWaitDwmComposeIdle` L194、`MsmPresentFence` L5118、`WAIT_SCANOUT_IDLE` L4397）、`adreno740.h`
- `Adreno740-D3D11-DXVK\a740_dxgi.c`（`a740_wait_scanout_idle` L983、`rotate_resource_identities` L1008、`a740_dxgi_mpo_compute_run_ahead` 等）、`a740_resource.c`
- `Adreno740-UMD-Mesa\`、`Adreno740-...`（四仓清单见 `native_build\REFERENCES.md` §7.4）

---

## 7. 与 6S Pro 的对照 / 已知差异（注意时效）

`docs\COMPARE_6SPRO.md` 是 **12-20（0x053E 时期）** 写的，其中"MPO 同步深度 / 无 run-ahead / 无 per-allocation fence"等条目 **已被 12-21 的 0x0555/0x0556 实现**（`run_ahead`、`RenderSeq` fence、`CTL_FLUSH` latch、pending/armed/latched 分离、persistent MPO3、async 多平面队列）。读它时请以本文件 §5 为准。

仍然可能没对齐的 6S Pro 机制：
- `MsmWaitDwmComposeIdle` / `g_DwmSubmitSeq` / `g_DwmLastFlipSubmitSeq` / `g_DwmComposeEvent` / DWM ring0 fence 等待（`msm.c` L96–272、L3823、L4195–4430）——DBY 没有。
- `DispWaitBoNotScanning` 对 `OnSharedList` BO 的 shared-with-DWM 判断——DBY 的 `EG_ALLOCATION` 没有这个标记。
- 6S Pro 的 `DispRunScanout` / `DispPanelScanoutLocked` 扫描线程模型（DBY 用 deferred DFP worker + VSync 确认）。
- 6S Pro UMD 的 `WAIT_SCANOUT_IDLE_V2`（POLL_ONLY 等）——DBY UMD 只发 V1。

---

## 8. 待验证的假设（按当前可能性）

**H1（最可能）DWM 合成 / MPO overlay 平面问题**
- 证据：其他软件也闪；左侧局部半透明/不显示；关闭 Edge 图形加速只是"少了"；全程 DWM 用单平面 MPO3；0x0555 新改了 MPO3 提交/层处理。
- 建议：① 关掉 Edge 硬件加速后抓一次拖动 ETW（看 DWM 是否改走别的路径、是否出现多平面）；② 试 Windows 已知的 **MPO 关闭开关**：`HKLM\SOFTWARE\Microsoft\Windows\Dwm\OverlayTestMode` = DWORD 5（改后需重启/重启 DWM）——若闪屏消失 → 就是 MPO 平面路径，重点查 `EgSetVidPnSourceAddressWithMultiPlaneOverlay3`、`EgCommitMpoLayersLocked`、层序/alpha/clip/rect、persistent `g_MpoLayers`；③ 用连续截屏（每 ~40 ms）在拖动中抓"半透明"帧，和 DWM 层的 rect/alpha 对照。
- 相关代码：KMD L12196 起（多平面分支 `snapCount>1`、`needMultiHw`、`allHwCapable`、`EgCommitMpoLayersLocked` L2345）、`dpu6_mpo.c`、UMD `a740_dxgi_present_mpo` L2329。

**H2 窗口移动/尺寸变化时 DWM 读取与 app 写入的冲突（DWM compose idle 缺失）**
- 证据：6S Pro 有而 DBY 没有 `MsmWaitDwmComposeIdle`；0557 的等待从未触发（说明不是 DPU 扫描冲突，但可能是 DWM 读冲突）。
- 建议：先在 `a740_dxgi_present_mpo`/`dby_gpu_present_primary` 或 KMD 里加计数，看 `needs_scanout_wait` 发生时 DWM 是否正在合成该 BO；再决定是否移植 DWM submit/flip 序号 + shared BO 等待。注意 6S Pro 的 `LastSeenSeq` 逻辑较绕（等"严格晚于 LastSeenSeq 的一次新 flip"）。

**H3 交换链重建 / page-in（只解释 resize 延迟，不解释半透明）**
- 证据：17 ms create 中 26 次 AllocationFault/PageIn；重建后 30–40 fps。
- 建议：看 `a740_make_resident`（a740_resource.c:55）与 `CreateResource`（L856）是否每次都同步 page-in；能否让 `pfnAllocateCb` 阶段就 resident / 异步；以及 Chromium resize 时是否可复用交换链（app 侧）。

**H4 其它**
- 左侧局部 = 屏幕左还是窗口左？是否固定宽度（例如 1/3）？是否与面板旋转（1600×2560 竖屏 + DWM 预旋转）有关？
- 关闭 Edge 硬件加速后其他软件是否也"少了"？关闭 DWM 透明效果/动画后？
- 是否只在 120 Hz 出现？把 `RefreshHz` 改 60（`Parameters\RefreshHz=60`，需重启）看是否还闪——可区分 DPU 时序/锁存问题。
- `DfpsEnable=1`（动态 60/120 切换）是否参与？可设 0 试。

---

## 9. 文件 / 数据路径总表

### 9.1 文档（`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\docs\`）
- `HANDOFF_EDGE_FLICKER_2026-12-21.md` —— 本文件
- `EDGE_DRAG_RESIZE_2026-12-21.md` —— 主分析文档（时间线、表格、0557 实测）
- `FRAMELAB_2026-12-20.md` —— 12-20 微基准/滚动/窗口/晚间补充（§6）
- `WETYPE_BLACKSCREEN_2026-12-20.md` —— 微信输入法 + 黑屏
- `COMPARE_6SPRO.md` —— 与 6S Pro 的硬件/软件对照（**0x053E 时期，部分已过时**）
- `HANDOFF_STATUS.md`、`PLAN.md`、`ARCHITECTURE.md`、`baseline_v1.md`、`kona_hw_table.md` —— 更早（12-15/16）
- 同一套文档也同步在 drivers git 仓库：`D:\workbuddy\2026-11-25-22-04-11\matepad11-dby-w09-woa-drivers\dby-gpu-v2\docs\`（含 `EDGE_DRAG_RESIZE_2026-12-21.md` 等；`COMPARE_6SPRO/FRAMELAB/WETYPE` 12-21 复制过去的）

### 9.2 数据（`native_build\dby-gpu-v2\frame-lab\`）
- `2026-12-21-edge\`：`live1838.etl`（21.6 MB）/ `live1838.csv`（80.6 MB）/ `live1838.cpu` / `dby-gpu-kmd.log`（18:39 抓的，含 18:38 采集时段计数）/ `posttrial.log`（18:33–18:36，DPC 试验后）/ `gpu-live-1221.log`（更早 18:11 抓的）/ `deploy_0557.ps1`
- `2026-12-20-pm\`：索引 `README.md`；`front3/4/6`（有效滚动）、`front1/2/5/7/8`（无效，页面 hidden）、`win01–04`（窗口三架构/ETW）、`we01–05`（微信输入法）、`scroll-auto.html`、`window.cpp`、`wescr.cpp`、`active-wddm.cc`、截图 `we3-*.png` 等（91 文件 676.7 MB）
- 顶层：`probe.cpp`、`aarch64*.exe`/`x86_64*.exe`/`i686*.exe`、`aarch64-v2-*.txt` 等微基准结果、`focus-out.txt`、`umd-time.log`、`probe-dxgkrnl.*`、`dxgkrnl-ids.tsv`、`dxgkrnl-manifest.xml`、`dwmcore-manifest.xml`、`README.md`
- 回退/对比用旧 ETL：`native_build\dby-gpu-v2\etw_edge.etl/.csv`、`etw_bili*.etl/.csv`、`etw_v3.*`（12-18）

### 9.3 试验目录（`native_build\dby-gpu-v2\`）
- `trial-0557-scanwait\`：当前部署的 0x0557（KMD+UMD 源码、构建脚本、`kmd\out\pkg\dbygpu.sys`、`umd\out\arm64\dby_d3d11umd.dll`、`README.md`、`build_umd.log`）
- `trial-0556-edge\`：0x0556 + DPC 唤醒试验（`kmd\out\pkg\dbygpu.sys` `75C0322F…`、`README.md`、`deploy_trial.ps1`）
- `trial-drag-1220\`：12-20 的 UMD 复用同步试验（未部署）
- `umd-dxvk\`：UMD 主源码（0x0555 版）；`kmd\`：KMD 主源码（0x0556）；`scripts\`：`build_kmd.ps1`、`deploy_0555.ps1`、`deploy_0554.ps1`…、`check_0555_state.ps1`、`deep_audit_out.txt`

### 9.4 会话目录（`E:\ai进程\`，helper，非正式归档）
- `tablet.ps1`、`capture.ps1`、`run-frame.ps1`、`run-win.ps1`、`trace-window.ps1`、`frames.py`、`windowstats.py`、`latched.py`、`window.cpp`、`display.cpp`、`wescr.cpp/.exe`、`scroll-auto.html`、`active-wddm.cc`、`deploy_0557.ps1`、`wslprobe.sh`、`README-dby-frame-lab.md`
- 截图/中间文件：`we-before.png`、`we-after.png`、`we3-before.png`、`we3-after.png` 等
- `gpu-live-1221.log`、`posttrial.log`、`live1838.*`、`dby-gpu-kmd.log`（已复制到 `frame-lab\2026-12-21-edge\`）

### 9.5 其它
- `D:\workbuddy\2026-11-25-22-04-11\native_build\REFERENCES.md`（§7.4 GPU 路线/参数核对；含 12-21 状态注）
- `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\ref\`（6S Pro 参考四仓）
- WSL：`/root/mesa-build/dby-v2/`（`mesa-26.2.7`、`dxvk-umd`、`build-dxvk-arm64`、`build-dxvk-x64`、`build-dxvk-x86`、`build-dxvk-arm64-scanwait`、`wdk-10.0.26100.0`）
- 平板端：`C:\Users\god\DBYFrameLab_7fad1ff0\`（测试 exe/html/ETW 产物）、`C:\dbygpu\`（staging/备份/部署脚本）、`C:\Windows\dby-gpu-kmd*.log`、`C:\Windows\System32\dby_d3d11umd*.dll`、`C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`

---

## 10. 抓数据 / 复现要点

**ETW 抓取（平板端，经 SSH）**
```powershell
# pf 文件在 C:\Users\god\DBYFrameLab_7fad1ff0\front6.pf（DxgKrnl 0x8000001 / DXGI 0x2 / Dwm-Core 0x1）
logman start DBYX -ets -pf C:\Users\god\DBYFrameLab_7fad1ff0\front6.pf -o C:\Users\god\DBYFrameLab_7fad1ff0\x.etl -f bincirc -max 128 -bs 128 -nb 32 96
# 用户操作 … 12–25 s …
logman stop DBYX -ets
```
本地：`tracerpt.exe x.etl -o x.csv -of CSV -y`（CSV 是 **latin-1/ANSI**，python 用 `encoding='latin1'`）；provider 名有尾随空格，用 `r[0].strip().split('Windows-')[-1]`。
- `live1838` 采集时还加了 DirectComposition provider（`we_live.pf`），并每秒记录 dwm/msedge CPU 到 `live1838.cpu`（`<FILETIME>,<pid>,<name>,<cpu_ms>`）。
- 事件 ID 见 `frame-lab\dxgkrnl-ids.tsv`：273=VSyncDPCMultiPlane（r[21]=FrameNumber）、184=Present、386/527/528=MPO3、42/43=DXGI Present start/stop、55/56=DWM PresentMultiplaneOverlay start/stop、71=AllocationFault、73=PageInAllocation、40/41=DXGI swapchain create/destroy、297/300=Wait/Unwait、175/176/177=DMA packet、179/180=QueuePacket、514=VSyncWaiterChange。
- 读 KMD 计数：`C:\Windows\dby-gpu-kmd.log` 的 `perf:` 行（十六进制！`EgLog` 以 0x 打印）。例：`dfp mpo imm/def/async/sup`、`dfp tmo fence/latch/sup_cnt`、`wait_scan calls/alloc/waited/tmo`（0557）、`edge trial DPC queued/delivered`（0556-edge）、`dflp ok/fail/eflp/mode`、`gpu busy permille`。
- 交互式计划任务跑 Edge/窗口测试的做法见 `E:\ai进程\run-frame.ps1`、`run-win.ps1`、`trace-window.ps1`（启动 Edge 带 `--remote-debugging-port=9222 --app=file:///.../scroll-auto.html`，加 `--disable-features=CalculateNativeWinOcclusion --disable-backgrounding-occluded-windows` 防止被判定遮挡而停 rAF；锁屏时 rAF 不跑）。
- 注意：平板 console 会话必须解锁（`Get-TabletState` 的 `unlocked=`）；`C:\Windows\dby-brightness.ps1`（PID 常驻）是亮度托盘；`DBY-M-Pencil-Agent` 计划任务是原有的笔输入代理，不要删。

---

## 11. 建议的下一步顺序（给接手的 AI）

1. **先做 2 个零成本 A/B（各 1 分钟）**：
   - `HKLM\SOFTWARE\Microsoft\Windows\Dwm\OverlayTestMode = 5`（DWORD；重启 DWM 或重启平板）→ 再拖/缩放。**若闪屏消失 → MPO 平面路径（H1）**，把精力放到 KMD MPO3 层处理/alpha/clip。
   - `Parameters\RefreshHz=60`（需重启）或关 DWM 透明/动画 → 看是否仍闪，区分时序/锁存（H4）。
2. 若 OverlayTestMode=5 有效：对照 6S Pro 的 `disp.c` 检查 DBY 的 `EgSetVidPnSourceAddressWithMultiPlaneOverlay3` 多平面分支、`EgCommitMpoLayersLocked`、层序（`LayerIndex==0` 是 TOP-MOST）、alpha/blend、clip/dst rect、persistent `g_MpoLayers` 的合并逻辑；配合在 DWM 的 `DdiSetVidPnMultiPlaneOverlay3` 事件里读层数/rect（ETW 字段需要查 manifest 模板）。
3. 同时用连续截屏（每 ~40 ms，session 1 的交互任务）在拖动中抓"半透明"帧，保存到 `frame-lab\2026-12-21-edge\`，和 DWM/DPU 状态对照。
4. H2（DWM compose idle）作为备选：先加计数确认 `needs_scanout_wait` 发生时 DWM 是否正在读该 BO，再决定是否移植 6S Pro 的 `MsmWaitDwmComposeIdle`（工作量大）。
5. H3（resize page-in）单独优化：`a740_make_resident` / CreateResource / 交换链重建 17 ms 的分解。

**任何部署前记得**：备份、`Get-FileHash` 校验、部署用 SYSTEM 计划任务（`New-ScheduledTaskPrincipal -UserId SYSTEM -LogonType ServiceAccount -RunLevel Highest`）、`shutdown /r /t 3 /f` 重启；重启后核对 KMD/UMD 哈希与 1600×2560@120 是否正常；不要留 `DBY_*` 计划任务（除原有 `DBY-M-Pencil-Agent`）。
