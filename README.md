# 华为 MatePad 11 2021（DBY-W09 / SM8250）Windows on ARM 驱动合集

本仓库收录华为 MatePad 11 2021（`DBY-W09`，高通骁龙 865 / SM8250 Kona，Adreno 650，12 GB RAM，`NT36523` 2560×1600 @ 120 Hz）运行 **Windows 11 ARM64** 所需的全部当前版本驱动源码、ACPI 定义与可安装驱动包。

配套 UEFI 镜像与补丁脚本请见：[hhdy/matepad11-dby-w09-uefi](https://github.com/hhdy/matepad11-dby-w09-uefi)。

安装步骤参考（AI 代写，仅供参考）：[INSTALL.md](INSTALL.md)。

## 目录结构

| 目录 | 说明 |
| :--- | :--- |
| `dby-gpu-v2/` | Adreno 650 GPU v2 栈：WDDM KMD（`dbygpu.sys`）、Venus 硬件视频解码（`dbyvenus.sys`）、Turnip Vulkan 覆盖层、DXVK D3D11/D3D11VA UMD 桥接层、脚本与文档 |
| `dby-audio/` | SmartPA TFA9874 / ADSP 音频驱动（`dby-audio.sys`）及 ACPI 表 |
| `dby-touch/` | NT36523 触摸屏与手写笔驱动（`dby-touch.sys`、`dby-pen.cpp`）及 ACPI 表 |
| `dby-sensors/` | SLPI / FastRPC / QMI HID 传感器驱动（`dby-sensors.sys`）及 ACPI 表 |
| `dby-bt/` | 蓝牙驱动（`dby-bt.sys`）及 ACPI 表 |
| `dby-wifi/` | Wi-Fi ACPI 定义与安装脚本 |
| `dby-wifibus/` | Wi-Fi 总线驱动（`dby-wifibus.sys`）及 ACPI 表 |
| `dby-batt/` | 电池 ACPI 定义与脚本 |
| `dby-pep/` | 高通 PEP（Power Engine Plug-in）ACPI 定义与脚本 |
| `dby-chg/` | 充电驱动源码 |
| `dby-otg/` | USB OTG 驱动源码 |
| `dby-blflt/` | 背光过滤驱动源码 |
| `dby-pcie/` | PCIe 驱动包与安装脚本 |
| `packages/` | 预编译小体积驱动包（`.sys` / `.inf` / `.cat`）及 GPU 安装/回滚脚本、`icd` JSON |

## 当前状态（2026-12-22）

- 仓库内 `dby-gpu-v2/` 源码与 `packages/dby-gpu-v2/` 已对齐到 **0x055I**（`build = 562`，2026-12-22 实机在线版本）：
  - `dbygpu.sys` 329,616 字节，SHA256 `AE64A95A801E66E5920BB1EDFF836CA501ED602BD8A23665DF784899B5B3AA0B`
  - `dbyvenus.sys` 48,528 字节，SHA256 `51B0816E4784FF024761540C08754D2D34FD14738D0BA96613B6D20CB929A306`
  - D3D11 UMD（`umd-dxvk/` 源码）：ARM64 `DB9C15C5…` / x64 `E1D84057…` / x86 `5181C36B…`
- 正在排查的问题：Edge / 其他窗口拖动时左侧局部半透明闪屏；调整窗口大小时的延迟不跟手。
  - `0x055D2`（DWM 自身 present 全同步）可**消除闪屏**，但 DWM 节拍从 ~73/s 掉到 ~58/s（拖动略掉帧）。
  - `0x055I` 为最新试验版：消除了超时死锁指标（`dwm_wait tmo` → 0），但闪屏/左侧半透明与拖拽/缩放延迟体感仍在。
- 完整时间线、实测数据与待排查问题见 `dby-gpu-v2/docs/`（重点：`EDGE_DRAG_RESIZE_2026-12-21.md`、`DATA_REPORT_0558_055C_2026-12-21.md`、`DATA_REPORT_055D_055D2_2026-12-22.md`、`REPORT_055H_2026-12-22.md`、`REPORT_055I_2026-12-22.md`）。

## 预编译发布包（Releases）

为保持 Git 仓库轻量，完整预编译驱动包统一发布在 **[Releases](https://github.com/hhdy/matepad11-dby-w09-woa-drivers/releases)**：

- `dby-gpu-v2-full-20261217.zip`：`dbygpu.sys`（`180,624` 字节，`2026-12-17`）、`dbyvenus.sys`（`40,336` 字节）及 ARM64 / x64 / x86 Turnip Vulkan、Zink OpenGL、DXVK D3D11/D3D11VA DLL 与安装脚本。
  - 注：仓库内 `packages/dby-gpu-v2/` 与 `dby-gpu-v2/` 源码已更新到 **0x055I**（见上「当前状态」）；该 Release 压缩包为 2026-12-17 的旧版。
  - **注意**：压缩包内（及 `packages/dby-gpu-v2/base_elishrgpu/`）已附带 `elishrgpu` 基础显示驱动包（`elishrgpu.inf` / `.cat` / `.sys`）。**MatePad 11（DBY-W09）目前也需要先安装该基础包**再运行 `install_dby_gpu.ps1`，等后续整个 GPU 驱动重新合并为一版后会删掉该依赖。
- `dby-peripheral-drivers-v29-20261217.zip`：`dby-audio`、`dby-bt`、`dby-sensors`、`dby-touch`、`dby-wifibus` 的 `.sys` / `.inf` / `.cat` 安装包。
- `dby-usb-platform-drivers-20261219.zip`（对应仓库内 `packages/pe-usb-drivers/`）：USB / Type-C / OTG / xHCI Filter / URS Ext 及 SM8250 Kona 平台基础驱动（`01_SCM`..`16_ResetProtection`、`inbox`、`otg`、`pep`、`urs-ext`、`xhci-filter` 与测试签名公钥证书）。

## 参考仓库与致谢

本项目在开发与移植过程中参考了以下开源项目与资料：

### SM8250 / 小米平板 5 Pro（elish）WoA 参考系
- [`lgs3137/windows_oem_xiaomi_elish`](https://github.com/lgs3137/windows_oem_xiaomi_elish) — 本项目自签驱动的主要参考来源（`elish-*` WDK ARM64 驱动架构、触摸/Wi-Fi/蓝牙/PEP 思路）
- [`WOA-Project/windows_silicon_qcom_kona`](https://github.com/WOA-Project/windows_silicon_qcom_kona) — 高通 Kona（SM8250）Windows BSP 参考
- [`nishant713/woa-pipa-v2`](https://github.com/nishant713/woa-pipa-v2) — QualcommPEP（`qcpep.sys`）上游源码参考
- [`Project-Aloha/mu_aloha_platforms`](https://github.com/Project-Aloha/mu_aloha_platforms) — elish UEFI 平台定义
- [`scx110a/xiaomi-elish-driver-pack`](https://github.com/scx110a/xiaomi-elish-driver-pack) — elish 驱动打包参考
- [`erdilS/Port-Windows-11-Xiaomi-Pad-5`](https://github.com/erdilS/Port-Windows-11-Xiaomi-Pad-5) — 安装流程与踩坑参考

### GPU / D3D11 / Vulkan / DXVK

**实现路径（`dby-gpu-v2`）：**
- **D3D11**：`D3D11 → DXVK (dby_d3d11umd) → Vulkan (Turnip) → KMD (dbygpu.sys) → Adreno 650`
- **Vulkan**：`Vulkan → Turnip (vulkan_freedreno) → KMD (dbygpu.sys) → Adreno 650`
- **OpenGL**：`OpenGL 4.6 → Zink (dby_ogl) → Vulkan (Turnip) → KMD (dbygpu.sys) → Adreno 650`
- **视频硬解**：`D3D11VA → dby_d3d11umd → \\.\QcomIris → Venus (dbyvenus.sys) → SM8250 Venus`
- **显示输出**：`DWM / DXGI → a740_dxgi（异步三缓冲 Flip）→ KMD (dbygpu.sys) → apps_smmu CB7 零拷贝 → MDSS / NT36523 (120 Hz)`

- [`sjkxciuciu/WOA-AT-ELISH`](https://github.com/sjkxciuciu/WOA-AT-ELISH) — GPU 驱动移植参考
- **Adreno740-KMD / Adreno740-UMD-Mesa / Adreno740-D3D11-DXVK** — `dby-gpu-v2` KMD、Turnip/Mesa UMD 与 D3D11 桥接层参考框架
- [`doitsujin/dxvk`](https://github.com/doitsujin/dxvk)、[`anonymix007/dxvk`](https://github.com/anonymix007/dxvk)（`umd` 分支）— DXVK D3D11 转 Vulkan（zlib/libpng License）
- [`Droid-VM/virtio-d3d11`](https://github.com/Droid-VM/virtio-d3d11) — D3D11 UMD 桥接架构参考（AGPL-3.0-or-later）
- [`bangbang0822/adreno740-a650`](https://github.com/bangbang0822/adreno740-a650)、[`FFT-infra/Adreno650`](https://github.com/FFT-infra/Adreno650) — Adreno 650 移植预研参考
- `thirdparty/triton/*`（Turing Software LLC，MIT License）、`include/winddk/winddk_compat.h`（VMware, Inc.，MIT License）

### DBY-W09 本机型 Linux / 音频 / UEFI 移植
- [`CoWave-Fall/linux-on-arm-matepad11`](https://github.com/CoWave-Fall/linux-on-arm-matepad11)（原 `StrayLoaf/linux-on-arm-matepad11`）— 音频关键参考（扬声器 TDM 与 WCD938x 采集补丁）
- [`svesnav/linux-dby-w09`](https://github.com/svesnav/linux-dby-w09) — DBY-W09 Linux 移植与设备树参考
- [`youzjuzi/dby-w09-linux`](https://github.com/youzjuzi/dby-w09-linux) — DBY-W09 Linux 移植参考
- [`glasses666/dby-w09-boot-research`](https://github.com/glasses666/dby-w09-boot-research) — 启动链路研究
- [`zytstudio/DBY-W09-Kernel`](https://github.com/zytstudio/DBY-W09-Kernel) — DBY-W09 内核参考
- `tfa987X_win` — NXP TFA9874 Windows 功放驱动参考
- [`WQSQW/uefi-dby_w09`](https://github.com/WQSQW/uefi-dby_w09) — DBY-W09 UEFI 上游基础（配套 UEFI 修改自该仓库）
- [`WQSQW/UniXNU-dby_w09`](https://github.com/WQSQW/UniXNU-dby_w09) — DBY-W09 UEFI / 移植参考
- **华为 Kona 官方开源内核源码**与 **DBY-W09 真机设备树（DTS）** — 寄存器、引脚、时钟与外设参数的权威依据

### UEFI 与 ACPI 基座
- [`Project-Silicium/Mu-Silicium`](https://github.com/Project-Silicium/Mu-Silicium)、[`Project-Silicium/Guides`](https://github.com/Project-Silicium/Guides) — UEFI 构建及 ACPI/PEP0 生成参考
- [`edk2-porting/edk2-msm`](https://github.com/edk2-porting/edk2-msm)、[`0xSelenicDove/edk2-msm-munch`](https://github.com/0xSelenicDove/edk2-msm-munch)
- [`tianocore/edk2-platforms`](https://github.com/tianocore/edk2-platforms)、[`microsoft/mu_basecore`](https://github.com/microsoft/mu_basecore)、[`microsoft/mu_plus`](https://github.com/microsoft/mu_plus)

## 注意事项

- 仓库已排除专有厂商固件（`vendor_fw/`、`dsp.img`）、崩溃转储（`.dmp`）、编译中间产物（`.obj`/`.pdb`）、运行日志以及 SSH/签名私钥。
- 所有驱动仍属实验性移植成果，刷入前请务必做好备份并保留可用的 Recovery 环境。
- 涉及 `Adreno740-D3D11-DXVK` 桥接层的组件沿用其上游许可证（**AGPL-3.0-or-later**），其余第三方组件保留各自原许可证。
