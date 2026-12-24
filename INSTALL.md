# 华为 MatePad 11 2021（DBY-W09）Windows 11 ARM64 安装教程（v2026.12.25）

本教程面向 **华为 MatePad 11 2021（`DBY-W09`，SM8250 Kona）**，按从准备到验收的顺序说明如何配合本仓库（`v2026.12.25`）与 [matepad11-dby-w09-uefi](https://github.com/hhdy/matepad11-dby-w09-uefi) 部署 Windows 11 ARM64。

> 本仓库目前**不包含** Windows 11 ARM64 系统镜像、`auto_*.cmd` 全自动 PE 装机脚本以及厂商专有固件（ADSP / SLPI DSP），分区、释放系统镜像和放置原厂固件需自行完成。

---

## 第一部分：准备工作与环境要求

1. **设备与前提**
   - 实测机型：**华为 MatePad 11 2021（`DBY-W09`，12 GB RAM，`NT36523` 2560×1600 @ 120 Hz）**。
   - **重要提示（内存版本）**：配套 UEFI `r79-slate-3fb.img` 写死了 **12 GB 内存表**。**6 GB / 8 GB 机型请勿直接刷入 12 GB 版 UEFI**（会导致 UFS `Code 10` 或启动蓝屏 `0x69`），需先按原机设备树 `/memory` 修改内存表后再使用。
   - 平板需已解锁 Bootloader，并保留可随时进入的第三方 Recovery / Fastboot 恢复环境。
2. **需要下载的文件**
   - **Windows 11 ARM64** 安装镜像（`.esd` / `.wim`）。
   - **本仓库最新 Release（[v2026.12.25](https://github.com/hhdy/matepad11-dby-w09-woa-drivers/releases/tag/v2026.12.25)）全部 4 个附件**：
     - `DBY-W09-Test-Driver-CA.cer`（仅公钥证书，SHA-1：`235BD4CDD2173AF4109F7F944599755972F2E847`，覆盖所有 `dby-*` 自签驱动）
     - `dby-usb-platform-drivers-20261225.zip`（USB / Type-C / OTG 与 SM8250 平台基础驱动）
     - `dby-peripheral-drivers-20261225.zip`（外设驱动合集 + `dby-pen-agent` + `dby-wltx` 无线充电驱动）
     - `dby-a650-sheng-full-20261225.zip`（统一独立版 Adreno 650 GPU 全栈 + `dbyvenus.sys`）
   - **配套 UEFI 镜像**（[r79-slate-3fb](https://github.com/hhdy/matepad11-dby-w09-uefi/releases/tag/r79-slate-3fb)）：
     - `Mu-dby_w09.r79-slate-3fb.img` 与 `.sha256` 校验文件
   - **原厂专有固件（需自行从平板原厂分区提取）**：音频 ADSP 固件（`vendor_fw/`）与传感器 SLPI 固件（`dsp.img`）。

---

## 第二部分：分区、释放系统镜像与刷写 UEFI

### 1. 分区与释放 Windows 11 ARM64 镜像

- 建议规划 **ESP 分区 1 GB–2 GB**（FAT32），**Windows 系统分区 40 GB 以上**（NTFS）。
- 操作前务必核对平板真实的分区设备号（切勿照抄其他机型的 `/dev/sdaXX`），并提前备份重要数据。
- 在 Linux / Recovery 下可用 `wimlib-imagex`，或在 WinPE 下用 `dism /Apply-Image` 释放镜像到目标 NTFS 分区，再将系统 `Windows\Boot\EFI\` 引导文件复制到 ESP 分区并确保正常卸载/同步磁盘。

### 2. 校验并刷写 UEFI 镜像（12 GB 机型）

1. 核对 `Mu-dby_w09.r79-slate-3fb.img` 的 SHA-256：
   ```text
   1EAF64EE6F04A856F5D8E2CCBEF87EA3512236B1F572F4751F505C8888E7A84C
   ```
2. **先完整备份原机 `boot` 分区**，确认备份可读且大小正常。
3. 在 Fastboot / Recovery 下刷入对应启动槽位。该镜像基于 `r77-slate` 仅对外层 `Sec` 区域做了三缓冲非阻塞扫描输出（`Display FB2` `0x9B000000` / `0x01000000`）补丁，完整保留原 DSDT（不含 `UFS0._DEP → SCM0` 死锁依赖）。

---

## 第三部分：开启测试签名并导入测试公钥证书

进入 Windows 11 ARM64 后（或在 WinPE 下使用 `bcdedit /store <ESP路径>\EFI\Microsoft\Boot\BCD` 离线修改），以**管理员权限**开启测试签名模式：

```cmd
bcdedit /set testsigning on
```

同时导入本仓库提供的 **`DBY-W09-Test-Driver-CA.cer`**（仅公钥证书，不含私钥；所有 `dbygpu`、`dbyvenus`、`dby-audio`、`dby-bt`、`dby-sensors`、`dby-touch`、`dby-wifibus`、`dby-wltx`、`dby-otg` 均由该证书签名）：

```cmd
certutil -addstore -f Root "C:\dby_pkg\DBY-W09-Test-Driver-CA.cer"
certutil -addstore -f TrustedPublisher "C:\dby_pkg\DBY-W09-Test-Driver-CA.cer"
```

完成后**重启一次**使 `testsigning on` 与证书信任生效。

---

## 第四部分：安装全套驱动（v2026.12.25）

### 推荐方式：制作全自动装机 WinPE（全程零触摸、零鼠标自动装完驱动）

由于裸 WinPE 与未装驱动的 Windows 都没有触摸和 USB OTG，整合包 `DBY-W09-All-In-One-Drivers-v2026.12.25.zip` 内置了 **`pe-auto/` 全自动接力装机套件**（`startnet.cmd`、`auto_dby.cmd`、`unattend.xml`）与电脑端制作脚本 **`0_电脑端制作全自动WinPE(boot.wim).bat`**：

1. **制作全自动 `boot.wim`（任选其一）**
   - **Windows 电脑**：解压整合包，右键以管理员身份运行 **`0_电脑端制作全自动WinPE(boot.wim).bat`**，拖入原版无驱动 WinPE 的 `boot.wim` 路径，脚本会自动挂载、替换 `startnet.cmd`、放入 `auto_dby.cmd` 与整套 `DBY_Drivers\` 并提交保存。
   - **Ubuntu / Linux（平板或电脑）**：
     ```bash
     sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add ./pe-auto/startnet.cmd /Windows/System32/startnet.cmd"
     sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add ./pe-auto/auto_dby.cmd /Windows/System32/auto_dby.cmd"
     sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add ./ /DBY_Drivers"
     ```
2. **部署 WinPE 引导并首次开机（全程免点击）**
   - 将改好的 `boot.wim` 放到平板 ESP 分区 `/sources/boot.wim`，并把刚释放好的 Windows 分区里的 `Windows\Boot\EFI\bootmgfw.efi`、`Windows\Boot\DVD\EFI\BCD`、`Windows\Boot\DVD\EFI\boot.sdi` 分别拷到 ESP 的 `/EFI/Microsoft/Boot/` 与 `/Boot/`。
   - 重启平板进入 Windows 引导，**全程不用触摸也不用接鼠标**：
     1. WinPE 自动运行 `auto_dby.cmd`：加载存储驱动 → 离线导入 `dby_ca.reg` 与 `elish_ca.reg` → 离线注入 USB/平台/触摸与 `dby-otg.sys`（`Start=1`）/`dbyvenus.sys` → 复制 `unattend.xml` 与 `DBY_Drivers\` → 注册 `RunOnce` → 自动重写 ESP 的 Windows UEFI BCD（开 `testsigning on`）并自动重启。
     2. Windows 自动通过 `unattend.xml` 跳过 OOBE 登录 `Administrator` 桌面，随后 `RunOnce` 自动弹出 `install_all.ps1` 装完 GPU、音频、蓝牙、传感器、手写笔服务与无线充电驱动，30 秒倒计时后自动重启完成全部安装。
3. **如果已进入带触摸/鼠标的 WinPE 或 Windows 桌面**：也可直接运行整合包根目录的 `1_WinPE离线注入驱动.bat` 或 `2_进系统后一键安装全部驱动(管理员运行).bat`。

---

### 手动分步方式（如分别下载了单独压缩包）

将三个 Release 压缩包解压至本地目录（下文以 `C:\dby_pkg\` 为例）。

### 1. 安装 USB / Type-C / OTG 与 SM8250 平台基础驱动

以**管理员 PowerShell** 运行解压目录中的安装脚本：

```powershell
cd C:\dby_pkg\pe-usb-drivers
powershell -ExecutionPolicy Bypass -File .\install_usb_platform.ps1
```

> **说明**：
> - `otg\dby-otg.sys` 是 Legacy 内核服务驱动（无 `.inf`），脚本会自动将其复制到 `C:\Windows\System32\drivers\dby-otg.sys` 并通过 `sc create dby-otg` 注册为 `system` 启动内核服务。
> - 其中 16 个 Kona 平台 `.cat` 由社区证书链 `Windows On Andromeda Production PCA 2023` 签名，在线安装如提示“无法验证发布者”请点击**“始终安装”**；若在 WinPE 下离线用 `dism /Add-Driver` 注入，请附加 `/ForceUnsigned`。

### 2. 安装外设驱动（`dby-peripheral-drivers-20261225.zip`）

在**管理员 PowerShell** 中通过 `pnputil` 安装核心外设驱动（Wi-Fi 总线优先使用 `dby-wifibus-fix`）：

```powershell
$pkg = "C:\dby_pkg\dby-peripheral-drivers"
foreach ($dir in @("dby-wifibus-fix", "dby-bt", "dby-touch", "dby-sensors", "dby-audio")) {
  $inf = Get-ChildItem "$pkg\$dir\*.inf" -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($inf) {
    Write-Host "Installing $($inf.Name) ..."
    pnputil /add-driver $inf.FullName /install
  }
}
```

按需安装手写笔代理与无线充电驱动（均以**管理员命令行**运行）：
- **手写笔后台服务**：运行 `C:\dby_pkg\dby-peripheral-drivers\dby-pen-agent\install-pen-agent.cmd`
- **手写笔无线充电驱动（`dby-wltx`）**：运行 `C:\dby_pkg\dby-peripheral-drivers\dby-wltx\install-wltx.cmd`

### 3. 安装统一独立版 Adreno 650 GPU 全栈（`dby-a650-sheng-full-20261225.zip`）

从 `v2026.12.25` 起，GPU 驱动已整合为**独立完整包**（内置 `dbygpu.inf` `2.19.5.12`、`dbygpu.cat`、`dbygpu.sys` 及 ARM64 / x64 / x86 的 D3D11、D3D12、OpenGL 双后端、Turnip Vulkan 动态库），**不再需要安装旧版 `base_elishrgpu`**。

在**管理员 PowerShell** 中直接安装：

```powershell
pnputil /add-driver "C:\dby_pkg\dby-a650-sheng-full\dbygpu.inf" /install
```

### 4. 注册并启动 Venus 硬件视频解码（`dbyvenus.sys`）

```cmd
copy /y "C:\dby_pkg\dby-a650-sheng-full\venus\dbyvenus.sys" "C:\Windows\System32\drivers\dbyvenus.sys"
sc create dbyvenus type= kernel start= auto binPath= "C:\Windows\System32\drivers\dbyvenus.sys"
sc start dbyvenus
```

> 后续升级 `dbyvenus.sys` 前，请先关闭 Edge / Chrome 等占用硬解的浏览器，再执行 `sc stop dbyvenus`。

---

## 第五部分：重启验收与排错

1. **安全重启**：更新内核驱动后，建议先执行 `Write-VolumeCache -DriveLetter C` 并等待数秒再正常重启，避免 NTFS 脏缓存导致文件损坏。
2. **基础功能检查**
   - **显示与刷新率**：确认桌面正常进入（`2560×1600 @ 120 Hz`）且亮度调节正常。
   - **图形 API**：`dbygpu.inf` 会自动注册 ARM64 / x64 / x86 的 D3D11（DXVK）、D3D12（vkd3d-proton）、OpenGL 4.6（Zink / Freedreno）与 Turnip Vulkan。
   - **Venus 硬解**：执行 `sc query dbyvenus` 确认状态为 `RUNNING`。
   - **外设与 OTG**：在设备管理器核对触摸、蓝牙、Wi-Fi、音频、传感器状态，执行 `sc query dby-otg` 确认 OTG 服务正常。
3. **固定 WLAN MAC（可选）**
   ```powershell
   Set-NetAdapterAdvancedProperty -Name "WLAN" -RegistryKeyword "NetworkAddress" -RegistryValue "021122334455"
   ```
4. **常见问题**
   - **6 GB / 8 GB 机型报 UFS `Code 10` 或启动蓝屏 `0x69`**：因为刷入了 12 GB 内存表的 `r79` UEFI；需按本机 `/memory` 调整 UEFI 内存表。
   - **驱动加载被签名拦截**：核对 `bcdedit /enum` 中 `testsigning` 是否为 `Yes`，以及 `DBY-W09-Test-Driver-CA.cer` 是否已导入 `LocalMachine\Root` 与 `LocalMachine\TrustedPublisher`。
   - **平板时间回到 `2024/4/1`**：在未完成 NTP 对时前不要只按文件修改时间排查日志，请直接查看日志内容。

---

> **免责声明**：本安装教程由 AI 代写，仅供参考。内容基于 `v2026.12.25` 仓库实际文件与脚本整理，不同批次设备与系统版本可能存在差异；操作前请务必自行核对命令与分区信息，并做好完整数据与分区备份。
