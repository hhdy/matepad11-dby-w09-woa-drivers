# DBY-W09 GPU 交接续记 · 2026-12-22

## 本次结果

实际工作目录为 `D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng`。接续同目录上一级 docs 下的 HANDOFF_2026-12-22_GPU_ALIGNMENT.md。当前 ARM64 的 KMD、Turnip、DXVK D3D11、VKD3D D3D12 都能构建。仅在主机验证，不能据此判断平板能启动或显示正常。没有连接或部署平板，055I 只是上一次记录。没有同步至 Git 副本、提交或推送，仓库 HEAD 仍为 d369f91。

## 本机验证

- MSVC 14.44 + WDK 26100 的 ARM64 构建通过，最终日志 `out/kona-build.log` 无编译警告。测试证书签名工具返回成功，Get-AuthenticodeSignature 为 UnknownError，证书链终止于本机不信任的根。未更改信任设置。
- `out/kona-host.log` 为 10/10，覆盖实际固件的全部截断长度、无效布局、GMU 地址映射、SMR 匹配、ATS PAR、模拟寄存器下的实际 gpu_smmu.c 页表、TLB 超时与路由恢复、固件解析、旋转、翻页和并发退出。旋转测试增加 1600×2560 和 2560×1600。退出测试自带的 ASan/UBSan 字样不代表本次 MSVC 开启了这些检测器。
- `out/pe-arm64.json` 记录四个文件的完整 SHA-256、架构、直接导入、导出和目标文件名。三套 DLL 未直接导入 dxgi、d3d12、d3d12core 或 vulkan-1。两套 D3D 仍含动态加载 vulkan-1 的回退路径。文件名和静态检查无法确认运行时实际加载哪个 DLL。
- 旧包与重构前快照保存在 `out/pre-kona-20261222/`。其中 sys 的 SHA-256 为 6986C8FFE9C78C65333496436A68F5E80EFA5BAE0BB22469702A0C9DFE1C13B7，属于上轮未上机的 KMD，不能当成平板 055I 的回退包。

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| out/pkg/dbygpu.sys | 348560 | ce83b4c1e906bdec5aef68c55136f32ad075c2bfdb2d40700157bbbafd05d4ab |
| out/umd/mesa/arm64/vulkan_freedreno.dll | 12725760 | f76b0604402c048d444397cd0d2a54fa1aca8a17a94f4d85b8d981ce521cfa37 |
| out/umd/d3d/dxvk/arm64/dby_d3d11umd.dll | 6186496 | 63606711d86dce392a5be24660e34c1adea67420141e6e02b3efca827f482f9d |
| out/umd/d3d/vkd3d/dby_d3d12umd.dll | 6084096 | 8f264774a7cbf70bd06b9b5b2005ffe47ebf68fd727ee76e9a28242872366f49 |

## 技术改动与限制

- 补全 src/kona_layout.h。使用 `../../dby-gpu/fw/a650_gmu.bin` 的九个描述符和七个数据块做布局检查，不验证载荷完整性。不同布局的固件会被拒绝。GMU 低窗口为 [0x4000, 0x160000)，共享区为 [0x60000000, 0x60009000)，HFI 在 0x60005000。CB1 只接管已核对的空槽，失败时禁止带着超时继续启用，关闭时恢复原 S2CR 并清空 HFI 引用。GICD 只做读取。
- 单环模式，优先级查询和队列创建使用同一个环数。抢占只申报 DMA 缓冲区边界。未验证四环和 IFPC。移除打开注册表后直接返回的旧迁移路径。DPU6 INTF1 改为 0x6A800，只报内屏，未开放亮度接口和动态切换，模式列表和 EDID 只给出一个启动频率。按旧 DBY 代码的 vtotal 区间估算 60 Hz，缺少有效时序时沿用 120 Hz 默认值，需实测。
- Mesa 27 使用指定 DLL 和 ICD 目标，避开依赖 fmemopen 的 IR3 测试程序。WSI 指向 DBY D3D11，ICD JSON 指向同目录 DLL。DXVK 保留 Makefile 的着色器生成目录。VKD3D 固定版本缺参考补丁要求的接口，改用本机相同提交的 DBY 兼容差异，保存于 umd/d3d 下的两份 patch 和 wddm_bridge_helpers.c，在独立目录从固定提交重新导出并编译。非主机一致性内存的 CPU 写入刷新仍返回 E_NOTIMPL，需继续适配。未使用旧 DLL 充当新产物。

## 重跑

在上述工作目录用 PowerShell 运行 `.\build_sheng_a650.ps1` 和 `.\run_host_tests.ps1`。主机测试需要保留上述固件路径。Ubuntu-24.04 内使用 root 在相同目录运行以下命令，按顺序每次一个构建任务。

```bash
work=/root/mesa-build/sheng-d3d-20261222T134805Z
ARCH=arm64 bash umd/mesa/build_mesa27.sh
ARCH=arm64 DXVK_WORK="$work" bash umd/d3d/build.sh
ARCH=arm64 bash umd/d3d/build_vkd3d.sh "$work"
python3 umd/verify_stack.py --arch arm64
```

## 下一步

1. 使用相同脚本分别生成并核验 x64、x86，检查 x86 的 Mesa ICD 目标名和跨架构加载。补 WGL、Venus，核对 D3D12 内存同步及 KMD/UMD 的分配与共享句柄协议。
2. out/pkg 仅有 SYS 和 INF，缺少 CAT、安装文件与完整的 UMD 绑定，禁止当成完整安装包。先核对固件版本、实际设备服务和回退包。验证启动、CB0/CB1 翻译、HFI、环指针、IRQ、翻页、闪屏、恢复和实际加载的 DLL。
3. 依照用户约定，部署须单独确认。实机验证成功并获同意后再同步、提交、推送。

