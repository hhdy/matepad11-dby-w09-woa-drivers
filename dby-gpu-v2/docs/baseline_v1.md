# v1 驱动实机性能基线（2026-12-15 采集）

- **驱动版本**：`elishrgpu.sys` (0x0416) + `elishumd_{arm64,x64}_dpi.dll` (`d3d10umd + Zink + Turnip`)
- **DWM 桌面帧缓冲（2560×1600，每 200 帧统计）**：
  - `fb: last 200 frames`: 173–190 partial, 10–26 whole, ~1740 rows/frame, **2557–2789 ms / 200 frames（平均 12.8–13.9 ms/帧 花在 map+escape CPU 拷贝）**
  - 单帧典型：`map 1.8–3.3 ms` + `escape 9.9–11.1 ms`
- **GDI 窗口合成开销（每 200 帧统计）**：
  - `gdi: last 200 frames`: 591–687 refreshes, 28k–43k rows uploaded, **1182–1499 ms（平均 5.9–7.5 ms/帧）**
- **CPU-GPU 同步开销**：
  - `D1b-6z2`: 4000 syncs avg **1036 us**（DWM） / 24000 syncs avg **642 us**（网易云音乐 x64）
- **V8 DComp 零拷贝首帧实测对照**：
  - 网易云音乐 `1868×1373` GPU `blit+wait` 仅 **1.62 ms**（对比 GDI 路径 10 MB 回读 + 缩放拷贝节省一个数量级），仅因旧 KMD `EgPresent` 拒绝 `Flags.Blt && NumDstAllocations == 0` (`0x88760873`) 而回退。
- **已知必须回归验证的视觉用例**：
  1. Windows 11 快捷设置 6 个图标（Dual-Source Blend + D3D11.1 LogicOp + `SV_Coverage`）。
  2. 网易云音乐（x64 Prism 转译，175% DPI，`1868×1373`）窗口完整铺满不缩角。