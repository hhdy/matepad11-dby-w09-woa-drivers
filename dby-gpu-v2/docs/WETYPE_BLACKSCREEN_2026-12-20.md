# 微信输入法滚动卡顿 & 2026-12-20 18:25 黑屏纪实

> 原始数据归档：`frame-lab/2026-12-20-pm/`（`we01–we05.*`、`we3-*.png`、`wescr.cpp`、`enumwin*.ps1`、`active-wddm.cc` 等；索引见该目录 `README.md`）。
> 测试时驱动：KMD 0x053E + ARM64 UMD `DF0B7795…`。12-21 另一条线已推进到 0x0555。

## A. 微信输入法（WeType 3.0.4.27）滚动卡顿排查

### 已确认事实

- `wetype_update.exe`（设置窗口，PID 5116）为 **x64** 进程（加载 `xtajit64se.dll`，Prism 转译），窗口类 `wetype.flutter.setting`，标题“设置”，rect 303,120–1159,794（1600×2560@175% 时的逻辑坐标）。同进程还有一个 `语音输入` 窗口（0,0–450,280）。
- 设置程序加载：`flutter_windows.dll`、`d3d11.dll`、`dx2d1.dll`、`d3d9.dll`、`OPENGL32.dll`、`dcomp.dll`、`webview_windows_plugin.dll`、`WebView2Loader.dll`、**`Microsoft.Internal.WarpPal.dll`**。
- **未加载** `dby_d3d11umd_x64.dll` / `vulkan_freedreno_x64.dll`。我们的 x64 探针能正常加载这两个 DLL，说明不是注册或加载机制坏了。
- 同机存在 msedgewebview2 进程（gpu-process 7284 **加载了 dby_d3d11umd.dll + vulkan_freedreno.dll**，ARM64 原生）→ WebView2 的 GPU 路径是走我们驱动的。但滚动设置页时 **WebView2 全部进程 0 CPU 增量**，实际没用它。
- 用户实际滚动 12 秒期间的 ETW（`we05.etl`，providers：DxgKrnl/DXGI/Dwm-Core/DirectComposition）：
  - `wetype_update` 自身 **CPU +15,469 ms / 12 s ≈ 1.29 核**（主线程 tid 10184 累计 67.6 s，次线程 4380 11.8 s、10160 7.9 s、10124 2.4 s）
  - `dwm` CPU +6,219 ms ≈ 0.52 核
  - msedgewebview2 全部 0 ms；wetype_renderer 0 ms
  - ETW 事件里 **没有一条属于 wetype_update 的 DXGI Present 或 DxgKrnl 提交**；只有 DWM 的 DirectComposition / DxgKrnl 事件。
- 另：`wetype_renderer.exe`（候选窗，x64）加载 `d2d1.dll + d3d11.dll + D3D10Warp.dll`，未见 dby UMD → 候选窗走 D2D/WARP 软件栈。
- 无滚轮测试时（我们发的 142 个 wheel 事件确实投递到“设置”窗口且在前台）截图前后完全相同 → “输入”页不可滚；用户实际滚动的是别的页面。

### 结论

**微信输入法设置页的滚动卡顿不是我们的 GPU 驱动造成的**：该页面是 x64 Prism 下的 Flutter 自绘 UI，滚动时几乎全部靠 wetype_update 自己的 CPU 线程（1.3 核）软件渲染，完全不经过我们的 D3D11 驱动提交。DWM 只是照常合成。候选窗还用了 D2D/WARP 软件渲染。

因此 GPU 驱动侧能做的有限；可能的方向：
1. 应用侧/输入法设置（若有硬件加速开关）或改用 ARM64 版微信输入法；
2. 减小窗口尺寸/降低显示缩放，可降低 CPU 光栅化像素量；
3. 若后续要帮它走 GPU：需要应用自身在 x64 下创建 D3D11 设备（目前没尝试加载我们的 x64 UMD），不是驱动能单方面切换的。
4. 若要在驱动侧做「对 x64 应用更友好」的优化，可对比 Prism 下 D3D11 设备创建（此前 x64 83–90 ms vs ARM64 39–47 ms，约 2 倍），但对 Flutter 纯 CPU 自绘无效。

## B. 2026-12-20 18:25 黑屏（背光亮→按电源后全黑→无法唤醒→强制重启）

### 现场与日志

- 用户描述：突然黑屏但**背光仍亮**；按电源键后**背光也灭**；再按不亮；只能强制重启。
- 重启后：系统于 **18:26:43** 重新启动（LastBootUpTime），DWM/explorer 换 PID；显卡状态 OK，驱动哈希仍为 0x053E KMD + DF0B UMD，无变化。
- **无** `C:\Windows\Minidump`、**无** `MEMORY.DMP`、**无** `LiveKernelReports` 转储；无 4101/TDR、无 1001 BugCheck、无 Kernel-Power 41；KMD 日志（LogEnable 默认 0）也没有文件。
- 系统事件（System/Kernel-Power，时间线）：
  - 18:17:58 进入睡眠（原因 Battery）→ 18:17:59 恢复 → 18:18:04 Resume from Hibernate → 18:19:31 SessionUnlock（解锁）
  - 18:19:31 进入现代待机（Idle Timeout）
  - **18:25:29 退出新型待机（Input Keyboard）**
  - **18:25:31 ScreenOffTimeout → Sleep Button → 进入新型待机**
  - 18:26:43 新 boot（即强制重启后的启动）
- `powercfg /query`：VIDEOIDLE 当前 AC/DC 值 0x708 = 1800 秒（30 分钟）。18:25:29 刚唤醒 2 秒后就 ScreenOffTimeout，说明这一轮是“刚唤醒即再次息屏/按电源键”。

### 判断

- 不是蓝屏/驱动 TDR（没有任何转储和 TDR 事件）。
- 现象（有背光无画面）符合「Windows 息屏/待机时只黑掉了画面，但背光控制和面板休眠没跟上」的形态；而按键后再也点不亮符合「现代待机进入后无法正常唤醒（黑屏）」。事件日志顺序也对得上：先退出待机→2 秒后 ScreenOffTimeout+Sleep Button→进入待机→之后没有恢复事件，只有重启。
- 代码线索：KMD `EgSetVidPnSourceVisibility` 只记 `a->Visible` 标志（L5141–5151）；`EgSetPowerState` 只置 `PowerSuspended` 并暂停 DCVS/IRQ（L5647–5673）；没有面板 OFF/ON、背光关闭动作（背光由独立的触摸/亮度逻辑 `dby-brightness.ps1` 控制）。`EgDisplayCopy` 在 `Visible==0` 时直接返回（L4329）。缺少「息屏时关背光/让面板 sleep」及「唤醒时重新点屏/DPU 重置」的完整处理，是很可能的原因。
- 目前还没有决定性证据（无 KMD 日志）。要定位下一步：临时开 `HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters\LogEnable=1`（0x053E 支持），复现一次息屏/唤醒（可用电源菜单“睡眠/关闭屏幕”或等待自动息屏）后取 `C:\Windows\dby-gpu-kmd*.log`，看是否走到 SetVidPnSourceVisibility(0)/SetPowerState(D3)、唤醒后 D0 时显示线程/DPU 状态如何。

### 立即规避建议

- 测试期间先把“屏幕关闭”设为“从不”/避免自动进入现代待机，或直接用「重启」代替睡眠唤醒；避免在锁屏/待机状态下继续长时间测试。
- 下次出现黑屏时：先别连按电源；先看是否还能通过 SSH 连上（能连说明系统还活着），尝试记录 `Get-PnpDevice -Class Display` 状态和 `dby-gpu-kmd` 日志（需先开 LogEnable）。
