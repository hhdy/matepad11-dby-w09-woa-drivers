$ErrorActionPreference = 'Stop'
$v2    = 'D:\\workbuddy\\2026-11-25-22-04-11\\native_build\\dby-gpu-v2'
$venus = "$v2\\venus"
$hw    = "$v2\\kmd\\hw_a650"
$out   = "$venus\\out"
$objd  = "$out\\obj"
$pkg   = "$out\\pkg"
New-Item -ItemType Directory -Force $objd,$pkg | Out-Null

$vcBin = 'D:\\VSBuildTools\\VC\\Tools\\MSVC\\14.44.35207\\bin\\Hostx64\\arm64'
$kit   = 'C:\\Program Files (x86)\\Windows Kits\\10'
$ver   = '10.0.26100.0'
$inc   = @("$kit\\Include\\$ver\\km", "$kit\\Include\\$ver\\km\\crt", "$kit\\Include\\$ver\\shared", $venus, "$v2\\ref\\Adreno740-D3D11-DXVK")
$defs  = @('_ARM64_', 'ARM64', '_WIN64', 'STD_CALL', 'CONDITION_HANDLING=1', 'NT_INST=0',
    'WIN32=100', '_NT1X_=100', 'WINNT=1', '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00',
    'NTDDI_VERSION=0x0A000008', 'POOL_NX_OPTIN=1', '_USE_DECLSPECS_FOR_SAL=1')
$clArgs = @('/nologo', '/c', '/kernel', '/Zi', '/W4', '/WX', '/O2', '/Oy-', '/GS-', '/Gy', '/GF',
    '/Zp8', '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/fp:precise', '/Qspectre',
    '/wd4146', '/wd4214', '/wd4201', '/wd4324', '/wd4996', '/FS', "/Fd$out\\dbyvenus.pdb") +
    ($defs | ForEach-Object { "/D$_" }) + ($inc | ForEach-Object { "/I$_" })

$objs = @()
foreach ($src in @('dbyvenus', 'venus_dec')) {
    & "$vcBin\\cl.exe" @clArgs "/Fo$objd\\$src.obj" "$venus\\$src.c"
    if ($LASTEXITCODE -ne 0) { throw "cl failed on $src.c" }
    $objs += "$objd\\$src.obj"
}

$smcObj = "$objd\\smc.obj"
& "$vcBin\\armasm64.exe" -nologo "$hw\\smc.asm" -o $smcObj
if ($LASTEXITCODE -ne 0) { throw 'armasm64 failed' }
$objs += $smcObj

$lib = "$kit\\Lib\\$ver\\km\\arm64"
& "$vcBin\\link.exe" /nologo /DRIVER /SUBSYSTEM:NATIVE,10.00 /ENTRY:DriverEntry /MACHINE:ARM64 `
    /NODEFAULTLIB /INCREMENTAL:NO /RELEASE /OPT:REF /OPT:ICF /DEBUG `
    /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /SECTION:INIT,d `
    /IGNORE:4198,4010,4037,4039,4065,4070,4078,4087,4089,4221,4108,4088,4218,4235 `
    "/LIBPATH:$lib" "/OUT:$pkg\\dbyvenus.sys" "/PDB:$out\\dbyvenus.pdb" `
    BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib ntstrsafe.lib libcntpr.lib @objs
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

$signtool = "$kit\\bin\\$ver\\x64\\signtool.exe"
& $signtool sign /fd SHA256 /sha1 235BD4CDD2173AF4109F7F944599755972F2E847 "$pkg\\dbyvenus.sys"
if ($LASTEXITCODE -ne 0) { throw 'sign failed' }

# Also build user-mode test_venus_info.exe and test_venus_dec.exe
$umInc = @("$kit\\Include\\$ver\\ucrt", "$kit\\Include\\$ver\\um", "$kit\\Include\\$ver\\shared", "D:\\VSBuildTools\\VC\\Tools\\MSVC\\14.44.35207\\include", "$v2\\ref\\Adreno740-D3D11-DXVK")
$umLib = @("$kit\\Lib\\$ver\\ucrt\\arm64", "$kit\\Lib\\$ver\\um\\arm64", "D:\\VSBuildTools\\VC\\Tools\\MSVC\\14.44.35207\\lib\\arm64")
$umClArgs = @('/nologo', '/O2', '/W3') + ($umInc | ForEach-Object { "/I$_" })
& "$vcBin\\cl.exe" @umClArgs "$venus\\test_venus_info.c" "/Fe$pkg\\test_venus_info.exe" /link ($umLib | ForEach-Object { "/LIBPATH:$_" })
if ($LASTEXITCODE -ne 0) { throw 'cl failed on test_venus_info.c' }
if (Test-Path "$venus\\test_venus_dec.c") {
    & "$vcBin\\cl.exe" @umClArgs "$venus\\test_venus_dec.c" "/Fe$pkg\\test_venus_dec.exe" /link ($umLib | ForEach-Object { "/LIBPATH:$_" })
    if ($LASTEXITCODE -ne 0) { throw 'cl failed on test_venus_dec.c' }
}
if (Test-Path "$venus\\test_d3d11va.c") {
    & "$vcBin\\cl.exe" @umClArgs "$venus\\test_d3d11va.c" "/Fe$pkg\\test_d3d11va.exe" /link ($umLib | ForEach-Object { "/LIBPATH:$_" }) d3d11.lib dxgi.lib
    if ($LASTEXITCODE -ne 0) { throw 'cl failed on test_d3d11va.c' }
}

Get-ChildItem $pkg | Select-Object Name,Length
Write-Output "VENUS_BUILD_OK"
