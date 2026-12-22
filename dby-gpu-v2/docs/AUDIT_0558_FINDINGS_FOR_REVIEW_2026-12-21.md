# 0x0558 审计复核：给另一个 AI 的发现清单（请判断 0x0559 方案要不要改）

> 2026-12-21 22:00（Asia/Shanghai）。基于对 `live0558` / `kmd_after.log` / `live1838` 的复算，以及在平板上的只读核查（21:47–21:55）。
> 背景：另一个 AI 读了 `HANDOFF_0558_SYNC_2026-12-21.md` 等后给出"3 个更深层根因 + 0x0559 分阶段方案（A 诊断 / B HwPreempt+DWM 高优 ring / C UMD Escape / D 2.2+1.3）"。
> 下面是复核后的新事实与更正（详见 `HANDOFF_0558_SYNC_2026-12-21.md` 文首"⚠️ 21:50 复核更正"）。

## 发现 1（最关键的新事实）：`live0558` 抓取时 Edge 的 GPU 进程是 **WARP 软件渲染**，没加载我们的 UMD

- msedge GPU 进程 **PID 9604**（21:10:02 启动，21:15–21:16 抓取期间未变）模块：`D3D10Warp.dll`、`Microsoft.Internal.WarpPal.dll`、`d3d11.dll`、`D3DCompiler_47.dll`、`dcomp.dll`、`dxcore.dll`、`dxgi.dll`；**没有 `dby_d3d11umd.dll`、没有 `vulkan_freedreno.dll`**。
- 命令行：`--type=gpu-process ... --use-gl=angle --use-angle=d3d11-warp-webgl ... --gpu-recent-crash-count=0 ...`。
- 其余 14 个 msedge 进程也都不加载 dby/vulkan。
- 对照：`dwm.exe`(1352)、`explorer.exe`(5640) 都加载 `dby_d3d11umd.dll` + `vulkan_freedreno.dll`。
- Edge `Local State`：`hardware_acceleration_mode:{"enabled":true}`、`hardware_acceleration_mode_previous:false`；Edge 主进程 PID 9372 仍是 21:10:01 启动的 → 设置现在是"开"，但该 Edge 进程仍是 WARP（若设置是之后改的，需完全退出 Edge 再开才生效）。

## 发现 2：基线 `live1838`（18:38）时 Edge 是跑在真 GPU 上的

- msedge 10020 有 GPU 渲染 ctx `0x…2B95AA00`：`RENDER_COMMAND_BUFFER`/`SIGNAL` 各 2192、DMA 包 2191（p50 3.84 ms），另有 present 用的 SOFTWARE ctx（1265）。
- 旧 KMD 日志（`E:\ai进程\dby-gpu-kmd.log`，18:38–18:39）`perf: submits/completed/preempts` 的 `preempts` = **1004/998/1028/1038/1073/1227/1633** 每 30 s。
- 0558 日志 `preempts` = **0/0/0/0/0/1**。
- ⇒ 18:38 → 21:15 之间 Edge 从"走我们的 UMD 上 GPU"变成 WARP（多半是 20:14 关闭图形加速后 Edge 21:10 重启的结果/GPU 回退）。**两个抓取不是同一后端**：DWM 61→95/s、1-VSync 换帧 13%→55% 等对比被污染；"0557 无改善 → 0558 极大缓解"也可能混入这个变化。

## 发现 3：所以"`g_DwmSubmitSeq` ≈ 全系统 submits（97–99%）"不是 bug，是误读

- 窗口对账（30 s）：`submits` 窗口值 **1003 / 2402 / 2367 / 2862**；`dwm submit` **973 / 2369 / 2324 / 2829**；差 **30 / 33 / 43 / 33** ≈ **explorer 的 ~1.1/s 真实 GPU 提交**（explorer 加载我们 UMD，ETW 41 包/37 s ≈ 33/30 s）。
- ETW [15–37 s]：DWM 包 ~91/s、explorer ~1.2/s、msedge 22/s。30 s 折算 DWM≈2740 + explorer≈35 ≈ `submits` 2862；**若 msedge 633 包进过 `EgQueueSubmit`，submits 应≈3550 而不是 2862**。
- `g_DwmLastRenderSeq` 是**全局** `RenderSeqSubmitted` 值；它 delta == `submits` delta 是定义恒等（只要窗口最后一次提交是 DWM 的），不是错配证据。
- ⇒ 无 `IsCompositor` 错配；msedge 的 633 "DMA 包/命令缓冲"是 dxgkrnl 的 WARP/软件路径流量，从未进 `EgQueueSubmit`。`g_NonDwmGpuSubmits` 等诊断计数可加，但预期只随 explorer 涨（Edge 在 WARP 期间）。

## 发现 4："Edge 高刷 → DWM 被硬队列/FIFO 堵回 64 fps → 要开 HwPreemptEnable / DWM 高优 ring"不成立/无证据

- Edge 在 WARP 下**没有 GPU 提交**；GPU 上只有 DWM（+explorer ~1/s）；`preempts` 从 ~1000–1600/30 s 掉到 0–1 是"Edge 离开 GPU 队列"的旁证。
- Edge 74.5 presents/s 时 DWM ~64/s，更像 DWM 跟源帧节拍合成（基线 Edge 60.7/s → DWM 61–64/s 同理）和/或 WARP 吃 CPU（本次 CPU 采样缺失）。
- ⇒ 建议**暂缓阶段 B**（`HwPreemptEnable=1` / DWM 高优 ring）：当前没有 GPU 竞争对象，白担稳定性风险。

## 发现 5：阶段 C（UMD 加 `needs_scanout_wait` / `MARK_REDIRECTED` escape）对当前 Edge 无效

- Edge 不加载我们的 UMD → 不走 `a740_dxgi.c`，不会发 `WAIT_SCANOUT_IDLE`，也不会有我们的 allocation 去 Escape/等待。
- 前提是先让 Edge 真正用上我们的 UMD（硬件加速）；"1.1/1.2 死路径"结论本身成立（`wait_scan` 调用者=DWM，`DdiPresent` 整个 boot 仅 3 次）。

## 发现 6：2.2 / 1.3 仍未做（成立）；但 429 次 page-in 的归属未证实

- `DxgkKrnl 71/73` 事件的 PID 都是 4（system），**无法从 ETW 归属到进程**；"429 page-in 是 resize 造成"目前只是合理推断。

## 发现 7（小）：另一个 AI 的 `_audit_0558.py` 有 bug，跑出来是空/错

- `eid = int(r[11])` 读的是 Processor Number（应为 `r[2]`）；179 行只有 22 列，被 `if len(r)<23: continue` 全过滤；175/177 配对字段应为 175:`(r[19],r[22],r[23])`、177:`(r[19],r[21],r[22])`。
- 已写修正版 `frame-lab\2026-12-21-edge\live0558\_audit_0558_verify.py`，输出 `_audit_0558_out.txt`。

## 请对方回答的问题

1. 是否同意**先做"同后端 A/B"**（让 Edge 回到 GPU：完全退出重启 Edge、确认新 GPU 进程加载 `dby_d3d11umd.dll`；再在 Edge-on-GPU 下对比 0557 vs 0558、配 CPU 采样）再决定 0x0559 做什么？
2. 阶段 B（HwPreemptEnable / DWM 高优 ring）是否暂缓/撤销？
3. 阶段 C 是否改为先查清"Edge 为什么用 WARP、如何让 Edge 用上 dby UMD"（`edge://gpu`、`--enable-logging --v=1`）？
4. 阶段 A 诊断清单是否按"Edge-WARP 现状"调整预期（`g_NonDwmGpuSubmits` 只会随 explorer 涨）？
5. 0x0559 还要不要带 2.2 / 1.3？
