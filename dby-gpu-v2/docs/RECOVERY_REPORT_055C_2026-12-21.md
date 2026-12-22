# 事故报告：0x055C 部署后平板卡开机徽章（2026-12-21 23:10 起）— 供救援参考

> 作者：子代理 mayi-0558sync（本次 0559→055C 全部部署/抓取都由我执行）
> 时间：2026-12-21 23:30 左右；**23:55 已按用户/另一 AI 的排查结果更正（见 §0）**
>
> ⚠️ **根因更正（23:52，用户/另一 AI 现场排查）**：真正原因**不是** 055C UMD 判据过宽，而是 **`deploy_055c.ps1` 复制完文件 3 秒后 `shutdown /r /t 3 /f` 强制重启 → NTFS 未落盘，新写入的 `elishrgpu.sys` 等文件被截断/清零损坏**。只换回 3 个 055A UMD 时仍卡死；把 `elishrgpu.sys` 换回 `stage_055a\dbygpu.sys`（`6218408b…`）后立刻进桌面。详见 §0。
>
> **平板现已恢复（23:44:53 boot）**：KMD `6218408B…`（055A，log `build = 55a`）、UMD `7E12E3C8…`/`A4B52439…`/`7935CC11…`（055A）；DWM PID 2044。
>
> 结论先行：**把 4 个文件（KMD + 3 个 UMD）都换回 055A 版**（平板 `C:\dbygpu\stage_055a\` 里有完整 4 件：`dbygpu.sys`=6218…、`dby_d3d11umd.dll`=7E12…、`dby_d3d11umd_x64.dll`=A4B5…、`dby_d3d11umd_x86.dll`=7935…）。平板是 WOA（Windows on Arm）平板，**没有 WinRE/自动修复**，只能靠 UEFI 菜单 / U 盘启动（WinPE 或 Linux live）离线挂载系统盘换文件。

---

## 0. 根因更正（23:52，用户/另一 AI 排查；推翻我 §1/§3.2 的旧推测）

**真正原因：deploy 脚本的强制重启导致 NTFS 未落盘 → 新写入的内核驱动被截断/清零损坏。**

证据链（用户/另一 AI 给出）：
1. **第一轮只换回 3 个 055A UMD 时依然卡死** → 卡死点不在 UMD；把 `elishrgpu.sys` 也换回 `stage_055a\dbygpu.sys`（`6218408b…`）后**立刻进桌面**。
2. 硬盘上 4 个新写入文件与预期哈希全不符：
   - `C:\dbygpu\deploy_055c_result.txt`：**整文件 `0x00` 空字节**（我用 SSH 读时就是空白/一串 NUL，当时没深究 → 其实是落盘没写完）。
   - `elishrgpu.sys` 变成 **`1205559e…`**（预期 055C 应为 `2c69b54f…`）。
   - `dby_d3d11umd_x64.dll`（`8b859fd2…`）、`dby_d3d11umd_x86.dll`（`dd55a2d5…`）也与 055C 预期哈希对不上。
   - 而 `C:\dbygpu\stage_055c\` 里的暂存副本是完好的（我 23:53 复核：`dbygpu.sys`=2C69B54F…、arm=E58B196A…、x64=EEC93944…、x86=4ADE8A2B…，与构建产物一致）→ **问题出在“复制到目标 → 3 秒后强制重启”这一步，不是构建产物本身**。
3. KMD 日志首行一直是 `build = 55b`；`C:\Users\Public\dby_055c_stats.log` 不存在 → 系统在加载损坏的 `elishrgpu.sys` 阶段就卡住，根本没走到 055C 的 UMD 逻辑。
4. 我 23:53 复核：`C:\dbygpu\deploy_055c_result.txt` 仍在（101 B，前 8 字节全 `00`）；`bak_055c_20261221_231036` 存在；`*.old_20261221_231036` 存在（UMD 都是 055A 的 6,203,392 / 6,654,464 字节）。

**我原报告里 §1「55C 卡徽章」和 §3.2「疑似卡死根因：UMD 判据过宽」的推测是错的**——UMD 判据是否真有问题未被证实（改正建议仍可保留，但**不是这次事故的原因**）。事故的直接原因是部署脚本在复制后立刻 `shutdown /r /t 3 /f`，没有把写入刷到盘。

### 部署教训（以后必须照做）
- 复制完驱动/UMD 后：**`Write-VolumeCache -DriveLetter C`**（管理员/SYSTEM PowerShell，强制刷卷缓存）→ **等待几秒（≥5 s）** → **正常重启（`shutdown /r /t 10` 不带 `/f`）**，不要复制完立刻 `shutdown /r /t 3 /f`。
- 重启前复核：目标文件哈希 == 预期（我已经做了这步，但文件在缓存里/写回未完成时 `Get-FileHash` 看到的仍是缓存内容 → 校验通过也不代表已落盘，必须 `Write-VolumeCache`）。
- 部署后看到 `deploy_*_result.txt` 全是 NUL / 哈希异常 → 立即停止、不要重启。
- 不放心可再 `Get-FileHash` 二次核对（`Write-VolumeCache` 之后）。

### 修好的部署脚本模板（备用；以后 deploy 用这个）
```powershell
# ...（校验 stage、备份、Move-Item 旧文件、Copy-Item 新文件、校验 hash 之后）...
Write-VolumeCache -DriveLetter C
Start-Sleep -Seconds 5
# 再核对一次 hash（此时应已落盘）
if((Get-FileHash $dstK).Hash -ne $hKmd){ throw 'hash after flush mismatch' }
shutdown /r /t 15      # 正常重启，不带 /f
```
（`Write-VolumeCache` 只在 PowerShell 4+ 有；SYSTEM 计划任务里可用。备选：`sync` 不存在；可用 `Flush-Volume`/`Write-VolumeCache`，或在复制后 `Start-Sleep` 5–10 s 再正常重启。）

---

## 1. 平板当前状态（**23:44:53 已恢复**；以下为 23:30 事故当时的记录，根因见 §0）

- 屏幕：**开机品牌徽章 + 转圈，一直停住**（用户 23:22 报告；23:27 仍开不起来）。进不了桌面，无自动修复界面。→ **23:44:53 换回 055A 的 `elishrgpu.sys`（+055A UMD）后已进桌面；现线上 = 055A（KMD `6218408B…`、UMD `7E12E3C8…`/`A4B52439…`/`7935CC11…`），`dby-gpu-kmd.log` 首行 `build = 55a`，DWM 2044。**
- 网络：`192.168.31.102` **ping 不通、SSH 22 超时、ARP 无记录**（最后可达约 23:07；23:10:35 部署并重启后就没再上线）。
- 最后成功运行的状态（23:10 之前）：KMD = 0x055B `8CE4E439…`，UMD = 0x055A `7E12E3C8…`（ARM64）。→ 055B/055A 都能正常启动。
- 055C 于 **23:10:35** 由 SYSTEM 计划任务 `DBY_Deploy055C` 执行 `C:\dbygpu\deploy_055c.ps1`（校验 4 个文件 SHA256 → 备份 → Move-Item 旧文件为 `*.old_<ts>` → 复制新文件 → 校验 → `shutdown /r /t 3 /f`）。部署脚本结果文件 `C:\dbygpu\deploy_055c_result.txt`。
- 之前几次重启（0559/055A/055B）都正常；更早的 boot 系统日志里**没有** BugCheck/1001/Kernel-Power 41/6008/TDR 4101/minidump/LiveKernelReports/应用崩溃 1000 —— 这次也没有崩溃记录（卡死不产生日志）。
- 用户此前说过「你重启经常会触发黑屏报错」；**这次卡徽章的事件与它是否同一原因未知**（系统里查不到崩溃记录）。每次重启是 deploy 的 `shutdown /r /t 3 /f`（干净 1074 关机）。
- 旁证：每个 boot 的 RTC 时间落后约 994 天，Time-Service 事件 52 校正 85,899,–85,904,000 秒（21:09 的 boot 就有，早于我的重启）——与本次卡死应无关。

## 2. 今天部署链（含哈希）

| 版本 | KMD sha256 (size) | UMD arm64 sha256 (size) | 部署/重启 | 结果 | 备份目录（平板 `C:\dbygpu\`） |
|---|---|---|---|---|---|
| 0x0558（前序，非我部署） | `B8918993F5B4E5B53CC1AB143E89A8E4F212AEA7ABC06A4FCAE02128B1EB495F` (321,424) | `8DBF4919…` | 21:09:32 boot | 正常 | `bak_0558_20261221_210234` |
| 0x0559（我） | `9852EAC067023076746E79FF39EE542A91036F58860A6AF3E306BEA1B17FA989` (324,496) | 同上 `8DBF4919…` | 22:31:30 deploy → boot 22:35:59 | 正常 | `bak_0559_20261221_223131` |
| 0x055A（我） | `6218408BB7FC96A4724C00FA192B8B01ECAAA4181DF195AC310EDCA6C7BDDCF1` (326,032) | `7E12E3C856BD0B206ECC18BEB59702C58882984EEDB7DC4065A10E38C2041942` (6,203,392) | 22:52:36 deploy → boot 22:53:35 | 正常（用户体感无区别） | `bak_055a_20261221_225237` |
| 0x055B-A（我） | `8CE4E43955056FF1780295E6F6B1556A55CC37A281FC0963920E8162A9D7D2DF` (326,032) | 同 055A `7E12E3C8…` 等 | 22:58:30 → boot 22:59:13 | 正常（preempts 没降） | `bak_055b_<ts>`（ts≈`20261221_2258xx`，用 `dir C:\dbygpu\bak_055b_*` 找） |
| **0x055C（我）** | `2C69B54F536B9C5CEDF5E587BC24BF387C69CBADCF7DAC8DBFE6723882B650C6` (326,032) | **`E58B196A066459AA304E98D4CEB4935E027137DF94DF74E3ACFFDD086DF73996`** (6,203,904) | **23:10:35 → 卡徽章，至今未上线** | **BOOT HANG** | `bak_055c_<ts>`（ts≈`20261221_2310xx`） |

055A/055C 的另外两个 UMD（同批部署到 `C:\Windows\System32\dby_d3d11umd_x64.dll`、`C:\Windows\SysWOW64\dby_d3d11umd_x86.dll`）：
- 055A：x64 `A4B52439705609C96F9D5EF26FEC65491BD58BA3F245B2E836EA1EF03DCE93D6` (6,654,464)；x86 `7935CC112F424438EC7E8BAAD8EE6A92EA77AA26D117C1419131AF73E1ED6813` (8,295,424)
- 055C：x64 `EEC93944353739D453AFF9C03CF4E27BDBE1B928052320CB1E4B1AA6CF567049` (6,654,976)；x86 `4ADE8A2B16F062969AEED9FEF9D1B9105A9FD6600E2A66B63973475935578567` (8,296,960)

## 3. 055C 到底改了什么（与 055A 的差异）

### 3.1 KMD（dbygpu.c）——功能与 055A 完全相同
`trial-055c-umd\kmd\wddm\dbygpu.c` 与 `trial-055a-nc\kmd\wddm\dbygpu.c` 的 diff 只有 6 行：2 处 build 字串 `0x055A→0x055C`（`EgLog("dbygpu v2 Phase 5 driver entry, build", …)` 和 `"dbygpu build=0x055C n0=…"`）+ 1 段注释。055C 的 KMD = 055A KMD 基础上把 055B-A 的 PreemptionCaps 改动**改回** `PRIMITIVE_BOUNDARY`/`DISPATCH_BOUNDARY`。
- diff 文件：`trial-055c-umd\kmd\wddm\dbygpu.c.055c.diff`
- **KMD 不用回退**。若想回退：`C:\dbygpu\stage_055a\dbygpu.sys`（= 055A `6218…`）或 `bak_055b_*\dbygpu.sys`（= 055A `6218…`）。

### 3.2 UMD（`a740_dxgi.c`，基于 055A UMD）
我实际部署的版本（源文件在 23:26:31 被**其他人**改成了窄判据并只重编了 arm64，见 §3.3）在 `a740_dxgi_present_common` 里有 3 处改动：
1. `#include <stdio.h>`
2. 在 `is_primary_present` 计算之后新增：
   ```c
   BOOL exp_force_wait = is_primary_present ? FALSE : TRUE;   /* ← 我写的（错误/过宽）判据 */
   if (exp_force_wait) {
       run_ahead = 0u;
   }
   ```
3. 在 `else` 分支（非 primary）里把 `hr = a740_sync_gpu_paced(device, run_ahead);` 改成计时版本：`run_ahead=0` → `a740_sync_gpu_paced(device, 0)`（= `a740_sync_gpu_done`，全量等 GPU fence 完成）在 `pfnPresentCb` 之前；并每 64 次向 `C:\Users\Public\dby_055c_stats.log` 追加一行 `0x055C force-wait n=… avg_us=… max_us=…`，同时 `A740_WARN("0x055C force-wait …")`。

**~~疑似卡死根因~~（已撤回，见 §0）**：我原先猜「`exp_force_wait = !is_primary_present` 条件太宽 → boot/登录阶段 DWM/登录 UI 的 present 被强制全同步 → 卡死」。**用户/另一 AI 的排查证明这不是本次卡死的原因**（根因是 deploy 强制重启 → NTFS 未落盘 → `elishrgpu.sys` 损坏）。这条判据是否真会误伤 DWM 路径**未被实测证实**；若要重做 055C，仍建议用下面的窄判据（`IsPresentable && is_optional_primary`）更稳妥。

**修好的判据（狭窄版，已有人改在源文件里）**：
```c
BOOL exp_force_wait = (src->base.IsPresentable && src->is_optional_primary) ? TRUE : FALSE;
```
（只对 app composed / optional-primary flip-model swapchain，例如 Edge；DWM 自己的 MPO/primary present 不受影响。）

### 3.3 注意：`trial-055c-umd` 源文件在 23:26:31 已被别人改过
- `trial-055c-umd\umd-dxvk\a740_dxgi.c` mtime **23:26:31**，包含 `/* 0x055C-fix: narrow to APP composed swapchains only … */` 注释与窄判据（我 23:09 的版本是 `is_primary_present ? FALSE : TRUE`）。
- `trial-055c-umd\umd\out\arm64\dby_d3d11umd.dll` mtime **23:26:40**，sha256 `4D0551DC1AF8182A…`（**这不是我部署的版本**；我部署到平板的是 `E58B196A…`）。
- x64 (`EEC93944…`) / x86 (`4ADE8A2B…`) 仍是 23:10 我编的旧（宽判据）版本。
- `trial-055c-umd\umd-dxvk\a740_dxgi.c.055c.diff` 是 23:29 生成的 diff（对 055A），内容已含 `0x055C-fix` 窄判据（**不是**我实际部署的代码）。

## 4. 恢复步骤（给救援的 AI）

### 4.1 要恢复的目标文件
把平板上这 3 个 UMD 换成 055A 版（或删掉/改名成别的也行——没有它们 Windows 会退回系统默认渲染）：

| 目标路径 | 应恢复为（055A）sha256 |
|---|---|
| `C:\Windows\System32\dby_d3d11umd.dll` | `7E12E3C856BD0B206ECC18BEB59702C58882984EEDB7DC4065A10E38C2041942` (6,203,392) |
| `C:\Windows\System32\dby_d3d11umd_x64.dll` | `A4B52439705609C96F9D5EF26FEC65491BD58BA3F245B2E836EA1EF03DCE93D6` (6,654,464) |
| `C:\Windows\SysWOW64\dby_d3d11umd_x86.dll` | `7935CC112F424438EC7E8BAAD8EE6A92EA77AA26D117C1419131AF73E1ED6813` (8,295,424) |

**055A 的源文件在平板 C: 上有这些副本（任选其一）**：
- `C:\dbygpu\stage_055a\dby_d3d11umd.dll` / `dby_d3d11umd_x64.dll` / `dby_d3d11umd_x86.dll`  ← 最直接
- `C:\dbygpu\bak_055c_*\dby_d3d11umd.dll` 等（055C 部署前的备份 = 055A UMD）
- `C:\Windows\System32\dby_d3d11umd.dll.old_20261221_2310xx`、`dby_d3d11umd_x64.dll.old_…`、`C:\Windows\SysWOW64\dby_d3d11umd_x86.dll.old_…`（055C 部署时 Move-Item 的旧文件 = 055A UMD；精确 ts 用 `dir ...\*.old_*` 看）
- 另外 `C:\dbygpu\bak_055b_*\` 里也是 055A UMD。

**KMD**（可选，不换也能启动）：`C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`（服务名 `elishrgpu`，真实路径以 `HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu` 的 `ImagePath` 去掉 `\SystemRoot\` 为准）。要回退就换成 `C:\dbygpu\stage_055a\dbygpu.sys`（055A `6218…`）或 `bak_055b_*\dbygpu.sys`。055C 的 sys 在 `C:\dbygpu\stage_055c\dbygpu.sys`（`2C69…`）。

### 4.2 怎么进得去（WOA 平板，无 WinRE）
用户确认「这不是电脑，没有自动修复那些东西」。可尝试：
1. **UEFI 菜单**：关机 → 按住 **音量上 + 电源**（或 音量下 + 电源 / 两个音量键 + 电源）开机，或接 USB 键盘按 Esc/F2/Del/F12，看是否有 Boot Manager / Device Manager / UEFI Shell 等。
2. **U 盘启动**：Windows PE 或 Linux Live（Ubuntu 等）。进 PE/Linux 后挂载 C:（NTFS），按 4.1 复制文件。
3. 最坏：重装/还原系统镜像。

### 4.3 命令（在 WinPE 的 cmd / Linux 里等价操作）
```cmd
dir C:\dbygpu
dir C:\dbygpu\stage_055a
dir C:\dbygpu\bak_055c_*
dir C:\Windows\System32\dby_d3d11umd*.old_*
dir C:\Windows\SysWOW64\dby_d3d11umd*.old_*

copy /y C:\dbygpu\stage_055a\dby_d3d11umd.dll     C:\Windows\System32\dby_d3d11umd.dll
copy /y C:\dbygpu\stage_055a\dby_d3d11umd_x64.dll C:\Windows\System32\dby_d3d11umd_x64.dll
copy /y C:\dbygpu\stage_055a\dby_d3d11umd_x86.dll C:\Windows\SysWOW64\dby_d3d11umd_x86.dll
```
（按 Y 覆盖；然后重启。也可把 `.old_…` 文件 copy 回去，效果一样。）
Linux live 里：`mount -t ntfs3 /dev/nvme0n1pX /mnt` 之类，然后 cp。

### 4.4 恢复后验证（能进系统的话）
- 能 SSH：`god@192.168.31.102`，key `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad`；helper `E:\ai进程\tablet.ps1`（`$o`/`$t`/`Invoke-Tablet`）。
- 核对：`Get-FileHash C:\Windows\System32\dby_d3d11umd.dll` 应为 `7E12E3C8…`；`Get-Content C:\Windows\dby-gpu-kmd.log -TotalCount 1` 应为 `… build = 55c`（`0x055C`）；`Get-Process dwm`、`msedge`、GPU 进程是否加载 `dby_d3d11umd.dll`。
- 看看 `C:\Windows\dby-gpu-kmd.log` 最后几行 tick，确认这次 boot 卡在哪一步（若还在的话）。
- 之后**不要再部署 055C 的宽判据版本**；如果要做 055C 实验，用 §3.2 的窄判据（`IsPresentable && is_optional_primary`），并且先只换 UMD、确认。

## 5. 环境/路径速查

### 平板端
- IP `192.168.31.102`，用户 `god`（SSH key 见上）。`E:\ai进程\tablet.ps1` 里 `Invoke-Tablet '<ps>'` 是封装。
- KMD 服务名 **`elishrgpu`**；sys：`C:\Windows\System32\DriverStore\FileRepository\elishrgpu.inf_arm64_172db243e84e3d9e\elishrgpu.sys`（以 ImagePath 为准）。
- KMD 日志：`C:\Windows\dby-gpu-kmd.log`（KEEP 1280 + ring 768，tick 15.625 ms）、`C:\Windows\dby-gpu-kmd-b.log`。
- UMD：`C:\Windows\System32\dby_d3d11umd.dll`、`C:\Windows\System32\dby_d3d11umd_x64.dll`、`C:\Windows\SysWOW64\dby_d3d11umd_x86.dll`。
- `C:\dbygpu\`：`stage_0558/0559/055a/055b/055c\`、`bak_0558_20261221_210234`、`bak_0559_20261221_223131`、`bak_055a_20261221_225237`、`bak_055b_<ts>`、`bak_055c_<ts>`、`deploy_0557..055c.ps1`、`deploy_055*_result.txt`、`stage_055c\`。
- 计划任务：`DBY_Deploy0558/0559/055A/055B/055C`（都是 Ready，SYSTEM，指向 `C:\dbygpu\deploy_*.ps1`；**别去启动它们**）、`DBYStopCap`、`DBY-M-Pencil-Agent`。
- 注册表 `HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters`：`LogEnable=1, RefreshHz=120, DfpsEnable=1, SelfBringup=2, DisplayEnable=1, PofxEnable=0, HwPreemptEnable=0`。
- `C:\Users\Public\dby_055c_stats.log`（055C UMD 写的统计，若存在可看有没有 force-wait 行 → 可反证 UMD 是否在 boot 阶段跑到）。
- `C:\dbygpu\gpu.disable` 是 KMD 崩溃熔断开关文件（存在→KMD 停 GPU）。可以在 PE 里 `echo > C:\dbygpu\gpu.disable` 作为尝试（但应优先恢复 UMD）。
- 抓取工具（若系统回来）：`E:\ai进程\capture_gpu.ps1 -Action start/fetch`，stop 用计划任务 `DBYStopCap`（`C:\Users\god\DBYFrameLab_7fad1ff0\stopcap.ps1`）。**目前没有在跑的 logman 抓取**（最后 live055bgpu 23:01:40 已 stop/fetch）。

### 本地 PC（D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2）
- 源码/构建目录：`trial-0558-sync\`（0558）、`trial-0559-diag\`（0559）、`trial-055a-nc\`（055A）、`trial-055b-preempt\`（055B-A）、`trial-055c-umd\`（055C；源文件 23:26 被他人改过，见 §3.3）、`trial-055c-outbound\`（**不是我建的**，23:05 出现）。
- 抓取目录：`E:\ai进程\live0558gpu3_2222\`、`live0559gpu2_2242\`、`live055agpu_2257\`、`live055bgpu_2301\`（各含 ETL/CSV/CPU/KMD before-after log + `SUMMARY.md`）。
- 部署脚本：`E:\ai进程\deploy_0559.ps1`、`deploy_055a.ps1`、`deploy_055b.ps1`、`deploy_055c.ps1`。
- 文档：`docs\HANDOFF_0558_SYNC_2026-12-21.md`（0558 之前的状态/历史坑）、`docs\AUDIT_0558_FINDINGS_FOR_REVIEW_2026-12-21.md`、`docs\FIX_PLAN_FLICKER_RESIZE_VS_6SPRO_2026-12-21.md`（旧计划 1.x/2.x）。
- 构建：KMD `trial-xxx\scripts\build_kmd.ps1`（MSVC `/W4 /WX`）；UMD 在 WSL Ubuntu-24.04（root）：`wsl -d Ubuntu-24.04 -u root -- bash -lc 'cd /mnt/d/.../trial-xxx && bash scripts/build_umd_055c.sh arm64|x64|x86'`。

## 6. 0x0558→055C 改动摘要（背景）

- **0x0558**（前序）：2.1+1.1+1.2（DWM compose 水位、DirectFlip->WAIT_SCANOUT_IDLE 联动等）。线上 21:09:32。
- **0x0559**（我）：诊断计数（compositor pid、create/destroy、proc table、nonDWM submits、dwm submits 3 节点、wait_scan caller 分桶、dfp imm fail 5 原因、mark/scanout 等）；加固（EgProcCurrentSnapshot 双校验、EgQueueSubmit 仅 IbCount>0 推 LastSubmittedRenderSeq、armed 被顶掉时补 DWM notify、MPO3 per-layer fence 保守版）；3 处 `KeDelayExecutionThread` 改 `EX_TIMER_HIGH_RESOLUTION` 500 µs 步进（共享 timer+mutex）；latch 确认时唤醒 DFP worker。→ 诊断确认：Edge-on-GPU 每 present 发 WAIT_SCANOUT_IDLE ~60/s（nonDwm 分桶）；CompositorPid=dwm；DWM 只 Node0。
- **0x055A**（我）：UMD `TOPAZGPU_NR_MARK_REDIRECTED`(0x1009) + KMD handoff 标记（`PresentedDwmSubmitSeq=g_DwmSubmitSeq; KeMemoryBarrier(); RedirectedActive=1`）→ **1.2 回站等待首次激活**（dwm_wait calls 85→327→476，waited≈96%）；**1.3** `SCANOUT_HINT`→`IsScanout`→leaf PTE 强制 NC（scanout allocs 86→146，nc ptes +42k/+38k 每窗口）。ETW 明显改善（DWM 73.3/s, present→frame p50 7.45 ms）。**但用户体感「没有任何区别，闪屏和延迟还是很严重」**。
- **0x055B-A**（我）：`PreemptionCaps`→`DMA_BUFFER_BOUNDARY`（只改 KMD）。preempts 仍 1111/1385/1303 每 30 s（没降），ETW 变差 → 已回退（055C KMD 里改回 PRIMITIVE/DISPATCH）。055B-B（页表 Segment 0）按 lead 指示未做。
- **0x055C**（我，出事）：UMD-only 实验——「出站竞态」假设：non-primary/composed present 强制 `run_ahead=0`（`a740_sync_gpu_paced(device,0)` 全量等 GPU 完成）再 `pfnPresentCb`。→ 部署后卡徽章。
- 用户体感时间线：0558-on-GPU 严重；0559 略好；055A 数字更好但体感无区别；055B-A 无区别；055C 卡死。

## 7. 历史坑（别踩）
- `QUERYSEGMENT4.Flags.CacheCoherent=1` 是 D1b-5c 历史坑（dxgkrnl 不 commit VidPn / 桌面崩），**不要动**。
- 055B-B 的规格（未做）：`o->PagingBufferSegmentId=0`、`d->PageTableSegmentId=0`、`d->PagingProcessPageTableSegmentId=0`、`c->ZeroInPteSupported=1`、compact 壳分配（见 `docs\FIX_PLAN_FLICKER_RESIZE_VS_6SPRO_2026-12-21.md` 修改项 2.2 第 2–3 条）。
- 触发 boot 异常的风险点：强制 `shutdown /r /t 3 /f`、以及任何影响 DWM/登录 UI present 路径的 UMD 改动。
