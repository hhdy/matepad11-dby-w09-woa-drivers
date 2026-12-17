$ErrorActionPreference = 'Continue'
$key = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu\openssh_arm64\id_ed25519_matepad'
$v   = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\venus'
$h   = 'god@DESKTOP-0M8RNCP'

ssh -i $key -o ConnectTimeout=5 $h 'sc stop dbyvenus' | Out-Null
ssh -i $key -o ConnectTimeout=5 $h 'mkdir C:\test' | Out-Null
scp -i $key "$v\out\pkg\dbyvenus.sys" "${h}:C:/Windows/System32/drivers/dbyvenus.sys"
scp -i $key "$v\out\pkg\test_venus_info.exe" "${h}:C:/test/test_venus_info.exe"
scp -i $key "$v\out\pkg\test_venus_dec.exe" "${h}:C:/test/test_venus_dec.exe"
ssh -i $key $h 'sc start dbyvenus'
ssh -i $key $h 'C:\test\test_venus_info.exe'
Write-Output '=== DEC TEST ==='
ssh -i $key $h 'C:\test\test_venus_dec.exe'
Write-Output '=== LOG ==='
ssh -i $key $h 'type C:\Windows\dby-venus.log'
