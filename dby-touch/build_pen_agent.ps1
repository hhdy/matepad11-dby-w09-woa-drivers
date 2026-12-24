$ErrorActionPreference = 'Stop'
$base = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-touch'
$out  = "$base\out_pen_agent"
$vcBin = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\arm64'
$vcInc = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\include'
$vcLib = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207\lib\arm64'
$kit = 'C:\Program Files (x86)\Windows Kits\10'
$ver = '10.0.26100.0'

New-Item -ItemType Directory -Force -Path $out | Out-Null
Write-Host '=== Building headless ARM64 dby-pen-agent.exe (offline) ==='
& "$vcBin\cl.exe" /nologo /utf-8 /O2 /W3 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE `
  "/I$vcInc" "/I$kit\Include\$ver\um" "/I$kit\Include\$ver\shared" "/I$kit\Include\$ver\ucrt" "/I$kit\Include\$ver\cppwinrt" `
  "$base\dby-pen-agent.cpp" "/Fo$out\dby-pen-agent.obj" `
  /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup `
  "/LIBPATH:$vcLib" "/LIBPATH:$kit\Lib\$ver\um\arm64" "/LIBPATH:$kit\Lib\$ver\ucrt\arm64" `
  windowsapp.lib hid.lib setupapi.lib user32.lib shell32.lib "/OUT:$out\dby-pen-agent.exe"
if ($LASTEXITCODE -ne 0) { throw "cl/link failed ($LASTEXITCODE)" }

Get-Item "$out\dby-pen-agent.exe" | Format-Table Name,Length,LastWriteTime -AutoSize
Get-FileHash "$out\dby-pen-agent.exe" -Algorithm SHA256 | Format-List
