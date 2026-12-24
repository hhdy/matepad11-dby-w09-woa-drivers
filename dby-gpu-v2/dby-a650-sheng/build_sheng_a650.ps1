$ErrorActionPreference = 'Stop'
$root  = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng'
$src   = "$root\src"
$hw650 = "$src\hw_a650"
$out   = "$root\out"
$objd  = "$out\obj"
$pkg   = "$out\pkg"
New-Item -ItemType Directory -Force $objd,$pkg | Out-Null

$vcBin = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64'
$kit   = 'C:\Program Files (x86)\Windows Kits\10'
$ver   = '10.0.26100.0'
$inc   = @("$kit\Include\$ver\km", "$kit\Include\$ver\km\crt", "$kit\Include\$ver\shared", $root, $src, $hw650)
$defs  = @('_ARM64_', 'ARM64', '_WIN64', 'STD_CALL', 'CONDITION_HANDLING=1', 'NT_INST=0',
    'WIN32=100', '_NT1X_=100', 'WINNT=1', '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00',
    'NTDDI_VERSION=0x0A000008', 'POOL_NX_OPTIN=1', '_USE_DECLSPECS_FOR_SAL=1')

$clArgs = @('/nologo', '/utf-8', '/c', '/kernel', '/Zi', '/W3', '/O2', '/Oy-', '/GS-', '/Gy', '/GF',
    '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise', '/Qspectre',
    '/wd4146', '/wd4214', '/wd4201', '/wd4324', '/wd4996', '/wd4068', '/wd4100', '/wd4244', '/wd4267',
    '/FS', "/Fd$out\dbygpu.pdb") +
    ($defs | ForEach-Object { "/D$_" }) + ($inc | ForEach-Object { "/I$_" })

$objs = @()
$srcFiles = @(
    "$src\log.c",
    "$src\a740_sched.c",
    "$src\disp_mpo.c",
    "$src\hw.c",
    "$src\msm.c",
    "$src\eng.c",
    "$src\disp.c",
    "$src\ddi.c",
    # Keep external DP disabled until the SM8250 path is validated on DBY.
    "$src\dp_stub_a650.c",
    "$hw650\gmu_fw.c",
    "$hw650\gmu_boot.c",
    "$hw650\gmu_hfi.c",
    "$hw650\gmu_run.c",
    "$hw650\gpu_boot.c",
    "$hw650\gpu_cp.c",
    "$hw650\gpu_smmu.c"
)

foreach ($f in $srcFiles) {
    $bn = [IO.Path]::GetFileNameWithoutExtension($f)
    $o1 = "$objd\$bn.obj"
    Write-Host "[CC] $bn.c"
    & "$vcBin\cl.exe" @clArgs "/Fo$o1" $f
    if ($LASTEXITCODE -ne 0) { throw "cl failed on $f" }
    $objs += $o1
}

$smcObj = "$objd\smc_arm64.obj"
Write-Host "[AS] smc_arm64.asm"
& "$vcBin\armasm64.exe" -nologo "$src\smc_arm64.asm" -o $smcObj
if ($LASTEXITCODE -ne 0) { throw 'armasm64 failed' }
$objs += $smcObj

$rcExe = "$kit\bin\$ver\x64\rc.exe"
$resObj = "$objd\dbygpu.res"
Write-Host "[RC] dbygpu.rc"
& $rcExe /nologo /fo $resObj "$src\dbygpu.rc"
if ($LASTEXITCODE -ne 0) { throw 'rc failed' }
$objs += $resObj

$lib = "$kit\Lib\$ver\km\arm64"
Write-Host "[LD] dbygpu.sys"
& "$vcBin\link.exe" /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:DriverEntry /MACHINE:ARM64 `
    /NODEFAULTLIB /INCREMENTAL:NO /RELEASE /OPT:REF /OPT:ICF /DEBUG `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221,4108,4088,4218,4235 `
    "/LIBPATH:$lib" "/OUT:$pkg\dbygpu.sys" "/PDB:$out\dbygpu.pdb" `
    BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib displib.lib ntstrsafe.lib libcntpr.lib @objs
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

$signtool = "$kit\bin\$ver\x64\signtool.exe"
Write-Host "[SIGN] dbygpu.sys"
& $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$pkg\dbygpu.sys"
if ($LASTEXITCODE -ne 0) { throw 'sign failed' }

Copy-Item "$src\dbygpu.inf" "$pkg\dbygpu.inf" -Force
$hash = (Get-FileHash "$pkg\dbygpu.sys" -Algorithm SHA256).Hash
$sig  = (Get-AuthenticodeSignature "$pkg\dbygpu.sys").Status
$size = (Get-Item "$pkg\dbygpu.sys").Length
Write-Host "BUILD_SIGN_OK: dbygpu.sys size=$size bytes sha256=$hash sig=$sig"
