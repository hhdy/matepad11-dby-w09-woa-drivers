$ErrorActionPreference = 'Stop'
$v2   = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'
$src  = "$v2\kmd\irq_bridge"
$out  = "$src\out"
New-Item -ItemType Directory -Force $out | Out-Null

$vcBin = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64'
$kit   = 'C:\Program Files (x86)\Windows Kits\10'
$ver   = '10.0.26100.0'
$inc   = @("$kit\Include\$ver\km", "$kit\Include\$ver\km\crt", "$kit\Include\$ver\shared")
$defs  = @('_ARM64_', 'ARM64', '_WIN64', 'STD_CALL', 'CONDITION_HANDLING=1', 'NT_INST=0',
    'WIN32=100', '_NT1X_=100', 'WINNT=1', '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00',
    'NTDDI_VERSION=0x0A000008', 'POOL_NX_OPTIN=1', '_USE_DECLSPECS_FOR_SAL=1')
$clArgs = @('/nologo', '/c', '/kernel', '/Zi', '/W4', '/WX', '/O2', '/Oy-', '/GS-', '/Gy', '/GF',
    '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise', '/Qspectre',
    '/wd4146', '/wd4214', '/wd4201', '/wd4324', '/FS', "/Fd$out\dbygpu_irq.pdb") +
    ($defs | ForEach-Object { "/D$_" }) + ($inc | ForEach-Object { "/I$_" })

& "$vcBin\cl.exe" @clArgs "/Fo$out\dbygpu_irq.obj" "$src\dbygpu_irq.c"
if ($LASTEXITCODE -ne 0) { throw 'cl failed on dbygpu_irq.c' }

$lib = "$kit\Lib\$ver\km\arm64"
& "$vcBin\link.exe" /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:DriverEntry /MACHINE:ARM64 `
    /NODEFAULTLIB /INCREMENTAL:NO /RELEASE /OPT:REF /OPT:ICF /DEBUG `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221,4108,4088,4218,4235 `
    "/LIBPATH:$lib" "/OUT:$out\dbygpu_irq.sys" "/PDB:$out\dbygpu_irq.pdb" `
    BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib libcntpr.lib "$out\dbygpu_irq.obj"
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

Copy-Item "$src\dbygpu_irq.inf" "$out\dbygpu_irq.inf" -Force
$inf2cat = "$kit\bin\$ver\x86\inf2cat.exe"
if (Test-Path $inf2cat) {
    & $inf2cat /driver:"$out" /os:10_VB_ARM64 | Out-Null
}
$signtool = "$kit\bin\$ver\x64\signtool.exe"
& $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$out\dbygpu_irq.sys"
if ($LASTEXITCODE -ne 0) { throw 'sign sys failed' }
if (Test-Path "$out\dbygpu_irq.cat") {
    & $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$out\dbygpu_irq.cat"
    if ($LASTEXITCODE -ne 0) { throw 'sign cat failed' }
}

wsl bash -lc 'iasl -tc -p /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/kmd/irq_bridge/out/ssdt_girq /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/kmd/irq_bridge/ssdt_girq.asl'
if ($LASTEXITCODE -ne 0) { throw 'iasl failed' }
Copy-Item "$out\ssdt_girq.aml" "$out\ACPITABL.DAT" -Force
Get-ChildItem $out | Select-Object Name, Length
Write-Output 'IRQ_BRIDGE_BUILD_OK'
