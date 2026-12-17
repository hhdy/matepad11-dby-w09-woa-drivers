MatePad 11 (DBY-W09) 目前也需要先安装此基础显示驱动包（elishrgpu.inf / .cat / .sys），用于在全新系统中注册 ROOT\ELISHGPU 与 DriverStore 目录，然后再运行 install_dby_gpu.ps1 原地替换为新版 dbygpu.sys。
等后续整个 GPU 驱动重新合并为独立完整的一版后，将移除此依赖包。
