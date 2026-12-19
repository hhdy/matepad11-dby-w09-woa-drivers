# 华为 MatePad 11 2021（DBY-W09）Windows 11 ARM64 安装教程

本教程面向 **华为 MatePad 11 2021（`DBY-W09`，SM8250 Kona）**，按从准备到验收的顺序说明如何配合本仓库与 [matepad11-dby-w09-uefi](https://github.com/hhdy/matepad11-dby-w09-uefi) 部署 Windows 11 ARM64。

> 与小米平板 5 Pro（`elish`）等成熟一键装机包不同，本仓库目前**不提供** `auto_*.cmd` 全自动 PE 注入、`unattend.xml` 无人值守应答及专有厂商固件，部分步骤需要手动完成。

---

## 第一部分：准备工作与环境要求

1. **设备与前提**
   - 实测机型：**华为 MatePad 11 2021（`DBY-W09`，12 GB RAM，`NT36523` 2560×1600 @ 120 Hz）**。6 GB / 8 GB 版本直接刷入 `r79-slate-3fb` 前请自行确认内存保留表兼容性。
   - 平板需已解锁 Bootloader，并保留可正常使用的第三方 Recovery / Fastboot 恢复环境。
   - 准备一台电脑用于连接平板（Fastboot / ADB / SSH）、校验镜像与解压驱动包。
2. **需要自行准备的文件**
   - **Windows 11 ARM64** 安装镜像（`.esd` / `.wim`）。
   - **配套发布包**（从本仓库 [Releases](https://github.com/hhdy/matepad11-dby-w09-woa-drivers/releases) 下载）：
     - `dby-gpu-v2-full-20261217.zip`
     - `dby-peripheral-drivers-v29-20261217.zip`
   - **UEFI 镜像**（从 [r79-slate-3fb](https://github.com/hhdy/matepad11-dby-w09-uefi/releases/tag/r79-slate-3fb) 下载）：
     - `Mu-dby_w09.r79-slate-3fb.img` 与 `.sha256` 校验文件
   - **原厂专有固件与基础依赖（仓库未包含）**：需自行从平板原厂分区提取并按驱动要求放置，例如 ADSP 音频固件（`adsp.*`）、SLPI/DSP 传感器固件（`dsp.img`）及高通平台相关基础驱动（如 `qcpep.sys`）。
3. **如打算自行编译驱动（可选）**
   - Windows 电脑需安装 Visual Studio + WDK（含 ARM64 编译组件）；如直接用 Release 预编译包可跳过编译，但仍需确保系统信任对应测试签名证书。

---

## 第二部分：分区、部署系统镜像与刷写 UEFI

### 1. 分区与释放 Windows 11 ARM64 镜像

- 建议规划 **ESP 分区 1 GB–2 GB**（FAT32），**Windows 系统分区 40 GB 以上**（NTFS）。
- 操作前请先确认平板实际的分区设备号（切勿照抄其他机型的 `/dev/sdaXX` 编号），并提前备份重要数据。
- 在 Linux / Recovery 环境可使用 `wimlib-imagex`，或在 WinPE 下使用 `dism /Apply-Image` 将 Windows 11 ARM64 镜像释放到目标 NTFS 分区；随后将系统 `Windows\Boot\EFI\` 下的引导文件复制到 ESP 分区以建立 UEFI 启动项。

### 2. 校验并刷写 UEFI 镜像

1. 核对 `Mu-dby_w09.r79-slate-3fb.img` 的 SHA-256 校验值：
   ```text
   1EAF64EE6F04A856F5D8E2CCBEF87EA3512236B1F572F4751F505C8888E7A84C
   ```
2. **先备份原机 `boot` 分区**，确认备份文件可读取且大小正常。
3. 在 Fastboot 或 Recovery 下将 `Mu-dby_w09.r79-slate-3fb.img` 刷入对应的启动槽位。该版本基于 `r77-slate` 仅修改外层 `Sec` 区域以启用三缓冲非阻塞扫描输出（`0x9B000000` / `0x01000000`），保留内层 `FV_IMAGE` 与原厂 DTB。

---

## 第三部分：引导参数与测试签名

由于仓库中的 `.sys` 驱动均为测试/自签名驱动，首次成功进入 Windows 11 ARM64（或在 WinPE 下用 `bcdedit /store <ESP路径>\EFI\Microsoft\Boot\BCD` 离线修改）后，需开启测试签名模式：

```cmd
bcdedit /set testsigning on
```

如排查早期启动蓝屏或驱动加载问题，也可按需开启启动日志与容错策略：

```cmd
bcdedit /set bootlog yes
bcdedit /set bootstatuspolicy ignoreallfailures
```

> 完成后请重启一次使 `testsigning on` 生效；若系统仍提示签名验证失败，需将对应签名证书导入受信任的根证书颁发机构（或使用自己的测试证书重新签名驱动与 `.cat`）。

---

## 第四部分：安装 DBY-W09 驱动与硬解组件

将两个 Release 压缩包解压至平板本地目录（下文以 `C:\dby_pkg\` 为例）。

### 0. 安装 USB / Type-C / OTG 与 SM8250 平台基础驱动（`pe-usb-drivers`）

从 Release 下载 `dby-usb-platform-drivers-20261219.zip`（对应仓库 `packages/pe-usb-drivers/`）并解压到 `C:\dby_pkg\pe-usb-drivers`，以**管理员 PowerShell** 运行自带安装脚本：

```powershell
cd C:\dby_pkg\pe-usb-drivers
powershell -ExecutionPolicy Bypass -File .\install_usb_platform.ps1
```

> **两点说明**：
> - **`otg\dby-otg.sys` 无配套 `.inf`**：它是 Legacy 内核服务驱动，不走 `pnputil`，脚本会自动将其复制到 `C:\Windows\System32\drivers\dby-otg.sys` 并执行 `sc create dby-otg type= kernel start= system binPath= "C:\Windows\System32\drivers\dby-otg.sys"` 与 `sc start dby-otg` 注册启动。
> - **签名提示说明**：其中 16 个 Kona 平台 `.cat` 的签发者为社区证书链 `Windows On Andromeda Production PCA 2023`，导入 `ElishTestDriverCert.cer` 后仍可能弹窗提示“无法验证发布者”。确保已开启 `testsigning on`，在线安装时点击**“始终安装”**即可；若在 WinPE 下使用 `dism /Add-Driver` 离线注入，请附加 `/ForceUnsigned` 参数。

### 1. 安装外设驱动包（`dby_v29_pkg`）

在**管理员 PowerShell** 中按顺序通过 `pnputil` 安装（若已放置好对应原厂固件，驱动加载更完整）：

```powershell
$pkg = "C:\dby_pkg\dby_v29_pkg"
foreach ($dir in @("dby-wifibus", "dby-bt", "dby-touch", "dby-sensors", "dby-audio")) {
  $inf = Get-ChildItem "$pkg\$dir\*.inf" -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($inf) {
    Write-Host "Installing $($inf.Name) ..."
    pnputil /add-driver $inf.FullName /install
  }
}
```

### 2. 安装 Adreno 650 GPU v2 栈

> **重要前提**：`install_dby_gpu.ps1` 采用**原地替换**逻辑，会在 `C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_*\` 中查找既有的 `elishrgpu.sys`，将其备份至 `C:\dbygpu\backup_pre_install` 后用 `kmd\dbygpu.sys` 覆盖，再部署 ARM64 / x64 / x86 的 Turnip Vulkan、Zink OpenGL、DXVK D3D11/D3D11VA 动态库及相应注册表项。

**全新系统请先安装附带的 `base_elishrgpu` 基础显示驱动包**（`MatePad 11` 目前也需要安装此包以注册 `ROOT\ELISHGPU` 与 DriverStore 壳；等后续整个 GPU 驱动重新合并为一版后会移除此依赖）：

```powershell
pnputil /add-driver "C:\dby_pkg\dby-gpu-v2-full\base_elishrgpu\elishrgpu.inf" /install
```

确认系统 DriverStore 已存在 `elishrgpu.inf_arm64_*` 后，在**管理员 PowerShell** 中运行：

```powershell
cd C:\dby_pkg\dby-gpu-v2-full
powershell -ExecutionPolicy Bypass -File .\install_dby_gpu.ps1
```

若需要回退本次 GPU 替换，可执行同目录下的 `.\rollback_dby_gpu.ps1`。若系统为全新安装且尚无 `elishrgpu.sys`，请先补齐基础显示驱动包，或基于 `dby-gpu-v2/kmd/` 自行打包安装。

### 3. 注册并启动 Venus 硬件视频解码（`dbyvenus.sys`）

1. 将解压目录中的 `venus\dbyvenus.sys` 复制到 `C:\Windows\System32\drivers\dbyvenus.sys`。
2. 在**管理员命令行**中创建并启动内核服务：
   ```cmd
   sc create dbyvenus type= kernel start= auto binPath= "C:\Windows\System32\drivers\dbyvenus.sys"
   sc start dbyvenus
   ```
3. 后续升级 `dbyvenus.sys` 前，请先关闭 Edge、Chrome 等可能占用视频硬解的浏览器，再执行 `sc stop dbyvenus`。

---

## 第五部分：重启验收与可选设置

1. **基础功能检查**
   - **显示与 GPU**：确认桌面正常进入（`2560×1600`），检查 `C:\Windows\elish-gpu-kmd.log` 或 `C:\Windows\elish-gpu-kmd-b.log` 确认 KMD 加载与运行状态。
   - **图形 API**：确认 `C:\Windows\System32\freedreno_icd.aarch64.json` 等 ICD 文件存在，并已写入 `HKLM:\SOFTWARE\Khronos\Vulkan\Drivers`。
   - **Venus 硬解**：执行 `sc query dbyvenus` 确认状态为 `RUNNING`，并查看 `C:\Windows\dby-venus.log`。
   - **外设**：在设备管理器检查触摸、蓝牙、Wi-Fi、音频与传感器状态。
2. **固定无线网卡 MAC（可选）**
   - 如因随机 MAC 导致无法连接路由器，可在管理员 PowerShell 中固定地址：
     ```powershell
     Set-NetAdapterAdvancedProperty -Name "WLAN" -RegistryKeyword "NetworkAddress" -RegistryValue "021122334455"
     ```
3. **常见排错**
   - **提示 `elishrgpu.sys not found`**：DriverStore 中缺少基础 `elishrgpu.inf_arm64_*` 包，需先安装基础包。
   - **无法进入桌面或黑屏**：进入 Recovery / Android 挂载 Windows 分区，使用 `C:\dbygpu\backup_pre_install` 备份还原 `elishrgpu.sys` 与对应 DLL，必要时刷回原机 `boot` 备份。
   - **日志时间戳异常**：平板在 NTP 同步前可能显示 `2024/4/1`，排查问题时请直接读取日志内容，不要只按修改时间排序。

---

> **免责声明**：本安装教程由 AI 代写，仅供参考。流程编排参考了社区同类 SM8250 WoA 项目的文档结构并结合本仓库实际内容重写；不同批次设备与系统版本可能存在差异，操作前请务必自行核对命令与分区信息并做好完整备份。
