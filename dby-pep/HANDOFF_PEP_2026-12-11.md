# 华为 MatePad 11 (DBY-W09) WoA — 高通 PEP 移植交接文档

> 生成时间：2026-12-11 23:45
> 适用对象：接手的下一个 AI / 工程师
> 阅读方式：**先看 §0 和 §7**，需要背景再看 §1–§6。

---

## §0 一句话现状 + 立刻要做的事

**ACPI 层已经打通，驱动层卡在一个被禁用的服务上。**

- 镜像 `Mu-dby_w09.r67-pep-full.img`（完整 PEP0，DSDT 283,112 B）**已刷入并读到回读校验通过**。
- Windows 里 `ACPI\DBYP0001`（Wi-Fi 总线）**Status=OK** → 这是 DSDT 被完整加载的铁证。
- `ACPI\QCOM2519`（PEP0）**存在**，`Status=Error`，`Problem=CM_PROB_DISABLED_SERVICE (32)`，`Service=qcpep_8480`。
- `ACPI\QCOM2527`（ABD）**完全不出现**，原因是它声明了 `_DEP → \_SB.PEP0`，依赖设备失败就不建节点。

**立刻要做的第一步（还没执行）**：把 `qcpep_8480` 服务的 `Start` 从 4（disabled）改回 3（demand），然后重启设备节点或重启系统。

```cmd
sc config qcpep_8480 start= demand
sc qc qcpep_8480
pnputil /restart-device "ACPI\QCOM2519\2&DABA3FF&0"
```

若 `pnputil /restart-device` 不支持，直接重启系统。

**判读**：
- `Status=OK` → PEP 真跑起来了，接着看 ABD 是否跟着出现（大概率会）。
- `Problem=10 / 43` → 驱动加载或初始化失败，看 `C:\Windows\LiveKernelReports`。
- `Problem=52` → 签名失效，需 `bcdedit /set testsigning on` + 导入证书后重启。
- **蓝屏 `0xA0`** → PEP 访问了 DBY 不存在的设备（`GPMD`/`CPMX` 引用 GPU/camera）。进安全模式把服务禁回 4，或重刷 r65（§9）。

---

## §1 任务背景

| 项 | 值 |
|---|---|
| 设备 | 华为 MatePad 11，型号 DBY-W09 |
| SoC | 高通 SM8250（kona） |
| 系统 | Windows on ARM（WoA） |
| 参照 | 小米平板 5 Pro（elish）的 WoA 包 `lgs3137/windows_oem_xiaomi_elish` + 华为原厂内核源码 / DBY Linux DT |
| 已完成 | USB 键鼠、触摸、磁吸蓝牙键盘、USB 有线键盘、**Wi-Fi（自签虚拟 PCI 总线驱动）**、音频 |
| 本次目标 | 移植高通平台电源管理 **PEP**（`ACPI\QCOM2519`） |

### PEP 是什么、为什么值得做

PEP = Power Engine Plug-in。Windows 电源框架（PoFx）留给芯片厂商的扩展点，负责：
CPU 性能/空闲状态、SoC 电源域（GDSC）开关、设备 D0ix、Modern Standby。

**对后续的意义**：Adreno GPU 驱动移植依赖 GDSC 与时钟基础设施，PEP 是前置条件。
**但对当前桌面卡顿没帮助**——卡顿是缺 Adreno WDDM 驱动（走 WARP 软件渲染），别指望装 PEP 治卡。
历史遗留：早期为点亮 USB/Wi-Fi，全部绕开了 PEP，属应急绕路，不是终点。

### PEP 相关的三个 ACPI 设备（本方案自定义组合）

| ACPI 设备 | HID | 驱动 | 作用 |
|---|---|---|---|
| `\_SB.PEP0` | `QCOM2519`（`_CID = PNP0D80`） | `qcpep.sys` | PEP 本体，`PPPP(57)`/`PRRP(27)` 资源包 + 6 中断 + 3 内存窗口 |
| `\_SB.ABD` | `QCOM2527` | `qcabd.sys` | ACPI Bridge Device，提供 `ROP1` GenericSerialBus 区域 |
| `\_SB.WFBS` | `DBYP0001` | `dby-wifibus.sys` | 自签虚拟 PCI 总线（Wi-Fi 用，**已 OK**） |

---

## §2 实机当前精确状态

以下为 2026-12-11 23:37 的真实输出，可直接作为基线。

### 2.1 设备枚举

```
Status Class  InstanceId                FriendlyName
------ -----  ----------                ------------
Error  System ACPI\QCOM2519\2&DABA3FF&0 Qualcomm Power Engine Plug-in Device (SM8250)
OK     System ACPI\DBYP0001\0           Huawei MatePad 11 PCIe0 Wi-Fi Bus (QCA6391)
```

- `ACPI\QCOM2527` **无记录**（完全没枚举）。
- 注意 PEP0 的 FriendlyName 是 `Qualcomm Power Engine Plug-in Device (SM8250)`：
  **ACPI 表里没有 `_STR`，这个名字来自某个 INF** → 说明 DriverStore 里已有一个 qcpep 驱动包绑上了它。

### 2.2 PEP0 的失败原因

```
Problem=CM_PROB_DISABLED_SERVICE  Service=qcpep_8480
Desc=A driver (service) for this device has been disabled. An alternate driver may be providing this functionality. (Code 32).
Status=Error
```

**这不是签名问题、不是加载失败，是服务启动类型被设成 4（SERVICE_DISABLED）。**
最可能是 12-07 那次调试的遗留（当时 PEP 一加载就 `0xA0`，就把服务禁掉了）。

### 2.3 为什么 ABD 不出现

`r67` DSDT 里 `Device (ABD)` 自己声明了：

```asl
Device (ABD) {
    Name (_DEP, Package (One) { \_SB.PEP0 })   // ← 单向 PnP 依赖
    Name (_HID, "QCOM2527")
    Alias (\_SB.PSUB, _SUB)
    Name (_UID, Zero)
    OperationRegion (ROP1, GenericSerialBus, Zero, 0x0100)
    Name (AVBL, Zero)
    Method (_REG, 2, NotSerialized) { If ((Arg0 == 0x09)) { AVBL = Arg1 } }
}
```

而 **PEP0 没有任何 `_DEP`**。所以依赖链是单向 `ABD → PEP0`。
PEP0 处于 Error → Windows 不给 ABD 建节点。

`ABD` 与 elish 原厂定义**逐字节相同（19 行 / 603 B）**，不是我们改坏的。

### 2.4 设备连接信息

| 项 | 值 |
|---|---|
| adb 序列号 | `W3VBB21724204537` |
| adb 可执行文件 | `native_build/platform-tools64/platform-tools/adb.exe` |
| 刷机需设备处于 | recovery（`adb devices` 显示 `recovery`） |

---

## §3 今天做过的三版镜像

### r65（基线，不是本次产物）

`Mu-dby_w09.r65-wifibus-audio.img`，10,067,968 B，sha `bbb40ef7ff46225f366001b72f41d6a36cd5e0f69d9a006a125b9561a610b7fd`

内容：USB + 触摸 + 蓝牙 + **Wi-Fi 虚拟总线（WFBS）** + 音频（AUD0）。**没有 PEP0/ABD。**
这是**回滚镜像**，任何时候刷回它都能恢复到"除 PEP 外一切可用"。

### r66（失败样本，仅作对照，不要刷）

`Mu-dby_w09.r66-pep.img`，sha `3f000244cd97d819fc53505b90a36f6d39c7d06ddac96179ced9e9f0fd224bd2`

从**被裁剪过的 closure 表**里搬了 `Device(PEP0)` + `Device(ABD)`，AML 只有 **8,376 B**。

**致命缺陷**：缺 `Method (PEPH)`。`make_elish_k.py:39-40` 原文明确：

> PEP0.PEPH returns the PEP's own hardware ID as a string ("ACPI\VEN_QCOM&DEV_0519");
> qcpep compares it with its device ID and fails AddDevice with STATUS_NO_SUCH_DEVICE (code 31) on a mismatch.

装了必然 code 31。**不要再走"裁剪版 PEP0"这条路。**

### r67（当前刷入，正确版本）

`Mu-dby_w09.r67-pep-full.img`，10,067,968 B，sha `466433fc2d06d846719f9773288641aeece1d4d8944c86b478fd08cb9f1dc4d0`

= r65 基线 + **完整 PEP0（16 个块 = `Device(PEP0)` ×1 + `Scope(\_SB.PEP0)` ×15，共 65,515 行 ASL / 2,749,311 B）**，AML **283,112 B**，编译 0 Errors。

构建脚本：`native_build/dby-pep/build_r67_pep_full.py`（WSL + iasl，可复现，输出 sha 与上面一致）

---

## §4 已验证的硬事实（附证据，可信任）

这些结论都做过实测或逐字节比对，后面的工作可以直接建立在其上。

| # | 事实 | 证据 |
|---|---|---|
| 1 | **DSDT 已被 Windows 完整加载** | `ACPI\DBYP0001` Status=OK；它是 r67 DSDT 里的 `Device(WFBS)` |
| 2 | PEP0 在 `\_SB` 下，路径 `\_SB.PEP0` | 缩进层级：`Scope(_SB)` 4 空格，`Device(PEP0)` 8 空格 |
| 3 | PEP0 **没有 `_STA`** | 统计为 0 次 → 默认 0x0F，设备一定被创建 |
| 4 | PEP0 `_HID=QCOM2519`、`_CID=PNP0D80` | DSDT 第 2、3 行 |
| 5 | `PEPH` 返回 `ACPI\VEN_QCOM&DEV_2519` | elish 原厂与 r67 **逐字一致**（注释里说的 `DEV_0519` 是 pipa 的旧值，elish 出厂已修好） |
| 6 | `ABD` 与 elish 原厂 **逐字节相同** | 19 行 / 603 B，含 `_DEP` / `ROP1` / `_REG` |
| 7 | `PEP0._CRS` 与 elish 原厂一致 | 空白归一化后 **1769 字符完全相同** |
| 8 | `_CRS` 是 **6 个中断** + 3 个 Memory32Fixed | `0x21A / 0x21B / 0x21C / 0x21D / 0x25 / 0x265` |
| 9 | 其中**只有 `0x25` 有 DT 证据** | DBY DT `rsc@18200000` 的 `interrupts=<0,5,4>` → SPI5+32 = 0x25 |
| 10 | `0x18220000` / `0x0C300000` 有 DT 证据 | DBY DT `rsc@18200000` 第 3 段 / `qmp-aop@c300000`（`reg=<0xc300000 0x1000>`） |
| 11 | `PPPP=57` / `PRRP=27` 正确 | `Package(N)` 声明值 = 实际元素数；`61/33` 会让 qcpep 报 `0xC014000F` |
| 12 | DSDT 表头身份未被改坏 | 三个镜像均 `QCOMM / SM8250 / rev3 / INTL 20230628`，仅 length+checksum 变 |
| 13 | 283 KB DSDT 塞得回 8 MB FD | `repack()` 用 `grow=True` 重压 LZMA，镜像仍 10,067,968 B，其余 FFS 逐字节不变 |
| 14 | `qcabd.sys` 不依赖 SCM/GLINK | 导入表只有 `ntoskrnl.exe` + `WDFLDR.SYS` |
| 15 | `qcpep.sys` 是 KMDF | 静态导入 `WDFLDR.SYS`（所以 INF 可不写 `KmdfService`） |
| 16 | 最小依赖链 = PEP0 + ABD + qcpep.sys + qcabd.sys | PEP0 全段共 **39 个外部 `\_SB` 引用**（27 个 `TZ*`、`AGR0`、`SVMJ`、`ABD`、`DPP0/1`、`MPP0/1`、`PLST`、`PSUB`、`SOID`）。但**只有 `ABD.ROP1` 是静态 `Field` 引用（表加载期必须存在）**，其余全在方法体内懒执行，`External` 声明即可编译通过。r65 已有后 7 个对象 |
| 17 | PEP0 里 6 处 "PMIC" 是**字符串**不是设备引用 | 形如 `"PPP_RESOURCE_ID_PMIC_GPIO_DV1"`，不产生命名空间依赖 |
| 18 | 不需要 SCM(`QCOM250B`) / GLINK(`QCOM258D`) | `PEP0._CRS` 直接给 AOP MSGRAM `0x0C300000`，是直连不是走 GLINK 转发；r67 里这两个节点也不存在 |

### 4.1 关于 `_CRS` 里那 5 个"无证据"中断

`0x21A / 0x21B / 0x21C / 0x21D / 0x265` 在 DBY DT 里找不到独立来源
（DBY 的 AOP 走 mailbox，不是 SMP2P）。但 `qcpep.sys` 是按 elish 资源布局读的，
**给少了可能索引越界**，所以按 elish 原样保留。

若实机出现中断风暴（表现为某个 IRQ 计数暴涨、CPU 占用飙高），再考虑裁剪。
r66 的 `build_r66_pep.py` 顶部曾有 `TOGGLE_DROP_UNVERIFIED_IRQ` 开关，r67 脚本没有，
需要的话自行加。

---

## §5 踩过的坑（**不要重复**）

### 5.1 关于 PEP 的

| 坑 | 结论 |
|---|---|
| 在 **WinPE 里** `pnputil` 在线加载 PEP | 必崩 `0xA0`。PEP 是 KMDF + 早期加载，PE 电源框架不完整。**只能在正常 Windows 里装** |
| 用裁剪版 PEP0（r66 路线） | 必 code 31（缺 `PEPH`）。**必须完整搬运 16 个块** |
| 以为 ACPI 路线能修 `pci.sys` 的 code 12 | 已彻底封死。Wi-Fi 最终靠 `dby-wifibus` **把 pci.sys 从链路里踢出去**才解决，不是修资源 |
| 以为"没有 ITS 就只能 INTx" | 错。SM8250 的 MADT **GIC MSI Frame（Type 0x0D）** 能给 PCIe 端点发 MSI |
| `--qpep-crs` 里的 `0xA1/0x1A5/0x40/0x41` | 是 **pipa(SM8150) 专用**，elish DSDT 里出现 0 次。不适用 |
| 担心 UFS 被 PEP 拖死 | r66/r67 的 `UFS0` **没有 `_DEP`**，不存在此风险（elish 原厂才有） |
| 用 elish 的 WDKTestCert 签包 | 不必要。**复用 `dby-test-ca`**（平板早已信任它，因为 dby-touch/bt/wifibus 都用它），不新增信任锚 |
| INF 里 `StartType=0`（BOOT_START） | 必须改成 **3（DEMAND_START）**。BOOT_START 失败 = 开不了机；DEMAND_START 失败 = 只是设备带感叹号 |
| 安装顺序"先 ABD 后 PEP" | **反了**。`ABD._DEP → PEP0`，先装 ABD 会让它停在 code 51。正确顺序 **PEP0 先、ABD 后** |

### 5.2 我自己说错、已被推翻的判断（供参考，避免误信旧结论）

- ❌ 曾把 `_CRS` 说成"5 个中断"——实际 **6 个**，漏了 `0x265`。
- ❌ 曾质疑 `PEPH` 的 code 31 注释"是我编的"——**注释真实存在**于 `make_elish_k.py:39-40`，
  当时只 grep 了文件头文档字符串没搜到函数体注释。
- ❌ 曾把"阶段 A 判据"定为"看到两个 code 28 未知设备"——**错的**。
  PEP0 的 `_CID=PNP0D80` 会被 **Windows 自带的 inbox PEP 驱动**接管，
  设备显示在「系统设备」里且状态正常，**根本不会变成感叹号**。

---

## §6 产物清单（路径 + 哈希）

工作根目录：`D:\workbuddy\2026-11-25-22-04-11`

### 6.1 镜像

| 文件 | 大小 | SHA-256 | 说明 |
|---|---|---|---|
| `native_build/entry_diag/Mu-dby_w09.r67-pep-full.img` | 10,067,968 | `466433fc2d06d846719f9773288641aeece1d4d8944c86b478fd08cb9f1dc4d0` | **当前刷入**，完整 PEP0 |
| `native_build/entry_diag/Mu-dby_w09.r65-wifibus-audio.img` | 10,067,968 | `bbb40ef7ff46225f366001b72f41d6a36cd5e0f69d9a006a125b9561a610b7fd` | **回滚用** |
| `native_build/entry_diag/Mu-dby_w09.r66-pep.img` | 10,067,968 | `3f000244cd97d819fc53505b90a36f6d39c7d06ddac96179ced9e9f0fd224bd2` | 失败样本，勿刷 |

### 6.2 DSDT 源与构建

| 文件 | 说明 |
|---|---|
| `native_build/dby-pep/build_r67_pep_full.py` | **r67 可复现构建脚本**（WSL + iasl） |
| `native_build/dby-pep/build_r66_pep.py` | r66 脚本（含 `TOGGLE_DROP_UNVERIFIED_IRQ` 开关，可参考） |
| `native_build/dby-pep/exp/r67-full.dsl` | 完整 ASL，2,767,220 B |
| `native_build/dby-pep/exp/r67-full.aml` | 编译产物，283,112 B |
| `native_build/dby-pep/exp/pep0_full_seg.asl` | 从 elish 抽取的 PEP0 全部块，2,749,311 B |
| `native_build/dby-pep/r66-pep.dsl` / `.aml` | r66 对照 |
| `native_build/entry_diag/patch_dsdt_into_boot.py` | **核心回填工具**：只替换 FD 里的 DSDT，其余逐字节保留，自带全量回读断言 |
| `native_build/kep-guard-stage/make_uefi_landscape.py` | FV / LZMA / boot header 解析库 |

### 6.3 驱动包（`native_build/dby-pep/drv/`）

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `qcpep.sys` | 3,486,128 | `927e30686170a13db30e8bcaca9f6048fc20288d4d8873367cfc6ea27489921b` |
| `qcpep8250.inf`（**StartType 已改 3**） | 3,478 | `16603929f8b28ac27e0336436b65198715b279495633e844b59312e8f6868e26` |
| `qcpep.cat`（Inf2Cat 重生成 + `dby-test-ca` 签名） | 2,598 | `af5ec88d07f78389ef35ecfb3a7a072b7de8e78b339443f08bd69c3e35cde66a` |
| `qcabd.sys` | 43,624 | `f8c5844a1e172efe1d3671c86de1f75ce273937b2fc4acf1be8536bcdbf1a986` |
| `qcabd.inf`（原本就是 StartType=3） | 3,942 | `de3e2a39e6ce634d28182ed58cbbb1774563c617fd926bdb3e8f0ecd513834d1` |
| `qcabd.cat`（重签） | 2,581 | `18e9c45f5c2c1a7da5cc9c0754cbcdbb049a4d649fd4ab51c1c4ecf43545f2e1` |
| `dby-test-ca.cer` | 790 | `ea14de53378da0f9b47ff5b422ebf8b8ad1b231517eb9480b873240c4bc97fd5` |

**关键约束**：`qcpep.cat` 的哈希绑定**当前这份 INF**。以后任何手工编辑 INF，都必须重跑
`Inf2Cat` + `signtool`，否则 cat 立即失效。

`native_build/dby-pep/backup/` 存原始件（`qcpep8250.orig.inf`、`qcpep.elish.cat`、`qcabd.elish.cat`、`ElishTestDriverCert.cer`）。

### 6.4 安装 / 验证 / 回滚脚本

| 文件 | 作用 |
|---|---|
| `native_build/dby-pep/install-pep.cmd` | 7 步安装：检查设备 → testsigning → 导入证书 → 预置 Start=3 → **先 PEP0** → **后 ABD** → 汇总 |
| `native_build/dby-pep/verify-pep.cmd` | 设备状态 + 服务状态 + DriverStore + 事件日志 |
| `native_build/dby-pep/rollback-pep.cmd` | 停服务 + 从 DriverStore 删除两个包 |
| `native_build/linux_root/flash_boot_r67.sh` | 设备端刷写脚本（含 sha 校验 + 回读校验） |
| `native_build/dby-pep/README.md` | 完整背景 + 证据链（比本文更细，可交叉阅读） |

### 6.5 参照资料

| 路径 | 说明 |
|---|---|
| `elish_repo/Platform/Kona/04_ACPI/qcabd.inf` / `.sys` | ABD 驱动来源，绑定 `ACPI\QCOM2527` |
| `elish_repo/Platform/Drivers/01_elish-pep/` | PEP 驱动来源 |
| `elish_repo/Mu-Silicium/Silicium-ACPI/Platforms/Xiaomi/elish/make_elish_k.py` | **DSDT 生成逻辑**，`PEPH` 注释在此 |
| `native_build/entry_diag/elish-merge-r1/in/elish-DSDT.dsl` | elish 原厂 DSDT 反编译（PEP0 在 982 行起） |
| `native_build/entry_diag/Mu-dby_w09.r65-wifibus-audio_unpack/dtb.dtb` | DBY 原厂设备树（`_CRS` 证据来源） |

---

## §7 下一步：决策树

### 7.1 第一优先：解除 qcpep_8480 的禁用

```cmd
sc config qcpep_8480 start= demand
sc qc qcpep_8480
pnputil /restart-device "ACPI\QCOM2519\2&DABA3FF&0"
```

（`restart-device` 不支持则重启系统）

然后查状态：

```cmd
powershell -NoProfile -Command "$d=Get-PnpDevice -InstanceId 'ACPI\QCOM2519\2&DABA3FF&0'; 'Status={0} Problem={1} Service={2}' -f $d.Status,$d.Problem,$d.Service"
```

#### 分支 A：`Status=OK`

**PEP 跑起来了。** 下一步：

1. 查 ABD 是否出现（依赖已满足，重启后应该会）：
   ```cmd
   reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2527"
   ```
2. **若 ABD 仍不出现** → 出 **r68：删掉 `ABD._DEP`**。
   理由见 §7.3。
3. 记录实际效果：`powercfg /a`、`powercfg /energy` 看 Modern Standby 能力有无变化。

#### 分支 B：`Problem=10` 或 `43`

驱动加载/初始化失败。完整 PEP0 仍缺东西。

1. 抓日志：
   ```cmd
   dir C:\Windows\LiveKernelReports
   Get-WinEvent -LogName System -MaxEvents 300 | ? {$_.ProviderName -match 'Kernel-PnP|Service Control'} | ? {$_.Message -match 'qcpep'} | fl
   ```
2. 用 WinDbg 抓 WDF 日志（前提能连内核调试）：`!wdfkd.wdflogdump qcpep -d`
3. 重点怀疑：`GPMD`（GPU 电源映射，34,883 行）引用的 GPU 设备 DBY 不存在 → PEP 读 `_STA`/`_DSM` 得 `AE_NOT_FOUND`。
   此时可尝试**裁剪 GPMD/CPMX 两个 Scope**，只保留 `PEPH/DVMM/APMD/BSMD/BPMD/PEMD`。
   这是"最小可加载子集"的下一个候选（r66 失败是因为只留了 PEPH 之外什么都没，方向对但量级算错）。

#### 分支 C：`Problem=52`

签名失效。`bcdedit /set testsigning on` → 重启 → 导入证书 → 再试。

#### 分支 D：蓝屏 `0xA0`

1. 进安全模式（不加载 DEMAND_START 驱动）
2. `sc config qcpep_8480 start= disabled`
3. 正常启动后按分支 B 抓日志
4. 或直接刷回 r65

### 7.2 如果 12-07 的残留包有干扰

先确认 DriverStore 里是哪个包：

```cmd
pnputil /enum-drivers | findstr /i "qcpep qcabd"
```

若存在多个/旧版本：
1. 跑 `rollback-pep.cmd`（会 `pnputil /delete-driver /uninstall /force`）
2. 重启 → PEP0 回到干净的 code 28
3. 再跑 `install-pep.cmd`

**注意**：`rollback-pep.cmd` 会卸载设备，**如果在 PEP 已经正常工作时跑它，会把设备断开**。
只在"设备处于 code 28 / 需要清残留"时用。

### 7.3 关于 r68（删 `ABD._DEP`）

**为什么**：`_DEP` 让 ABD 等 PEP0。但逻辑上 PEP0 要读 `ABD.ROP1`，
必须等 `qcabd.sys` 把 GenericSerialBus handler 注册好——**顺序本来就该是 ABD 先**。
这个 `_DEP` 是 elish 原厂为它自己的 PEP 框架留的，在 DBY 上纯属负收益。

**怎么做**：

1. 改 `build_r67_pep_full.py`，或直接改 `exp/r67-full.dsl`：
   把 `Device (ABD)` 块里这 4 行删掉
   ```asl
   Name (_DEP, Package (One)  // _DEP: Dependencies
   {
       \_SB.PEP0
   })
   ```
2. `iasl -tc` 重编译
3. 用 `patch_dsdt_into_boot.repack(r65_bytes, new_aml)` 出镜像
4. 刷写，验证 `ACPI\QCOM2527` 出现

**风险**：极低。ABD 不再依赖任何设备，纯增益。

### 7.4 若要重新构建镜像（完整流程）

```bash
# 在 WSL 里
cd /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-pep
python3 build_r67_pep_full.py
# 输出到 native_build/entry_diag/Mu-dby_w09.r67-pep-full.img
```

脚本内部做的事（关键逻辑，理解后可自行改）：
1. 从 `elish-DSDT.dsl` 精确提取 `Device(PEP0)` + 全文件所有 `Scope(\_SB.PEP0)`（共 16 块）
2. 括号配平裁剪，避免把中间的 I2C8/SPI4 等设备一起带进来
3. 从 r65 基底删掉旧 PEP0，插入新块
4. 自动补 `External`：扫 `\_SB.XXX` 引用（3–4 字符名），排除 r65 已有的
5. `iasl -tc` 编译
6. `patch_dsdt_into_boot.repack()` 回填 FD，自带全量回读断言

---

## §8 命令速查

### 8.1 设备连接与刷写

```bash
# 本机（Git Bash）——注意必须关掉路径转换，否则 /tmp 会被改成 Windows 临时目录
export MSYS_NO_PATHCONV=1
ADB="D:/workbuddy/2026-11-25-22-04-11/native_build/platform-tools64/platform-tools/adb.exe"

"$ADB" devices                       # 期望看到 recovery
"$ADB" push <img> /tmp/dby-boot-r67.img
"$ADB" push <sh>  /tmp/flash_boot_r67.sh
"$ADB" shell "chmod 755 /tmp/flash_boot_r67.sh && sh /tmp/flash_boot_r67.sh"

# 独立回读校验（脚本报 141 时用这个确认真实状态）
"$ADB" shell "dd if=/dev/block/by-name/boot of=/tmp/v.img bs=1048576 count=10 2>/dev/null; head -c 10067968 /tmp/v.img | sha256sum"
```

**踩坑记录**：`flash_boot_r67.sh` 最初用 `dd | head -c | sha256sum`，在 `set -o pipefail` 下
`head` 提前关管道会给 `dd` 发 SIGPIPE，脚本返回 **141** 但其实刷写已成功。
已改为「先 `dd` 到临时文件再 `head -c`」。看到 141 不要慌，独立回读校验 sha 即可。

### 8.2 Windows 内诊断

```cmd
:: 设备与状态
powershell -NoProfile -Command "Get-PnpDevice -PresentOnly | ? InstanceId -match 'QCOM2519|QCOM2527|DBYP0001' | ft Status,Class,InstanceId,FriendlyName -Auto"

:: 注册表直接查
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2519"
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2527"

:: 服务
sc qc qcpep_8480
sc qc qcABD

:: DriverStore
pnputil /enum-drivers | findstr /i "qcpep qcabd"

:: 电源能力
powercfg /a
```

> 注意：`Get-PnpDevice` 是 PowerShell cmdlet，在 **cmd** 里要写成
> `powershell -NoProfile -Command "..."`，直接敲会报"不是内部或外部命令"。

---

## §9 风险与回滚

### 风险评估

| 风险 | 概率 | 后果 | 应对 |
|---|---|---|---|
| PEP 加载后 `0xA0` 蓝屏 | 中 | 无法进系统 | 安全模式禁服务；或刷 r65 |
| PEP 起来但功能残缺（读不到 TZ/GPU） | 高 | 部分电源功能无效，**不崩** | 可接受，属"功能不完整" |
| 中断风暴（5 个无证据中断） | 低 | CPU 占用高 | 裁剪 `_CRS` 只留 `0x25` + 3 内存窗口 |
| ABD 始终不枚举 | 中 | PEP 读 `ROP1` 失败 | 出 r68 删 `_DEP` |
| 残留包干扰 | 中 | 装不上/版本混乱 | `rollback-pep.cmd` 清包后重装 |

### 回滚三级

1. **驱动级**：`rollback-pep.cmd`（删包）→ 或 `sc config qcpep_8480 start= disabled`
2. **安全模式**：不加载 DEMAND_START 驱动，系统必能进
3. **镜像级**：刷回 `Mu-dby_w09.r65-wifibus-audio.img`（sha `bbb40ef7…b7fd`），
   恢复到"USB/触摸/蓝牙/Wi-Fi/音频全可用、无 PEP"的状态

### 必须记住的一条

**PEP 成功也不会让桌面变流畅。** 那是 Adreno GPU 驱动的事（当前走 WARP 软件渲染）。
PEP 的价值在于：`_LPI` 开始被消费、待机功耗有基础、以及后续 GPU 移植所需的 GDSC/时钟前置。

---

## §10 给下一个 AI 的建议顺序

1. 先跑 §7.1 的三条命令，把 PEP0 的 ProblemCode 拿到手 —— **不要跳过这步直接改表**。
2. 按分支走。分支 A 最理想，分支 B 才是需要动 DSDT 的。
3. 动 DSDT 之前，**先确认 r68 是否真的必要**（ABD 很可能在 PEP0 起来后自己就出现了）。
4. 每次改镜像都要：`iasl -tc` 0 Errors → `repack()` 断言通过 → 刷写后独立回读 sha → 进系统确认 `DBYP0001` 仍 OK（这是 DSDT 生效的探针）。
5. 不要把"设备管理器里没看到感叹号"当成失败——`PNP0D80` 会被 Windows inbox 驱动接管。

---

*文档结束。所有路径与哈希均于 2026-12-11 23:45 实测采集。*
