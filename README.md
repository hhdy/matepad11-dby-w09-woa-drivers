# 华为 MatePad 11 2021（DBY-W09 / SM8250）Windows on ARM 驱动合集

本仓库收录华为 MatePad 11 2021（`DBY-W09`，高通骁龙 865 / SM8250 Kona，Adreno 650，12 GB RAM，`NT36523` 2560×1600 @ 120 Hz）运行 **Windows 11 ARM64** 所需的全部当前版本驱动源码、ACPI 定义与可安装驱动包。

配套 UEFI 镜像与补丁脚本请见：[hhdy/matepad11-dby-w09-uefi](https://github.com/hhdy/matepad11-dby-w09-uefi)。

安装步骤参考（AI 代写，仅供参考）：[INSTALL.md](INSTALL.md)。

## 目录结构

| 目录 | 说明 |
| :--- | :--- |
| `dby-gpu-v2/dby-a650-sheng/` | **最新统一独立版 Adreno 650 WDDM 2.7 GPU 栈**：独立 `dbygpu.inf`（`2.19.5.12`）+ `dbygpu.sys`（120Hz HW DFPS、`BRIGHTNESS_2`、GMU HFI、DPU 6.0 MPO3）+ 3 架构 D3D11（DXVK）/ D3D12（vkd3d-proton）/ OpenGL 双后端（Zink + Freedreno）/ Turnip Vulkan（不再依赖 `base_elishrgpu`） |
| `dby-gpu-v2/` | GPU v2 其他模块：Venus 硬件视频解码（`venus/dbyvenus.sys`）、`kmd/`、`turnip-overlay/`、`umd-dxvk/`、`scripts/`、`docs/` |
| `dby-audio/` | SmartPA TFA9874 / ADSP 音频驱动（`dby-audio.sys`）及 ACPI 表 |
| `dby-touch/` | NT36523 触摸屏与手写笔驱动（`dby-touch.sys` v40、`dby-pen-agent.cpp`）及 ACPI 表 |
| `dby-wltx/` | 手写笔无线充电驱动与控制工具（`dby-wltx.sys`、`dby-wltx-ctl.exe`） |
| `dby-sensors/` | SLPI / FastRPC / QMI HID 传感器驱动（`dby-sensors.sys`）及 ACPI 表 |
| `dby-bt/` | 蓝牙驱动（`dby-bt.sys` v1008）及 ACPI 表 |
| `dby-wifi/` | Wi-Fi ACPI 定义与安装脚本 |
| `dby-wifibus/` | Wi-Fi 总线驱动（`dby-wifibus.sys`）及 ACPI 表 |
| `dby-batt/` | 电池 ACPI 定义与脚本 |
| `dby-pep/` | 高通 PEP（Power Engine Plug-in）ACPI 定义与脚本 |
| `dby-chg/` | 充电驱动源码 |
| `dby-otg/` | USB OTG 驱动源码 |
| `dby-blflt/` | 背光过滤驱动源码 |
| `dby-pcie/` | PCIe 驱动包与安装脚本 |
| `packages/` | 预编译小体积驱动包（`dby-gpu-v2/dby-a650-sheng/`、`dby-gpu-v2/venus/`、`dby_v29_pkg/`、`dby-pen-agent/`、`dby-wltx/`、`pe-usb-drivers/`） |

## 预编译发布包（Releases）

为保持 Git 仓库轻量，完整预编译驱动包统一发布在 **[Releases](https://github.com/hhdy/matepad11-dby-w09-woa-drivers/releases)**（最新：`v2026.12.25`）：

- **`DBY-W09-All-In-One-Drivers-v2026.12.25.zip`（推荐首选，56.26 MB）**：**一键整合包**，已合并全部驱动、公钥测试证书与中英文脚本。内含 `1_WinPE离线注入驱动.bat`（离线注入 USB/触摸/平台/GPU 并离线注册 `dby-otg.sys` 与测试证书，**首次开机即可直接用触摸和 USB 拓展坞/鼠标**）与 `2_进系统后一键安装全部驱动(管理员运行).bat`（进桌面后右键管理员运行一键补齐手写笔服务与无线充电）。

- `dby-a650-sheng-full-20261225.zip`：**统一独立版 Adreno 650 GPU 全栈包**，内置独立 `dbygpu.inf`（`2.19.5.12`）、`dbygpu.cat`、`dbygpu.sys`（`361,360` 字节，`2026-12-23`）、ARM64/x64/x86 D3D11（DXVK）/ D3D12（vkd3d-proton）/ OpenGL（Zink + Freedreno）/ Turnip Vulkan DLL 及最新 `venus/dbyvenus.sys`（`51,088` 字节，已修复 `IRP_MJ_CLEANUP` 按句柄清理）。已无需 `base_elishrgpu`，直接通过 `pnputil /add-driver dbygpu.inf /install` 安装。
- `dby-peripheral-drivers-20261225.zip`：最新外设驱动合集，含 `dby-audio`、`dby-bt`（v1008）、`dby-sensors`、`dby-touch`（v40）、`dby-wifibus-fix`、`dby-pen-agent` 与新增的 `dby-wltx`（无线充电驱动）。
- `dby-usb-platform-drivers-20261225.zip`（对应仓库内 `packages/pe-usb-drivers/`）：USB / Type-C / OTG（`dby-otg.sys`）/ xHCI Filter / URS Ext 及 SM8250 Kona 平台基础驱动，附带 `install_usb_platform.ps1`。

## 参考仓库与致谢

本项目在开发与移植过程中参考了以下开源项目与资料：

### SM8250 / 小米平板 5 Pro（elish）WoA 参考系
- [`lgs3137/windows_oem_xiaomi_elish`](https://github.com/lgs3137/windows_oem_xiaomi_elish) — 本项目自签驱动的主要参考来源（`elish-*` WDK ARM64 驱动架构、触摸/Wi-Fi/蓝牙/PEP 思路）
- [`WOA-Project/windows_silicon_qcom_kona`](https://github.com/WOA-Project/windows_silicon_qcom_kona) — 高通 Kona（SM8250）Windows BSP 参考
- [`nishant713/woa-pipa-v2`](https://github.com/nishant713/woa-pipa-v2) — QualcommPEP（`qcpep.sys`）上游源码参考
- [`Project-Aloha/mu_aloha_platforms`](https://github.com/Project-Aloha/mu_aloha_platforms) — elish UEFI 平台定义
- [`scx110a/xiaomi-elish-driver-pack`](https://github.com/scx110a/xiaomi-elish-driver-pack) — elish 驱动打包参考
- [`erdilS/Port-Windows-11-Xiaomi-Pad-5`](https://github.com/erdilS/Port-Windows-11-Xiaomi-Pad-5) — 安装流程与踩坑参考

### GPU / D3D11 / D3D12 / Vulkan / DXVK

**实现路径（`dby-gpu-v2` / `dby-a650-sheng`）：**
- **D3D11**：`D3D11 → DXVK (dby_d3d11umd) → Vulkan (Turnip) → KMD (dbygpu.sys) → Adreno 650`
- **D3D12**：`D3D12 → vkd3d-proton (dby_d3d12umd) → Vulkan (Turnip) → KMD (dbygpu.sys) → Adreno 650`
- **Vulkan**：`Vulkan → Turnip (vulkan_freedreno) → KMD (dbygpu.sys) → Adreno 650`
- **OpenGL**：`OpenGL 4.6 → Zink / Freedreno (dby_ogl) → Vulkan (Turnip) → KMD (dbygpu.sys) → Adreno 650`
- **视频硬解**：`D3D11VA → dby_d3d11umd → \\.\QcomIris → Venus (dbyvenus.sys) → SM8250 Venus`
- **显示输出**：`DWM / DXGI → WDDM 2.7 MPO3 / 异步 Flip → KMD (dbygpu.sys) → apps_smmu CB7 零拷贝 → MDSS / NT36523 (120 Hz HW DFPS)`

- [`sjkxciuciu/WOA-AT-ELISH`](https://github.com/sjkxciuciu/WOA-AT-ELISH) — GPU 驱动移植参考
- **Adreno740-KMD / Adreno740-UMD-Mesa / Adreno740-D3D11-DXVK / Adreno740-D3D12-VKD3D** — `dby-a650-sheng` KMD、Turnip/Mesa UMD 与 D3D11/D3D12 桥接层参考框架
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

- 仓库已排除专有厂商固件（`vendor_fw/`、`dsp.img`）、崩溃转储（`.dmp`）、编译中间产物（`.obj`/`.pdb`）、ETW 抓取日志以及 SSH/签名私钥。
- 所有驱动仍属实验性移植成果，刷入前请务必做好备份并保留可用的 Recovery 环境。
- 涉及 `Adreno740-D3D11-DXVK` 桥接层的组件沿用其上游许可证（**AGPL-3.0-or-later**），其余第三方组件保留各自原许可证。
