# frame-lab（数据不在 git 仓库内）

完整实测数据与脚本在项目 native_build 目录：

`D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\frame-lab\`

- 顶层：12-20 第一轮（probe 微基准、共享纹理分步计时、ETW）
- `2026-12-20-pm\`：12-20 第二轮（前台滚动、三架构窗口拖动/缩放、微信输入法），索引见该目录 README.md
- `2026-12-21-edge\`：12-21 Edge 拖动/缩放基线（`live1838.etl/.csv/.cpu`，KMD 0x0556+DPC / UMD 0x0555）+ `live0558\`（0x0558 实机 37 s 抓取）
- 12-21 晚 ~ 12-22 的实机抓取在 `E:\ai进程\live*` 目录（0558 / 0559 / 055A / 055B / 055D / 055D2 / 055D3 / 055E / 055G / 055H / 055I 各轮的 ETW + CSV + CPU 采样 + KMD 日志），对应报告见 `docs/DATA_REPORT_*.md`、`docs/REPORT_*.md`
- 文档：`docs/FRAMELAB_2026-12-20.md`、`docs/WETYPE_BLACKSCREEN_2026-12-20.md`、`docs/COMPARE_6SPRO.md`、`docs/EDGE_DRAG_RESIZE_2026-12-21.md`、`docs/DATA_REPORT_0558_055C_2026-12-21.md`、`docs/DATA_REPORT_055D_055D2_2026-12-22.md`、`docs/REPORT_055H_2026-12-22.md`、`docs/REPORT_055I_2026-12-22.md`
- 数据属于 KMD 0x053E / UMD DF0B7795 时期；12-21 已推进到 0x0555；当前线上 0x055I（build 562）。
