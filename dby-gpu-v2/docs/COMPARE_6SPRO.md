# GPU 对照：DBY-W09（Adreno 650）vs 小米平板 6S Pro `sheng`（Adreno 740）

> 2026-12-19 23:4x 整理。对照对象：
> - **我们**：`native_build\dby-gpu-v2\`（KMD `dbygpu.sys` 0x053E、`umd-dxvk`、`turnip-overlay`、`umd\out_d3d12`、`venus`）
> - **6S Pro 对照组**：`native_build\dby-gpu-v2\ref\Adreno740-*`（SharkyWoA-sheng 四件套，12-15 clone，HEAD 12-15）＋ `native_build\woa-windows-candidate\Platforms\Xiaomi\shengPkg`（sheng UEFI）
>
> DBY 的 KMD 沿用 elish 的 A650 底座。后续 GPU 优化以小米平板 6S Pro 的 SharkyWoA 驱动路线为主，参数或行为对不上时再查华为原厂源码和真机 DTS。
>
> **版本注（2026-12-21 18:00）**：本文的源码/计数对照基于 0x053E 时期（UMD `DF0B7795…`）。12-21 另一条线已推进到 **0x0555**（KMD 17:47:47，UMD 17:47:48，ARM64 `6DB22619…`、x64 `83A594EA…`、x86 `51BD483B…`，`LogEnable=1`）；相关数据见 `frame-lab/2026-12-20-pm/README.md` 与 `FRAMELAB_2026-12-20.md` §6。

---

## 1. 硬件对照

| 项 | **DBY-W09（华为 MatePad 11）** | **小米平板 6S Pro（sheng）** |
|---|---|---|
| SoC | SM8250 Kona（骁龙 865，2019） | SM8550（骁龙 8 Gen 2，2022） |
| GPU | **Adreno 650**（A650 rev2） | **Adreno 740**（A740） |
| `chip_id` | `0x06050002` | `0x43050a01` |
| GPU_ID | 650 | 740 |
| GMEM | **1 MiB** @ `0x00100000` | **3 MiB** @ `0x01000000` |
| 最高频 | **587 MHz** | **680 MHz** |
| Highest bank bit | 16 | 16 |
| UBWC | **3.0**（swizzle `0x6`、macrotile=1） | **4.0** |
| DPU | **DPU 6.0**（SM8250） | **DPU 9.0**（SM8550） |
| 屏幕 | 2560×1600 @ 120 Hz（KMD 同时操作 DSI0/1，NT36523） | 3048×2032 @ 120 Hz（Dual-DSI）＋ DP Alt-Mode 4K60 |
| GPU VA | `0x40000000..0x100000000`（3 GiB） | 39-bit GpuMmu，per-process VA 隔离（+WSL2 GPU） |

寄存器、时钟、DSI 和面板指令以 DBY 为准。当前驱动缺少某项能力，不能直接推断为硬件限制。

---

## 2. 软件栈对照

| 层 | 我们（dby-gpu-v2） | 6S Pro 参考（Adreno740-*） |
|---|---|---|
| KMD | `dbygpu.sys` **0x053E**（210,832 B，WDDM 2.7） | `Adreno740.sys`（WDDM 2.7） |
| KMD 代码 | `dbygpu.c` 347 KB（单文件）＋ `dpu6_mpo.c` 24 KB ＋ `a650_preempt.c` 14 KB ＋ `hw_a650/*`（GMU/CP/SMMU/CP 共 ~200 KB） | `ddi.c` 117 KB、`disp.c` 425 KB、`disp_mpo.c` 54 KB、`msm.c` 224 KB、`hw.c` 268 KB、`dp.c` 91 KB、`dp_hw_core.c` 100 KB、`a740_sched.c` 37 KB、`eng.c` 35 KB、`disp_rotate.h` |
| DDI 数 | **90**（比 740 多 overlay 5 个 + ETW/ACPI 等；少 `SetPalette`） | 84 |
| Vulkan (Turnip) | **Mesa 26.2.7**，Vulkan **1.3.354**，165 扩展 | **Mesa 27.0**，Vulkan **1.4** |
| OpenGL | Zink → Turnip（`dby_ogl*.dll`） | Zink ＋ **native Freedreno WGL ICD** |
| D3D11 UMD | DXVK-based（ARM64 / x64 / x86），UBWC 3.0 | DXVK-based（ARM64X / x86），**UBWC 4.0 shared surfaces** |
| D3D12 UMD | vkd3d UMD（12-18 编译，**实机未验**） | vkd3d-proton + dxil-spirv，UBWC 4.0 interop |
| 视频硬解 | `dbyvenus.sys`（Venus）＋ D3D11VA bridge | `QcomIris` DMA-BUF 内核互操作 ＋ async D3D11VA（H.264/HEVC/VP9/AV1） |
| DP Alt-Mode | 无（没有 dp.c） | 有（dp.c + dp_hw_core.c，4K60） |
| UMD 构建源 | `umd-dxvk/`（apply_dxvk_adreno650.py 等）；Turnip 走 `turnip-overlay/apply_dby_turnip.py` | 同名 apply 脚本：`apply_turnip_27.py`(268KB)、`apply_turnip_wgl.py`、`apply_d3d11_1_video.py` 等 |

---

## 3. KMD 功能对照

| 特性 | 我们 | 6S Pro |
|---|---|---|
| WDDM 2.7 / VidMm BO 驻留、lazy alloc、eviction | ✔（`msm_bo_sync.c`） | ✔ |
| 4-ring 硬件抢占 | ✔ `a650_preempt.c`（4 ring，CP_PREEMPT） | ✔ `a740_sched.c` |
| SMMU 隔离 | **per-process** TTBR0 slot 池（32 槽、ASID 轮转、per-process TLB gen） | **per-device** SMMU TTBR0 隔离（+WSL2 GPU） |
| GMU HFI DVFS | 305–587 MHz（6 个非零档，当前策略选 305、490、587） | 独立线程处理唤醒升频 |
| DPU 零拷贝 scanout | ✔ DPU 6.0（MDP / CB7 / 双缓冲 flip） | ✔ DPU 9.0 |
| MPO3 | **1–3 plane**（`dpu6_mpo.c`） | **4-plane** |
| DFPS 刷新切换 | 已见启动时 60 → 120 Hz（`EgIntfTryPanel120Hz`），未验证运行时双向切换 | 60/120/144 |
| 缩放 | QSEED3L（DPU6 VIG） | QSEED4 |
| 旋转 | ✔（DWM 预旋转 + ROTATE270，见 `R1..R8` 注释） | ✔ |
| DP Alt-Mode | ✘ | ✔ 4K60 |
| DMA-BUF 视频互操作 | 自建 `dbyvenus.sys`（\\.\QcomIris 同类角色） | QcomIris |

> 我们已对齐 6S Pro 的点（源码注释）：`FlipImmediateMmIo=1`（0x0532）、`DirectFlip=1`（0x0533）、GIRQ/CP CACHE_FLUSH_TS（0x0538）、1.5 GiB UMA aperture（0x053D）、MPO3（0x0527/0x0531/0x0532/0x0533）、preemption、per-process SMMU（0x0522/0x0525/0x053C）。

---

## 4. 0x053D 历史计数器复核（12-20 更正）

`native_build\logs\kmd_20261219_b.log` 第 1900–2043 行。`EgLogWrite` 按十六进制输出，末窗 `0x7531` = 30,001 ms。该窗口没有同步记录拖动、缩放或 MotionMark 的起止时刻。

| 指标 | 值 | 解读 |
|---|---|---|
| GPU 时钟 | **587 MHz** | 已经跑在最高频 |
| GPU busy | **12.2%**（CP 12.2%、VBIF 11.4%、UCHE 10.7%） | GPU 很闲 |
| dxgkrnl in-flight | 20% | — |
| 队列等待 | **0.1%** | 队列基本不堵 |
| batches | 1914 个 / 30.001 s（63.8/s） | 批次数与屏幕帧数分别统计 |
| batch wall 平均 / 最大 | 2.612 ms / 16.185 ms | 120 Hz 单帧预算 8.33 ms，不能用批次耗时直接推算掉帧 |
| submits / preempts | 1914 / 47 | — |
| VSync / flips | 3599 / 1340 | 同步通知约 119.96 Hz，窗口内含静止时间，不能代表拖动帧率 |
| DFLP 成功 / 失败 | 累计 2844 / 0 | 前窗累计 1504，本窗增加 1340 |
| SMMU hw-switch / cpu-drain | 547 / 0 | 硬件切换 OK |
| SMMU slot hits / misses | 489 / 58 | — |
| 硬件 IRQ 计数 | 0（`hw irq has/armed/count = 0`） | 没在用 GIRQ 中断 |
| DPU6 MPO（single/multi/restores） | 0 / 0 / 0 | 未观察到多平面硬件合成 |
| MPO check / present | 0 / 3866（累计） | Present 回调本窗增加 1340，与 DFLP 增量一致。不能以 check 为零推断完全未经过 MPO 接口 |
| a650 preempt hw-switches / timeouts | 1 / 0 | — |

平均利用率不能定位首帧尖峰。旧日志中一次硬件周期读数 `0x14588` 对应 8.3336 ms。12-20 实机 KMD 0x053E、ARM64 UMD `DF0B7795…`，系统报 120 Hz，短时 ETW 未取得有效同步样本。MotionMark 1.3.2 的 `@90fps` 是启动时依据 300 次 rAF 回调选出的目标档，487.23 ±15.88% 仅作 medium 同档基线。[计分源码](https://browserbench.org/MotionMark1.3.2/resources/runner/motionmark.js)

---

## 5. 可优化方向（从对照得出，按建议优先级）

> 2026-12-20 新增实测见 `FRAMELAB_2026-12-20.md`：共享纹理创建 ~1.3 ms 的瓶颈在 Turnip `vkAllocateMemory`（0.64 ms）；三架构微基准稳态都远低于 8.33 ms。最可疑的差异是 **MPO 呈现同步深度**：6S Pro 用 `a740_dxgi_mpo_compute_run_ahead` + KMD `MsmPresentFence` 扫描等待；DBY 三个 MPO 入口都是 `sync_gpu_paced(0)` 且单平面还会再等一次。待解锁后测滚动时间线验证。

1. **先测单平面呈现的重复等待**
   - 6S Pro 的 `ref/Adreno740-D3D11-DXVK/a740_dxgi.c` 第 1324、1401、1456 行按交换链计算提前提交深度。DBY 的 `umd-dxvk/a740_dxgi.c` 第 2218、2301、2362 行等待当前帧，随后进入第 739 行直接翻页时可能再次等待。成功时第 750 行返回，跳过第 856 行性能日志。
   - 6S Pro `ref/Adreno740-KMD/src/disp.c` 第 4533–4567 行在等待渲染完成前释放扫描锁，等待结束后重新检查当前帧。DBY 在 KMD 有同等保护之前应保留直接翻页前的完成检查。
   - `trial-drag-1220` 仅在单平面、已同步、已初始化且已映射的直接翻页分支复用外层等待。保留首次映射、普通 Present、多平面、旋转拷贝和 KMD 锁存保护。未上机，无性能收益结论。
   - 缩放先对照 `ref/Adreno740-D3D11-DXVK/a740_resource.c` 第 1209–1280 行的延迟回收和同步兜底。DBY 额外持有外部映射 token，延迟释放前需证明资源、映射、驻留引用能一起存活至最后一次 GPU 访问完成。
2. **将空闲拖动和连续缩放分开测**
   - 原厂 `trial-drag-1220/kona/adreno.c` 第 410–485 行在触摸时按电源状态预唤醒，默认延时 100 ms。DBY `kmd/hw_a650/gmu_hfi.c` 第 601–698 行在提交时通知调频线程，空闲 1.5 s、4 s 分级降频。比较静置 5 秒后的起拖与立即再拖，记录前 10 帧及频率变化。蓝牙鼠标需单测。
   - 现版 `umd-dxvk/a740_resource.c` 第 1078–1185 行重新尝试 ESTD 零拷贝，成功跳过 CPU 复制，但第 1612、1662–1665 行在正常设备上同步回收带 token 的资源。回退分支第 1435–1499 行按行比较并上传。分别测命中率与释放延迟，保留页表和扫描输出保护，避免重现旧版 SMMU 缺页。原厂 `kona/msm_atomic.c` 第 522–560 行等待渲染完成后提交，等显示提交完成后清理旧平面。
   - 小米 `ref/Adreno740-KMD/src/hw.c` 第 5115–5162 行按空闲间隔和当前档位异步申请短时升频。DBY `kmd/wddm/dbygpu.c` 第 3846–3849 行已在有 IB 的提交中唤醒调频线程。先测空闲后的第一批提交，避免直接延长满频时间。
   - 固定方向、缩放、窗口类型与电源模式，对照首帧、P95、超过 12.5 ms 的间隔占比，以及闪屏、花屏、菜单缺失和显示重置。
3. **Turnip 26.2.7 → Mesa 27.0 / Vulkan 1.4**
   - 6S Pro 的 `apply_turnip_27.py`（268 KB）可直接参照，把 DBY 的 `turnip-overlay/apply_dby_turnip.py` 升上去（Vulkan 1.4 + A6xx 新优化）。
4. **DPU6 能用满的**：QSEED3L scaling（目前 VidPN 只 identity？）、DFPS 60↔120（`EgIntfTryPanel120Hz` 已有代码，确认是否启用）。
5. **视频**：对照 6S Pro 的 async D3D11VA→QcomIris（H.264/HEVC/VP9/AV1），核对我们 `dbyvenus.sys` 的 codec 覆盖/性能。
6. **OpenGL**：6S Pro 还有 native Freedreno WGL ICD；我们只有 Zink → 若需要 GL 性能可评估。
7. **per-device SMMU / WSL2 GPU**：6S Pro 的卖点之一；我们现在是 per-process slot 池，若以后要 WSL2 GPU 可参考。

> 先独立验证呈现同步、资源回收、空闲唤醒，再评估 Mesa 版本迁移。移植新版本不保证 Vulkan 1.4 能力或性能提升。
