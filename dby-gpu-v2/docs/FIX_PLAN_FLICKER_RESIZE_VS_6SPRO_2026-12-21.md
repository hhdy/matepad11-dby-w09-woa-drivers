# DBY-W09（Adreno 650）窗口拖动半透明闪屏与缩放延迟：根因对比（vs 小米平板 6S Pro）与详细修改方案

- **文档版本**：v1.0（基于 `trial-0557-scanwait` 代码与 2026-12-21 实机日志 / ETW 审计）
- **目标修复版本**：`0x0558`（KMD + 三架构 UMD 同步发布）
- **对照基线**：
  - **DBY 当前源码**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-0557-scanwait\`
  - **小米平板 6S Pro 参考源码**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\ref\Adreno740-KMD\` 与 `ref\Adreno740-D3D11-DXVK\`
- **实测数据来源**：`frame-lab\2026-12-21-edge\live1838.etl/.csv`、平板 `192.168.31.102` 实时 `C:\Windows\dby-gpu-kmd.log`（2026-12-21 20:25 采样）

---

## 0. 一句话结论

通过对 DBY (`0x0557`) 与小米平板 6S Pro (`Adreno740-KMD/DXVK`) 的源码逐行对照及实机计数器验证，**“拖动时窗口左侧局部变半透明/不显示”**与**“Edge 缩放严重延迟、掉至 30–40 fps”**并非单一 bug，而是由**三组核心架构缺口**叠加导致：

1. **闪屏 / 左侧半透明（P0）**：**App ↔ DWM 跨进程共享缓冲双向同步全部失效**（`EgPresent(RedirectedFlip)` 查错句柄表永远不等待生产者完成；`WAIT_SCANOUT_IDLE` 缺少 6S Pro 的 `MsmWaitDwmComposeIdle` 导致 56,952 次调用 **0 次等待**，App 在 DWM 合成读取期间抢跑 `Clear(0,0,0,0)` 与重绘），叠加 **GPU (LLC 写回) → DPU6 (NC 非缓存) 缓存非一致性风险**。
2. **缩放延迟 / 掉帧（P0）**：**全局单一 `RenderSeq` 强耦合**导致 93% 的 DWM 翻转被迫卡在异步队列等 Edge 的重负载 3D DMA 包（`dbygpu.c:12395`），再叠加 **SwapChain 重建时的 17 ms 分页风暴**（页表与分页缓冲放在 Aperture Segment 1 + 双重 WDDM 分配同步 `MakeResident` 引发 26 次 `AllocationFault(NOT_RESIDENT)` + 26 次 `PageInAllocation`）。
3. **环境与工程缺口（P1）**：平板上 `x64/x86 UMD` 仍停留在旧版 `0x0555`（未与 `0x0557` 同步），且 `LogEnable=1` / `DfpsEnable=1` 在排查期带来额外扰动。

---

## 1. 现象与实机客观证据汇总

### 1.1 用户实测现象
1. 拖动 Edge 及**其他系统/第三方软件窗口**时均出现闪屏；慢动作录像确认**闪屏本质为窗口左侧局部变成半透明/不显示**。
2. 关闭 Edge「使用图形加速」后，**闪屏明显变少且延迟减小**（但未 100% 消除，其他软件依旧会闪）。
3. 调整 Edge 窗口大小时严重不跟手、明显掉帧。

### 1.2 实机日志与 ETW 铁证

| 指标 | 实测值 | 来源 | 指向的直接结论 |
|---|---|---|---|
| `wait_scan calls / alloc / waited / tmo` | `0xde78 / 0xde78 / 0 / 0`（**56,952 次调用，0 次等待**） | `dby-gpu-kmd.log` (20:25) | `0x0557` 仅检查 DPU 直扫属性，对走 DWM 合成的 App 缓冲**从未生效** |
| `dfp mpo imm / def / async / sup` | `0x9ec / 0x83de / 0x83de / 0`（**93% 掉入延迟队列**） | `dby-gpu-kmd.log` (20:25) | DWM 翻转几乎每次都被全局 `RenderSeq` 阻塞，无法立即锁存 |
| `dpu6 mpo single / multi / restores` & `mpo check calls` | 全为 `0` | `dby-gpu-kmd.log` (20:25) & `live1838.etl` | 当前场景 DWM **全程只走单平面 MPO3**，并非多平面硬件 Overlay 层序出错 |
| VSync / DWM 锁存 | VSync `120.0/s`，DWM `1316` 帧一一对应锁存，`tmo = 0` | `live1838.etl` | **没有丢帧，也不是 VSync/DPC 唤醒延迟**（闪屏是帧内像素内容竞争） |
| Edge GPU DMA 耗时 vs DWM GPU 耗时 | Edge 中位 `3.85 ms`（p95 `7.95 ms`, max `18.13 ms`）；DWM 中位 `1.07–1.32 ms` | `live1838.etl` | DWM 渲染极快，但被 Edge 重负载包通过全局 `RenderSeq` 拖慢 |
| Resize 交换链重建 | 单次 DXGI Create **`17.0 ms`**，连建 2 次，间隔 `28.7 ms`，随后帧间隔涨至 **`25–32 ms`（30–40 fps）** | `live1838.etl` | 重建耗时由 **26 次 `AllocationFault(NOT_RESIDENT)` + 26 次 `PageInAllocation` + 13 次 `PagingQueuePacket`** 主导 |

---

## 2. DBY (0x0557) vs 小米平板 6S Pro 核心架构逐项对比

| # | 机制维度 | 小米平板 6S Pro (`Adreno740-KMD/DXVK`) | DBY-W09 (`trial-0557-scanwait`) | 影响与症状对应 |
|---|---|---|---|---|
| **1** | **App → DWM 交接同步** (`DxgkDdiPresent` / `RedirectedFlip`) | `ddi.c:1505-1523` (`TgPresent`)：先等 `MsmPresentFence(srcAl)` 确保 App 生产者 GPU 完成，再调用 **`MsmMarkRedirected(srcAl->Bo)`** | `dbygpu.c:10668-10688` (`EgPresent`)：拿 Turnip KMT 句柄 `rsrc->Topaz.bo` 去查 `DbyMsmBoReadPresentFence(&g_DbyMsmState, ...)`，**永远返回 `0` → 零等待放行** | **直接导致闪屏**：App `run_ahead=1~2` 尚未画完，DWM 就提前采样未完成表面 |
| **2** | **DWM → App 归还同步** (`WAIT_SCANOUT_IDLE`) | `msm.c:172-272, 3823-3850, 4224-4244, 4397-4435` + `disp.c:1956, 2218`：维护 `g_DwmSubmitSeq` / `g_DwmLastFlipSubmitSeq` / `g_DwmLastRing0Fence` / `ConsumerFence`，非关键进程共享 BO 走 **`MsmWaitDwmComposeIdle()`** | `dbygpu.c:10925-11005` (`EgAllocScanoutBusy`)：只查 `al->DirectFence` 和 `al->DirectIova`（仅 DWM 主缓冲有值）；对 App 共享缓冲恒返回 `FALSE`（实测 **56,952 次调用 0 次等待**） | **直接导致“局部半透明/不显示”**：DWM 还在采样，App 就抢跑 `Clear(0,0,0,0)` 清成透明并重写 |
| **3** | **跨进程共享 BO 依赖屏障** | `msm.c:3373-3410` (`SubmitCollectDepsLocked`)：扫描 `g_SharedBos`，若提交进程与对端进程共享 BO 且跨 Ring，强制等待对端 Ring 的最后 Fence | `dbygpu.c:10387` (`EgSubmitCommandVirtual`)：**无跨进程共享 BO 依赖追踪**，仅依赖单线程串行执行顺序 | 高频拖动/缩放时，多进程间读/写交错无保障 |
| **4** | **DWM 翻转 Fence 粒度** | `disp.c:8678`：只等该平面自身 BO 的 `MsmPresentFence(snap[l].Alloc)`；DWM 独享高优先级 Ring 0，不被 App Ring 2 阻塞 | `dbygpu.c:12395-12399` (`EgSetVidPnSourceAddressWithMultiPlaneOverlay3`)：用**全适配器全局 `a->RenderSeqSubmitted`** 覆写抬高 `dFence` | **93% DWM 翻转落入延迟队列**；DWM 被 Edge 3.85–18 ms DMA 包卡死，引发拖动卡顿与 Resize 后 30–40 fps 反压 |
| **5** | **GPU → DPU 非一致性缓存 (`MmWriteCombined`)** | `msm.c:2257-2272` + `disp.c:8674, 9044`：响应 `TOPAZGPU_NR_SCANOUT_HINT` 分配 `MmWriteCombined` 分散页；禁止非 WC BO 上硬件直扫 | `dbygpu.c:6037` GPU PTE 全打 `EG_PTE_ATTR_LLC`（写回系统缓存）；`L3417` DPU CB7 PTE 打 `NC`（绕过缓存读 DRAM）；**未实现 WC 分配，也未在翻转前刷 LLC** | 脏缓存行滞留 LLC 时，DPU 直扫读到陈旧/零数据，引发闪烁与残影（即使关掉 Edge 硬件加速，DWM 主缓冲仍受此影响） |
| **6** | **Paging / 页表段配置与 Resize 缺页** | `ddi.c:480-538`：`PagingBufferSegmentId=0`、`PageTableSegmentId=0`、`CacheCoherent=1`、`ZeroInPteSupported=1`；`ddi.c:1218` 避免 UMD 共享表面 2x Aperture 重复占位 | `dbygpu.c:9452-9506`：`PagingBufferSegmentId=1`、`PageTableSegmentId=1`、`CacheCoherent=0`、`ZeroInPteSupported=0`；`L9993` 非 compact 全量映射 Aperture；Node 1 Paging 与 Node 0 3D 共享单线程 `EgWorker` | **直接导致 Resize 17 ms 卡顿**：每次交换链重建爆发 26 次 `NOT_RESIDENT` + 26 次 `PageInAllocation` + 13 次 `PagingQueuePacket` |

---

## 3. 六大根因深度机理剖析

### 3.1 为什么慢动作看到的是“窗口左侧局部变半透明/不显示”？
1. **半透明/消失的本质（双向竞态 + 预乘 Alpha）**：
   - Windows 11 的 Edge（DirectComposition）、设置、资源管理器、WinUI/Mica/Acrylic 窗口均使用 **`DXGI_ALPHA_MODE_PREMULTIPLIED`** 预乘 Alpha 交换链。
   - **回站竞态**：由于 DBY `WAIT_SCANOUT_IDLE` 等待次数为 `0`，App 在 `RotateResourceIdentities` 拿回刚交给 DWM 的缓冲后，第一时间执行 `ClearRenderTargetView(0, 0, 0, 0)`（全透明）并开始分块绘制，而 DWM 此时正在采样这块缓冲 → 采样到 `alpha = 0` 的像素块，经 DWM 预乘混合后直接透出背景/桌面，肉眼即**半透明/不显示**。
   - **出站竞态**：由于 `EgPresent(RedirectedFlip)` 查 `DbyMsmBoReadPresentFence` 永远返回 `0`，App 在 `run_ahead = 1~2` 下刚提交渲染命令尚未完成，DWM 就提前采样，读到只画了一半（部分 tile 仍是 Clear 后的 `alpha = 0`）的表面。
2. **为什么集中在“窗口左侧”？**
   - **Adreno 650 GMEM Tiled/Binning 顺序**：Adreno 分块渲染按 tile 网格依次执行 clear → draw → resolve 写回 DRAM；窗口表面从左上角 `(0, 0)` 起步，当 Clear 已落盘或部分 bin 尚未 resolve 时，竞态最先暴露在窗口起始侧（左侧）。
   - **竖屏面板横屏预旋转效应**：本机为 `1600×2560` 竖屏面板，DWM 预旋转为 `2560×1600` 横屏，竖屏顶部扫描行对应横屏一侧边缘，与 DWM 主缓冲非 WC 缓存/DPIN 竞态叠加后，拖动手势下该侧最易暴露异常。
3. **为什么“关掉 Edge 图形加速后闪得少了，但其他软件也闪”？**
   - 关闭 Edge 硬件加速后，Edge 退出 D3D11 FlipModel `run_ahead` 路径，消除了 Edge 自身的双向竞态，因此闪屏大幅减少、且不再通过全局 `RenderSeq` 拖慢 DWM（延迟同步变小）。
   - 但 Win11 的资源管理器、设置、通知中心等系统窗口依然走 D3D11 FlipModel + RedirectedFlip，且 DWM 主缓冲本身仍存在根因 #2（LLC vs NC 缓存非一致），所以“其他软件也闪”、Edge 只是“少了”而非彻底清零。

### 3.2 为什么 Edge 缩放严重不跟手、重建后跌至 30–40 fps？
1. **全局 `RenderSeq` 互锁反压（`dbygpu.c:12395`）**：
   ```c
   // trial-0557-scanwait/kmd/wddm/dbygpu.c:12395-12399
   UINT subFence = (UINT)InterlockedCompareExchange(&a->RenderSeqSubmitted, 0, 0);
   UINT doneFence = (UINT)InterlockedCompareExchange(&a->RenderSeqCompleted, 0, 0);
   if ((LONG)(subFence - dFence) > 0) {
       dFence = subFence; // <--- 致命问题：把 Edge 刚提交的重负载包强加给 DWM 翻转等待！
   }
   ```
   Resize 期间 Edge 重绘复杂页面时 DMA 耗时可达 `8–18 ms`。DWM 仅花 `1.2 ms` 就合成完了桌面，却因为这 3 行代码被强制挂进 `EgDirectFlipThreadProc` 傻等 Edge 的下一帧，直接导致 DWM 错过 120 Hz VBlank → 反压 DXGI 帧延迟信号量 → 帧率腰斩至 `30–40 fps`。
2. **17 ms 交换链重建与分页风暴**：
   - Resize 拖动鼠标每产生新尺寸，Chromium 就销毁旧 SwapChain 并新建 2–3 个新缓冲。
   - 在 DBY 上，每个新缓冲同时经历：`Turnip D3DKMTCreateAllocation2 + MakeResident + MapGpuVA` → `UMD pfnAllocateCb`（完整尺寸 Aperture 分配）→ `a740_make_resident`（CPU 同步等 Paging Fence）→ 页表本身也位于 Aperture Segment 1 引发二次 `MAP_APERTURE_SEGMENT` → Node 1 Paging 包进入单线程 `EgWorker` 与 3D 包竞争。一次重建触发 26 次缺页与分页，直接吃掉 **17 ms**（>2 个 120 Hz 周期）。

---

## 4. 详细开发修改方案（可直接按步骤实施）

> **修改原则**：严禁修改原有正常工作的 3-Node 拓扑、SMMU Stage-1 回滚保护与 DIRQL 安全锁；所有新增同步必须严格遵守 **IRQL 约束**（`PASSIVE_LEVEL` 才可等待，`DISPATCH_LEVEL` / `DIRQL` 绝不阻塞）与**有界超时**（防止死锁/TDR）。

### Phase 0：修改前 2 分钟快速验证（零代码改动，确认 MPO 边界）
在平板执行一次性验证（可随时恢复）：
1. 检查是否多平面干扰：将 `HKLM\SOFTWARE\Microsoft\Windows\Dwm\OverlayTestMode` 设为 `DWORD 5` 并重启，确认闪屏是否仍存在（因实机日志 `mpo check calls = 0`，预期单平面闪屏依然存在，进一步 100% 坐实为跨进程同步而非多平面层序）。
2. 测试期间建议先将 `HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters\DfpsEnable` 设为 `0`，排除 60/120 Hz 动态切频 `g_DfpsFreeze` 干扰；测试完毕后可恢复。

---

### Phase 1（P0）：彻底修复闪屏与左侧局部半透明

#### 修改项 1.1：修复 `EgPresent(RedirectedFlip)` 生产者 GPU Fence 同步（打通 App → DWM 出站同步）
- **涉及文件**：`kmd/wddm/dbygpu.c`（`EG_PROCESS`、`EG_ALLOCATION`、`EgQueueSubmit`、`EgSubmitCommandVirtual`、`EgPresent`）
- **根因**：`EgPresent` L10676 查 `DbyMsmBoReadPresentFence(..., rsrc->Topaz.bo)` 永远返回 `0`。
- **具体改法**：
  1. 在 `EG_PROCESS` 结构体增加：
     ```c
     volatile LONG LastSubmittedRenderSeq;   // 该进程最后一次提交到 3D Node(0/2) 的 RenderSeq
     volatile LONG LastCompletedRenderSeq;   // 该进程最后一次完成的 RenderSeq
     BOOLEAN       IsCompositor;             // 在 EgCreateProcess 中按 EgIsCriticalSystemProcess() 或进程名 "dwm.exe" 精确判定
     ```
  2. 在 `EG_SUBMIT` 结构体增加 `EG_PROCESS *OwnerProc;` 字段；在 `EgSubmitCommandVirtual` 中填入 `s.OwnerProc = p;`。
  3. 在 `EgQueueSubmit`（`dbygpu.c:5955`）成功入队且 `s->IbCount > 0` 时：
     - 若 `s->OwnerProc != NULL`，记录 `InterlockedExchange(&s->OwnerProc->LastSubmittedRenderSeq, (LONG)dst->RenderSeq);`
     - 若 `s->OwnerProc != NULL && s->OwnerProc->IsCompositor`，同步推进 DWM 提交状态（见修改项 1.2）。
  4. 在 `EgCompleteOnce` / `EgDrainInflight` 完成每个 `EG_INFLIGHT` 槽位时，若 `slot->OwnerProc != NULL`（需在入队前对 `EG_PROCESS` 增加引用或采用只递增的全局 `ProcessSeq` / 安全指针生命周期管理，推荐用 **固定槽位 `g_ProcSeqTable[hash]` 或 `EG_PROCESS` 引用计数** 防止进程退出 UAF！），更新 `LastCompletedRenderSeq`。
  5. **重写 `EgPresent` 的 `RedirectedFlip` 分支（`dbygpu.c:10668`）**：
     - 不再依赖失效的 `DbyMsmBoReadPresentFence(..., rsrc->Topaz.bo)`。
     - 通过 `ctx->Device->Process` 获取当前调用进程 `proc` 的 `prodSeq = (UINT)InterlockedCompareExchange(&proc->LastSubmittedRenderSeq, 0, 0)`。
     - 在 `KeGetCurrentIrql() == PASSIVE_LEVEL` 下，若 `prodSeq != 0u` 且 `(LONG)(prodSeq - ad->RenderSeqCompleted) > 0`（更优：对比该进程自己的 `LastCompletedRenderSeq`），调用 `EgWaitRenderSeq(ad, prodSeq, 100u)` **等待该 App 本帧渲染真正完成**，再返回 `STATUS_SUCCESS` 交给 DWM！
     - 同时对源分配 `rsrc` 打上重定向标记（见修改项 1.2：`EgMarkAllocRedirected(rsrc)`）。
  6. **UMD 配合检查（`umd-dxvk/a740_dxgi.c:103-112`）**：
     - 确认 `a740_dxgi_present_common` 在调 `pfnPresentCb` 前，`a740_sync_gpu_paced` 已调用 `DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands` 将 DXVK CS 队列全部推入 Turnip -> KMD `EgSubmitCommandVirtual`（当前 `run_ahead > 0` 分支已调用 `FlushRenderingCommands`，但注意 **`run_ahead == 0` 分支只调了 `ID3D11DeviceContext1_Flush` 而未调 `FlushRenderingCommands`，建议统一优先调用 `FlushRenderingCommands`**，避免命令仍滞留在 DXVK 后台线程）。

#### 修改项 1.2：移植 6S Pro DWM 合成状态机并接入 `WAIT_SCANOUT_IDLE`（打通 DWM → App 回站同步）
- **涉及文件**：`kmd/wddm/dbygpu.c`（新增 DWM 合成跟踪块 + 更新 `EgDirectFlipArmLocked` / `EgVsyncLatchedAddress` / `EgWaitScanoutAllocIdle`）
- **对照参考**：`ref/Adreno740-KMD/src/msm.c:172–272, 3823–3848, 4224–4244, 4397–4435`
- **具体改法**：
  1. 新增全局 DWM 合成同步状态（对齐 6S Pro `msm.c`）：
     ```c
     static KSPIN_LOCK        g_DwmComposeLock;
     static KEVENT            g_DwmComposeEvent;       // NotificationEvent
     static KDPC              g_DwmComposeWakeDpc;     // DIRQL 安全唤醒 DPC
     static volatile LONG     g_DwmComposeReady = 0;
     static volatile LONG     g_DwmSubmitSeq = 1;      // DWM 每次 3D GPU 提交自增
     static volatile LONG     g_DwmLastFlipSubmitSeq = 1; // DWM 每次面板翻转锁存时快照的 g_DwmSubmitSeq
     static volatile LONG     g_DwmLastRenderSeq = 0;  // DWM 最后一次 3D 提交的 RenderSeq
     static volatile LONG64   g_DwmLastSubmitQpc = 0;
     static volatile LONG64   g_DwmLastFlipQpc = 0;
     ```
  2. 在 `EG_ALLOCATION` 新增字段：
     ```c
     volatile LONG PresentedDwmSubmitSeq;   // 最近一次 RedirectedFlip 交给 DWM 时的 g_DwmSubmitSeq
     volatile LONG RedirectedActive;        // 1 = 已交给 DWM 合成（共享给 DWM 读取）
     ```
  3. **3 个关键埋点**：
     - **埋点 A（DWM 提交 GPU 合成任务）**：在 `EgQueueSubmit` 中，当 `s->IbCount > 0 && s->OwnerProc != NULL && s->OwnerProc->IsCompositor` 时：
       - `InterlockedExchange(&g_DwmLastRenderSeq, (LONG)dst->RenderSeq);`
       - 递增 `g_DwmSubmitSeq`（跳过 0）；
       - 更新 `g_DwmLastSubmitQpc = KeQueryPerformanceCounter(NULL).QuadPart;`。
     - **埋点 B（App 移交画面给 DWM）**：在 `EgPresent(RedirectedFlip)` 等待生产者 Fence 完成后，调用 `EgMarkAllocRedirected(rsrc)`：
       - `InterlockedExchange(&rsrc->PresentedDwmSubmitSeq, InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0));`
       - `InterlockedExchange(&rsrc->RedirectedActive, 1);`
     - **埋点 C（DWM 完成面板翻转锁存）**：新增 `EgNotifyCompositorFlip()`（完整照搬 6S Pro `MsmNotifyCompositorFlip`，`msm.c:172-192`，`IRQL <= DISPATCH_LEVEL` 直接 `KeSetEvent(&g_DwmComposeEvent)`，`DIRQL` 走 `KeInsertQueueDpc(&g_DwmComposeWakeDpc)`），在以下位置调用：
       - `EgDirectFlipArmLocked` 完成硬件提交后（或在 `EgVsyncLatchedAddress` 确认 `EgDpuIsFlipLatched` 锁存后——**推荐放在锁存确认点 `EgVsyncLatchedAddress` 及 `EgDirectFlipArmLocked` 更新 `g_DwmLastFlipSubmitSeq`**，确保 DWM 确实已完成本轮合成读并提交到面板）。
       - 当 `EgNotifyCompositorFlip()` 触发时，将 `g_DwmLastFlipSubmitSeq` 更新为当前 `g_DwmSubmitSeq` 并唤醒 `g_DwmComposeEvent`。
  4. **升级 `EgAllocScanoutBusy()` 与 `EgWaitScanoutAllocIdle()`（`dbygpu.c:10925-11005`）**：
     - 保留现有 `0x0557` 对直扫 BO（`DirectIova != 0`）的判定；
     - **新增对 `al->RedirectedActive != 0` 且当前调用进程不是 DWM（`!EgIsCriticalSystemProcess()`）的判定**：
       - 读取 `baseline = al->PresentedDwmSubmitSeq`、`curFlipSeq = g_DwmLastFlipSubmitSeq`、`curSubSeq = g_DwmSubmitSeq`、`dwmRenderSeq = g_DwmLastRenderSeq`；
       - 先判 DWM 活跃窗口（如 6S Pro `msm.c:207`，`150 ms` 内有提交或翻转才等待，避免 DWM 静止时误等）；
       - 等待条件（与 6S Pro `msm.c:225` 一致）：
         `((LONG)(curFlipSeq - baseline) <= 0) || ((LONG)(curSubSeq - curFlipSeq) > 0)`
         即：**等到 DWM 完成至少一次严格晚于 `baseline` 的新提交 + 翻转，且没有更新的 DWM 提交仍在半途**；
       - 然后检查 `dwmRenderSeq` 是否已完成（若未完成，调用 `EgWaitRenderSeq(ad, dwmRenderSeq, remainMs)`）；
       - 等到后用 `InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, baseline)` 原子清零并清 `RedirectedActive = 0`（防止无关的后续 DWM 帧重复延长等待）；
       - 等待上限沿用 UMD 传入的 `timeout_ms`（当前 `25 ms`，可按需放宽到 `35–50 ms` 以覆盖偶尔的 2–3 VSync 抖动，但绝不超过 `100 ms`）。
  5. **新增诊断计数器**：在 `perf: wait_scan` 行旁增加 `perf: dwm_wait calls / waited / tmo / seq_delta`，实机验证不再是 `0`！

#### 修改项 1.3：消除 GPU (LLC) → DPU6 (NC) 缓存非一致性
- **涉及文件**：`kmd/wddm/dbygpu.c`（`EgEncodePte`、`EgMdssDirectPinUser`、`EgDirectFlipArmLocked`）及 Turnip `tu_knl_wddm.cc`
- **具体改法（两步走，低风险优先）**：
  1. **短期保底（KMD 侧立刻可做）**：
     - 确认在 GPU 每次 3D batch 尾部（`gpu_cp.c` / `EgHwSubmitAsync`）已正确发出 `CP_EVENT_WRITE(CACHE_FLUSH_TS)` + `UCHE/CCU` 刷出；
     - 在 `EgEncodePte` (`dbygpu.c:6037`) 中：对于标记为 Primary / Scanout 的分配（或在 `TOPAZGPU_NR_SCANOUT_HINT` 开启期间创建的分配），页表属性改用 **NC (`MAIR0[0]=0x44`)** 而非 `EG_PTE_ATTR_LLC`，直接绕过 LLC 写 DRAM，从硬件上 100% 保证 GPU 写入对 DPU6 CB7 (`EG_MDSS_PTE_L3_PAGE_NC`) 立即可见！
  2. **长期对齐 6S Pro（推荐同步实施）**：
     - 在 `EgEscape` 中真正实现 `TOPAZGPU_NR_SCANOUT_HINT`（参考 6S Pro `msm.c:2053-2090` 记录线程 ID 槽位）；
     - 结合 Turnip `tu_knl_wddm.cc` 与 `EgCreateAllocation`：当 allocation 带有 `TOPAZGPU_ALLOC_F_PRIMARY` / `TOPAZGPU_ALLOC_F_PRESENT` 时，标记 `al->IsScanout = TRUE`，确保其 GPU PTE 不走 LLC 写回缓存（或由 `MmAllocatePagesForMdlEx(..., MmWriteCombined)` 分配 WC 页）。

---

### Phase 2（P0）：彻底修复 Edge 缩放延迟、不跟手与掉至 30–40 fps

#### 修改项 2.1：解耦全局 `RenderSeq`，阻止 App 渲染阻塞 DWM 翻转
- **涉及文件**：`kmd/wddm/dbygpu.c`（`EgMdssDirectPinUser`、`EgSetVidPnSourceAddressWithMultiPlaneOverlay3`、`EgDirectFlipThreadProc`、`EgCompleteOnce`）
- **根因**：`dbygpu.c:12395` 用全局 `a->RenderSeqSubmitted` 覆写 DWM 的 `dFence`，导致 93% 的 DWM 翻转落入异步等待并被 Edge 的 3.85–18 ms DMA 包拖死。
- **具体改法**：
  1. **删除 `dbygpu.c:12395-12399` 的全局覆盖逻辑**：
     ```c
     // 删除以下导致 DWM 被 Edge 卡死的 3 行：
     // if ((LONG)(subFence - dFence) > 0) {
     //     dFence = subFence;
     // }
     ```
  2. **精确记录 DWM 自己的 `DirectFence`**：
     - 在 `EgMdssDirectPinUser` (`dbygpu.c:3482`) 中，不再快照全适配器 `ad->RenderSeqSubmitted`，而是快照**当前调用进程（即 DWM）自己的 `curProc->LastSubmittedRenderSeq`**（若取不到再回退 `g_DwmLastRenderSeq`）。
     - 在 `EgDirectFlipThreadProc` (`dbygpu.c:2699`) 和 `EgSetVidPnSourceAddressWithMultiPlaneOverlay3` (`dbygpu.c:12400`) 中，对比 `dFence` 时改用 **DWM 自己的 `g_DwmLastCompletedRenderSeq`**（在 `EgCompleteOnce` / `EgDrainInflight` 完成属于 DWM 进程的 `EG_INFLIGHT` 时立即推进，而不必等 `EgAdvanceRenderSeqCompleted` 等待队列里还没跑完的 Edge DMA 包！）。
  3. **DWM 优先出队调度（`dbygpu.c:5680`, `EgCompleteOnce`）**：
     - 在 `EgCompleteOnce` 挑选下一笔待提交 GPU 任务时，若 `Queue[0]` 或独立高优队列中存在 `IsCompositor == TRUE` 的提交，优先于普通 App 的 `Node 0/2` 提交入硬件 Ring（即使 `HwPreemptEnable=0` 走软件 FIFO，也能把 DWM 排队延迟从 8–18 ms 压缩到 `< 1–2 ms`）。
  4. **预期效果**：`dfp mpo imm`（立即锁存）比例将从目前的 `7%` 大幅跃升，`live1838` 中 DWM 呈现间隔抖动显著收敛。

#### 修改项 2.2：消除 Resize 17 ms 交换链重建与 26 次分页风暴
- **涉及文件**：`kmd/wddm/dbygpu.c`（`EgQueryAdapterInfoInner`、`EgCreateAllocation`、`EgCompleteOnce`）、`umd-dxvk/a740_resource.c`
- **对照参考**：`ref/Adreno740-KMD/src/ddi.c:480–538, 1218–1240`
- **具体改法（按风险从低到高逐项合入并单测）**：
  1. **Node 1 Paging 快速无阻塞完成（`dbygpu.c:5855`）**：
     - 在 `EgCompleteOnce` 中，Node 1（`s.Node == 1u`，纯软件 Paging 缓冲，无 GPU IB）的完成路径：
       - **禁止调用 `EgDrainInflight(a, TRUE, FALSE)`**（当前 L5860 对 `s.Virtual` 做了全队列 drain；需确保非 GPU Paging 包直接完成并立即通知 `EgNotifyCompleted(a, 1, s.Fence)`，绝不被正在跑的 3D DMA 阻塞！）。
       - 提高 `Queue[1]` 调度配额（允许单次连续清空全部待完成 Paging 包，不再受 `PagingBurst` 上限切回慢 3D 队列）。
  2. **把 PageTable 和 PagingBuffer 迁回 Segment 0（对齐 6S Pro `ddi.c:487, 530`）**：
     - 在 `EgQueryAdapterInfoInner`：
       - `DXGKQAITYPE_QUERYSEGMENT4`：`o->PagingBufferSegmentId = 0;`（Segment 0 系统内存）；
       - `DXGKQAITYPE_PAGETABLELEVELDESC`：`d->PageTableSegmentId = 0; d->PagingProcessPageTableSegmentId = 0;`；
       - `DXGKQAITYPE_GPUMMUCAPS`：`c->ZeroInPteSupported = 1;`（并在 `EgEncodePte` 确认支持 `Zero` PTE 快速映射，避免大面积清零页表缺页）。
     - **注意回归验证**：修改 `PageTableSegmentId = 0` 前，确认 `EgBuildPagingBuffer` 中 `UPDATE_PAGE_TABLE` 通过 `u->PageTableAddress.CpuVirtual` 直接写页表（已是 `DXGK_PAGETABLEUPDATE_CPU_VIRTUAL`）且 `EgPtePhysical` 已支持 `p->Segment == 0`，重启后确认无 Code 43 和 SMMU fault。
  3. **消除共享/交换链纹理的“双重 Aperture 占位”（对齐 6S Pro `ddi.c:1218`）**：
     - 检查 `DbyParseTopazAlloc` 与 `EgCreateAllocation` (`dbygpu.c:9993`)：
       - Turnip 创建 Vulkan 图像时已经通过 `D3DKMTCreateAllocation2` 分配并驻留了真正的 GPU 物理页；UMD `a740_create_resource` 随后的 `pfnAllocateCb` (`TOPAZGPU_ALLOC_UMD`) 只是 WDDM 共享/Present 壳分配。
       - 确认对非 Primary、非 GDI、已有底层 BO 的 `TOPAZGPU_ALLOC_UMD` 壳分配，设为 `compact_vidmm = TRUE`（仅占 `PAGE_SIZE` = 4 KB），避免 dxgmms2 在每次 Resize 时给同一个交换链缓冲分配 2 倍 Aperture 空间并跑两遍数千页的 `MAP_APERTURE_SEGMENT` + `PageInAllocation`！
     - **注意边界**：保留 `TOPAZGPU_ALLOC_F_PRIMARY`、`TOPAZGPU_ALLOC_F_PRESENT`（若 win32k/dxgkrnl 校验其大小）及 `GDI` 表面的完整尺寸，先在 `win-aarch64.exe` 逐帧 Resize 测试确认 dxgkrnl 无校验报错。
  4. **优化 `a740_make_resident` 阻塞（`umd-dxvk/a740_resource.c:55-100`）**：
     - 对 `pfnMakeResidentCb` 返回 `E_PENDING` 的情况，保持正确等待，但在完成上述 1–3 项后，Paging 队列不再被 3D 队列卡住且无需重复映射 Aperture，`MakeResidentCb` 将大概率直接返回 `S_OK`（零 CPU 阻塞），单次 SwapChain 创建耗时有望从 `17 ms` 降至 `< 3–4 ms`。

---

### Phase 3（P1）：工程卫生与三架构同步发布（避免隐藏回归）

1. **三架构 UMD 同步构建与部署**：
   - 当前平板 `C:\Windows\System32\dby_d3d11umd_x64.dll` 与 `C:\Windows\SysWOW64\dby_d3d11umd_x86.dll` 仍为旧版 `0x0555`，必须用同一份 `0x0558` 源码在 WSL 中一次性编齐 **ARM64 + x64 + x86** 三个 DLL 同步部署。
2. **加固部署脚本，根除 NTFS 重启零填充损坏**：
   - 在 `scripts/deploy_0558.ps1` 复制驱动与 DLL 后，必须使用 `.NET FileStream(..., FileOptions.WriteThrough)` + `.Flush($true)` 并在重启前执行 `Write-VolumeCache -DriveLetter C` + `Start-Sleep -Seconds 2`，再执行 `shutdown /r /t 3 /f`。
   - 重启上线后强制对 4 个线上文件（KMD + 三架构 UMD）做二次 `Get-FileHash -Algorithm SHA256` 核对。
3. **日常回归测试关闭高频磁盘日志**：
   - 验证完成后将 `Parameters\LogEnable` 恢复为 `0`（仅在采数据窗口临时开启 `1`），避免 `EgLogFlushNow()` 写盘引入额外微卡顿。

---

## 5. 修改文件总清单与关键防踩坑红线

| 文件 | 改动摘要 | 锁 / IRQL 与防踩坑红线 |
|---|---|---|
| `kmd/wddm/dbygpu.c` | ① `EG_PROCESS` / `EG_SUBMIT` / `EG_ALLOCATION` 增加每进程 `RenderSeq`、`IsCompositor`、`PresentedDwmSubmitSeq`、`RedirectedActive`；② 重写 `EgPresent(RedirectedFlip)` 等待进程 `LastSubmittedRenderSeq` + `EgMarkAllocRedirected`；③ 移植 `g_DwmCompose*` 状态机 + `EgNotifyCompositorFlip` + `EgWaitDwmComposeIdle` 接入 `WAIT_SCANOUT_IDLE`；④ 删除 `L12395` 全局 `subFence` 覆盖 `dFence`，改按 DWM 自身 `RenderSeq` 判定；⑤ `EgEncodePte` 对 Scanout/Primary 走 NC 消除 LLC 脏页；⑥ Node 1 Paging 快速通道 + `PageTableSegmentId=0` / `PagingBufferSegmentId=0` | 1. **`EG_PROCESS` 生命周期**：`EG_SUBMIT` / `EG_INFLIGHT` 异步引用 `OwnerProc` 时，严禁在 `EgDestroyProcess` 后解引用野指针——必须在 `EgCreateProcess` 初始化引用计数（或改用全局小表 `g_ProcRenderSeq[slot]` 按世代号索引）！<br>2. **IRQL 红线**：`EgNotifyCompositorFlip()` 可能在 DIRQL 被调用，必须用 `KeGetCurrentIrql() <= DISPATCH_LEVEL` 分支 + `KDPC` 唤醒，绝不可在 DIRQL 调 `KeSetEvent` 或 `KeAcquireSpinLock`！<br>3. **`EgWaitDwmComposeIdle` 超时红线**：必须保留 `150 ms` DWM 活跃窗口判断 + 最大 `50–100 ms` 上限，避免锁屏/息屏时 DWM 不翻转导致 App 死等。 |
| `umd-dxvk/a740_dxgi.c` | ① `a740_sync_gpu_paced` 在 `run_ahead == 0` 时也优先调 `DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands` 确保指令冲出 DXVK 线程；② 确保三架构统一传 `hKMAllocation` 给 `a740_wait_scanout_idle`（与 `0x0557` 一致） | 1. 保持 `a740_wait_scanout_idle` 函数签名与 escape 结构体 ABI 不变。<br>2. 同时编译 ARM64 / x64 / x86 三个产物，避免混合版本。 |
| `umd-dxvk/a740_resource.c` | 检查 `TOPAZGPU_ALLOC_UMD` 标志位，确保非 Primary/GDI 共享壳分配正确启用 `compact_vidmm` | 严禁把 `is_primary` 或 `GDI` 表面改成 `PAGE_SIZE`，否则 win32k/dxgkrnl 尺寸校验失败会导致黑屏或蓝屏。 |
| `scripts/deploy_0558.ps1` | 加入 `WriteThrough` + `Flush($true)` + `Write-VolumeCache C` + 重启后 4 文件 SHA256 二次核对 | 部署前必须备份当前可用 `0x0556/0x0557` 到 `C:\dbygpu\bak_0558_<ts>`，保留一键回退路径。 |

---

## 6. 验收标准（定量 + 定性）

修改并部署 `0x0558` 重启后，按以下清单逐项验收：

1. **驱动健康度与哈希对齐**：
   - `Qualcomm Adreno 650 (elish)` 状态 `OK / CM_PROB_NONE`，`1600×2560@120` 正常亮屏，`dwm.exe` 正常加载新 UMD；
   - 重启后 KMD + ARM64/x64/x86 UMD 共 **4 个文件线上 SHA256 100% 匹配本地产物**（无零填充损坏）；
   - 近 10 分钟 System/Application 日志 0 条 TDR / 驱动 Error。
2. **KMD 计数器实证（开启 `LogEnable=1` 拖动/缩放 Edge 15 秒后读取 `C:\Windows\dby-gpu-kmd.log`）**：
   - `wait_scan` / `dwm_wait`：**`waited > 0`** 且 **`tmo == 0`**（证明 DWM 合成回站同步已真正生效且无超时）；
   - `dfp mpo imm / def`：**`imm`（立即锁存）占比显著提升**（告别目前 93% 落入 `def` 的异常状态），`dfp tmo fence/latch == 0`。
3. **闪屏消除验证（定性 + 慢动作复核）**：
   - Edge 开启「使用图形加速」拖动与缩放、以及拖动资源管理器/设置窗口，**慢动作录像中窗口左侧不再出现半透明/消失块**。
4. **缩放流畅度验证（ETW + `win-aarch64.exe` 复测）**：
   - 复测 `live` ETW：单次 DXGI SwapChain Create 耗时从 **`17.0 ms` 明显下降**，`AllocationFault(NOT_RESIDENT)` / `PageInAllocation` 次数大幅减少；
   - Resize 后 Edge Present 间隔不再掉至 `25–32 ms`（30–40 fps），跟手感明显改善；
   - `win-aarch64.exe` 逐帧 `ResizeBuffers` 实际换帧率（`latched.py`）较基线 `65–76/s` 明显提升。
