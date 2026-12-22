# trial-0556-edge

0x0556 KMD 的未部署试验副本。它只增加 DFP worker 的 DIRQL → DPC 唤醒，保留 RenderSeq fence、CTL_FLUSH latch 和 PresentId 保护。

- 构建脚本：`native_build/dby-gpu-v2/trial-0556-edge/scripts/build_kmd.ps1`
- 输出：`native_build/dby-gpu-v2/trial-0556-edge/kmd/out/pkg/dbygpu.sys`（ARM64，已签名）
- **未部署到平板**
- 需要先用拖动/缩放 ETW 对比 `edge trial DPC queued/delivered` 与 FrameNumber 长间隔，再决定是否部署

分析文档：`dby-gpu-v2/docs/EDGE_DRAG_RESIZE_2026-12-21.md`
