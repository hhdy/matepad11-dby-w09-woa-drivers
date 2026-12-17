# DBY-W09 电池 / 电量统计 / 快充 方案说明

> 生成时间：2026-12-12 02:0x
> **更新 2026-12-12 13:5x：r68 已刷入并启动过。实机结果 = 设备枚举出 `ACPI\DBYB0001`（Code 28），
> 但 `install-dby-batt.cmd` 在 [4/7] 之前就退出了（原因见交接文档 §5：中文 bcdedit 把
> testsigning 显示成"是"，旧脚本 `findstr "Yes"` 永远判假）。脚本已修为 v1.0.0.2。**
> **→ 先读上级目录的 `HANDOFF_DBY_2026-12-12.md`，那里有当前完整状态、扬声器回归分析和执行顺序。**
> 前置：当前实机 boot = r68（`260aab49…ec5f1`），含完整 PEP0 + AUD0 + BATT

---

## §1 结论先行

| 目标 | 可行性 | 说明 |
|---|---|---|
| **电量统计（SOC/电压/电流/温度）** | ✅ **高** | PM8150B FG gen4 已在整个平台启用，寄存器地址与 elish 完全一致 |
| **任务栏电池图标 / 剩余时间** | ✅ 高 | 走 `battc.sys` miniport，与 dby-touch/bt/wifibus 同样的自签路线 |
| **普通充电状态显示（是否在充）** | ✅ 高 | 读 SPMI `0x1310` bit4（USBIN 在线）+ `0x1006`（充电状态） |
| **实际充电功率判断** | ✅ 高 | 上报的 mA 直接反映真实充电电流，可据此判断是否已被硬件自主快充 |
| **SCP / FCP 超级快充（10V/2.25A）** | ❌ **不可行** | 华为私有协议栈（BQ25970 + HL7139 + PD/SCP 协商），Windows 侧无对应实现 |
| **PD 快充（9V/2A）** | ⚠️ 难 | 需要 PM8150B 的 TCPM（TypeC Port Manager）驱动 + PD 协商，工作量大 |
| **提高输入限流（IINLIM）** | ⚠️ 中等 | 需写 HL7139(0x55) / BQ25970(0x65) 的 I2C 寄存器，寄存器定义需逆向 |

**先做电量统计，再根据实测电流决定要不要碰充电寄存器。**
很可能硬件已经自主以 5V/1.5–2A 在充电，只是 Windows 看不到而已——那样"快充"问题会自动降级成"显示问题"。

---

## §2 硬件证据链

### 2.1 电池本体（来自真机 live DTS `crossref_gate/work/live_12gb.dts`）

```dts
qcom,4975853_huawei_debussy_7150mah_PM8150B {
    qcom,nom-batt-capacity-mah = <0x1bee>;   // 7150 mAh
    qcom,batt-id-kohm          = <0x6e>;     // 110 kΩ
}
qcom,4980919_huawei_debussy_7150mah_PM8150B { ... }   // 第二个供应商批次

qcom,fg-cutoff-voltage      = <0xd7a>;   // 3450 mV 截止
qcom,fg-cc-cv-threshold-mv  = <0x1126>;  // 4390 mV 满充
qcom,battery-beta           = <0xd34>;   // 3380
```

**电池型号代号 `debussy`，容量 7150 mAh。**
能量估算：7150 mAh × 3.85 V ≈ **27,527 mWh**（v1.0.0.2 将采用 27500）。

### 2.2 电量计（FG）—— 与 elish 完全同款

```dts
qpnp,fg {
    compatible = "qcom,fg-gen4";
    status = "ok";
    qcom,soc-hi-res;              // ← 高分辨率 SOC，对应读双副本
    qcom,linearize-soc;
    qcom,hold-soc-while-full;
    qcom,five-pin-battery;

    qcom,fg-batt-soc@4000  { reg = <0x4000 0x100>; status = "okay"; }
    qcom,fg-batt-info@4100 { reg = <0x4100 0x100>; status = "okay"; }
    qcom,fg-rradc@4200     { reg = <0x4200 0x100>; status = "okay"; }
    qcom,fg-memif@4300     { reg = <0x4300 0x100>; status = "okay"; }
}
```

与 `elishbatt.c` 读取的寄存器**逐项对应**：

| 数据 | SPMI (SID 2) | FG 子区域 | 换算 |
|---|---|---|---|
| SOC | `0x4009`（2B，双副本取小） | `batt-soc@4000` | `(raw-1)*1000/253` ‰ |
| 电压 | `0x41A0`（2B） | `batt-info@4100` | ×122.07 µV |
| 电流 | `0x41A2`（2B，有符号） | `batt-info@4100` | ×488.281 µA，正=放电 |
| 温度 | `0x4288`（2B，有符号） | `rradc@4200` | 1 LSB = 1 °C → deci°C |
| USB 在线 | `0x1310` bit4 | charger 区 | — |
| 充电状态 | `0x1006` [2:0] | charger 区 | trickle..taper |

### 2.3 充电 IC —— 华为私有方案（与小米不同）

| 器件 | I2C | 位置 | 参数 |
|---|---|---|---|
| **HL7139** | `0x55` | `i2c@884000` | `scp_support=1`, `fcp_support=1`；`vbat_ovp=5000mV`, `ibat_ocp=6000mA`, `vin_ovp=11500mV`, `iin_ocp=3500mA` |
| **BQ25970** | `0x65` | `i2c@884000` | `switching_frequency=675kHz`, `ibus_low_deglitch=5` |
| SMB1390 | — | — | `qcom,smb1390-charger-psy` 存在 |
| PM8150B SMB5 | SPMI SID2 `0x1000` | — | **只作 `smb5-vbus`/`smb5-vconn` regulator**，无 charger 驱动节点 |

`i2c@884000` 关键信息（将来写快充驱动要用）：
```
reg = <0x884000 0x4000>
interrupts = <0x00 0x247 0x04>     →  GSI = 0x247 + 32 = 0x267
qcom,clk-freq-out = 0x61a80        →  400 kHz
```

两个充电芯片的中断共用 **GPIO 51**（`bq25970_irq_pins_default`）。

### 2.4 真机 dmesg 佐证（`live-fdt-2026-11-30/dmesg_full.txt`）

```
[I/bq25970] VBUS_ADC=0x12d7      → 4.8V 输入，正在供电
[I/bq25970] VBAT_ADC=0xf17
[I/bq25970] TDIE_ADC=0x29
HUAWEI_BATTERY: battery_monitor_charging_work
[I/huawei_charger] update iin_thermal current: 2300
[I/power_vote] BATT: usb_icl: CHARGE_THERMAL_VOTER,0 ... value=2000
FG_WS: fg_sram_read,1            → FG 在工作
```

**关键**：`iin_thermal = 2300 mA` / `CHARGE_THERMAL_VOTER value=2000`。
说明系统在热限流到 **2.0–2.3 A**，5V × 2A = 10 W 左右。
即 **不需要 SCP 也有 10W 级充电**，这部分是硬件+充电 IC 自主完成的。

---

## §3 方案设计

### 3.1 路线选择

三条候选：

| 路线 | 评价 |
|---|---|
| ACPI `PNP0C0A` + `CMBATT` | ❌ 需要 ACPI 方法（`_BST`/`_BIF`）去读 FG，而我们没有可用的 ACPI 访问路径 |
| 移植 `elishpwr` + `elishbatt`（父子 PDO） | ⚠️ 可行但重，`elishpwr` 是为电源域设计的，DBY 用不上 |
| **自签 `dby-batt`，直绑自造 ACPI 设备** | ✅ **选它**。与 dby-touch / dby-bt / dby-wifibus 同构，最小依赖 |

### 3.2 dby-batt 结构

```
DSDT:  Device (BATT) { _HID "DBYB0001"; _UID 0; _STA → 0x0F }   ← 无 _CRS
          ↓ PnP
       dby-batt.sys (KMDF, Class=Battery, StartType=3)
          ↓ MmMapIoSpace
       SPMI_CORE 0x0c440000 (0x1100)   ← 找 PPID→APID 映射
       SPMI_OBS  0x0e600000 (0x10000)  ← 只读事务通道
          ↓ SID 2
       PM8150B FG 0x4009 / 0x41A0 / 0x41A2 / 0x4288
          ↓ BatteryClassInitializeDevice (battc.sys)
       Windows 电源管理器 → 任务栏电池图标 / Win32_Battery
```

**为什么 `_CRS` 留空**：驱动自己 `MmMapIoSpace` 物理地址，不需要 PnP 分配资源。
WFBS 也是这个模式（它给了 _CRS 但只是为了让 pci 不介入），BATT 更简单，直接不给。

**为什么能复用 elishbatt.sys 不改一行**：实测其二进制内**不含 `ELISH` 字符串**，导入表只有
`BATTC.SYS / ntoskrnl.exe / HAL.dll / WDFLDR.SYS`，不校验硬件 ID —— 换 INF 绑定即可。

### 3.3 版本节奏

| 版本 | 内容 | 状态 |
|---|---|---|
| **v1.0.0.1** | elishbatt.sys 原样 + 改 INF 绑 `ACPI\DBYB0001` | ✅ 已备好（无需编译） |
| v1.0.0.2 | 重新编译：容量 34.3 Wh → **27.5 Wh**，名称改 DBY | ⏳ 待做（需 MSVC+WDK） |
| v1.0.0.3 | 加速率平滑、健康度、循环计数 | ⏳ 可选 |

v1.0.0.1 的容量偏差**只是数字**：SOC%、电压、电流、温度都直接来自电量计，**本来就是 DBY 的真实值**。
唯一影响是"设计容量"显示 34.3 Wh 而非 27.5 Wh，以及剩余时间按错误的容量算。

---

## §4 产物清单

路径均在 `D:\workbuddy\2026-11-25-22-04-11\native_build\`

### 4.1 镜像

| 文件 | 大小 | SHA-256 | 说明 |
|---|---|---|---|
| `entry_diag/Mu-dby_w09.r68-batt.img` | 10,067,968 | `260aab49a8169a47fe435900b96dc01985bcf6486cdb1fa2098404884beec5f1` | **r67 + Device(BATT)**，待刷 |
| `entry_diag/Mu-dby_w09.r67-pep-full.img` | 10,067,968 | `466433fc2d06d846719f9773288641aeece1d4d8944c86b478fd08cb9f1dc4d0` | **当前实机** |
| `entry_diag/Mu-dby_w09.r65-wifibus-audio.img` | 10,067,968 | `bbb40ef7ff46225f366001b72f41d6a36cd5e0f69d9a006a125b9561a610b7fd` | 回滚基线 |

r68 的 DSDT：**283,150 B**（r67 是 283,112，只多 38 B），checksum 0，`Device(BATT)` 在 `Scope(_SB)` 内、
插在 `Device(WFBS)` 之后。回读反编译确认：`PEPH` 仍在 4205 行，`WFBS/AUD0/ABD/PEP0/ACPI0010×2/ACPI0007×8` 全部保留。

### 4.2 驱动包（`dby-batt/pkg/`）

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `dby-batt.sys` | 23,984 | `6db1fe576debd49cce0a6f94afaa1fc0c86daebac576d16f454d00a56904202b` |
| `dby-batt.inf` | 1,407 | `b1dc33b92928a041692373c4a58158d9b46394950aefa9916441379cae6ef509` |
| `dby-batt.cat` | 2,540 | `fea720f1aef0d273503ddd2dba553843994bb150fd6c51b37525e9814f29390d`（`CN=DBY-W09 Test Driver CA` 签名） |
| `dby-test-ca.cer` | 790 | `ea14de53378da0f9b47ff5b422ebf8b8ad1b231517eb9480b873240c4bc97fd5` |

INF 关键字段：
```
Class       = Battery
ClassGuid   = {72631e54-78a4-11d0-bcf7-00aa00b7b32a}
%Desc%      = Batt_Inst, ACPI\DBYB0001
AddService  = dbybatt ; StartType=3 ; ServiceBinary=%13%\dby-batt.sys
KmdfService = dbybatt, 1.31
```

### 4.3 脚本

| 文件 | 用途 |
|---|---|
| `dby-batt/build_r68_batt.py` | r68 可复现构建（WSL + iasl） |
| `dby-batt/install-dby-batt.cmd` | 6 步安装（管理员运行） |
| `dby-batt/verify-batt.cmd` | 8 项验证（设备/服务/WMI/图标/事件/崩溃） |
| `linux_root/flash_boot_r68.sh` | 设备端刷写（含 sha + 回读校验） |

---

## §5 实施步骤（用户自行执行）

### 步骤 0：前置条件（**先验掉，否则失败后无法判断原因**）

`dby-batt.sys` 静态导入 `BATTC.SYS`，并链接 KMDF 1.31。这两项不满足，驱动根本进不到读寄存器的阶段。

在平板上以管理员 cmd 跑：

```cmd
dir C:\Windows\System32\drivers\battc.sys
powershell -NoProfile -Command "(Get-Item C:\Windows\System32\drivers\Wdf01000.sys).VersionInfo.FileVersion"
```

| 结果 | 含义 | 处理 |
|---|---|---|
| 找不到 battc.sys | 精简镜像，缺少 Battery Class Driver | 从同版本 Windows 烤 ARM64 的 `battc.sys` 放进 drivers 目录，或换镜像 |
| Wdf01000 主版本.次版本 < 1.31 | KMDF 太旧 | 需把驱动按 KMDF 1.15 重编（改 INF 的 `KmdfLibraryVersion` 不够，sys 也要重链） |
| 两者都有且 ≥1.31 | ✅ | 继续 |

> 这一步已内置到 `install-dby-batt.cmd` 的 `[0/7]`，不满足会直接 `exit /b 4` 或 `5`，不会装一半。

### 步骤 1：刷 r68

设备进 recovery，然后：

```bash
export MSYS_NO_PATHCONV=1
ADB="D:/workbuddy/2026-11-25-22-04-11/native_build/platform-tools64/platform-tools/adb.exe"
R="D:/workbuddy/2026-11-25-22-04-11/native_build"

"$ADB" devices                      # 必须显示 recovery
"$ADB" push "$R/entry_diag/Mu-dby_w09.r68-batt.img" /tmp/dby-boot-r68.img
"$ADB" push "$R/linux_root/flash_boot_r68.sh" /tmp/flash_boot_r68.sh
"$ADB" shell "chmod 755 /tmp/flash_boot_r68.sh && sh /tmp/flash_boot_r68.sh"
```

看到 `BOOT FLASHED: 260aab49…ec5f1` 即成功。
若脚本返回 141，独立读回校验：

```bash
"$ADB" shell "dd if=/dev/block/by-name/boot of=/tmp/v.img bs=1048576 count=10 2>/dev/null; head -c 10067968 /tmp/v.img | sha256sum"
```

### 步骤 2：重启进 Windows，确认设备出现

```cmd
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\DBYB0001"
```

能列出 `DeviceDesc` 就说明 DSDT 生效。此时设备管理器「电池」下会有一个**代码 28 的未知设备**。

### 步骤 3：装驱动

把 `native_build\dby-batt\` 整个目录拷到平板，**右键管理员**运行 `install-dby-batt.cmd`。

脚本会：检查设备 → 检查 testsigning → 导入证书 → 预置 `Start=3` → `pnputil /add-driver /install` → 显示状态。

### 步骤 4：重启一次，然后验证

```cmd
verify-batt.cmd
```

**成功的三个标志**：
1. `ACPI\DBYB0001` → `Status=OK, PC=0`
2. `Win32_Battery` 出现，`EstimatedChargeRemaining` 是合理百分比
3. **任务栏出现电池图标**

---

## §6 判读表

| 现象 | 含义 | 处理 |
|---|---|---|
| 设备 OK + WMI 有百分比 + 图标出现 | ✅ 完全成功 | 看 §7 判断实际充电功率 |
| 设备 OK 但 WMI 显示 `Charge=255` / 图标显示未知 | 驱动加载了，但 **SPMI 一笔都读不到** ← **不是成功** | 见 §8.0d（静默失败模式）与 §8.1 |
| 设备 `PC=10`（CM_PROB_FAILED_START） | **START 阶段失败** | 最常见是 `MapPhys` 返回 NULL（地址被占用）或 KMDF 版本不满足；查 `LiveKernelReports` |
| 设备 `PC=39`（CM_PROB_DRIVER_FAILED_LOAD） | **驱动镜像本身无法加载** | 几乎一定是 `battc.sys` 缺失（精简镜像），见 §5 步骤 0 |
| 设备 `PC=52` | 签名不认 | `bcdedit /set testsigning on` + 导入证书后重启；若 Secure Boot 开着则必须先关 |
| `ACPI\DBYB0001` 根本没有 | DSDT 未生效 | 回读校验 boot sha；确认刷的是 r68 |
| 蓝屏 / 起不来 | 极少见（DEMAND_START） | 安全模式卸载，或刷回 r67/r65 |

### §6.1 用电流数据判断是否已在快充

装好后看 `Rate` / 电流值（正=放电，负=充电）：

```cmd
powershell -NoProfile -Command "Get-CimInstance Win32_Battery | fl EstimatedChargeRemaining,BatteryStatus,DesignVoltage"
```

更精确的方式是读驱动上报的 `Rate`（mW）。判据：

| 充电电流 | 功率（按 4V） | 判定 |
|---|---|---|
| ≈ -300 ~ -500 mA | ~1.5 W | 涓流 / 被限流 |
| ≈ -1000 ~ -1500 mA | 4–6 W | 5V 常规充电 |
| ≈ -2000 ~ -2300 mA | 8–9 W | **已达到 dmesg 里的热限流值，说明硬件自主快充正常工作** |
| > -3000 mA | > 12 W | 已进入高压快充（意外之喜） |

**如果落在第三档，就说明"快充"其实一直在工作，只是以前 Windows 看不见。**
那时唯一要补的就是本驱动。

---

## §7 快充的后续路线（若实测电流确实被限死）

按投入产出排序：

1. **先试 PD 触发（零代码）**
   用支持 PD 的充电器 + C-to-C 线。PM8150B 的 TypeC 侧可能自主完成 9V 协商，
   不需要 Windows 参与。观察电流是否变大即可验证。

2. **写 HL7139 的 IINLIM（中等工作量）**
   `i2c@884000` 基址 `0x884000`，从机 `0x55`。
   需要：GENI I2C 驱动（或用现有 SPMI 类似的 MmMapIoSpace 直接操作 GENI 寄存器）
   + 逆向 HL7139 寄存器表（可从华为内核源码或 HL7139 datasheet 获得）。
   **风险**：写错充电寄存器可能损坏电池或充电 IC，必须逐位谨慎。

3. **SCP/FCP 快充（不建议）**
   需要完整的华为协议栈：PD 报文、SCP 握手、direct charge 状态机、温度/电流闭环。
   华为在 Linux 里用了 `huawei_charger` + `direct_charge_ic_manager` + `charge_pump` 一整套。
   移植到 Windows 是另一个量级的工程，且没有参考实现。

---

## §8 风险

### 8.0 二次核查已排除的项（2026-12-12 02:0x）

| # | 检查项 | 方法 | 结果 |
|---|---|---|---|
| 1 | `DBYB0001` 与已有自签驱动 HID 冲突？ | 列出 r68 DSDT 全部 `_HID` | ✅ 不冲突。`DBYB0001` 仅 1 次；另有 `DBYP0001`(Wi-Fi总线) / `DBYA0001`(音频) / `DBY6391`(蓝牙) / `DBYT3652`(触摸) |
| 2 | DSDT 是否占用 SPMI 地址，导致 `MmMapIoSpace` 冲突 | 搜 `0x0c440000` / `0x0e600000` / 全部 `Memory32Fixed` | ✅ **DSDT 里完全没有 SPMI 地址和 SPMI 设备节点**，Windows 不会把它分配给别的设备 |
| 3 | `dby-batt.sys` 的导入依赖 | 解析 PE 导入表 | ✅ `BATTC.SYS`(4 函数: InitializeDevice/Ioctl/Unload/StatusNotify) + `ntoskrnl`(10) + `HAL.dll`(1) + `WDFLDR`(5) |
| 4 | INF 结构是否合法 | `Inf2Cat` 签名性测试 | ✅ `Errors: None`，5 个 ARM64 OS 目标全过 |
| 5 | 实机当前是否已有电池设备 | 扫 `pnp-r54…r63.txt` 全部 12 份 | ✅ 匹配数全为 **0** —— 系统从未有过电池类设备，本次是首次尝试，无历史残留干扰 |
| 6 | install 脚本 batch 语法 | 括号配平 + 换行符 | ✅ 深度 0；CRLF 115/115 一致；`%%` 转义正确 |

### 8.0b 由此新增的前置检查

核查发现一个**会直接致命但此前没写进流程**的前提：
`elishbatt.sys` 静态导入 `BATTC.SYS`，且按 KMDF 1.31 链接。
实机诊断里电池设备数为 0，**无法从历史数据证明平板上存在 `battc.sys`**。

因此 `install-dby-batt.cmd` 已加 `[0/7]` 前置检查：
- `battc.sys` 不存在 → `exit /b 4`，提示需要同版本 ARM64 的 battc.sys
- `Wdf01000.sys` 版本 < 1.31 → `exit /b 5`，提示需按 KMDF 1.15 重编

这样失败时能立刻区分"没装进去"和"装进去但读不到电量"。

### 8.0c 三轮核查：把"驱动为什么能独立工作"这条链走通了（2026-12-12 02:0x）

前两轮只核对了表结构、导入表和文件存在性，**并没有证明 `elishbatt` 脱离 `elishpwr` 真能工作**。
第三轮直接读源码 + 真机 iomem + PE 头，逐项落实：

| # | 关键问题 | 证据 | 结论 |
|---|---|---|---|
| 1 | `elishbatt` 靠什么拿到 SPMI 访问权？会不会依赖父设备接口？ | `elishbatt.c:299-300` —— `MmMapIoSpaceEx(0x0c440000, 0x1100)` / `(0x0e600000, 0x10000)`，**硬编码物理地址**，既不用 `WdfFdoInitQueryProperty`，也不取任何 GUID interface | ✅ **完全自足**，绑到 `ACPI\DBYB0001` 不需要任何前置驱动 |
| 2 | `elishpwr` 会先替它初始化 arbiter 吗？ | `elishpwr.c:218-232` —— 同样是只读探测：映射 → 读几笔 → **立刻 `MmUnmapIoSpace`**，全文件无任何 arbiter 配置写入 | ✅ arbiter 是 XBL/UEFI 阶段配好的，Windows 侧双方都只是"消费者" |
| 3 | DBY 的 SPMI 区域地址/大小是否与代码常量一致？ | 真机 `/proc/iomem`：`0c440000-0c4410ff : core`、`0e600000-0e6fffff : obsrvr` | ✅ 与 `SPMI_CORE=0x0c440000 SZ=0x1100` / `SPMI_OBS=0x0e600000 SZ=0x10000` **逐字节吻合** |
| 4 | DBY 的 PM8150B 也是 SID 2 吗？ | live DTS `qcom,pm8150b@2 { reg = <0x02 0x00> }` | ✅ SID=2。`SpmiApid(sid2, 0x4009)` → PPID `0x0240`，正是 `known[0]` |
| 5 | `ELISH-PM8150B-FG` 会不会造成固定设备名冲突？ | 二进制为 UTF-16、紧邻 `GUID_DEVICE_BATTERY` 与 `"Xiaomi"`；源码 `elishbatt.c:165` 将其用于 `BatteryUniqueID` | ✅ 只是 `BATTERY_INFORMATION` 的 UniqueID 字符串，**不是 `\Device\` 固定名**，无 `STATUS_OBJECT_NAME_COLLISION` 风险 |
| 6 | PE 头有没有 `FORCE_INTEGRITY`（那会要求 EV 签名）？ | `DllCharacteristics = 0x4160` = GUARD_CF + NX_COMPAT + DYNAMIC_BASE + HIGH_ENTROPY_VA，**不含 0x0080**；OSVersion/SubsystemVer 均 `10.0` | ✅ 自签 + testsigning 可用 |
| 7 | r68 相对 r67 是否只动了 DSDT？ | 逐字节比对：3 个差异块 `0x240-0x253`(20B，boot header `id[8]` 哈希) / `0xF0D0`(10B，FD 头) / `0xB57DC-0x1040E0`(LZMA 流) | ✅ 无意外改动；DSDT 改动导致整段压缩流变化属正常 |
| 8 | AML 里 `DBYB0001` 是 String 还是 EISAID？ | `5B 82 24 "BATT"` → `08 5F 48 49 44` → `0D "DBYB0001" 00` | ✅ `0x0D` = StringPrefix + ASCII + NUL。Windows 生成硬件 ID `ACPI\DBYB0001`，与 INF 匹配 |

**由此确立两个此前含糊的判断**：

- `elishbatt.sys` **不是**"必须挂在 elishpwr 子 PDO 下的驱动"，它是一个完全自足的 battc miniport。改 INF 绑定任意 `ACPI\*` 设备即可。
- SPMI 能否读通，**取决于本次启动 UEFI 有没有把 APID 表配好**，与装哪个驱动无关。

### 8.0d 一个会被误判成"成功"的失败模式（重要）

`elishbatt.c:193-196`：

```c
if (!s.ok) {
    bs->Capacity = BATTERY_UNKNOWN_CAPACITY;
    bs->Voltage  = BATTERY_UNKNOWN_VOLTAGE;
    bs->Rate     = BATTERY_UNKNOWN_RATE;
    return STATUS_SUCCESS;      /* 仍然是 SUCCESS */
}
```

**SPMI 一笔都读不到时，设备依然是 `Status=OK, PC=0`**，只是所有值变成 UNKNOWN。

所以判读必须分三层（`install-dby-batt.cmd` 结尾已写入这段）：

| 现象 | 含义 |
|---|---|
| 设备 OK + `Win32_Battery` 有真实数字 | **真正成功** |
| 设备 OK + `Charge=255`（UNKNOWN） | **驱动加载成功，但 SPMI 读失败** ← 不是成功 |
| 设备 Error（10 / 39 / 52） | 加载失败：39=battc 缺失，52=签名，10=初始化失败 |

只看"设备管理器没有感叹号"会得出错误结论。

### 8.0e 本轮修掉的两个脚本缺陷

1. **testsigning 开启可能进入死循环**：Secure Boot 开启时 `bcdedit /set testsigning on` 会失败，
   而旧脚本不检查返回值就直接提示"重启再跑"，重启后仍是 OFF。
   现已改为：先读 `HKLM\SYSTEM\CurrentControlSet\Control\SecureBoot\State\UEFISecureBootEnabled`，
   检查 `bcdedit` 的退出码，失败时明确提示"Secure Boot 阻止 test-signing，需先关 Secure Boot"。
2. **`Charge=255` 会被当成异常值**：安装脚本的 WMI 输出现会把它显式标注为
   `255-UNKNOWN(gauge not readable)`，而不是裸数字。

### 8.0f 四轮核查：三个"看似该做、实际不该做"的项（2026-12-12 02:2x）

这一轮专门验证三个"凭直觉会觉得缺了就会坏"的东西，结论**都是不需要动**：

| # | 直觉上缺了什么 | 实际验证 | 结论 |
|---|---|---|---|
| 1 | DSDT 没有 AC Adapter（`ACPI0003`），任务栏会不会不显示"已接通电源"？ | **elish 原厂 DSDT 同样没有** `ACPI0003`、也没有任何 ACPI 电池节点（`grep PNP0C0A` = 0）。它完全靠 `elishbatt` miniport，而作者明确说"任务栏电量图标与 WMI BatteryStatus"工作正常 | **不要加**。`elishbatt` 的 `QueryStatus` 在 `s.online` 时置 `PowerState = BATTERY_POWER_ON_LINE`，battc 据此推断 AC 在线。硬加 `ACPI0003` 反而要求 `_PSR` 返回真实状态，而 ACPI 方法**无法读 SPMI 寄存器** → 只能假报，比不加更糟 |
| 2 | `BATT` 会不会和表里别的对象重名 | 全文搜 `\bBATT\b` 只有 **1 处**（即新增的 `Device (BATT)`），无 `Name (BATT)` / `Method (BATT)` / Field 同名 | **无冲突** |
| 3 | `BattTimer` 每 15 s 在 DISPATCH_LEVEL 调 `Sample()`（内含 `KeStallExecutionProcessor` 忙等），会不会拖垮系统？ | `elishbatt.c:269-274`：timer **只调 `BatteryClassStatusNotify`**，**完全不读寄存器**。真正的 `Sample()` 由 battc 发 IOCTL 进来时才执行（`QueryStatus` / `QueryInformation`） | **不存在"定时忙等"**。每 15 s 仅发一次通知，代价可忽略 |

另外把 `dby-batt.inf` 与 `elishbatt.inf` 逐段对照，**结构完全一致、无遗漏段**：

| 段 | elish 原版 | dby-batt | 是否一致 |
|---|---|---|---|
| `[Version]` | `Class=Battery` / `ClassGuid={72631e54…}` / `PnpLockdown=1` | 同 | ✅ |
| `[DestinationDirs]` / `[SourceDisksNames]` / `[SourceDisksFiles]` | `DefaultDestDir=13` | 同 | ✅ |
| `[Manufacturer]` | `%Mfg% = Std,NTARM64.10.0...16299` | 同 | ✅ |
| `[Std.NTARM64.10.0...16299]` | `%Desc% = Batt_Inst, <硬件ID>` | 同（ID 换成 `ACPI\DBYB0001`） | ✅ |
| `[Batt_Inst.NT.Services]` | `AddService` / `StartType=3` / `ErrorControl=1` | 同 | ✅ |
| `[Batt_Inst.NT.Wdf]` | `KmdfLibraryVersion = 1.31` | 同 | ✅ |

elish 的 `DriverVer` 是 `12/07/2026,18.45.48.638`（四段式，与其 `.sys` 的 `TimeDateStamp 2026-12-07 10:45` 对应）；
我们用 `12/10/2026,1.0.0.1` —— 均为过去日期，不会触发 `pnputil` 的"驱动日期在未来"拒绝。

### 8.1 FG 是否已被初始化（最大不确定性）

UEFI 有 `huawei_edk2_charger { poweron_charger_enable = <0x01>; status = "ok" }`，
说明**开机阶段 UEFI 会读电量来显示充电图标**，因此 FG 大概率已初始化。

但仍有两种可能：
- UEFI 只在检测到充电器时初始化 FG，**拔掉充电器冷启动**时 FG 可能是关的 → SOC 读回 0 或全 0xFF。
- FG 的 SRAM/profile 需要 Linux 驱动加载后才完整 → 只读 `0x4009` 可能够用（它是硬件实时寄存器）。

**如果第一次读数无效**：插上充电器再重启一次，或让设备先跑一段 Android 再进 Windows。
后续可在 v1.0.0.2 里加"FG 使能"写操作（`0x4000` 区的 `FG_EN` 之类），但需要先确认寄存器语义。

### 8.2 SPMI 地址冲突

`0x0c440000` / `0x0e600000` 若被 Windows 其他驱动（如 qcppx、qcpep）占用，`MmMapIoSpaceEx` 会返回 NULL。

**这个风险已被实证排除了大半**：

- DSDT 里完全没有这两个地址，也没有任何 SPMI 设备节点（§8.0 第 2 项）
- 真机 `/proc/iomem` 显示它们由 `spmi-pmic-arb` 以 `core` / `obsrvr` 名义认领，
  属于 **MMIO 区而非 RAM**；`MmMapIoSpaceEx(..., PAGE_NOCACHE)` 对 MMIO 是合法操作
  （反过来，若该区域被标成 RAM，`PAGE_NOCACHE` 映射才会被拒绝 —— 目前无此证据）
- elishbatt 在 elish 上与 qcpep 共存无问题，DBY 同 SoC，风险低

若真失败，症状是 `BattPrepare` 返回 `STATUS_INSUFFICIENT_RESOURCES`（`elishbatt.c:301`），
设备进入 **PC=10（CM_PROB_FAILED_START）**。

> ⚠️ 此处更正 §8.2 早期版本的一个错误：先前写"症状是 PC=39"。
> PC=39 是 `CM_PROB_DRIVER_FAILED_LOAD`，指**驱动镜像本身无法加载**，典型原因是 `battc.sys` 缺失；
> 映射失败属于 START 阶段失败，是 **PC=10**。

### 8.2b 与 dby-touch 共享同一个 SPMI arbiter（实测比对的副作用）

`dby-touch` **早就在用同一个 SPMI arbiter v5 observer 通道**读音量/电源键
（`dby-touch.c:147-154` 定义、`1761-1776` 映射、`1363-1368` 轮询），每约 24 ms 读一次。
装上 `dby-batt` 后，两个驱动会**同时访问同一块硬件**。逐项对照如下：

| 项 | dby-touch | dby-batt (elishbatt) | 是否冲突 |
|---|---|---|---|
| `SPMI_CORE_PA` | `0x0C440000` | `0x0c440000` | 同址，但两者**只读扫描 APID 表**、从不写 → 无冲突 |
| `SPMI_CORE_SZ` | `0x1200` | `0x1100` | 各自独立映射，互不可见 → 无冲突 |
| `SPMI_OBS_PA` | `0x0E600000` | `0x0e600000` | 同址；`MmMapIoSpaceEx` 允许重复映射同一物理区、各得虚拟地址 → 无冲突 |
| `SPMI_OBS_SZ` | `0x20000` | `0x10000` | 同上，无冲突 |
| 目标 PMIC | **SID 0**（PM8150）：PPID `0x0008`(PON) / `0x00C5`(GPIO6) | **SID 2**（PM8150B）：PPID `0x0240` | **不同 APID** → 各用 `0x80*apid` 独立寄存器窗口 → 无冲突 |
| CMD 的 owner 位 | `1u << 27`（EE=1） | `15u << 27`（EE=15，同 Linux `SPMI_SPECIAL_EE`） | APID 不同，落在不同寄存器，不会互相覆盖 → 无冲突 |
| 读失败重试 | **无**（单次） | **5 次**（间隔 200 µs） | 见下 |

**结论：硬件资源层面不冲突**（不同 PMIC、不同 APID、不同寄存器窗口）。

**唯一真实副作用**：两者共用 arbiter 的事务通道。`dby-batt` 每 15 s 读 6 个寄存器，
`dby-touch` 每 ~24 ms 读 2 个。碰撞窗口很窄（<1 ms / 15 s），且 `dby-batt` 有 5 次重试会自愈；
但 `dby-touch` **没有重试**，一旦那一刻撞上，表现为
**"偶发一次音量键没反应，再按一次就好"**。

这可以解释（并可能略微加重）用户此前反馈的"音量偶尔失灵"。
若实测明显，v1.0.0.2 有两个低成本选项：

- 把 `dby-batt` 的 `POLL_MS` 从 `15000` 放宽到 `60000`（电池 SOC 变化慢，15 s 本就过剩）；
- 或给 `dby-touch` 的 `SpmiObsRead` 加 2~3 次重试（需重编 `dby-touch`）。

**不要**为了这个去改 `elishbatt` 的 SPMI 读逻辑 —— 那部分已与 DBY 寄存器表逐项对上。

### 8.3 与 PEP 的相互影响

r68 = r67 + BATT，PEP0 仍存在且仍是 **code 32（服务被禁用）**。
装电池驱动不会改变 PEP 状态。两者独立。

**建议**：先把电池跑通，再单独处理 PEP 的 `Start=4 → 3`。不要一次动两个变量。

### 8.4 回滚

| 层级 | 操作 |
|---|---|
| 驱动 | `sc config dbybatt start= disabled` 或 `pnputil /delete-driver` 删包 |
| 镜像 | 刷回 r67（保留 PEP0 实验）或 r65（干净基线） |

---

## §9 待办（给下一个接手的人）

> **静态检查已收敛。** 四轮核查覆盖了 DSDT 结构/AML 编码/Scope 归属/命名唯一性、
> 驱动导入表/PE 头/INF 签名性/硬件 ID 匹配、SPMI 地址与真机 `iomem` 逐字节比对、
> SID/PPID/APID 路径、依赖链、与 dby-touch 的 SPMI 共存、INF 逐段对照、
> 两个脚本的语法与换行。**继续纯静态复查不会产生新结论**，剩下的必须上机。

1. **先跑零成本前置检查（不用刷机）** —— 在平板管理员 cmd 里：

   ```cmd
   dir C:\Windows\System32\drivers\battc.sys
   powershell -NoProfile -Command "(Get-Item C:\Windows\System32\drivers\Wdf01000.sys).VersionInfo.FileVersion"
   ```

   - `battc.sys` 不存在 → 先补（见 §5 步骤 0），否则刷了也只会 `PC=39`
   - KMDF 版本 < 1.31 → 需按 1.15 重编，否则 `PC=10`

2. **刷 r68 + 装驱动 + 跑 `verify-batt.cmd`**，按 §6 判据区分"真成功 / 静默失败 / 加载失败"。
3. 若 WMI 显示 `255-UNKNOWN` → 按 §8.1 排查（先试**插着充电器重启**）。
4. 若成功 → 用 §6.1 的电流判据确认实际充电功率，决定是否要做 §7 第 2 步。
5. 编译 v1.0.0.2 修正容量与品牌字符串（27.5 Wh / DBY / Huawei）。
   参考 `native_build/dby-touch/dby-touch.vcxproj` 的工程结构，
   源码基础是 `elish_repo/Sources/elish-batt/elishbatt.c`，只需改：
   ```c
   #define DESIGN_MWH  27500    /* 7150 mAh x 3.85 V, was 34300 */
   #define DESIGN_MV   3850
   ```
   `BatteryDeviceName` → `L"DBY Battery"`，`BatteryManufactureName` → `L"Huawei"`。
   若 §8.2b 的 SPMI 碰撞实测明显，顺手把 `POLL_MS` 从 `15000` 放宽到 `60000`。
   **不要动 SPMI 读逻辑**，那部分已验证与 DBY 寄存器表一致。
   **不要加 `ACPI0003`**，理由见 §8.0f 第 1 项。

---

*本文档中所有硬件参数取自真机 live DTS 与真机 dmesg，不是推测。*
*镜像与驱动包均已构建并校验；r68 **已于 2026-12-12 凌晨刷入实机**，*
*当前状态与故障分析见 `../HANDOFF_DBY_2026-12-12.md`。*
