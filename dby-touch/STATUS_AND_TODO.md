# MatePad 11 (DBY-W09) 触控与 M-Pencil 2 代驱动进度与待办清单

更新日期：2026-12-13  
当前部署版本：**v28**

## 1. 硬件与编译环境

- **设备**：Huawei MatePad 11 2021（`DBY-W09`，SM8250 Kona，12 GB，SN `W3VBB21724204537`）
- **系统**：Windows 11 ARM64（`10.0.26300.9550`）
- **触控 IC**：Novatek `NT36523`（QUPv3 GENI SPI）
- **手写笔**：Huawei M-Pencil 2 代（`VID 0x12D1`，`PID 0x10A5`，MAC `70:61:ee:3a:d6:60`，华为私有 HPP 3.0 协议）
- **源码目录**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-touch\`
  - 内核驱动：`dby-touch.c`
  - 蓝牙伴侣：`dby-pen.cpp` -> `dby-pen.exe`（平板路径 `C:\dbydrv\dby-pen.exe`）
  - 原厂参考库：`vendor_fw\libafehalW2599Z1300.so`
- **驱动输出目录**：`D:\workbuddy\2026-11-25-22-04-11\native_build\dby_drivers_fix_20261212\dby-touch\`
- **编译与签名**：
  - MSVC ARM64：`D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64\{cl,link}.exe`
  - WDK：`C:\Program Files (x86)\Windows Kits\10`（`10.0.26100.0`，KMDF `1.31`，需包含 `km\crt` 及 `/DNTDDI_VERSION=0x0A000008 /D_WIN32_WINNT=0x0A00`）
  - 签名证书 SHA1：`235BD4CDD2173AF4109F7F944599755972F2E847`（`/s My`，`inf2cat /os:10_VB_ARM64 /uselocaltime`）
- **Recovery 推送硬性规则**：
  - 挂载 `/dev/block/by-name/Windows` 到 `/mnt/win`（`/system/bin/ntfs-3g -o rw`）；
  - 必须同步覆盖 `System32\drivers\dby-touch.sys` 及全部 7 个 `DriverStore\FileRepository\dby-touch.inf_arm64_*` 下的 `.sys` 和 `.cat` 并核对 MD5；
  - 推送脚本必须保存为纯 LF 的 `.sh` 文件执行，避免 PowerShell 引号转义问题；
  - 严禁刷入 `r66-pep.img` 或启用 `qcpep_8480`。

## 2. 已完成项（截至 v28）

### 当前产物 MD5
- `dby-touch.sys` (v28)：`D2292F6BEF765614FF5B04D77820C521`
- `dby-touch.cat` (v28)：`70AD7FC181FBADBD3FA72D25A1D18D9D`
- `dby-pen.exe` (v25+)：`DF23F185DCD65844AFF1ABBD9AD336A6`

### 核心能力与已验证修复
1. **触控、按键、背光基础能力**
   - `NT36523` 固件加载、动态基准校准、多点电容手指触控正常工作；
   - PM8150 音量键/电源键 SPMI 轮询正常；RT8555 背光控制与息屏静音正常。
2. **华为私有 HPP 3.0 协议完整打通**
   - `dby-pen.exe` 完成 BLE GATT（`fe41`/`fe42`）私有握手（`MBB_sup=0 tpParam=0 MBB_match2=0`）；
   - 解析 BLE HID `rid=0x58`（Stylus ID `0x05` + 初始双频）与 `rid=0x55`（实时双频 `8B/C3` + 4096 级压感）；
   - 内核侧完整实现原厂 SPI 序列：
     - `15 BB 00 00`（`thp_afe_force_exit_idle`，强制退出芯片 IDLE，解决不切射频帧问题）
     - `C2 BB 01 00`（`thp_afe_enable_hpp3_0`）
     - `CA 04 05 00`（`thp_afe_set_stylus_id(5)`）
     - `CA 00 <f1> <f2>`（`thp_afe_set_hpp3_0_detect_freq_immediately`）
     - `CA 05 <hi> <lo>`（`thp_afe_set_stylus_press`，仅在落笔/抬笔边沿同步，零刷屏）
   - 稳定锁定 `A5 5A 5A A5` 原生射频帧，硬件悬浮光标正常，零误触防掌触生效。
3. **精度、流畅度与退出恢复**
   - `NvtSolvePenRf`：分区域远场动态噪声基底 + 5-tap 质心 + 整数 Q14 S-curve 查表校正（`+0.050 * sin(2*pi*f)`，实测 34 帧斜线最大波浪误差由 `0.60 mm` 降至 `0.38 mm`）；
   - 零滞后自适应滤波：移除 RF 路径 3 点中值滤波，低速轻柔抑抖 `160/256`、正常书写 `256/256` 直出原始坐标；
   - 笔模式下手指 4 子帧（`sub=1..4`）改为 `fingerSubMask` 粘滞缓存，解决拖拽断触；
   - 自动退出笔模式双保险：内核 `DbyCtrlFileClose`（`EvtFileClose`）+ `dby-pen.cpp` `CtrlHandler` 退出发 `DrvSetPenState(0)`，直接点 `×` 关窗口自动退回正常手指模式；
   - 悬停自动唤醒（v27）：笔蓝牙 `rid=0x55` 活跃（`<1s`）、无手指触摸且芯片退出 `A5 5A 5A A5` 超过 `1.2s` 时静默唤醒（冷却 `1.5s`，80 ms 电容静音，不刷日志）；
   - **240 Hz 满血采集管线（v28）**：
     - 固件下载保持 9.6 MHz（`div=2`），进入采帧后自动提频至 **19.2 MHz（`div=1`）**，连续 3 帧校验失败自动回退 9.6 MHz；
     - 撤掉 `WdfTimer` 线程池调度，改用 `LOW_REALTIME_PRIORITY` 专用内核线程 + `EX_TIMER_HIGH_RESOLUTION`（笔模式 `0.5 ms`、手指触摸 `1.5 ms`、空闲 `6 ms`、息屏 `50 ms`）。

### 已踩坑与严禁复发项
- **严禁高频定时重发 `NvtSendPenStatus(1)` 且重置日志计数**（v23 曾导致 134 KB 同步写盘卡死 + `C2` 瞬间电容尖峰触发全屏疯狂乱点）；
- **SPI 帧长固定 `NVT_FRAME_LEN = 3203 (0xC83)`**，切勿改 3257（会破坏 `A5 5A 5A A5` 帧结构）；
- **无 GPU 驱动时的出墨慢是软渲染瓶颈**：v26 已实测悬停光标极低延迟，落笔出墨慢系 Microsoft 基本显示适配器 CPU 软渲染画布所致，勿误判为触控驱动延迟。

## 3. 待完成项（后续 GPU 驱动就绪后继续）

1. **手写笔体验收尾（需配合 GPU 硬件加速实测）**
   - [ ] 验证 v28 的 19.2 MHz SPI 是否稳定无回退、实际 `penFrames` 报点率是否拉满接近 240 Hz、以及悬停自动唤醒手感；
   - [ ] 解算 **Tilt X/Y 侧锋倾斜角**（目前 `SendPenReport` 里 `tiltX = 0, tiltY = 0`，可从 `A5 5A 5A A5` 射频矩阵峰形不对称度/双频相位推导）；
   - [ ] 在 GPU 硬件加速就绪后，微调 4096 级压感非线性曲线及是否需要轻度笔迹预测；
   - [ ] 完善笔身**双击切换橡皮擦**逻辑（解析 M-Pencil 双击 HID 报文并映射到橡皮擦/工具切换）。
2. **`dby-pen.exe` 后台服务化**
   - [ ] 将 `dby-pen.exe` 改造为开机自启的后台 Windows Service（可参考开源项目 `EGoTouchRev` 的服务架构），支持蓝牙断连自动重连、休眠唤醒自动恢复，彻底去掉命令行黑框。
3. **普通手指触控 240 Hz 评估（可选）**
   - [ ] 检查 `libafehalW2599Z1300.so` 是否存在普通手指 240 Hz 游戏高采样命令（目前普通手指已随 v28 1.5 ms 线程贴满原生 120 Hz）。
4. **整机待机省电与休眠**
   - [ ] 息屏时向 `NT36523` 下发休眠命令（`7A BB 00 00`）、亮屏下发唤醒命令（`7B BB 00 00`）并彻底暂停采帧；
   - [ ] 结合 `powercfg /sleepstudy` 排查耗电大户并测试 S4 休眠恢复。
