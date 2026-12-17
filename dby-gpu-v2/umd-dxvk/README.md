# Adreno740-D3D11-DXVK

English | [中文](README.zh-CN.md)

> [!CAUTION]
> **分发声明：请勿将本项目及其发布文件发布或转载至酷安，严禁使用任何中国的网盘进行分发。**

DXVK-based WDDM Direct3D 11 user-mode display driver (`adreno740_d3d11umd.dll` ARM64X and `adreno740_d3d11umd_x86.dll` x86) for Qualcomm Adreno 740.

## Features

- WDDM D3D11 UMD backed by Turnip Vulkan with UBWC 4.0 shared surfaces
- Async D3D11VA hardware video decode bridge with `QcomIris` (H.264, HEVC, VP9, AV1)

Built as part of [SharkyWoA-sheng](https://github.com/SharkyWoA/SharkyWoA-sheng).

## License

Licensed under the **GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`)**. See [LICENSE](LICENSE).

Includes third-party components (DXVK, Triton, winddk_compat); see [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
