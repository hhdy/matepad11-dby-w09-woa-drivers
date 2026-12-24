$ErrorActionPreference = "SilentlyContinue"
$inf = Get-ChildItem "C:\Windows\System32\DriverStore\FileRepository\qcpep8250*\qcpep8250.inf" | Select-Object -First 1
Write-Output ("=== INF: {0} ===" -f $inf.FullName)
Get-Content $inf.FullName | Select-String -Pattern "CpuPerformance|CpuIdle|Enable|HKR|Reg|Parameters|Service|PEP|8250|8480" -Context 1,1

Write-Output "=== ALL HKLM\SYSTEM\CurrentControlSet\Services\qcpep_8480 ==="
Get-ChildItem "HKLM:\SYSTEM\CurrentControlSet\Services\qcpep_8480" -Recurse | ForEach-Object {
    Write-Output $_.PSPath
    Get-ItemProperty $_.PSPath | Format-List
}

Write-Output "=== QCOM2519 PnP Resources & Device Params ==="
$dev = "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM2519\2&daba3ff&0"
Get-ChildItem $dev -Recurse | ForEach-Object {
    Write-Output $_.PSPath
    Get-ItemProperty $_.PSPath | Format-List
}
