# GPU 全栈对齐审计（6S Pro sheng → SM8250/A650）

- 日期：2026-12-22
- 主线：`dby-a650-sheng/`
- 旧线：`kmd/` 的 0x055x 单文件 KMD，已废弃，仅作回退与历史对照
- 范围：只审 GPU 驱动栈。包括 KMD、GPU SMMU、GMU/CP、4-Ring/IRQ/Keepalive、DPU/MDSS、Turnip/Vulkan、DXVK/D3D11、D3D12、Venus
- 不包含：UEFI、USB、触摸、音频、Wi-Fi 等外围驱动

## 结论

当前状态**还没有彻底对齐 6S Pro**。

KMD 已采用 6S Pro sheng 的模块边界，并把多处核心硬件参数替换为 SM8250/A650/DPU6/DBY-W09 参数。KMD 当前可编译、8 项主机测试全通过。UMD/Turnip/DXVK/D3D12/Venus 仍未完成新主线接入，当前平板仍运行旧 055I 组合。

## 本轮已完成的 KMD 修复

1. 构建清单补入 `gmu_run.c`、`gpu_boot.c`、`gpu_cp.c`。DP 仍由 `dp_stub_a650.c` 安全提供，外接 DP 没有启用。
2. 固件块写入改为按 A650 固件 extent 检查，不再用连续线性偏移覆盖未映射内存。已纳入真实 `0x00157000` 外部块。GMU pool 扩大到 100 页，extent 表增加该块。
3. GPU SMMU 窗口从 `0x40000` 收敛到 DBY MMU1 资源长度 `0x10000`，CB0/CB2 从 A740 固定偏移改为基于 DBY IDR1 已验证的 `0x8000/0xA000`。
4. 禁止直接映射 `apps_rsc_drv2`，避免与 QualcommPEP 的 RPMh TCS 所有权冲突。
5. GMU 启动值切到 SM8250/A650 方向。AHB fence `0x802800A0`，GMU SFR chip id `0x06050200`，清空私有 CP log 指针，GENERAL_10 使用 A650 chip id。
6. 删除启动和恢复路径的 A650 禁止 PM4 `CP_THREAD_CONTROL (0x17)`。单 Ring 启动超时现在返回失败，不再伪造 RPTR 继续运行。
7. QTB ECATS 未有 DBY 硬件资源证据时禁用，不再把 QTB 映射失败当成功。
8. LLCC `BCAST_AND=0` 时不再映射物理地址 0。
9. MPO IO 初始化补齐 `write_fetch_pipe_active`，MDSS 新建 SMR 使用 DBY 实测 `0x84020820`。
10. A650 不再上报 `MSM_PARAM_RAYTRACING=1`。内部面板刷新率枚举收敛到 120/60，不再发布 144Hz。

## KMD 对照结果

`dby-a650-sheng/src` 与 `ref/Adreno740-KMD/src` 对照：

- 26 个参考文件
- 9 个逐字节相同
- 17 个同名文件存在差异，主要是 A740/SM8550 → A650/SM8250/DPU6 参数替换和少量兼容层
- 新增硬件层：`src/hw_a650/`
- 新增 DBY DP 代码，但当前构建默认使用 `dp_stub_a650.c`
- 6S Pro 的 WDDM、Escape、BO、SMMU 地址空间、扫描槽位、DPU 规划和 fence/IRQ 框架已作为主干

## KMD 仍未完成或需实机核对

- GMU 启动顺序还需要与 `gmu_boot.c`/`gmu_run.c` 逐段合并验证。当前代码已经切换关键寄存器，但尚未在 DBY 实机启动。
- `apps_rsc_drv2` 禁用后，RPMh vote 必须由 PEP/GMU 现有路径提供，需实机日志确认电源/时钟稳定。
- QTB/ATS1PR/PAR 的 DBY 资源未证实，当前采取禁用 QTB 验证并回退路径。
- A650 4-Ring 硬件抢占尚未启用。代码保留 4-Ring 框架，但运行路径目前固定单 Ring。能力上报、调度实际状态还需统一。
- DP 是 stub，外接显示未接入。
- DBY NT36523 背光 DCS、60/120Hz 动态 DCS 还未完成。当前只收敛了枚举，不能宣称动态刷新已完成。
- DPU6 MPO 参数仍需要实机/主线寄存器核对。当前主机 MPO 测试通过不等于面板路径已经验证。
- `ddi.c` 的旧 UMD 注册迁移路径应继续清理，保持 DBY INF 绑定且所有句柄正确关闭。

## UMD/Turnip/DXVK/D3D12/Venus 状态

### 未完成

- 6S Pro Mesa 27 Turnip 尚未构建接入新 KMD。
- 新主线三架构 Vulkan ICD 尚未产出。
- 6S Pro 参考 DXVK 尚未完成三架构 DBY 命名和加载路径适配。
- D3D12/VKD3D 尚未构建接入。
- Venus DMA-BUF/GEM 交接尚未与新 `msm.c`/`adreno740_dmabuf.h` 完成消费者验证。
- 当前平板仍运行旧 055I UMD/KMD 组合，未部署 Pass 12。

### 接入原则

1. 参考源码、Mesa/DXVK/vkd3d-proton 版本和补丁哈希必须固定到隔离输入清单。
2. 新构建输出放在 `dby-a650-sheng/out/umd/<build-id>/<arch>/`，不覆盖旧 `umd/` 或系统 DLL。
3. 先做 PE/ABI/ICD/INF 静态检查，再做离屏提交和回读，再做 WSI、桌面、Edge 拖动缩放。
4. 任何上机验证必须携带完整 KMD+UMD+ICD+INF 的同版备份，使用安全刷盘和可验证回退。
5. 未经用户明确确认不部署到平板，不自动上传 GitHub。

## 构建与测试

- KMD 构建：`dby-a650-sheng/build_sheng_a650.ps1`
- 主机测试：`dby-a650-sheng/run_host_tests.ps1`
- 本轮结果：`HOST_TEST_SUMMARY: pass=8 fail=0`
- 本轮 KMD：326,544 B，SHA256 `6986C8FFE9C78C65333496436A68F5E80EFA5BAE0BB22469702A0C9DFE1C13B7`
- 签名工具执行成功，`Get-AuthenticodeSignature` 显示 UnknownError 是本机信任链不信任测试根证书导致，不能表述为系统已信任签名。

## 下一阶段

1. 完成 KMD 的 SM8250 逐段启动验证和静态审计收口，重点是 GMU、SMMU、CP 初始化、能力申报、DP/面板能力。
2. 建立 UMD 隔离输入清单与 ABI/package 检查器。
3. 构建 Mesa 27 Turnip ARM64，再做离屏 Escape/GET_PARAM/回读。
4. 构建参考 DXVK 三架构，再做 D3D11 WSI 和共享资源测试。
5. 之后单独接入 D3D12、WGL 和 Venus，逐项验收。
6. 全栈通过后再由用户决定是否部署到平板，最后才提交/上传仓库。
