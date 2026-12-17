# 华为 MatePad 11 2021（DBY-W09）Windows 11 ARM64 安装教程

本文档整理自本仓库当前的驱动结构与部署脚本，帮助你了解从零部署到复现当前进度的完整流程。**当前仓库仍属实验性移植成果，并非一键“开箱即用”整合包**，请务必先做好备份。

---

## 一、前置条件与风险提醒

1. **硬件确认**：实测验证机型为 **华为 MatePad 11 2021（`DBY-W09`，SM8250 Kona，12 GB RAM，`NT36523` 面板）**。其他内存容量（6 GB / 8 GB）或不同批次面板直接刷入 UEFI 可能存在内存表或显示兼容性风险。
2. **恢复环境**：刷写前请确保能够随时进入第三方 Recovery 或 Fastboot，并完整备份原机 `boot` 分区。
3. **Windows 环境**：平板端需已安装 **Windows 11 ARM64**，并提前准备一台可连接平板的电脑（ADB / Fastboot / SSH）。
4. **专有固件（需自行准备）**：出于合规与安全原因，本仓库**不包含**厂商专有固件（如 `dby-audio` 的 `vendor_fw/`、`dby-sensors` 的 `dsp.img`）及高通 `qcpep.sys` 等依赖，需要从你自己的平板原厂分区提取，或参考相关开源项目自行配齐。

---

## 二、刷写 UEFI（`r79-slate-3fb`）

1. 前往配套 UEFI 仓库下载最新镜像与校验文件：
   - 仓库：[hhdy/matepad11-dby-w09-uefi](https://github.com/hhdy/matepad11-dby-w09-uefi)
   - Release：[r79-slate-3fb](https://github.com/hhdy/matepad11-dby-w09-uefi/releases/tag/r79-slate-3fb)
2. 校验 `Mu-dby_w09.r79-slate-3fb.img` 的 SHA-256 是否为：
   ```text
   1EAF64EE6F04A856F5D8E2CCBEF87EA3512236B1F572F4751F505C8888E7A84C
   ```
3. 备份当前 `boot` 分区后，在 Fastboot / Recovery 下将其刷入对应启动槽位。该镜像在 `r77-slate` 基础上仅对外层 `Sec` 区域做了三缓冲非阻塞扫描输出（`Display FB2` `0x9B000000` / `0x01000000`）补丁。

---

## 三、开启 Windows 测试签名

本仓库内的 `.sys` 驱动均为自签或测试签名驱动，进入 Windows 11 ARM64 后请以管理员权限打开终端执行：

```cmd
bcdedit /set testsigning on
```

重启一次使测试签名模式生效。如果你使用自己编译的驱动，请同时将自己的测试证书导入受信任的根证书颁发机构；若直接使用预编译包，系统需信任对应签名证书（否则可能加载失败或提示签名错误）。

---

## 四、下载发布包

从本仓库 **[Releases](https://github.com/hhdy/matepad11-dby-w09-woa-drivers/releases)** 下载两个压缩包并解压到本地目录（例如 `C:\dby_pkg\`）：

- `dby-gpu-v2-full-20261217.zip`：GPU v2 完整用户态动态库（ARM64 / x64 / x86 Vulkan Turnip、OpenGL Zink、DXVK D3D11/D3D11VA）、最新 `kmd\dbygpu.sys`、`venus\dbyvenus.sys` 以及安装/回滚脚本。
- `dby-peripheral-drivers-v29-20261217.zip`：外设驱动 `.sys` / `.inf` / `.cat` 包（`dby-audio`、`dby-bt`、`dby-sensors`、`dby-touch`、`dby-wifibus`）。

---

## 五、安装外设驱动（`dby_v29_pkg`）

在以管理员权限运行的终端中，依次使用 `pnputil` 添加并安装各驱动的 `.inf`（示例路径假设已解压到 `C:\dby_pkg\dby_v29_pkg`）：

```powershell
$pkg = "C:\dby_pkg\dby_v29_pkg"
foreach ($dir in @("dby-wifibus", "dby-bt", "dby-touch", "dby-sensors", "dby-audio")) {
  $inf = Get-ChildItem "$pkg\$dir\*.inf" | Select-Object -First 1
  if ($inf) {
    Write-Host "Installing $($inf.Name) ..."
    pnputil /add-driver $inf.FullName /install
  }
}
```

> 说明：
> - `dby-audio`、`dby-sensors` 等驱动在运行时需要配套的厂商固件（ADSP / SLPI DSP 固件），缺少固件时设备可能无法正常工作。
> - 如果此前已安装过旧版本驱动或存在文件占用，请先在设备管理器卸载旧设备或重启后再安装。

---

## 六、安装 Adreno 650 GPU v2 栈与 Venus 硬解

### 1. 安装 GPU 用户态与 KMD（`install_dby_gpu.ps1`）

**前置说明**：`install_dby_gpu.ps1` 采用“原地替换”方式工作，脚本会在 `C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_*\` 下查找既有的 `elishrgpu.sys`，将其备份到 `C:\dbygpu\backup_pre_install` 后用 `kmd\dbygpu.sys` 替换，并复制 `system32\` / `syswow64\` 中的 Vulkan、OpenGL、D3D11 动态库与注册表项。

因此请先确认系统中已存在 `elishrgpu.inf_arm64_*` 驱动包，然后以管理员 PowerShell 运行：

```powershell
cd C:\dby_pkg\dby-gpu-v2-full
powershell -ExecutionPolicy Bypass -File .\install_dby_gpu.ps1
```

如需回滚，可运行同目录下的 `.\rollback_dby_gpu.ps1`。

> 若你的系统是全新安装、尚未包含 `elishrgpu.sys`，请不要直接运行替换脚本，需先部署对应的基础显示驱动包或参考 `dby-gpu-v2/kmd/` 自行打包安装。

### 2. 部署 Venus 硬件视频解码（`dbyvenus.sys`）

1. 将解压包中的 `venus\dbyvenus.sys` 复制到 `C:\Windows\System32\drivers\dbyvenus.sys`。
2. 以管理员权限注册并启动服务（如已存在则先停止再替换）：
   ```cmd
   sc create dbyvenus type= kernel start= auto binPath= "C:\Windows\System32\drivers\dbyvenus.sys"
   sc start dbyvenus
   ```
3. 如后续需要更新 `dbyvenus.sys`，请先关闭 Edge / Chrome 等可能占用硬解的浏览器，再执行 `sc stop dbyvenus`。

---

## 七、重启与基础验收清单

重启平板进入系统后，可按以下顺序核对：

1. **显示与刷新率**：确认桌面正常进入、分辨率为 `2560×1600`，检查 `C:\Windows\elish-gpu-kmd.log` 或 `elish-gpu-kmd-b.log` 确认 GPU 驱动已加载。
2. **Vulkan / OpenGL / D3D11**：确认 `C:\Windows\System32\freedreno_icd.aarch64.json` 等 ICD 文件与注册表项已就位。
3. **Venus 硬解**：在终端执行 `sc query dbyvenus` 确认状态为 `RUNNING`，并查看 `C:\Windows\dby-venus.log`。
4. **外设**：在设备管理器中核对触摸、蓝牙、Wi-Fi、音频与传感器状态，确保无意外感叹号或崩溃。

---

## 八、常见问题

- **执行 `install_dby_gpu.ps1` 提示 `elishrgpu.sys not found`**：说明 DriverStore 里还没有基础 `elishrgpu.inf_arm64_*` 驱动包，需先安装基础包后再执行原地替换。
- **驱动提示无法验证数字签名**：检查 `bcdedit /enum` 中 `testsigning` 是否为 `Yes`，以及签名证书是否已受信任。
- **无法进桌面或显示异常**：通过 Recovery / Android 侧挂载 Windows 分区，用 `C:\dbygpu\backup_pre_install` 中的备份文件还原 `elishrgpu.sys` 与 `System32` / `SysWOW64` 下对应 DLL，或刷回原机 `boot` 分区备份。
- **平板时间回到 `2024/4/1`**：在未完成 NTP 对时前不要依赖文件修改时间排序排查日志，请直接查看对应日志内容。

---

> **免责声明**：本安装教程由 AI 代写，仅供参考。内容基于仓库现有文件与脚本结构整理，可能随项目迭代或不同设备环境存在差异；请在操作前自行核对命令与路径，并做好完整数据与分区备份。
