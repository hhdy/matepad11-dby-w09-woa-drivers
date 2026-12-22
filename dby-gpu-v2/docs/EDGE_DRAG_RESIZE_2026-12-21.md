# Edge 拖动闪屏与缩放延迟（2026-12-21）

## 当前版本核对

平板当前使用：

- KMD `elishrgpu.sys` 0x0556，SHA256 `9A6D12BF3D2A5901…`，12-21 17:47:47
- ARM64 UMD `dby_d3d11umd.dll` 6,202,880 B，SHA256 `6DB22619E484C38F…`
- x64 / x86 UMD 分别为 `83A594EA…` / `51BD483B…`
- 1600×2560 @ 120 Hz，KMD `LogEnable=1`
- 0x0556 已包含 6S Pro 路线的核心保护
  - per-allocation `RenderSeq` fence 检查
  - DPU `CTL_FLUSH` latch 确认
  - pending / armed / latched PresentId 分离
  - deferred direct-flip worker
  - DPC / DIRQL 兼容处理
  - persistent MPO layer snapshot

## 现有日志中的证据

`gpu-live-1221.log` 的一段窗口统计：

- VSync period 约 `0x14585` ×100 ns，约 8.33 ms
- `dpu6 mpo single/multi/restores = 0/0/0`，当前主要走 persistent MPO/DFP 逻辑
- `dfp mpo imm / def / async / sup = 634f034f030000`，说明 direct-flip worker 同时存在 immediate、deferred、async、superseded 记录
- direct flip 任务大量提交，`disp: flips` 持续增加，VSync 本身没有停止

## 已知实测

12-20 的窗口实测（0x053E，保留在 `frame-lab/2026-12-20-pm/`）表明：

| 场景 | 应用提交 | 显示端真正换帧 |
|---|---:|---:|
| 移动窗口 | ~120/s | ~119/s |
| 逐帧 `ResizeBuffers` 缩放 | 83–102/s | 65–76/s |
| 复用交换链，只改窗口尺寸 | ~120/s | 69–80/s |
| DirectComposition `ScaleTransform`，窗口大小不变 | ~120/s | ~119/s |

因此延迟感的关键是 **窗口尺寸改变触发的 DWM primary / swapchain 重建和 direct-flip 重新锁存**。普通移动窗口不是同一问题。

## 对照 Xiaomi Pad 6S Pro

6S Pro `Adreno740-KMD/src/disp.c` 在 DIRQL 提交后通过 `KeInsertQueueDpc(&g_ScanDpc, ...)`，让扫描线程立即重做快照。DBY 0x0556 已有 `g_DfpWakeEvent` worker，但在 MPO3 deferred 分支中，`KeGetCurrentIrql() > DISPATCH_LEVEL` 时可能只写入 job 状态，**没有把工作明确排入一个 DPC**。这会把下一次 direct-flip arm 延迟到 2 ms safety wait 或下一次唤醒，尺寸变化时可能表现为拖动闪屏和不跟手。

## 独立试验

`trial-0556-edge/` 是不覆盖平板的独立 KMD 副本。改动：

- 增加 `g_DfpWakeDpc`
- `EgDfpKickPublishedJob()` 在普通 IRQL 直接唤醒 worker，在 DIRQL 调 `KeInsertQueueDpc`
- worker 启动时初始化 DPC，停止时移除并 flush
- 记录 `edge trial DPC queued / delivered`
- 保留原有 RenderSeq fence 和 CTL_FLUSH latch 保护

构建结果：ARM64 KMD 编译、链接、签名成功，`trial-0556-edge/kmd/out/pkg/dbygpu.sys` 311,696 B（SHA256 `75C0322F…`）。

**已于 18:31 部署并实测（`dbygpu.sys` 换成 `75C0322F…`，备份 `C:\dbygpu\bak_trial0556_20261221_183045\dbygpu.sys` = 原 0x0556 `9A6D12BF…`）。用户测试后问题依旧。**

部署后日志（`posttrial.log`，18:33–18:36）：

- `edge trial DPC queued / delivered` 逐窗口相等（如 `0x38d/0x38d`、`0x18aa/0x18aa`、`0x5cb4/0x5cb4`）→ 每个入队 DPC 都执行了
- `dfp tmo fence / latch / sup_cnt = 0` → 没有 fence 超时、没有 latch 超时
- 结论：**DIRQL 唤醒延迟不是根因**。此改动可回退到原 0x0556（备份路径见上），不必保留。

---

## 18:38 现场采集（`live1838.etl/.csv`，用户手动拖动/缩放 Edge）

环境：KMD 试验版 `75C0322F…`（0x0556+DPC），UMD 0x0555 `6DB22619…`，1600×2560@120。
采集 20.8 s：DxgKrnl/DXGI/Dwm-Core/DirectComposition + 每秒 dwm/msedge CPU（`live1838.cpu`）；同时段 KMD 日志 `dby-gpu-kmd.log`（18:38:32–18:39）。

### 数据

| 指标 | 值 |
|---|---|
| VSync（DxgKrnl 273） | 2501 次 → **120.0/s**，间隔 p50 8.32 ms、p95 8.93 ms、>12.5 ms 28 次 |
| Edge GPU 进程（PID 10020）Present | **1265 次 → 60.8/s**；调用耗时 p50 **0.72 ms**、p95 2.23 ms、max 9.22 ms |
| DWM 呈现 | **全部走 MPO3**：`DdiSetVidPnMultiPlaneOverlay3` 1316、`MMIOFlipMultiPlaneOverlay3` 1316、`PresentMultiplaneOverlay` 1316；调用耗时 p50 **0.64 ms**、p95 1.22、max 3.58 ms |
| 实际换帧 | `VSyncDPCMultiPlane.FrameNumber` 1316 个不同值 = DWM 呈现 1316 次 → **每帧都显示了一次，没有丢帧**；每帧停留 2 个 VSync 1100 次、1 个 175 次、3 个 39 次 |
| DWM 呈现间隔 | p10 10.6 ms、**p50 15.38 ms**、p90 20.51 ms、max 62.4 ms（≈60 Hz 但有抖动） |
| 呈现→换帧 | 中位 5.97 ms（p10 4.15、p90 9.27），多数在下一个 VSync 锁存，没有多等一整帧 |
| Edge GPU 上下文 | 2191 个 DMA 包，p50 **3.85 ms**、p95 7.95、max 18.13 ms，79 个 >8.33 ms；合计 9.88 s / 20.8 s |
| DWM GPU 上下文 | 两个上下文 p50 1.07 / 1.32 ms |
| 交换链重建 | 20.087 s 与 20.109 s **连续 2 次**（resize 突发）：DXGI create 各 17.0 ms，destroy 2.5 ms；20.0776→20.1063 间隔 28.7 ms |
| 重建后 | Edge Present 间隔变成 25–32 ms（~30–40/s），持续到采集结束；20.03–20.77 s 里有 7 次 >25 ms 的间隔 |
| 重建时分页 | 20.088–20.111 s：Edge 进程 26 次 `AllocationFault(NOT_RESIDENT)` + 26 次 `PageInAllocation`、22 次 `ReserveResource`、15 次 `PagingPreparation`、13 次 `PagingQueuePacket` → 新交换链缓冲的 page-in 占了 17 ms 的大头 |
| 其他长间隔 | t≈4.94 s 有一次 51.15 ms 的 Present 间隔 |
| KMD | fence/latch 超时 0；DPC queued==delivered；`dflp ok/fail = 1/0` |

### 结论

1. **没有丢帧**：DWM 每提交一帧，显示端都换到了该帧。用户感到的“延迟/不跟手”是节奏问题：拖动期间 Edge 和 DWM 都只跑 **~60 Hz**（VSync 120），帧间隔抖动（10.6–20.5 ms，甚至 62 ms），换交换链那一下要 **28.7 ms**。
2. **闪屏不能只靠帧号证明**：帧号只说明“换了帧”，不能说明“换上去的内容对不对”。要查的是缓冲区复用/交接（见下节缺陷）以及交换链重建窗口。
3. 全程 DWM 只走 **单平面 MPO3**（无多平面），`dpu6 mpo single/multi` 这类旧计数器为 0，不代表没走 MPO 路径。
4. **resize 不跟手的直接来源**：20.09 s 起连续两次交换链重建（各 ~17 ms，其中 26 次 NOT_RESIDENT 分页），重建后 Edge 提交周期变成 25–32 ms（~30–40/s）；而 Edge/DWM 的 Present 调用本身都 <1 ms。说明瓶颈在「重建交换链 + 新缓冲 page-in + 应用重绘」这一段，而不是 Present 被卡住。

---

## 新发现缺陷：`WAIT_SCANOUT_IDLE` escape 在 DBY 上是空操作（对照 6S Pro 未对齐）

6S Pro 的 UMD 在 `RotateResourceIdentities`（flip 交换链轮换后）给新 back buffer 置 `needs_scanout_wait`，第一次 Clear/SetRenderTargets 时调用 `a740_wait_scanout_idle(gem_bo, 25ms)`，KMD 侧 `MsmWaitScanoutV2` 做两件事：

- `DispWaitBoNotScanning(bo, timeout)`：等这个 BO 不再被 DPU 扫描 / 不再处于 pending flip
- 若 BO 与 DWM 共享且非关键进程：`MsmWaitDwmComposeIdle(...)` 等 DWM 合成完成

DBY 的对应实现**两处对不上**：

1. **句柄表不对**：UMD 传的 `gem_bo` 是 Turnip 导出的 KMT 全局共享句柄（`vkGetMemoryWin32HandleKHR(OPAQUE_WIN32_KMT)` → `wddm_global_share`，见 `a740_resource.c:504` 与 `active-wddm.cc:931`）。而 KMD `dbygpu.c` 的 `TOPAZGPU_NR_WAIT_SCANOUT_IDLE` 分支把它当 MSM BO 句柄，查 `g_DbyMsmState.bos[]`（句柄由 `handle_gem_new` 从 1 开始分配，`msm_bo_sync.c:222`，只有 MSM ioctl 路径会填）。**KMT 句柄不在那张表里 → `DbyMsmBoReadPresentFence` 返回 0、`DbyMsmBoGetIova` 返回 0 → 判断条件直接不成立 → 不等待、直接返回。**
2. **地址空间不对**：即使查到了，`EgIsScanoutAddrBusy(iova)`（`dbygpu.c:10844`）拿 MSM iova 和 `g_MdssDirectLatchedAddr / g_MdssDirectArmedAddr` 比较；后者存的是 `curPrim = a->PrimaryAddress`（WDDM 段地址），而 DPU 实际扫描的是 CB7 slot 的 IOVA（`0x40000000 + slot*0x02000000`，`al->DirectIova`）。两者永远不相等。

`WAIT_SCANOUT_IDLE_V2` 同样受影响（`scanBusy` 恒 false、`fenceBusy` 恒 false → 永远返回 idle）。

**影响**：窗口尺寸变化 / 交换链重建后，app（Edge/DWM）把新 back buffer 当空闲立刻开始画，而旧帧可能还在扫描或处于 armed/pending；这正是 resize 时撕裂/闪屏的典型窗口。6S Pro 靠这个等待兜底，DBY 实际上没有。

### 修复方案（待实施）

**UMD**（`umd-dxvk/a740_dxgi.c` / `a740_device.c`）：`a740_wait_scanout_idle` 的入参从 `gem_bo` 改为 `resource->base.hKMAllocation`（WDDM allocation 句柄；与 DPIN 用的 `km_alloc` 同一命名空间）。

**KMD**（`dbygpu.c` escape 分支）：用与 `EgMdssDirectPinUser` 相同的方式 `DxgkCbAcquireHandleData(hObject=w->handle, Type=DXGK_HANDLE_ALLOCATION)` 解析 `EG_ALLOCATION *al`（失败再回退旧 MSM 表，兼容混合版本）。busy 判定：

- `al->DirectFence` 尚未完成（`(LONG)(DirectFence - RenderSeqCompleted) > 0`）→ `EgWaitRenderSeq`
- `al->DirectIova` 等于当前 DPU `VIG0/VIG1 SRC0_ADDR`，或 `al->DirectSlot` 处于 active / prev / queued / superseded 保护 → 正在扫描
- `EgFlipPending()` / `g_DfpHasJob` / `g_MdssDirectPending` → 锁存还没确认
- 循环等待（1 ms 粒度，上限 `w->timeout_ms`，已限制 500 ms），结束后返回结果；V2 填 `result`
- 增加 `wait_scanout calls / resolved / waited / timeout` 计数到 perf 行，便于验证是否真的在等

**验证**：`win-aarch64.exe` 的逐帧 ResizeBuffers 阶段 + Edge 缩放；看等待是否命中、FrameNumber 重复/长间隔是否减少、resize 是否仍闪。

## 0x0557 试验实施（2026-12-21 19:56 部署）

`trial-0557-scanwait/`（在 trial-0556-edge 的 DPC 改动之上）：

- KMD `5D2A3ECF35F3AF9D266E9CE8F5B760DA7F23D9DDD63F11A22CB9C564DCF0992E`，313,232 B
- ARM64 UMD `8DBF4919F0032CC96F09287B2BA6902C483DA405E93095833ED915B7B554AB79`，6,202,880 B
- 部署于 19:56:55，备份 `C:\dbygpu\bak_0557_20261221_195655\`（原 KMD `75C0322F…` + UMD `6DB22619…`）
- 重启后显示 1600×2560@120 正常

**KMD 侧**（纯新增 ~207 行）：
- `EgWaitScanAcquireAlloc` / `EgWaitScanReleaseAlloc`：escape 里在锁外、PASSIVE 用 `DxgkCbAcquireHandleData(DXGK_HANDLE_ALLOCATION)` 把 `w->handle` 解析为 `EG_ALLOCATION *`；解析失败回退旧 MSM 表路径（旧 x64/x86 UMD 仍可用）
- `EgAllocScanoutBusy`：只看该分配自身证据 —— ① `DirectFence` 未完成；② 已 DPIN 绑定（`DirectIova != 0`）且 `DirectSlot` 处于 active/prev/queued/superseded 保护；③ `DirectIova` 等于当前 VIG0/VIG1 `SRC0_ADDR`
  （初版曾把全局 `EgFlipPending/g_DfpHasJob/g_MdssDirectPending` 也算 busy，复核后去掉：DWM 每帧提交会让全局量常为 1，导致空闲 BO 每帧白等）
- `EgWaitScanoutAllocIdle`：1 ms 粒度轮询到空闲或超时（≤500 ms）；V2 填 result
- 计数器 `perf: wait_scan calls / alloc / waited / tmo`（`calls<<48|alloc<<32|waited<<16|tmo`）

**UMD 侧**：`a740_wait_scanout_idle` 改传 `res->base.hKMAllocation`（与 DPIN 的 km_alloc 同一命名空间）；`needs_scanout_wait` 改看 `hKMAllocation`。

部署后首次读数（19:58，开机约 1 分钟，无操作）：`calls=0x45(69) / alloc=0x30(48) / waited=0 / tmo=0`。有 21 次未解析成分配（来自仍为旧版的 x64/x86 UMD 传 gem_bo，或非分配句柄）→ 走旧回退，符合预期。**需要用户实际拖动/缩放 Edge 后看 `waited` 是否 >0、问题是否变化。**

## 0557 实测结果：等待一次都没触发（2026-12-21 20:00 用户测试后）

用户拖动/缩放 Edge 后读数（窗口 `0x2857`，7.53 s）：

```
perf: wait_scan calls / alloc / waited / tmo = 11c7 11c7 0000 0000
```

- calls=4551，alloc=4551（全部解析成我们的 allocation），**waited=0、tmo=0**
- 结论：`WAIT_SCANOUT_IDLE` 的 busy 判据（DirectFence / DirectSlot 保护 / DPU SRC0 地址）对 Edge 轮换的 back buffer **从不成立** → 这条修复在实机上没有被触发，用户反馈“问题依然存在没有任何缓解”与之一致。
- 说明 Edge 的 back buffer 并不是被 DPU 直接扫描的 BO（没有 `DirectIova` 绑定或已不在保护）——它们是给 **DWM 合成**读取的，冲突点在 DWM 读取/合成一侧，而不是 DPU 扫描。
- 6S Pro 对应逻辑还有另一半：`sharedWithDwm` 的 BO 要 `MsmWaitDwmComposeIdle()`（等 DWM 完成一次新的 flip、无更新的 DWM submit 在飞、并等 DWM ring0 fence，80–100 ms 上限；见 `ref/Adreno740-KMD/src/msm.c` L172–272、L4195–4430）。DBY 完全没有这套 DWM submit/flip 序号跟踪。

## 20:14 用户新观察（关键，改变方向）

- 关闭 Edge“使用图形加速”后：**闪得少了，延迟也小了一些**
- **其他软件也闪屏**
- **闪屏基本只出现在窗口的左侧**
- 慢动作录像：**闪的那一块变成半透明/不显示了**

解读：不只是 Edge 的 D3D11 路径，更像**系统合成/显示平面（DWM / MPO overlay）**层面；"半透明/不显示"= 该区域这一帧没画出来（alpha=0/旧内容缺失）或被带 alpha 的 overlay 盖掉。下一步优先：`HKLM\SOFTWARE\Microsoft\Windows\Dwm\OverlayTestMode=5`（关 MPO，需重启）做 A/B；若有效 → 查 KMD MPO3 层处理/alpha/clip/层序；同时连续截屏抓"半透明"帧。
完整交接见 `HANDOFF_EDGE_FLICKER_2026-12-21.md`。

---

## 0x0558 实测结果（21:15–21:16，37.08 s，用户操作；数据在 `E:\ai进程\live0558_211537\`）

**用户反馈：闪屏和延迟都有“极大的缓解”。** 与 0x0557 的 live1838 对比（活跃段）：

| 指标 | 0556+DPC 基线（live1838） | **0x0558（live0558）** |
|---|---|---|
| DWM MPO3 呈现 | 61–64/s（最高 78） | 中位 73/s（最高 **95.5/s**） |
| DWM present 间隔 p50 / ≤10ms 占比 | 15.73 ms / 9.6% | **11.53 ms / 43.4%** |
| 换帧间隔 p50 / 1-VSync 换帧占比 | 16.67 ms / 13.1% | **8.67 ms / 54.8%** |
| 呈现→换帧 p50 | 8.04 ms | **6.74 ms** |
| Edge Present 调用耗时 p50 | 0.72 ms | **0.27 ms** |
| `dfp mpo imm` 占比 | 7–9% | 7.7%（**没有跃升**） |
| `dfp tmo fence/latch` | 0 | 0 |
| `dwm_wait calls` / `dwm mark` / `wait_scan waited` | 0 / 0 / 0 | **0 / 0 / 0** |

- **改善来自 2.1**：`dFence` 只取 DWM 自己的 per-process `RenderSeq`，完成判断用 `g_DwmLastCompletedRenderSeq`（不再等全适配器 `RenderSeqCompleted`）；deferred worker 的 fence 等待同样只等 DWM 自己水位 → 仍是 deferred，但等待变短，DWM 呈现节拍从“2 VSync 一帧”变成大量“1 VSync 一帧”。
- **1.1/1.2 是死路径被再次证实**：`DxgkKrnl 184 Present` 的 flag 是 `RedirectedFlip`（692 次），但 `DxgkDdiPresent` 整个 boot 只被调 3 次（启动时）→ `EgPresent(RedirectedFlip)` 收不到 app 的 Present；`RedirectedActive` 永不置位，`EgWaitDwmComposeIdle` 永不执行。
- 其他：本次用户操作是混合（4–24 s DWM 40–96/s 而 Edge 仅 8–10/s；24–28 s Edge 46–65/s；29.40 s 有一次 7 create/6 destroy 的 resize 突发）；分页事件 429 次 fault/429 次 page-in（分散在各段，含拖动/缩放）；`_samples*.txt`/`_analysis*.txt` 有明细。
- 小疑点：日志注册的是 `compositor registered (dwm) pid=548`，而当前 DWM 是 1352（548 已退出）。seq 仍随 DWM 1352 增长 → 1352 已被标记，只是那条注册日志落在 1280 行 ring 之后被覆盖；下版可加 ring-safe 的 compositor pid 记录。

---

## 下一步（2026-12-21 21:35 更新）

0x0558 已让闪屏/延迟"极大缓解"。当前线上 0x0558（KMD `B8918993…` + UMD `8DBF4919…`）。**详细的待排查问题 Q1–Q9 与建议顺序见 `HANDOFF_0558_SYNC_2026-12-21.md` §6/§8**（同文在 `trial-0558-sync\`、`frame-lab\2026-12-21-edge\live0558\`、`E:\ai进程\live0558_211537\`）。要点：

1. **残留闪屏是否根治**：需用户确认。若仍有 → 把“交给 DWM”的标记从 KMD `EgPresent`（收不到）挪到 **UMD Present 路径**（`pfnPresentCb` 成功后发 escape 标记 allocation 已移交）→ 接上已写好的 `EgWaitDwmComposeIdle` + `WAIT_SCANOUT_IDLE`（1.1/1.2 才生效）。若已无 → 1.1/1.2 死代码可清理/标注。
2. **1.1/1.2 当前是死路径**（再次证实）：`DxgkKrnl 184 Present` 的 flag 是 `RedirectedFlip`（692 次）但 `DxgkDdiPresent` 整个 boot 只调 3 次；`dwm mark=0`、`dwm_wait calls=0`。
3. **残留 resize 延迟** → 2.2 分页：PageTable/PagingBuffer 迁 Segment 0、`ZeroInPteSupported`、compact 壳分配、Node1 Paging 快速通道（本次 37 s 内 429 fault / 429 page-in；29.4 s 一次 7 create/6 destroy）。
4. **Q3 2.1 的早放行风险**：`g_DwmLastCompletedRenderSeq` max 语义、多平面仍用全局 subFence、`DirectDwm` 依赖 `IsCompositor` 判定；可用回退 0557 的 A/B 验证因果。
5. **Q4**：`compositor registered (dwm)` 日志被 ring 覆盖（pid 548≠1352）；`g_ProcTable` 128 槽只增不减（`DestroyProcess` 无摘除计数）需关注。
6. **Q6**：`dfp mpo imm` 仍 ~8%，为何上不去可继续查。
7. **Q8**：live0558.cpu 缺失（采集脚本 `$cpu` 是字符串 .Add 失败）；以后补 CPU 采样。
8. 老的多平面 / 抓屏 / 归因问题（原“下一步”节）在需要时仍可用：`OverlayTestMode=5` A/B、播放视频页面抓多平面 MPO3、每 40 ms 截屏。

## 黑屏边界

12-20 黑屏事件是现代待机 / ScreenOffTimeout 唤醒链路，没有 TDR、BugCheck 或转储。不要把它和 Edge 缩放闪屏混为同一个故障。测试期间应关闭自动息屏，避免在比较驱动时混入待机状态转换。
