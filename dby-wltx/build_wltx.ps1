$ErrorActionPreference = 'Stop'
$src = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-wltx'
$out = "$src\out"
New-Item -ItemType Directory -Force $out | Out-Null

$vcBin = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64'
$vcInc = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\include'
$vcLib = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\lib\arm64'
$kit   = 'C:\Program Files (x86)\Windows Kits\10'
$ver   = '10.0.26100.0'

$inc  = @("$kit\Include\$ver\km", "$kit\Include\$ver\km\crt", "$kit\Include\$ver\shared")
$defs = @('_ARM64_', 'ARM64', '_WIN64', 'STD_CALL', 'CONDITION_HANDLING=1', 'NT_INST=0',
    'WIN32=100', '_NT1X_=100', 'WINNT=1', '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00',
    'NTDDI_VERSION=0x0A000008', 'POOL_NX_OPTIN=1', '_USE_DECLSPECS_FOR_SAL=1')
$clArgs = @('/nologo', '/c', '/kernel', '/Zi', '/W4', '/O2', '/Oy-', '/GS-', '/Gy', '/GF',
    '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise', '/Qspectre',
    '/wd4146', '/wd4214', '/wd4201', '/wd4324', '/FS', "/Fd$out\dby-wltx.pdb") +
    ($defs | ForEach-Object { "/D$_" }) + ($inc | ForEach-Object { "/I$_" })

Write-Host '=== Compiling dby-wltx.sys (ARM64 WDM) ==='
& "$vcBin\cl.exe" @clArgs "/Fo$out\dby-wltx.obj" "$src\dby-wltx.c"
if ($LASTEXITCODE -ne 0) { throw "cl failed on dby-wltx.c ($LASTEXITCODE)" }

$kmLib = "$kit\Lib\$ver\km\arm64"
& "$vcBin\link.exe" /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:DriverEntry /MACHINE:ARM64 `
    /NODEFAULTLIB /INCREMENTAL:NO /RELEASE /OPT:REF /OPT:ICF /DEBUG `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221,4108,4088,4218,4235 `
    "/LIBPATH:$kmLib" "/OUT:$out\dby-wltx.sys" "/PDB:$out\dby-wltx.pdb" `
    BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib libcntpr.lib "$out\dby-wltx.obj"
if ($LASTEXITCODE -ne 0) { throw "link failed on dby-wltx.sys ($LASTEXITCODE)" }

$signtool = "$kit\bin\$ver\x64\signtool.exe"
& $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$out\dby-wltx.sys"
if ($LASTEXITCODE -ne 0) { throw "signtool failed ($LASTEXITCODE)" }

Write-Host '=== Compiling dby-wltx-ctl.exe (ARM64 userland CLI) ==='
& "$vcBin\cl.exe" /nologo /O2 /W3 /MT `
    "/I$vcInc" "/I$kit\Include\$ver\um" "/I$kit\Include\$ver\shared" "/I$kit\Include\$ver\ucrt" `
    "$src\dby-wltx-ctl.c" "/Fo$out\dby-wltx-ctl.obj" `
    /link /SUBSYSTEM:CONSOLE `
    "/LIBPATH:$vcLib" "/LIBPATH:$kit\Lib\$ver\um\arm64" "/LIBPATH:$kit\Lib\$ver\ucrt\arm64" `
    kernel32.lib "/OUT:$out\dby-wltx-ctl.exe"
if ($LASTEXITCODE -ne 0) { throw "cl/link failed on dby-wltx-ctl.c ($LASTEXITCODE)" }

Get-Item "$out\dby-wltx.sys","$out\dby-wltx-ctl.exe" | Format-Table Name,Length,LastWriteTime -AutoSize
Get-FileHash "$out\dby-wltx.sys","$out\dby-wltx-ctl.exe" -Algorithm SHA256 | Format-Table Path,Hash -AutoSize
Write-Host 'WLTX_BUILD_OK'
