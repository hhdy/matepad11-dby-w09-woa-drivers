# Huawei MatePad 11 2021 (DBY-W09, SM8250) Windows on ARM Drivers

Source code and installable driver packages for running Windows 11 ARM64 on the Huawei MatePad 11 2021 (\DBY-W09\, Qualcomm Snapdragon 865 / SM8250 Kona, Adreno 650).

## Contents

| Directory | Description |
| :--- | :--- |
| \dby-gpu-v2/\ | Adreno 650 GPU stack: WDDM KMD (\dbygpu.sys\), Venus hardware video decode (\dbyvenus.sys\), Turnip Vulkan overlay, DXVK D3D11/D3D11VA UMD wrapper, scripts & docs |
| \dby-audio/\ | SmartPA TFA9874 / ADSP audio driver (\dby-audio.sys\) & ACPI tables |
| \dby-touch/\ | NT36523 touchscreen & stylus driver (\dby-touch.sys\, \dby-pen.cpp\) & ACPI tables |
| \dby-sensors/\ | SLPI / FastRPC / QMI HID sensor driver (\dby-sensors.sys\) & ACPI tables |
| \dby-bt/\ | Bluetooth driver (\dby-bt.sys\) & ACPI tables |
| \dby-wifi/\ | Wi-Fi ACPI definitions & install scripts |
| \dby-wifibus/\ | Wi-Fi bus driver (\dby-wifibus.sys\) & ACPI tables |
| \dby-batt/\ | Battery ACPI definitions & scripts |
| \dby-pep/\ | PEP (Power Engine Plug-in) ACPI definitions & scripts |
| \dby-chg/\ | Charging driver source |
| \dby-otg/\ | USB OTG driver source |
| \dby-blflt/\ | Backlight filter driver source |
| \dby-pcie/\ | PCIe driver package & install scripts |
| \packages/\ | Prebuilt small driver packages (\.sys\/\.inf\/\.cat\) and GPU install scripts |

## Prebuilt Releases

Full prebuilt userspace GPU/Vulkan/OpenGL/D3D11 DLL bundles (\dby-gpu-v2-full\, updated with the latest \dbygpu.sys\ and \dbyvenus.sys\) are attached under **GitHub Releases** to keep this repository lightweight.

## Notes

- Proprietary vendor firmware blobs (\endor_fw/\, \dsp.img\), crash dumps, debug symbols, logs, and SSH/signing keys are intentionally excluded.
- Tested on \DBY-W09\ (12 GB RAM, \NT36523\ 2560x1600 @ 120 Hz, Windows 11 ARM64).
- All drivers are experimental porting work; use at your own risk and keep a working recovery environment available.
