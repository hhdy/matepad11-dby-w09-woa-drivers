$ErrorActionPreference = 'Stop'
$regPath = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000'
Set-ItemProperty -Path $regPath -Name 'UserModeDriverName' -Value @('elishumd.dll','elishumd.dll','elishumd.dll','elishumd.dll') -Type MultiString
Remove-ItemProperty -Path $regPath -Name 'UserModeDriverNameX64' -ErrorAction SilentlyContinue
Write-Host '=== ROLLED BACK TO v1 elishumd.dll (REBOOT TO APPLY) ==='
Get-ItemProperty -Path $regPath -Name UserModeDriverName | Format-List UserModeDriverName
