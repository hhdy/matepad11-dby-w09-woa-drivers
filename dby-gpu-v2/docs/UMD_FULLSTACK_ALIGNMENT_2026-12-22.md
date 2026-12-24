# DBY-W09 / A650 sheng 用户态图形栈接入计划

2026-12-22 · 静态审计与实施建议 · 所有相对路径以 `native_build/dby-gpu-v2/` 为根。下文 KMD 指 `dby-a650-sheng/`，旧线指 `kmd/wddm/`、`turnip-overlay/` 和 `umd-dxvk/` 的现有组合。

**建议先在隔离目录构建 Mesa 27 + 参考 DXVK，保留 DBY 三架构文件名。** 先验证 ARM64 离屏提交、回读及跨进程共享，再验证 WSI 和桌面。D3D12、WGL、Venus 分别验收并单独启用。旧 Turnip 和旧 DXVK 留作成套对照，避免逐个替换系统 DLL。第一批只需新增离线检查、构建适配和测试，详见第 5 节。

本次核查了三份参考仓库、现有脚本、KMD 源码和九个历史 PE 的机器类型及导出。未编译、加载驱动、改注册表、部署或运行硬件测试。当前 WSL 用户无权读取 `/root/mesa-build/dby-v2`，其中的源码版本、补丁状态、交叉文件与历史二进制的对应关系均未核实。下列版本号和硬件返回值来自源码，不能代替实测。

## 1. 构建入口与移植边界

| 参考仓库与本地 HEAD | 可复用入口 | 移植到 DBY 的工作 |
| --- | --- | --- |
| `ref/Adreno740-UMD-Mesa` · `e0a52d6166af` | `apply_turnip_27.py:1–45` 指定上游 Mesa `3b45ed48e81f5237e66199add1d4aaa25150e270`。先复制 `overlay/src/freedreno/drm/wddm/` 到干净 Mesa 的 `src/freedreno/drm/`，再运行 `python3 apply_turnip_27.py <mesa_root>`。 | 新增 Meson/Ninja 三架构交叉构建入口，逐架构独立源码副本或隔离生成文件。确认 `FD_WDDM`、Freedreno Vulkan、`fd_wddm.c`、`tu_knl_drm_msm.cc` 实际参与编译。先构建 `src/freedreno/vulkan/vulkan_freedreno.dll`，再按架构归档。保留补丁锚点检查，单独改生成代码中的 DLL 查找。 |
| `ref/Adreno740-D3D11-DXVK` · `da6fcef09fe2` | `apply_dxvk_adreno740.py` 面向 `anonymix007/dxvk` 的 `umd` 分支，含外部图像、P010/P016 和 dxbc-spirv 修正。`Makefile` 需要 DXVK 子模块、WDK 头、LLVM-MinGW、Python、glslangValidator。 | 在固定提交的完整 DXVK 副本上先应用 740 脚本，再应用 `umd-dxvk/apply_dxvk_adreno650.py`。沿用 `umd-dxvk/build_dxvk_umd.sh:12–48` 的 `PREFIX/BUILD_DIR/DXVK_PATH/WDK_INC/UMD_NAME/DEF_FILE` 参数和 x86 `--kill-at`，改为指向隔离前端与 DBY 的三套 `.def`。现有脚本只调用 make，未自动执行两个补丁。 |
| `ref/Adreno740-D3D12-VKD3D` · `0dcfca59448a` | `apply_vkd3d_wddm.py:1–18` 面向 vkd3d-proton v3.2.0+，静态链接 `a740_d12_vkd3d.c/.h`、WDDM helpers、dxil-spirv 与 `adreno740_d3d12umd.cpp`。 | 参照 `scripts/prep_vkd3d_wsl.sh` 和 `scripts/build_d3d12_arch.sh arm64\|x64\|x86` 重建隔离流程。先准备完整 vkd3d-proton 和前端副本，再复制 bridge、运行补丁、生成含 `widl` 的 cross file、Meson/Ninja、链接并核验 `OpenAdapter12`。排除旧的 `fd740_d3d12umd.c` 和 `a740_d12_vk.cpp` 路径。 |

### 现有脚本中不能直接沿用的假设

- `dby-a650-sheng/build_sheng_a650.ps1:61–79` 链接并签名 `dbygpu.sys`，复制 `dbygpu.inf`。该步骤没有收集 UMD、ICD JSON 或生成完整安装包。先单独做离线 staging 和缺件检查。
- `turnip-overlay/apply_dby_turnip.py:1–50` 针对 Mesa 26.2.7 的 `tu_knl_wddm.cc`，复制旧线头文件。`apply_dby_wsi_dxgi.py` 可参考架构分支和 WSI 布局。Mesa 27 已有 WSI 实现，避免再叠整套旧补丁。`trial-055i-sync/scripts/patch_and_build_turnip_055{e,f}.sh` 会还原旧源码备份并写入其他 trial，不能用作新构建入口。
- `umd-dxvk/build_umd_fix.sh` 会原地改变旧 DXVK 的内存、等待和 Map 策略。新线先保留参考实现。与参考仓库对比，本地 `a740_dxgi.c` 有 +1084/−40 行，`a740_resource.c` 有 +436/−22 行，`a740_dxvk.cpp` 与 `a740_adapter.c` 相同。建议按功能移植 bootstrap、视频与 ABI 头选择，避免捎带旧帧缓冲和同步补丁。
- `scripts/prep_vkd3d_wsl.sh:99–111` 复制旧 `dby_escape.h`，生成空 `a740_pm4.h` 并改写 include。改用 KMD 的 `src/adreno740_escape.h`、`src/msm_drm_k.h` 和项目根 `a740_pm4.h`，按实际依赖检查编译。`build_d3d12_arch.sh:50–82` 收集构建目录所有 `.a`，应固定库清单，防止残留库参与链接。保持禁用递归 D3DKMT 建设备，核验无直接 `dxgi.dll`、`d3d12.dll` 导入。
- WGL 另建产物组。参考 `apply_freedreno_ogl.py` 使用 `freedreno-native-ogl27.patch`，`build_ogl_dispatch.py` 和 `verify_freedreno_ogl.py` 负责分发器构建与验证。参考分发器使用 ARM64X/x86，分别选择 Zink 或原生 Freedreno。旧 `turnip-overlay/dby_ogl_dispatch.c` 选择 `dby_ogl_arm64.dll` / `dby_ogl_x64.dll`。仅在分发器、后端、依赖和注册名成套验证后启用。`--zink-name` 有固定候选，直接传 DBY 名会失败。

## 2. DLL 命名、加载和安装包

下表是现有构建目录中已核对的 PE，也作为新线建议沿用的名字。D3D11 取自 `umd-dxvk/out/<arch>/`，Vulkan 取自 `turnip-overlay/out/<arch>/`，D3D12 取自 `umd/out_d3d12/`。三个参考项目 README 的 ARM64X + x86 约定与 DBY 现存三份独立构建不同。不要把无后缀文件复制改名当作 x64 编译结果。

| 架构 / PE Machine | D3D11 | Turnip ICD | D3D12（后启用） |
| --- | --- | --- | --- |
| arm64 / `AA64` | `dby_d3d11umd.dll` | `vulkan_freedreno.dll` | `dby_d3d12umd.dll` |
| x64 / `8664` | `dby_d3d11umd_x64.dll` | `vulkan_freedreno_x64.dll` | `dby_d3d12umd_x64.dll` |
| x86 / `014C` | `dby_d3d11umd_x86.dll` | `vulkan_freedreno_x86.dll` | `dby_d3d12umd_x86.dll` |

- 三套 D3D11 都导出 `OpenAdapter10_2` 和 `A740D11SetWsiShell`，D3D12 都导出 `OpenAdapter12`。三套 ICD 都有 `vk_icdGetInstanceProcAddr`、`vk_icdGetPhysicalDeviceProcAddr`、`vk_icdNegotiateLoaderICDInterfaceVersion`。旧 ARM64 ICD 还导出 `elish_ext_register/unregister`、`elish_fb_bo_claimed/request`。这些旧扩展不应成为 Mesa 27 的必需导出。
- 需要双向对齐。D3D11 → ICD 参考本地 `a740_vk_bootstrap.c:221–240` 和 `.h:29–35`。ICD → D3D11 的 Mesa 27 脚本第 2077 行仍选择 `adreno740_d3d11umd[_x86].dll`，应采用 `apply_dby_wsi_dxgi.py:480–484` 的三分支。Zink → ICD 第 4564–4566 行、D3D12 → ICD 的 `a740_d12_vkd3d.c:529–548` 同样缺少独立 x64 名。记录命中模块绝对路径、架构和 LUID，防止回退到旧系统 ICD 或其他显卡造成误判。
- `dby-a650-sheng/src/dbygpu.inf:12–64` 把 ARM64 和 x64 D3D11 放到 `%11%`，x86 放到 SysWOW64。`DbyGpu.UmdX64` 虽声明 SyChpe32，实际 `CopyFiles` 没引用。三组 `UserModeDriverName{,X64,Wow}` 四槽均指向对应 D3D11。当前只复制无后缀 Vulkan DLL 和 `vulkan_freedreno_icd.json`，缺 x64/x86 专用 ICD，未覆盖它们的 loader 发现路径。D3D12、WGL 也未随包启用。
- 先检查直接加载 DLL，再分别用三种进程验证 Vulkan loader 的 JSON、注册视图与 `library_path`。仅补 DLL 不保证 loader 可见。D3D12 通过后再生成可选 INF 差异，参考 `scripts/deploy_d3d12_umd.ps1:19–24` 的第四槽及独立条目，并以运行时实际命中为准。该脚本会直接部署和写注册表，审计时不执行。
- `src/ddi.c:177–246` 的 `TgMigrateLegacyUmdRegistry` 保留 DBY 绑定，但成功打开 `hKey` 后第 208 行无条件返回，绕过第 233 行 `ZwClose`。建议在打开前直接禁用这段迁移，或保证所有成功打开路径都关闭，保持 740 注册写入禁用。作为独立小修审阅，避免与 UMD 切换混在一起。

## 3. 必须保持的图形 ABI

### 3.1 Turnip ↔ KMD

`src/adreno740_escape.h` 与参考 KMD 版本一致。旧 `kmd/wddm/dby_escape.h` 仅在末尾多一组 DBY 常量，两边 `msm_drm_k.h` 的 SHA-256 相同。旧 `umd-dxvk/a740_d11_abi.h:20–32` 会优先选中旧头。新线建议显式选择主线头，并用编译器依赖清单检查实际来源。Mesa 自带 `overlay/src/freedreno/drm/wddm/topazgpu_escape.h`，适合用独立翻译单元验证公共部分，避免重定义或用 include guard 掩盖差异。

| 检查项 | 当前源码契约与验证重点 |
| --- | --- |
| Escape | `TGPU=0x55504754`，`topazgpu_escape` 为 1040 字节，`data` 偏移 16、容量 1024。KMD `msm.c:4333–4341` 检查 8 字节对齐。客户端同时检查 NTSTATUS、`ret` 和有效载荷结果。`VERSION=0x1000` 返回 `msm 1.12.0`，符合 `fd_wddm.c:1139–1161` 的 `msm` 前缀探测。`VERSION` 路径会先调用 `HwStart()`，不能当成纯离线查询。 |
| DRM/MSM | `DRM_COMMAND_BASE=0x40`，GET_PARAM、GEM_SUBMIT、VM_BIND 的 Escape nr 分别为 `0x40/0x46/0x4D`。覆盖 GEM 创建、映射、提交、syncobj/fence、flink/open、关闭。校验三架构嵌套数组、64 位指针字段和数量上限。旧 `D3DKMTSubmitCommand` 路径成功无法证明新 `D3DKMTEscape` 提交成功。 |
| GET_PARAM | `src/adreno740.h:23–28,54` 与 `msm.c:4143–4162` 给出 GPU 650、chip `0x06050002`、GMEM 1 MiB、587 MHz、HBB 16、swizzle `0x6`、macrotile 1。VA 起点 `0x02000000`，大小为 `HwUserVaEnd() - start`。禁止沿用旧常量 `0x40000000/0xC0000000`。核对实际 PP_PGTABLE、优先级、FAULTS 和每进程映射。 |
| 显示同步 | `SCANOUT_HINT=0x1004`。参考和本地 `a740_dxgi.c` 都有 V1 `0x1005`，8 字节。Mesa `fd_wddm.c:2181–2199` 探测 V2 `0x1007`，请求 32 字节，`present_serial` 偏移 24。保留两条路径。区分 retired、busy、timeout、invalid allocation 和 device lost，禁止把超时或传输成功直接看作可复用。 |

**两个影响硬件验证的分歧**

1. `turnip-overlay/apply_dby_turnip.py:181–219` 按旧版本 ≥2.0.3 自动放开 GMEM/UBWC，并将 `device->gmem_base` 固定为 0。主线 `msm 1.12.0` 在该旧判断下默认走 SYSMEM+NOUBWC，主线 `GET_PARAM(GMEM_BASE)` 却返回 `0x00100000`。保留 `msm` 名称和协议版本。先测 SYSMEM 线性读回，再单独测 GMEM clear、跨 tile 图案、resolve 和读回，记录实际基址及故障计数，通过后再开 UBWC 3.0。旧注释和常量均无法单独证明正确基址。
2. `msm.c:4156` 对 `MSM_PARAM_RAYTRACING` 固定返回 1，需要核查 A650 实际支持和最终 Vulkan/D3D 功能枚举。`MSM_PARAM_VM_BIND=0x15` 按 PRR 支持返回 0/1/2。Mesa 27 脚本第 3530–3535 行读取 `MSM_PARAM_HAS_PRR`，构建时核对上游头数值及布尔语义。未验证前不要把零页模拟等同于硬件 PRR，暂不承诺稀疏驻留或硬件光追。

### 3.2 D3D11、WSI、D3D12 的共享资源

- `topazgpu_alloc` 固定 64 字节，`TPGA=0x41475054`，`bo/bo_offset/flags/reserved` 偏移为 24/28/40/44。`flags` 保留 primary、D3D12、present、VidMm BO、旋转位 8–10 和 non-prerotated 位 11。`a740_d11_abi.h:47–52,490–498` 规定 `reserved[0]` 线性 `0xA740D110` 或 optimal `0xA740D111`，`[1]` 为 DXGI 格式，`[2:3]` 可为第二平面 offset/pitch，`[4]` 打包 mip/array/sample 及 storage 位 24。按资源类型解码，部分 primary 在 `[2:3]` 写刷新率，D3D12 线性资源可能在 `[0]` 写 pipe format，`[3]` 写 D3D12 flags。参考 `a740_resource.c` 本地第 652–653 行及 `adreno740_d3d12umd.cpp:992–995,4759–4765`。
- `apply_turnip_27.py:3969–3995` 通过 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT` 导出 32 位 GEM flink name 并写入 modifier。参考 D3D11 `a740_resource.c:434–503` 和 D3D12 `a740_d12_vkd3d.c:1793–1889` 使用相同类型。区分 GEM 名、进程内句柄、IOVA、CPU VA 与 NT 句柄。验证生产者退出、消费者延迟释放、重新打开和错误格式拒绝。先以线性 primary 和 NV12/P010 验证，再测试 optimal 的 UBWC 3.0、元数据和 storage 用法一致性。禁止继承 UBWC 4.0 假设。
- `A740D11SetWsiShell` 是 `__cdecl`，`A740WsiShellHook` 的 magic `0xA7405753`、版本 1、大小 108、`current_slot` 偏移 40、`gem_bo[16]` 偏移 44，缓冲数 2–16。对照 Mesa 脚本第 1654–1670 行和本地 `a740_d11_abi.h:683–709`，测试 resize、旧链销毁、槽位轮换、异常退出与跨线程生命周期。保留 A740 线协议标记。
- 旧 `umd-dxvk/a740_dxgi.c:556–560` 和 `a740_resource.c:1099–1100` 运行时获取 `elish_ext_register/unregister`，缺失时部分路径会退回 CPU。新线优先采用参考 GEM 共享和 KMD fence/扫描退役语义。用实际呈现路径和 GPU 回读验收，不能只看 DLL 能否加载。
- `apply_dxvk_adreno650.py:18–27` 让 `storageBuffer8BitAccess` 和 `VK_KHR_swapchain` 在 DXVK UMD 设备选择时可选。验证生成 shader 未使用缺失能力，另测 Vulkan 应用 WSI。D3D12 独立查询功能。`adreno740_d3d12umd.cpp:6061–6096` 跳过 DWM 并写入 `0x43050A01` 作为适配器标识，改为查询 DBY 身份并保留 DWM 使用 D3D11，禁止仅通过强制 Feature Level 验收。

## 4. Venus 视频桥接

`venus/build_venus.ps1:13,48` 与 `venus/venus_priv.h` 直接使用 `umd-dxvk/win_iris_ioctl.h`。现有 `venus/out/pkg/dbyvenus.sys` 通过 `\\.\QcomIris` 与 `\\.\WinQcomIris` 暴露兼容接口。设备名可打开仅说明存在该接口。

| 路径 | 差异与处理 |
| --- | --- |
| 能力 | `venus/dbyvenus.c:1429,1501–1510` 的 `GET_INFO` 报 H.264、HEVC、VP9，`venus_dec.c:1036–1038` 也只映射这三类。本地 `a740_d11_video.cpp:233–245` 的 AV1 开关默认打开。建议按 `codec_mask` 与实测格式取交集，探测失败不暴露硬解。 |
| 现有 VA 零拷贝 | 本地头新增 `IOCTL_IRIS_ATTACH_GPU_BUFS_VA=0x00222028`，传 `uint64_t user_vas[]` 和大小。本地视频代码第 1015–1031 行先尝试 VA，再试 GEM。`venus_dec.c:1497,1779–1829` 锁定用户页并处理 VA、`DECODE_ZC=0x00222024` 等请求，未见 GEM attach 分支。保留 VA 请求与映射寿命，先验 `DECODE_FRAME` 拷贝，再试 ZC，失败关闭外部输出会话后重开拷贝模式。 |
| 参考 GEM 零拷贝 | 参考视频代码只使用 `IOCTL_IRIS_ATTACH_GPU_BUFS=0x00222020`。KMD 的 `src/adreno740_dmabuf.h` 和 `msm.c:4899–5005` 已提供 `\Callback\Adreno740GemDmaBuf`、`A7DB` v1 PIN/UNPIN。Venus 尚需实现消费者。验证 owner、GEM 名到 BO 的解析、容量、缓存属性、MDL、cookie、SMMU 映射与逐项失败回滚。先排空 DMA、解除映射及 UNPIN，再释放 Vulkan 内存。独立覆盖进程退出、重复关闭和分辨率变化。 |

## 5. 第一批可安全实现的代码动作

以下均为后续建议，路径为拟新增位置。前四项可在无平板、无安装权限的环境完成，所有输出进入独立 `dby-a650-sheng/out/umd/<build-id>/<arch>/`。

| 顺序 | 工作项 | 验收方式 |
| --- | --- | --- |
| 1 | 新建 `dby-a650-sheng/umd/inputs.json` 与 `tools/check_umd_inputs.py`。固定三个参考 HEAD、Mesa SHA、DXVK/vkd3d-proton 及递归子模块 SHA、工具链版本和补丁哈希。允许传入路径，拒绝就地修改参考树与旧构建树。 | 缺源、错版本、未初始化子模块和重复补丁锚点均明确报错。旧工作目录不变。 |
| 2 | 新增 `tests/test_umd_abi_host.*`，独立编译 KMD、Mesa、D3D11、视频头并比较布局、枚举和样本。补齐 V1/V2 退役结果、WSI 槽位、D3D12 flags、VA/GEM 两类 attach 测试。 | 三架构静态断言通过。故意改变偏移、命令号或缓冲数能被拒绝。复用 `tests/test_msm_present_host.c`、参考 DXVK `tests/test_d3d11_dxvk_host.c` 和 Mesa 的 `test_fd740_waits.py`、`test_wddm_present.py`、`test_phase5.py`，先核对各自路径假设。 |
| 3 | 新建 `tools/check_umd_package.py`，只读解析 PE、imports/exports、JSON 和 INF。先用九个历史 PE 做输入，再检查候选包。区分必需 D3D11+ICD、可选 D3D12/WGL/Venus。 | 现有 INF 应报告 x64/x86 ICD 缺项。能拒绝架构错配、x86 符号修饰、旧 740 DLL 查找名、错误 JSON 路径和意外依赖。输出文件哈希及缺件表。 |
| 4 | 新建 `umd/build_mesa27.sh`、`umd/build_dxvk.sh` 和最小 DBY 补丁，先实现 `--dry-run`。隔离应用参考补丁、主线头、DBY 三架构加载和 A650 特性配置。保留旧线作对照。 | 两次干净构建的输入、补丁清单和导出一致。新 DXVK 不依赖 `elish_ext_*`。构建失败不覆盖历史产物。D3D12 单独加 `build_vkd3d.sh`，先只链接与检查。 |
| 5 | 新增独立 probe，输出当前模块路径、架构、LUID、VERSION、GET_PARAM、提交回读及跨进程共享结果。另提单独的注册表句柄修复，保持原绑定。 | probe 可先用模拟响应测试错误分支。执行真实 Escape 前确认 KMD 硬件初始化已就绪。无部署、写注册表或自动重启动作。 |

## 6. 联调顺序与回退

1. **主线 KMD + ARM64 ICD。** 从 `turnip-overlay/test_phase2_vk.c` 的显式 DLL 参数开始。补充真实 GPU 提交、fence 与图案回读，比较 SYSMEM、GMEM、UBWC 三组结果。记录故障、超时及实际模块，任一像素错误或 SMMU fault 暂停下一步。
2. **D3D11 + WSI。** 从 `umd-dxvk/test_phase3_d3d11umd.c` 扩展到跨进程生产/消费、resize、DWM 合成和扫描退役。分别测试 ARM64、x64、x86。桌面稳定后按主线设计做 Edge 45 秒拖动缩放，核对 120 Hz、闪屏、半透明、1-VSync 占比、Present p99、TDR 和 CPU 回退。保留同场景对照数据。
3. **可选模块。** 用 `scripts/build_probe.sh` 和 `scripts/test_d3d12_probe.cpp` 验证 D3D12 创建、绘制回读与 D3D11 互开。WGL 独立测后端加载。Venus 依次跑 `test_venus_info`、`test_venus_dec`、`test_d3d11va`，分别对照拷贝、VA 和后续 GEM 路径。
4. **发布前。** 准备可恢复的同版 KMD、UMD、ICD、JSON、INF/catalog 与原绑定快照。每次只启用一个已验收的功能组。发现错架构、软件回退、闪屏、花屏、GPU fault、TDR 或持续泄漏，恢复上一个完整组合。保留三份参考仓库的许可证、第三方声明和对应源码记录。
