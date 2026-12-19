#Requires -RunAsAdministrator
$ErrorActionPreference = "Continue"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "[1/3] Importing ElishTestDriverCert.cer into Root and TrustedPublisher..."
$cer = Join-Path $here "ElishTestDriverCert.cer"
if (Test-Path $cer) {
  certutil -addstore -f Root $cer | Out-Null
  certutil -addstore -f TrustedPublisher $cer | Out-Null
}

Write-Host "[2/3] Installing SM8250 platform & USB/Type-C INF drivers via pnputil..."
Write-Host "NOTE: Some Qualcomm Kona .cat files are signed by 'Windows On Andromeda Production PCA 2023'."
Write-Host "      If Windows prompts 'cannot verify publisher', choose 'Install anyway' (requires testsigning on)."
Get-ChildItem $here -Recurse -File -Filter "*.inf" | Sort-Object FullName | ForEach-Object {
  Write-Host "  -> $($_.Name)"
  pnputil /add-driver $_.FullName /install
}

Write-Host "[3/3] Installing dby-otg.sys as a kernel service (no .inf needed)..."
$otgSrc = Join-Path $here "otg\dby-otg.sys"
$otgDst = "C:\Windows\System32\drivers\dby-otg.sys"
if (Test-Path $otgSrc) {
  sc.exe stop dby-otg | Out-Null
  Copy-Item $otgSrc $otgDst -Force
  sc.exe query dby-otg | Out-Null
  if ($LASTEXITCODE -ne 0) {
    sc.exe create dby-otg type= kernel start= system binPath= "C:\Windows\System32\drivers\dby-otg.sys"
  }
  sc.exe start dby-otg
}

Write-Host "Done. Please reboot to let all platform/USB/OTG drivers take effect."
