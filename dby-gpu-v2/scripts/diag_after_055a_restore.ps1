$adb = 'E:\platform-tools\adb.exe'
$cmds = @(
    'mkdir -p /mnt/win',
    'ntfs-3g -o rw /dev/block/sda42 /mnt/win',
    'echo === DEPLOY RESULT ===',
    'cat /mnt/win/dbygpu/deploy_055c_result.txt 2>&1',
    'echo === KMD LOG META ===',
    'ls -la /mnt/win/Windows/dby-gpu-kmd*.log 2>&1',
    'echo === KMD LOG A HEAD/TAIL ===',
    'head -n 3 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null',
    'tail -n 10 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null',
    'echo === KMD LOG B HEAD/TAIL ===',
    'head -n 3 /mnt/win/Windows/dby-gpu-kmd-b.log 2>/dev/null',
    'tail -n 10 /mnt/win/Windows/dby-gpu-kmd-b.log 2>/dev/null',
    'echo === CURRENT elishrgpu.sys ===',
    'ls -la /mnt/win/Windows/System32/DriverStore/FileRepository/elishrgpu.inf_arm64_172db243e84e3d9e/elishrgpu.sys 2>&1',
    'sha256sum /mnt/win/Windows/System32/DriverStore/FileRepository/elishrgpu.inf_arm64_172db243e84e3d9e/elishrgpu.sys 2>&1',
    'echo === STAGE SYS ===',
    'sha256sum /mnt/win/dbygpu/stage_055a/dbygpu.sys /mnt/win/dbygpu/stage_0556/dbygpu.sys /mnt/win/dbygpu/stage_055b/dbygpu.sys 2>&1',
    'echo === GPU.DISABLE CHECK ===',
    'ls -la /mnt/win/dbygpu/gpu.disable 2>&1',
    'echo === UMD FILES CHECK ===',
    'ls -la /mnt/win/Windows/System32/dby_d3d11umd*.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd*.dll 2>&1',
    'echo === BOOTEX / NTBTLog / MINIDUMP ===',
    'ls -la /mnt/win/Windows/Minidump/ /mnt/win/Windows/ntbtlog.txt /mnt/win/bootex.log 2>&1'
)
& $adb shell ($cmds -join '; ')
