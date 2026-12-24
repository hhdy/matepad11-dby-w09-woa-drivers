$ErrorActionPreference = 'Stop'
$v2    = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$hw    = "$v2\kmd\hw_a650"
$wddm  = "$v2\kmd\wddm"
$out   = "$v2\kmd\out"
$objd  = "$out\obj"
$pkg   = "$out\pkg"
New-Item -ItemType Directory -Force $objd,$pkg | Out-Null

$vcBin = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64'
$kit   = 'C:\Program Files (x86)\Windows Kits\10'
$ver   = '10.0.26100.0'
$inc   = @("$kit\Include\$ver\km", "$kit\Include\$ver\km\crt", "$kit\Include\$ver\shared", $hw, $wddm)
$defs  = @('_ARM64_', 'ARM64', '_WIN64', 'STD_CALL', 'CONDITION_HANDLING=1', 'NT_INST=0',
    'WIN32=100', '_NT1X_=100', 'WINNT=1', '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00',
    'NTDDI_VERSION=0x0A000008', 'POOL_NX_OPTIN=1', '_USE_DECLSPECS_FOR_SAL=1')
$clArgs = @('/nologo', '/c', '/kernel', '/Zi', '/W4', '/WX', '/O2', '/Oy-', '/GS-', '/Gy', '/GF',
    '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise', '/Qspectre',
    '/wd4146', '/wd4214', '/wd4201', '/wd4324', '/FS', "/Fd$out\dbygpu.pdb") +
    ($defs | ForEach-Object { "/D$_" }) + ($inc | ForEach-Object { "/I$_" })

$objs = @()
& "$vcBin\cl.exe" @clArgs "/Fo$objd\dbygpu.obj" "$wddm\dbygpu.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on dbygpu.c' }
$objs += "$objd\dbygpu.obj"

& "$vcBin\cl.exe" @clArgs "/Fo$objd\msm_bo_sync.obj" "$wddm\msm_bo_sync.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on msm_bo_sync.c' }
$objs += "$objd\msm_bo_sync.obj"

& "$vcBin\cl.exe" @clArgs "/Fo$objd\a650_preempt.obj" "$wddm\a650_preempt.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on a650_preempt.c' }
$objs += "$objd\a650_preempt.obj"

& "$vcBin\cl.exe" @clArgs "/Fo$objd\dpu6_mpo.obj" "$wddm\dpu6_mpo.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on dpu6_mpo.c' }
$objs += "$objd\dpu6_mpo.obj"

& "$vcBin\cl.exe" @clArgs "/Fo$objd\dby_dp.obj" "$wddm\dby_dp.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on dby_dp.c' }
$objs += "$objd\dby_dp.obj"

foreach ($f in @('gpu_boot.c', 'gmu_fw.c', 'gmu_boot.c', 'gmu_hfi.c', 'gpu_smmu.c', 'gmu_run.c', 'gpu_cp.c')) {
    $o1 = "$objd\" + [IO.Path]::GetFileNameWithoutExtension($f) + '.obj'
    & "$vcBin\cl.exe" @clArgs '/wd4996' '/wd4068' "/Fo$o1" "$hw\$f"
    if ($LASTEXITCODE -ne 0) { throw "cl failed on $f" }
    $objs += $o1
}
$smcObj = "$objd\smc.obj"
& "$vcBin\armasm64.exe" -nologo "$hw\smc.asm" -o $smcObj
if ($LASTEXITCODE -ne 0) { throw 'armasm64 failed' }
$objs += $smcObj

$lib = "$kit\Lib\$ver\km\arm64"
& "$vcBin\link.exe" /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:DriverEntry /MACHINE:ARM64 `
    /NODEFAULTLIB /INCREMENTAL:NO /RELEASE /OPT:REF /OPT:ICF /DEBUG `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221,4108,4088,4218,4235 `
    "/LIBPATH:$lib" "/OUT:$pkg\dbygpu.sys" "/PDB:$out\dbygpu.pdb" `
    BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib displib.lib ntstrsafe.lib libcntpr.lib @objs
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

$signtool = "$kit\bin\$ver\x64\signtool.exe"
& $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$pkg\dbygpu.sys"
if ($LASTEXITCODE -ne 0) { throw 'sign failed' }
Copy-Item "$wddm\dbygpu.inf" "$pkg\dbygpu.inf" -Force
Get-ChildItem $pkg | Select-Object Name,Length
Write-Output "PHASE1_KMD_BUILD_SIGN_OK"