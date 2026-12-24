import os

root = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src'

def patch(rel, reps):
    p = os.path.join(root, rel)
    txt = open(p, 'r', encoding='utf-8').read()
    for old, new in reps:
        cnt = txt.count(old)
        assert cnt == 1, f'{rel}: expected 1 match for {old[:70]!r}, got {cnt}'
        txt = txt.replace(old, new, 1)
    open(p, 'w', encoding='utf-8').write(txt)
    print(f'PATCHED {rel} ({len(reps)} edits)')

patch('hw.c', [
    ('#define PA_GICD           0x17100000ULL /* SM8550 GIC-600 Distributor (read-only telemetry) */',
     '#define PA_GICD           0x17A00000ULL /* SM8250 GICv3 Distributor (read-only telemetry) */'),
    ('#define PREEMPT_REC_PAGES  (A740_PREEMPT_RECORD_SIZE / PAGE_SIZE) /* 1048 pages (4192 KiB) per ring */',
     '#define PREEMPT_REC_PAGES  (A740_PREEMPT_RECORD_SIZE / PAGE_SIZE) /* 256 pages (1024 KiB) per ring on A650 */'),
    ('L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\adreno740\\\\gmu_gen70200.bin"',
     'L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\a650\\\\a650_gmu.bin"'),
    ('L"\\\\??\\\\C:\\\\Users\\\\Public\\\\gmu_gen70200.bin"',
     'L"\\\\??\\\\C:\\\\Users\\\\Public\\\\a650_gmu.bin"'),
    ('LogPrint("hw: missing gmu_gen70200.bin\\n");',
     'LogPrint("hw: missing a650_gmu.bin\\n");'),
    ('L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\adreno740\\\\a740_zap.mbn"',
     'L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\a650\\\\a650_zap.mbn"'),
    ('L"\\\\??\\\\C:\\\\Users\\\\Public\\\\a740_zap.mbn"',
     'L"\\\\??\\\\C:\\\\Users\\\\Public\\\\a650_zap.mbn"'),
    ('LogPrint("hw: invalid/missing a740_zap.mbn\\n");',
     'LogPrint("hw: invalid/missing a650_zap.mbn\\n");'),
    ('L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\adreno740\\\\a740_sqe.fw"',
     'L"\\\\??\\\\C:\\\\Windows\\\\System32\\\\drivers\\\\a650\\\\a650_sqe.fw"'),
    ('L"\\\\??\\\\C:\\\\Users\\\\Public\\\\a740_sqe.fw"',
     'L"\\\\??\\\\C:\\\\Users\\\\Public\\\\a650_sqe.fw"'),
    ('LogPrint("hw: missing/invalid a740_sqe.fw\\n");',
     'LogPrint("hw: missing/invalid a650_sqe.fw\\n");'),
])

patch('disp.c', [
    ('    if (g_IntfTimingValid && g_IntfBootHtotal >= 600u && g_IntfBootHtotal <= 660u && g_IntfVtotal < 4250u) {\n        g_HwPanelHz = 144u;\n    } else if (g_IntfTimingValid && g_IntfVtotal >= 4250u) {',
     '    if (g_IntfTimingValid && g_IntfVtotal >= 4250u) {'),
    ('ULONG newHtotal = (Hz == 144u) ? 627u : 752u;',
     'ULONG newHtotal = 752u; /* DBY-W09 SM8250: 60/120 Hz only (no 144 Hz mode) */'),
    ('(Hz != 60u && Hz != 120u && Hz != 144u)) {',
     '(Hz != 60u && Hz != 120u)) {'),
])

for fn in ['disp.c', 'eng.c']:
    p = os.path.join(root, fn)
    txt = open(p, 'r', encoding='utf-8').read()
    old = 'KeSetSystemAffinityThreadEx((KAFFINITY)0xF8u); /* SM8550 Gold (A715/A710) + Prime (X3) */'
    new = 'KeSetSystemAffinityThreadEx((KAFFINITY)0xF0u); /* SM8250 Gold (CPU 4-6) + Prime (CPU 7) */'
    c = txt.count(old)
    assert c == 2, f'{fn}: expected 2 affinity hits, got {c}'
    txt = txt.replace(old, new)
    open(p, 'w', encoding='utf-8').write(txt)
    print(f'PATCHED {fn} (2 affinity edits 0xF8u -> 0xF0u)')

patch('ddi.c', [
    ('/* SM8550 ACPI does not expose Windows HAL IOMMU for KGSL',
     '/* SM8250 ACPI does not expose Windows HAL IOMMU for KGSL'),
])

patch('a740_sched.h', [
    ('/* 64 GiB SM8550 SMMU OAS */',
     '/* 64 GiB SM8250 SMMU OAS */'),
])

print('ALL_PATCHES_OK')
