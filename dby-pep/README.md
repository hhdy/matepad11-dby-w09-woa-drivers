# DBY-W09 Qualcomm PEP (QCOM2519) 移植包 — r67

目标：为华为 MatePad 11（DBY-W09 / SM8250 kona）的 Windows on ARM 补上**高通平台电源管理（PEP）**。
依据：`lgs3137/windows_oem_xiaomi_elish`（小米平板 5 Pro，同为 Kona）+ DBY 原厂 DT 交叉验证。

---

## 1. 结论先行：这次和之前"必崩 0xA0"有什么不同

| 维度 | 12-07 那次（失败） | 本次 r67 |
|---|---|---|
| 安装时机 | **在 WinPE 里** `pnputil` 在线加载 | 刷完 r67 → **进正常 Windows** → 再装驱动 |
| 环境 | PE 电源框架不完整 | 完整 PoFx / PnP 电源栈 |
| ACPI 节点 | 一次性塞 7 个平台设备，含大量未验证依赖 | 只加 **ABD + PEP0** 两个节点，依赖全部命中 r65 已有对象 |
| thermal 方法 | 原样保留（引用不存在的 TZ1..TZ99） | **已裁剪** `THTZ`、`NPUR` |
| CPU 电源 | 未明确 | INF 里 `CpuPerformanceEnable=0 / CpuIdleEnable=0`（SM8250 无 SCMI/CPUCP） |

12-07 的记录明确写着：**"他们的 PE 只是安装器，从不在 PE 里跑 PEP/TypeC 栈；我们在 PE 里在线装平台栈 → 必然 0xA0。"**
这次的流程正是按 elish 的方式：驱动由**正常 Windows 启动时**加载，而不是在 PE 里热装。

---

## 1.5 从已跑通的三个自签驱动（dby-wifibus / dby-touch / dby-bt）学到的

这三个驱动是本机唯一**实机验证通过**的自签驱动，代码与安装脚本可直接对照：

| 它们的做法 | qcpep 的原状 | 本次处理 |
|---|---|---|
| `StartType = 3`（DEMAND_START，PnP 枚举时加载） | `StartType = 0`（BOOT_START，开机最早期） | **INF 里直接改成 3**，并重新签名 cat |
| INF 显式写 `KmdfService` + `KmdfLibraryVersion=1.15` | 没写，但 `qcpep.sys` **静态导入 `WDFLDR.SYS`** | 不补（静态链接已足够，与 elish 原版一致） |
| 驱动自己写 `C:\Windows\Temp\dby_*_diag.txt` | 走 WPP（`WppRecorder.sys` + `WPPEnabled=1`） | `verify-pep.cmd` 收 ETW / LiveKernelReports |
| 证书 `dby-test-ca.cer` 自签，`certutil -addstore` | `qcpep.cat` 原由 WDKTestCert 签 | **用同一张 `dby-test-ca` 重签 cat** |

### 重签流程（本轮实际执行，可复现）

1. 编辑 `qcpep8250.inf`：`StartType 0 → 3`，其余一字不动（原版备份在 `backup/qcpep8250.orig.inf`）。
2. 重新生成目录文件：

```powershell
Inf2Cat /driver:native_build\dby-pep\drv `
        /os:10_19H1_ARM64,10_VB_ARM64,10_CO_ARM64,10_NI_ARM64,10_GE_ARM64 /verbose
# -> Signability test complete.  Errors: None  Warnings: None
```

3. 用 DBY 测试 CA 签名：

```powershell
signtool sign /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 /fd SHA256 qcpep.cat
# -> Successfully signed.  Signer = CN=DBY-W09 Test Driver CA
```

**为什么能这么做**：该 CA 的私钥就在**本机 `Cert:\CurrentUser\My`**（`HasPrivateKey=True`），
不需要管理员、不需要 `.pfx` 口令。签名后 cat 从 1244 B 变成 2532 B（多出证书链）。

**为什么改了 INF 必须重签**：catalog 里存的是 **INF 与 SYS 的内容哈希**，改任何字节都会让旧 cat 失效。
`Inf2Cat` 的 `Signability test complete` + 0 错误，同时验证了 INF 语法与文件引用完整。

**收益**：平板上 `dby-test-ca.cer` 早已因 dby-touch / dby-bt / dby-wifibus 被导入 Root，**不需要新增任何信任锚**；
驱动启动类型也从"开机最早期"变成"常规 PnP 枚举"，失败只留感叹号，不再有开不了机的风险。

> 脚本里仍会再写一次 `Start=3` 作为双保险（见 [3/6]、[5/6] 步），防止 Windows 缓存过旧 INF。

---

## 1.6 关键依赖：ABD 驱动必须一起装（二次审查仓库时发现）

重读 `Platform/Kona/` 时发现 **`04_ACPI/qcabd.inf` 绑定的正是 `ACPI\QCOM2527`** —— 也就是我们加进 DSDT 的
`ABD` 节点。而 PEP0 里有 `Field(\_SB.ABD.ROP1)`，这个 GenericSerialBus 区域必须由 `qcabd.sys` 提供 handler，
否则 PEP 读 ROP1 会直接拿到 `AE_NOT_EXIST`。

`install-all.ps1` 的顺序也印证了这点：**步骤 2 装 Kona 01–16（含 `04_ACPI`）→ 步骤 3 才装 `01_elish-pep`。**

因此驱动包补齐为两套：

| 驱动 | 绑定 | StartType | 大小 |
|---|---|---|---|
| `qcabd.sys` / `qcabd.inf` | `ACPI\QCOM2527`（ABD） | 3（原版就是 3） | 43,624 B |
| `qcpep.sys` / `qcpep8250.inf` | `ACPI\QCOM2519`（PEP0） | 3（**已改**，原为 0） | 3,486,128 B |

安装顺序固定为 **PEP0 → ABD**（第四轮审查修正，见下）。

### 为什么是 PEP0 先、ABD 后（不是反过来）

DSDT 里 ABD 自己声明了 `Name(_DEP, Package(One){ \_SB.PEP0 })`，而 **PEP0 没有任何 `_DEP`**。
`_DEP` 是 Windows PnP 的硬依赖：ABD 必须等 PEP0 配置完成才能启动。

- 先装 ABD：PEP0 还是 code 28 → **ABD 会停在 code 51（waiting on dependency）**，看起来像失败。
- 先装 PEP0：它没有 `_DEP`，可以独立起来；随后 ABD 的依赖立刻满足。

PEP0 对 ABD 的 `Field(\_SB.ABD.ROP1)` 是**命名空间引用、且在方法体内懒执行**，不是 PnP 依赖，
所以 PEP0 先启动完全没问题——它初始化时只读 `_CRS`（ECAM / 内存 / 中断），不碰 ROP1。

`install-all.ps1` 看起来是反的（先 Kona 后 PEP），那是因为它**批量装完后只重启一次**，
顺序不影响终态；我们是往运行中的系统装，顺序就会体现为可见的中间状态。

### 为什么这次不需要 SCM / GLINK

- PEP0 的 `_CRS` 直接给了 **AOP MSGRAM `0x0C300000`**，说明 `qcpep.sys` 是直接映射这块内存与 AOP 通信，不走 GLINK 转发。
- 实测 `qcpep.sys` 的全部 `\_SB` 引用只有 `ABD / DPP0 / DPP1 / MPP0 / MPP1 / PLST / PSUB / SOID`，**没有 SCM0/GLNK/SPMI**。
- `qcabd.sys` 导入表只有 `ntoskrnl.exe` + `WDFLDR.SYS`，也不依赖 SCM。
- `SCM0`(`QCOM250B`) / `GLNK`(`QCOM258D`) 各自需要 DSDT 节点，r66 没有；但它们不在 PEP 的最小链路上。

> 什么时候才需要补 SCM/GLINK：当要让 PEP 的**电源域投票**真正生效（PEP→GLINK→AOP 走 RPMh 请求）时才需要。
> 当前阶段的目标是"PEP 能加载、能注册、不崩"，不涉及那一层。

### elish-pep 上游来源（仓库原文）

`Sources/elish-pep/README.md` 写明：驱动直接采用开源 **QualcommPEP** 项目的 SM8250 移植版
（`nishant713/woa-pipa-v2/pep/QualcommPEP`），绑定 `ACPI\QCOM2519`，依赖 `make_elish_k.py --qpep-crs`
注入的 `RSC DRV2 0x18220000` + `AOP MSGRAM 0x0C300000` —— 与我们 r66 的 `_CRS` 完全一致。
同一份 README 还写着：**"每次 build-all 都用你本地的测试证书重新签名 qcpep.sys 与 qcpep.cat"**，
这正好验证了本文 §1.5 用 `dby-test-ca` 重签的做法就是仓库设计流程本身。

---

## 1.7 致命缺陷修正：r66 缺 `PEPH`，改用 r67（完整 PEP0）

二次审查源码后发现 r66 有一个**必然导致 code 31** 的缺陷：它只搬了 `Device (PEP0)` 主体，
而那份主体来自被裁剪过的 closure 表，**没有 `Method (PEPH)`**。

qcpep 在 `AddDevice` 时调用 PEPH，取其返回值 `"ACPI\VEN_QCOM&DEV_2519"` 与自身设备 ID 比对；
方法缺失即 `AE_NOT_FOUND` → `STATUS_NO_SUCH_DEVICE`（code 31）。两处硬证据：

1. `make_elish_k.py` 头部原文：
   > PEP0.PEPH returns the PEP's own hardware ID as a string ("ACPI\VEN_QCOM&DEV_0519"); qcpep compares it with its device ID and fails AddDevice with STATUS_NO_SUCH_DEVICE (code 31) on a mismatch.
2. `qcpep.sys` 二进制里存在 `\_SB.PEP0#BWM0/1/2`、精确的 `BPMD` / `BSMD`，以及
   `Invalid TLMMGPIO / RPMH commit / NPARESOURCE resource package` 错误串 —— 证明它确实会解析 PEP0 的电源资源包。

### elish 的真实 PEP0：16 个块 / 63,016 行

| 块 | 关键方法 | 行数 |
|---|---|---|
| `Device(PEP0)` | _HID/_CID/_CRS、THTZ、_SUB、PPPP(57)/PRRP(27)、GEPT/NPUR/INTR/STND/CTPM/PGDS/PPPM/PPRR/FPMD/DPRF/DMRF/MPRF/MMRF | 2,128 |
| Scope 1 | **`PEPH`**（硬件 ID，AddDevice 必需） | 10 |
| Scope 2 | `DVMM` / `DVMP` | 8 |
| Scope 3 | **`APMD` / `APCC`**（ACPI 电源配置） | 570 |
| Scope 4 | `GPMD` / `G0MD`…`GLMD` / `GPCC`（GPU 电源映射） | **34,883** |
| Scope 5–7 | `MPMD` / `OPMD` / `LPMD` | 32 |
| Scope 8 | `BPMD` / `SDMD` / `BPCC`…`LPCC`（总线电源） | 9,748 |
| Scope 9 | `IPMD` / `IPSC` | 101 |
| Scope 10 | `EWMD` / `WBRX` / `WBRC` | 423 |
| Scope 11 | `PEMD` / `PEMC` / `PEMX` / `PEMH` | 2,932 |
| Scope 12 | `CPMX` / `CPXC`（camera） | 5,506 |
| Scope 13 | `C0MD`/`C1MD`/`C2MD` / `CPC0..2` | 6,672 |
| Scope 15 | **`BSMD` / `BSRC`** | 2,500 |

**r67 = r65 基线 + 完整 PEP0**：DSDT **283,112 B**（r66 只有 8,376 B），编译 0 Errors，boot.img **仍是 10,067,968 B**。

缺失对象（`TZ1`…`TZ99`、`AGR0`、`SVMJ`、`BSID`）用 `External` 声明，表可编译；只有 PEP 真正去读热区时才会
`AE_NOT_FOUND`，而 DBY 没有 thermal-zone 树。`APCC` 里的 `"\\_SB.ADSP..."` 是**字符串字面量**，不会被解析。

> **实际刷 r67。** r66 保留仅作对照（它证明了"裁剪版"这条路走不通）。

---

## 1.8 第四轮核查：逐项对表结果

这一轮不猜、只看二进制与原文，逐条核对了 6 个此前"说过但没验死"的结论。

| # | 检查项 | 方法 | 结果 |
|---|---|---|---|
| 1 | `PEPH` 是否真是 code 31 的开关 | 读 `make_elish_k.py:39-40` 原文 + 比对 AML 字符串 | ✅ 原文确认；elish 原厂与 r67 的 PEPH **都返回 `ACPI\VEN_QCOM&DEV_2519`**，逐字一致 |
| 2 | `ABD` 设备定义是否被裁剪过 | 括号配平提取全文对比 | ✅ 两者 **19 行 / 603 B 完全相同**（含 `_DEP`、`ROP1`、`_REG`） |
| 3 | DSDT 表头身份是否被改 | 读 `<4sIBB6s8sI4sI` 前 36 字节 | ✅ r65/r66/r67 全是 `QCOMM / SM8250 / rev3 / INTL 20230628`，仅 length+checksum 变 |
| 4 | `PPPP` / `PRRP` 元素数是否会让 qcpep 报 `0xC014000F` | 数 `Package(N)` 声明值 vs 实际顶层元素数 | ✅ 两者均 **57 / 27**，声明=实际（`--pkg-fix` 是 pipa 的事，elish 出厂就是对的） |
| 5 | `PEP0._CRS` 是否与 elish 原厂一致 | 提取 `Method (_CRS)` 全文做空白归一化比较 | ✅ **1769 字符完全一致**；6 个 Interrupt + 3 个 `Memory32Fixed` |
| 6 | 283 KB DSDT 能否塞回 8 MB FD | `repack()` 的 `grow=True` + 全量回读断言 | ✅ 镜像仍是 10,067,968 B，其余 FFS 文件逐字节不变 |

### 纠正两处我自己说错的

- **中断是 6 个，不是 5 个**：`0x21A / 0x21B / 0x21C / 0x21D / 0x25 / 0x265`。
  其中只有 `0x25`（= SPI 5 + 32）在 DBY 自己 DT 的 `rsc@18200000` 里有证据，
  另外 5 个仍是"照 elish 复刻"。这 5 个如果引发中断风暴，表现是异常高的 ISR 计数，不是蓝屏。
- **`CatalogFile` 是有的**：`CatalogFile.ntarm64 = qcpep.cat`（带架构修饰），与包内 `qcpep.cat` 一致，签名链完整。

### 由此修掉的一个真问题

`ABD._DEP → \_SB.PEP0` 是单向 PnP 依赖，而脚本原来**先装 ABD 并立即打印状态** ——
那一刻 PEP0 还是 code 28，ABD 必然显示 `PC=51`，极易被误判成安装失败。
现已改为 **PEP0 先、ABD 后**，并在输出里明确"ABD 短暂 PC=51 属正常"。

### 仍未消除的风险（静态无法验证）

`qcpep.sys` 实际读取的 `PEP0` 方法里，`GPMD`（34,883 行 GPU 电源映射）、`CPMX`（camera）
引用的设备 DBY 全都没有。ACPI 层会返回 `AE_NOT_FOUND`；若 PEP 内部对这些返回值没做错误检查，
仍是 `0xA0` 的来源之一。这一条只能靠实机看 `LiveKernelReports`。

---

## 2. 产物

| 文件 | 说明 |
|---|---|
| `native_build/entry_diag/Mu-dby_w09.r67-pep-full.img` | **推荐刷这个**：r65 基线 + 完整 PEP0，10,067,968 B，sha `466433fc…c4d0` |
| `native_build/entry_diag/Mu-dby_w09.r66-pep.img` | 仅对照（裁剪版 PEP0，缺 PEPH，10,067,968 B，sha `3f000244…bd2`） |
| `native_build/dby-pep/exp/r67-full.dsl` | 完整 DSDT 源，2.77 MB |
| `native_build/dby-pep/exp/r67-full.aml` | 编译产物，283,112 B，checksum 0 |
| `native_build/dby-pep/build_r67_pep_full.py` | r67 可复现构建脚本 |
| `native_build/dby-pep/r66-pep.dsl` / `.aml` / `build_r66_pep.py` | r66 裁剪版（对照用，**不要刷**） |
| `native_build/dby-pep/drv/` | `qcpep.sys` / `qcpep8250.inf`（StartType=3）/ `qcpep.cat`（重签）+ `qcabd.sys` / `qcabd.inf` / `qcabd.cat`（重签）+ `dby-test-ca.cer` |
| `native_build/dby-pep/backup/` | 原版 INF、elish 原 cat（qcpep/abd）、ElishTestDriverCert.cer（回退用） |
| `native_build/dby-pep/install-pep.cmd` | **阶段 B** 安装（正常 Windows，管理员） |
| `native_build/dby-pep/verify-pep.cmd` | 查 QCOM2519 / 服务 / DriverStore / 事件日志 |
| `native_build/dby-pep/rollback-pep.cmd` | 卸载驱动（不改 DSDT） |

**r67 镜像 SHA-256：`466433fc2d06d846719f9773288641aeece1d4d8944c86b478fd08cb9f1dc4d0`**
（DSDT AML sha256 `81d66ea947b3149e7c49ae2719241111e17081b6e11c3058fcb45683b50cda49`）

---

## 3. 证据链（为什么这次的资源值可信）

DBY 自己的原厂 DT（`Mu-dby_w09.r65-wifibus-audio_unpack/dtb.dtb`，dtc 反编译）：

```
rsc@18200000 {
    reg = <0x18200000 0x10000  0x18210000 0x10000  0x18220000 0x10000>;
    interrupts = <0 3 4>, <0 4 4>, <0 5 4>;      /* SPI 3/4/5 -> GSI 0x23/0x24/0x25 */
};
qcom,qmp-aop@c300000 {
    reg = <0xc300000 0x1000>;                     /* AOP MSGRAM */
};
```

对应 PEP0 `_CRS`：

| PEP0 资源 | DBY DT 证据 | 状态 |
|---|---|---|
| `Memory32Fixed 0x18220000 / 0x10000` | `rsc@18200000` 第 3 段 = drv-2 窗口 | ✅ 完全一致 |
| `Interrupt GSI 0x25`（Level/Exclusive） | `rsc` 第 3 组 `SPI 5 + 32` | ✅ 完全一致 |
| `0x0C300000/0x400 + 0x0C300400/0xC00` | `qmp-aop@c300000 / 0x1000` | ✅ 合计 0x1000 |
| `0x21A/0x21B/0x21C/0x21D` | 无独立证据（DBY 的 AOP 走 mailbox，不走 SMP2P） | ⚠️ 按 elish 原样保留 |
| `0x265`（Edge） | 无独立证据 | ⚠️ 同上 |

> **更新**：r67 的 `_CRS` 直接取自 elish 原厂 AML（未经任何改写），并已逐项核对
> elish-DSDT.dsl 第 2598 行——两者完全一致。elish 实机可用，故此 `_CRS` 可信度最高。
> 若实机出现异常中断风暴，可回退 r66 的裁剪机制（`TOGGLE_DROP_UNVERIFIED_IRQ`）。

命名空间依赖也已核对：PEP0 只引用 `ABD / SOID / PSUB / PLST / DPP0 / DPP1 / MPP0 / MPP1`，
其中后七个 **r65 的 DSDT 里本来就有**（r57 时代从 elish 融合过来的），本次只需补 `ABD`。
`PPID()` / `_BID()` 两个 `_SUB` 辅助方法一并补齐。

---

## 4. 操作流程（严格分两阶段，一次只动一个变量）

### 阶段 A：只刷镜像，不装驱动（验证 ACPI 表本身）

1. 刷 **`Mu-dby_w09.r67-pep-full.img`** 到 boot 分区（不要刷 r66）。
2. 正常启动 Windows（若卡住 → 见 §6 回滚）。
3. 打开设备管理器 → 查看 → 显示隐藏的设备，或直接看"其他设备/未知设备"。
4. **预期**：出现**两个** `未知设备`，硬件 ID 分别是：
   - `ACPI\QCOM2519`（PEP0）— **代码 28**
   - `ACPI\QCOM2527`（ABD）— **代码 28**
   - 两个都出现 = ACPI 表正确 → 进阶段 B。
   - 只有 QCOM2519、没有 QCOM2527 = ABD 节点没进表，检查构建。
   - 都不出现 = DSDT 没生效，检查镜像 sha 与刷写。
   - 系统起不来 = ACPI 问题，直接回滚刷 r65。

命令行核对：

```bat
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2519"
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2527"
```

### 阶段 B：装驱动（关键：必须在正常 Windows，不能进 PE）

1. 确认阶段 A 通过。
2. 把整个 `native_build\dby-pep\` 拷到平板（含 `drv\` 子目录）。
3. 右键 `install-pep.cmd` → **以管理员身份运行**。
4. 脚本会依次：检查 QCOM2519 / QCOM2527 存在 → 检查/开启 testsigning（若刚开启需重启再跑）→ 导入证书 → 预置两个服务 `Start=3` → **先装 `qcabd.inf`（ABD）并确认枚举** → **再装 `qcpep8250.inf`（PEP）** → 再次写回 `Start=3`。
5. 按提示重启一次（`pnputil` 返回 3010/1641 时），重启后跑 `verify-pep.cmd`。

> ⚠️ **绝对不要在 WinPE 里跑这个脚本。** 这是 12-07 蓝屏 0xA0 的直接原因。

### 阶段 C：验证

运行 `verify-pep.cmd`，判读：

| 现象 | 含义 |
|---|---|
| ABD `QCOM2527` Status=OK | ✅ ABD 先到位，PEP 的 ROP1 才有 handler |
| PEP `QCOM2519` Status=OK，PC=0 | ✅ PEP 已加载，正常 |
| PEP OK 但 ABD PC=10/43 | PEP 会读不到 ROP1，先修 ABD |
| Status=OK，但 `sc qc` 显示 STOPPED | 驱动注册成功但未启动，查 `System` 日志 |
| PEP PC=10（无法启动） | 驱动加载失败，看 `C:\Windows\LiveKernelReports` / `System` 日志里的 qcpep |
| PC=28 | 还在用兼容驱动，pnputil 没绑上（检查 INF 的硬件 ID 与设备实例） |
| PC=43 | 驱动报告设备故障，多为 PEP 访问 RSC/AOP 失败 |

---

## 5. 装载后会发生什么（现实预期）

PEP 的定位是**电源与性能调度**，不是"让硬件动起来"。即便如此，本次装载后最值得观察的是三件事：

1. **`QCOM2527`（ABD）和 `QCOM2519`（PEP）都从未知设备变成 OK** —— 这是"PEP 移植成功"的最低标准。
2. **`_LPI`（Low Power Idle）是否开始被消费** —— r65 的 8 个 `ACPI0007` 各带 `_LPI`，没有 PEP 时基本闲置；PEP 到位后 Windows 才可能真正进入这些 C-state。
3. **Modern Standby / 待机耗电** —— 有 PEP 才能谈 S0ix，但 SM8250 这版 INF 里 `CpuIdleEnable=0`，所以不要期待立刻省电。

**不要期待**：装 PEP 不会让桌面变流畅（那是 Adreno GPU 的事），也不会让 Wi-Fi/音频更快。

如果 PEP 能稳定加载，下一阶段才是：
- 补 `SCM0 / GIO0 / GLNK / PTCC / SPMI / PMIC` 等基础设施节点（PEP 的电源域投票要经 GLINK→AOP）；
- 再往上是 `AGR0`、thermal zone 树、以及真正打开 CPU idle；
- 最终为 Adreno GPU 的 GDSC/时钟提供前置。

---

## 6. 风险与回滚

**风险已降低，但没消除**：`qcpep8250.inf` 里的 `StartType` 已改为 `3`（DEMAND_START），它不再在开机最早期加载。剩下两种可能：

- **加载时 `0xA0`**：现在发生在 PnP 枚举阶段（已在进桌面过程中），能看到蓝屏代码；重启后多半还能进系统；
- **设备 `Code 10 / 43`**：驱动加载了但自检失败，系统不受影响，Wi-Fi/音频/触摸照常。

仍有一处不可控：若驱动在 `D0Entry` 中同步访问 RSC/AOP 失败且未做错误处理，仍可能触发 bugcheck。INF 里的 `EnableBugcheck=0` 已尽量抑制主动蓝屏，但不能保证。

**回滚顺序（从轻到重）**：

1. **能进系统** → 跑 `rollback-pep.cmd`（管理员）→ 重启。DSDT 里的 PEP0 节点会保留，只是没驱动，无害。
2. **进不了系统** → 进安全模式（PEP 是 BOOT_START，安全模式不加载它）→ 跑 `rollback-pep.cmd` → 重启。
3. **安全模式也进不去** → 进 recovery / fastboot，重刷 `Mu-dby_w09.r65-wifibus-audio.img` 恢复 DSDT；
   若仍蓝屏，说明驱动还在 DriverStore 里被加载，需要在 PE 里用 `dism /Remove-Driver` 或离线下删除
   `C:\Windows\System32\drivers\qcpep.sys` + 对应 `oemNN.inf`。

**刷机前请务必保留当前 r65 镜像**（它已在 `entry_diag/` 下，sha `bbb40ef7…b7fd`）。

---

## 7. 与前序工作的关系

- **r64/r65 已解决**：Wi-Fi（`WFBS` 虚拟 PCIe 总线 + MADT GIC MSI Frame）、音频（`AUD0`）。
  r66 **完整保留**这些节点与 MADT/MSI Frame，只是追加 ACPI 设备，不触碰它们。
- **r65 的 CPU 设备已是标准 `ACPI0010` + 8×`ACPI0007`（各带 `_LPI`）** —— 这是 PEP 能做 CPU 电源管理的前提，已经具备。
- **本次不修改**：MCFG、IORT、WFBS、AUD0、DBBT、TP01、USB0。

---

## 8. 复现构建

```bash
wsl -e bash -lc 'cd /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-pep && python3 build_r66_pep.py'
```

依赖：WSL 内 `iasl`（v20230628）、`python3`；输入为
`dby-audio/r65-audio.dsl` + `entry_diag/elish-merge-r1/candidate/dby-usb-pep-only-r1.dsl`。
脚本内置断言：AML checksum、`QCOM2519/QCOM2527/DBYP0001/DBYA0001/DBY6391/DBYT3652/ACPI0010/ACPI0007` 存在性、
`repack()` 对非 DSDT 段的逐字节回读校验。
