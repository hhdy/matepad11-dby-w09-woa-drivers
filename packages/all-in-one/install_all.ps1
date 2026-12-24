#Requires -RunAsAdministrator
param(
  [int]$AutoRebootSeconds = 0,
  [switch]$SkipUsbBase
)
$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

Write-Host "================================================================"
Write-Host " MatePad 11 (DBY-W09) All-In-One Online Driver Installer"
Write-Host "================================================================"

Write-Host "`n[1/7] Enabling testsigning and importing public test CA certificates..."
bcdedit /set testsigning on | Out-Null
foreach ($cer in @(
  (Join-Path $root "certs\DBY-W09-Test-Driver-CA.cer"),
  (Join-Path $root "pe-usb-drivers\ElishTestDriverCert.cer")
)) {
  if (Test-Path $cer) {
    certutil -addstore -f Root $cer | Out-Null
    certutil -addstore -f TrustedPublisher $cer | Out-Null
    Write-Host "  -> Imported $(Split-Path -Leaf $cer)"
  }
}

if (-not $SkipUsbBase) {
  Write-Host "`n[2/7] Installing USB / Type-C / SM8250 platform INF drivers..."
  Write-Host "  NOTE: If prompted for 'Windows On Andromeda Production PCA 2023', click 'Install anyway'."
  $usbDir = Join-Path $root "pe-usb-drivers"
  if (Test-Path $usbDir) {
    Get-ChildItem $usbDir -Recurse -File -Filter "*.inf" | Sort-Object FullName | ForEach-Object {
      Write-Host "  -> $($_.Name)"
      pnputil /add-driver $_.FullName /install
    }
  }
} else {
  Write-Host "`n[2/7] Skipping USB/Kona base INF install (-SkipUsbBase; already injected in WinPE)."
}

Write-Host "`n[3/7] Ensuring dby-otg.sys (USB OTG kernel service)..."
$otgSrc = Join-Path $root "pe-usb-drivers\otg\dby-otg.sys"
$otgDst = "C:\Windows\System32\drivers\dby-otg.sys"
if (Test-Path $otgSrc) {
  sc.exe query dby-otg | Out-Null
  if ($LASTEXITCODE -ne 0) {
    Copy-Item $otgSrc $otgDst -Force
    sc.exe create dby-otg type= kernel start= system binPath= "\SystemRoot\System32\drivers\dby-otg.sys" DisplayName= "DBY-W09 USB OTG Driver"
  }
  sc.exe start dby-otg | Out-Null
}

Write-Host "`n[4/7] Installing peripheral drivers (WiFi / BT / Touch / Sensors / Audio)..."
$periph = Join-Path $root "peripheral"
foreach ($d in @("dby-wifibus-fix", "dby-bt", "dby-touch", "dby-sensors", "dby-audio")) {
  $inf = Get-ChildItem (Join-Path $periph $d) -File -Filter "*.inf" -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($inf) {
    Write-Host "  -> $($inf.Name)"
    pnputil /add-driver $inf.FullName /install
  }
}

Write-Host "`n[5/7] Installing unified Adreno 650 GPU stack (dbygpu.inf)..."
$gpuInf = Join-Path $root "gpu\dbygpu.inf"
if (Test-Path $gpuInf) {
  pnputil /add-driver $gpuInf /install
}

Write-Host "`n[6/7] Ensuring dbyvenus.sys (Venus hardware video decode)..."
$venusSrc = Join-Path $root "gpu\venus\dbyvenus.sys"
$venusDst = "C:\Windows\System32\drivers\dbyvenus.sys"
if (Test-Path $venusSrc) {
  sc.exe query dbyvenus | Out-Null
  if ($LASTEXITCODE -ne 0) {
    Copy-Item $venusSrc $venusDst -Force
    sc.exe create dbyvenus type= kernel start= auto binPath= "\SystemRoot\System32\drivers\dbyvenus.sys" DisplayName= "DBY-W09 Venus Video Decode"
  }
  sc.exe start dbyvenus | Out-Null
}

Write-Host "`n[7/7] Installing dby-pen-agent and dby-wltx (wireless pen charging)..."
$penCmd = Join-Path $periph "dby-pen-agent\install-pen-agent.cmd"
if (Test-Path $penCmd) { cmd /c "`"$penCmd`"" }
$wltxCmd = Join-Path $periph "dby-wltx\install-wltx.cmd"
if (Test-Path $wltxCmd) { cmd /c "`"$wltxCmd`" auto" }

Write-Host "`nFlushing NTFS volume cache (C:)..."
try { Write-VolumeCache -DriveLetter C } catch {}
Start-Sleep -Seconds 3

Write-Host "`n================================================================"
Write-Host " ALL DONE! 全部驱动安装完成！"
Write-Host "================================================================"
if ($AutoRebootSeconds -gt 0) {
  Write-Host "Rebooting in $AutoRebootSeconds seconds... Press Ctrl+C to cancel."
  Start-Sleep -Seconds $AutoRebootSeconds
  shutdown /r /t 15
}
