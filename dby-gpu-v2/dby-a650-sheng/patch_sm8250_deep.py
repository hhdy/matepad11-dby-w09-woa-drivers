import os

p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c'
txt = open(p, 'r', encoding='utf-8').read()

reps = [
    ('#define PA_RSCC           0x03D50000ULL',
     '#define PA_RSCC           0x03DE0000ULL /* SM8250 A650 RSCC (hw_a650/gmu_regs.h) */'),
    ('#define SZ_GMU_CORE       0x00026000UL',
     '#define SZ_GMU_CORE       0x00030000UL  /* SM8250 A650 GMU window (hw_a650/gmu_regs.h) */'),
    ('#define PA_GMU_PDC        0x0B280000ULL',
     '#define PA_GMU_PDC        0x0B290000ULL /* SM8250 A650 PDC (hw_a650/gmu_regs.h) */'),
    ('#define PA_ZAP_REGION     0x9B09A000ULL',
     '#define PA_ZAP_REGION     0x8681A000ULL /* SM8250 sm8250.dtsi zap-shader region (hw_a650/gpu_cp.c) */'),
    ('#define PA_TSENS2         0x0C273000ULL',
     '#define PA_TSENS2         0x0C263000ULL /* SM8250 tsens0 TM base (hw_a650/dby_tsens.h) */'),
    ('#define GCC_GPU_MEMNOC_GFX_CBCR    0x71010U',
     '#define GCC_GPU_MEMNOC_GFX_CBCR    0x7100CU /* SM8250 GCC_GPU_PAGE + 0x00C (hw_a650/gpu_boot.c) */'),
    ('#define GMU_RPMH_CTRL              0x143C4U',
     '#define GMU_RPMH_CTRL              0x143A0U /* SM8250 R(0x50E8u) (hw_a650/gmu_regs.h) */'),
    ('#define RSCC_SEQ_MEM_0_DRV0        0x0550U',
     '#define RSCC_SEQ_MEM_0_DRV0        0x0600U /* SM8250 R(0x0180u) (hw_a650/gmu_regs.h) */'),
    ('/* PDC + RSCC SM8550 GEN7_2_1 ucode */',
     '/* PDC + RSCC SM8250 A650 ucode */'),
]

for old, new in reps:
    cnt = txt.count(old)
    assert cnt == 1, f'Expected 1 match for {old!r}, got {cnt}'
    txt = txt.replace(old, new, 1)

open(p, 'w', encoding='utf-8').write(txt)
print(f'PATCHED hw.c ({len(reps)} deep SM8250 hardware fixes)')
