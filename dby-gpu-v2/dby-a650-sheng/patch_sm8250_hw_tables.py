p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c'
txt = open(p, 'r', encoding='utf-8').read()

reps = [
    ('#include "a740_llcc.h"',
     '#include "a740_llcc.h"\n#include "hw_a650/a650_hw_tables.h"'),
    ('{0x3C05u, 0x00071620u}, {0x3C06u, 0x00071620u}, {0x0011u, 0x02120212u},',
     '{0x3C05u, 0x00071620u}, {0x3C06u, 0x00071620u}, {0x0011u, 0x00000003u}, /* A650 RBBM_GBIF_CLIENT_QOS_CNTL */'),
    ('    if (KgslR32(0x00AEu) != 0x8AA8AA82u) {\n        for (ULONG i = 0; i < 54u; i++) KgslW32(kA740Hwcg[i][0], kA740Hwcg[i][1]);\n        KgslW32(0x00AEu, 0x8AA8AA82u);\n    }',
     '    if (KgslR32(A650_RBBM_CLOCK_CNTL_REG) != A650_RBBM_CLOCK_CNTL_ON) {\n        for (ULONG i = 0; i < RTL_NUMBER_OF(g_A650Hwcg); i++) KgslW32(g_A650Hwcg[i].Reg, g_A650Hwcg[i].Val);\n        KgslW32(A650_RBBM_CLOCK_CNTL_REG, A650_RBBM_CLOCK_CNTL_ON);\n    }'),
    ('    KgslW32(0x0E0Bu, 0x01000000u); KgslW32(0x0E0Cu, 0u);\n    KgslW32(0x0E0Du, 0x012FFFFFu); KgslW32(0x0E0Eu, 0u);',
     '    KgslW32(0x0E0Bu, 0x00100000u); KgslW32(0x0E0Cu, 0u); /* A650 1 MiB GMEM window */\n    KgslW32(0x0E0Du, 0x001FFFFFu); KgslW32(0x0E0Eu, 0u);'),
    ('KgslW32(0x001Fu, 0x40CFFFFFu); /* Mainline A740 REG_A6XX_RBBM_INTERFACE_HANG_INT_CNTL: (1<<30)|0xcfffff */',
     'KgslW32(0x001Fu, 0x401FFFFFu); /* Mainline A650 REG_A6XX_RBBM_INTERFACE_HANG_INT_CNTL */'),
    ('    KgslW32(0x084Fu, 0x0000000Bu);\n    for (ULONG i = 0; i < 45u; i++) KgslW32(kA740Protect[i][0], kA740Protect[i][1]);',
     '    KgslW32(A650_CP_PROTECT_CNTL_REG, A650_CP_PROTECT_CNTL_VALUE);\n    {\n        ULONG nProt = (ULONG)RTL_NUMBER_OF(g_A650Protect);\n        ULONG i;\n        for (i = 0; i + 1u < nProt; i++) KgslW32(A650_CP_PROTECT_REG_BASE + i, g_A650Protect[i]);\n        for (; i < A650_CP_PROTECT_INFINITE_SLOT; i++) KgslW32(A650_CP_PROTECT_REG_BASE + i, 0u);\n        KgslW32(A650_CP_PROTECT_REG_BASE + A650_CP_PROTECT_INFINITE_SLOT, g_A650Protect[nProt - 1u]);\n    }'),
    ('KgslW32(0x0844u, 0x6Fu);',
     'KgslW32(0x0844u, 0x6Eu); /* Exact SM8250 A650 CP_APRIV_CNTL */'),
]

for old, new in reps:
    cnt = txt.count(old)
    assert cnt == 1, f'Expected 1 match for {old[:70]!r}, got {cnt}'
    txt = txt.replace(old, new, 1)

open(p, 'w', encoding='utf-8').write(txt)
print(f'PATCHED hw.c ({len(reps)} A650 table & register fixes)')
