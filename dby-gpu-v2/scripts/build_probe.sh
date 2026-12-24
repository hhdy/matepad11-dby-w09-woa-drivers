#!/bin/bash
set -e
cd /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts
if command -v aarch64-w64-mingw32-gcc >/dev/null 2>&1; then
    aarch64-w64-mingw32-gcc -O2 freq_probe.c -o freq_probe.exe
    echo "BUILT_WITH_MINGW"
elif [ -x /opt/llvm-mingw/bin/aarch64-w64-mingw32-clang ]; then
    /opt/llvm-mingw/bin/aarch64-w64-mingw32-clang -O2 freq_probe.c -o freq_probe.exe
    echo "BUILT_WITH_LLVM_MINGW"
else
    echo "LOOKING_FOR_ARM64_CC"
    find /opt /usr -name '*aarch64*mingw*clang' -o -name '*aarch64*mingw*gcc' 2>/dev/null | head -n 5
fi
if command -v iasl >/dev/null 2>&1; then
    iasl -d dsdt.aml >/dev/null 2>&1 || true
    echo "=== CPU DEVICES IN DSDT ==="
    grep -n "ACPI0007\|Device (CPU\|Device (CLU" dsdt.dsl | head -n 30
fi
