$ErrorActionPreference = 'Stop'
$root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng'
$msvc = 'D:\VSBuildTools\VC\Tools\MSVC\14.44.35207'
$kit  = 'C:\Program Files (x86)\Windows Kits\10'
$ver  = '10.0.26100.0'
$env:INCLUDE = "$msvc\include;$kit\Include\$ver\ucrt;$kit\Include\$ver\shared;$kit\Include\$ver\um"
$env:LIB = "$msvc\lib\x64;$kit\Lib\$ver\ucrt\x64;$kit\Lib\$ver\um\x64"
$cl64 = "$msvc\bin\Hostx64\x64\cl.exe"
$outd = "$root\out\tests"
New-Item -ItemType Directory -Force $outd | Out-Null

$suites = @(
  @{ Name = 'test_kona_irq_host'; Extra = @(); Flags = @("/I$root\tests\mock") },
  @{ Name = 'test_kona_smmu_host'; Extra = @("$root\src\hw_a650\gpu_smmu.c","$root\src\hw_a650\gmu_fw.c"); Flags = @("/I$root\tests\mock"); RunArgs = @("$root\..\..\dby-gpu\fw\a650_gmu.bin") },
  @{ Name = 'test_kona_layout_host'; Extra = @(); Flags = @(); RunArgs = @("$root\..\..\dby-gpu\fw\a650_gmu.bin") },
  @{ Name = 'test_disp_flip_sync_host'; Extra = @(); Flags = @() },
  @{ Name = 'test_disp_mpo_host'; Extra = @("$root\src\disp_mpo.c"); Flags = @() },
  @{ Name = 'test_disp_rotate_host'; Extra = @(); Flags = @() },
  @{ Name = 'test_eng_fence_order_host'; Extra = @(); Flags = @() },
  @{ Name = 'test_msm_present_host'; Extra = @(); Flags = @() },
  @{ Name = 'test_mainline_perf_host'; Extra = @("$root\src\a740_sched.c"); Flags = @() },
  @{ Name = 'test_eng_blt_fast_host'; Extra = @(); Flags = @("/I$root\tests") },
  @{ Name = 'test_hw_teardown_rundown_host'; Extra = @(); Flags = @("/I$root\tests", '/std:c11', '/experimental:c11atomics') }
)

$pass = 0; $fail = 0
foreach ($s in $suites) {
  $name = $s.Name
  $src  = "$root\tests\$name.c"
  $exe  = "$outd\$name.exe"
  $out = & $cl64 /nologo /W3 /O2 /I"$root" /I"$root\src" @($s.Flags) /Fe"$exe" /Fo"$outd\\" $src @($s.Extra) 2>&1
  if ($LASTEXITCODE -ne 0) {
    Write-Host "COMPILE_FAIL $name :`n$($out | Out-String)"
    $fail++
  } else {
    $run = & $exe @($s.RunArgs) 2>&1
    if ($LASTEXITCODE -eq 0) {
      Write-Host "PASS $name : $(($run | Select-Object -Last 1))"
      $pass++
    } else {
      Write-Host "RUN_FAIL $name (rc=$LASTEXITCODE):`n$($run | Out-String)"
      $fail++
    }
  }
}
Write-Host "HOST_TEST_SUMMARY: pass=$pass fail=$fail"
if ($fail -ne 0) { exit 1 }
