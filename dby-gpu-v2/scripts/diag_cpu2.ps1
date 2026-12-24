$ErrorActionPreference = "SilentlyContinue"
Write-Output "=== 1. PROCESSOR & PEP PNP DRIVERS ==="
Get-PnpDevice | Where-Object { $_.Class -eq "Processor" -or $_.InstanceId -match "QCOM2519|ACPI0007|ACPI0010|QCOM25A2|QCOM252E|QCOM2533|QCOM24|QCOM25" } | Sort-Object InstanceId | ForEach-Object {
    $id = $_.InstanceId
    $drv = (Get-PnpDeviceProperty -InstanceId $id -KeyName "DEVPKEY_Device_Service").Data
    $inf = (Get-PnpDeviceProperty -InstanceId $id -KeyName "DEVPKEY_Device_DriverInfPath").Data
    $ver = (Get-PnpDeviceProperty -InstanceId $id -KeyName "DEVPKEY_Device_DriverVersion").Data
    $prob = (Get-PnpDeviceProperty -InstanceId $id -KeyName "DEVPKEY_Device_ProblemCode").Data
    Write-Output ("{0} | {1} | Prob={2} | Svc={3} | INF={4} | {5}" -f $id, $_.Status, $prob, $drv, $inf, $_.FriendlyName)
}

Write-Output "=== 2. PEP / PPM KERNEL DRIVERS (sc query) ==="
Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -match "pep|ppm|proc|qc|qcom|acpi" } | Select-Object Name, State, StartMode, PathName | Format-Table -AutoSize

Write-Output "=== 3. PROCESSOR REGISTRY / PPM POLICY ==="
Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Power" | Select-Object CsEnabled, PlatformAoAcOverride, EnergyEstimationEnabled, HiberEnabled
Get-ChildItem "HKLM:\SYSTEM\CurrentControlSet\Services\qcpep*" -ErrorAction SilentlyContinue | Select-Object PSPath
Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\qcpep*\Parameters" -ErrorAction SilentlyContinue | Format-List

Write-Output "=== 4. ACPI TABLES IN REGISTRY ==="
Get-ChildItem "HKLM:\HARDWARE\ACPI" | Select-Object PSChildName
$dsdt = Get-ChildItem "HKLM:\HARDWARE\ACPI\DSDT" -Recurse | Where-Object { $_.Property -contains "00000000" } | Select-Object -First 1
if ($dsdt) {
    $bytes = (Get-ItemProperty $dsdt.PSPath)."00000000"
    Write-Output ("DSDT found: {0} ({1} bytes)" -f $dsdt.PSPath, $bytes.Length)
    [IO.File]::WriteAllBytes("C:\Users\god\dsdt.aml", $bytes)
    $txt = [Text.Encoding]::ASCII.GetString($bytes)
    Write-Output ("DSDT contains _CPC: {0}, _PSS: {1}, _PSD: {2}, _PCT: {3}, _PPC: {4}, _LPI: {5}, QCOM2519: {6}" -f $txt.Contains("_CPC"), $txt.Contains("_PSS"), $txt.Contains("_PSD"), $txt.Contains("_PCT"), $txt.Contains("_PPC"), $txt.Contains("_LPI"), $txt.Contains("QCOM2519"))
}
