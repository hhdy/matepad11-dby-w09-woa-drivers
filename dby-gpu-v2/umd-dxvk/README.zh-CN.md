# Adreno740-D3D11-DXVK

[English](README.md) | 中文

> [!CAUTION]
> **分发声明：请勿将本项目及其发布文件发布或转载至酷安，严禁使用任何中国的网盘进行分发。**

基于 DXVK 的高通 Adreno 740 WDDM Direct3D 11 用户态显示驱动（`adreno740_d3d11umd.dll` ARM64X 与 `adreno740_d3d11umd_x86.dll` x86）。

## 主要功能

- 基于 Turnip Vulkan 的 WDDM D3D11 UMD，支持 UBWC 4.0 跨进程共享表面
- 与 `QcomIris` 对接的异步 D3D11VA 硬件视频解码桥接（H.264 / HEVC / VP9 / AV1）

作为子模块集成于 [SharkyWoA-sheng](https://github.com/SharkyWoA/SharkyWoA-sheng)。

## 许可证

本项目采用 **GNU Affero General Public License v3.0 或更高版本（`AGPL-3.0-or-later`）** 开源，详见 [LICENSE](LICENSE)。

包含 DXVK、Triton、winddk_compat 等第三方组件，详见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)。
