p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c'
txt = open(p, 'r', encoding='utf-8').read()

old_block = (
    '        static const ULONG kGv[10] = { 0u,3408385u,3408385u,3670530u,3932675u,4194820u,5243653u,8389382u,9438215u,12583944u };\n'
    '        static const ULONG kGk[10] = { 0u,124800u,220000u,295000u,348000u,401000u,475000u,550000u,615000u,680000u };\n'
    '        static const ULONG kMv[3]  = { 0u,4194818u,8389379u };\n'
    '        /* Mainline sm8550.dtsi gmu_opp_table: {0, 200000, 500000} kHz */\n'
    '        static const ULONG kMk[3]  = { 0u,200000u,500000u };'
)

new_block = (
    '        /* SM8250 A650 OPP tables (verified against hw_a650/gmu_hfi.c elish-cmddb.bin dump) */\n'
    '        static const ULONG kGv[7]  = { 0u, 0x00400202u, 0x00800203u, 0x00900304u, 0x00C00305u, 0x00E00406u, 0x01000507u };\n'
    '        static const ULONG kGk[7]  = { 0u, 305000u, 400000u, 441600u, 490000u, 525000u, 587000u };\n'
    '        static const ULONG kMv[2]  = { 0u, 0x00400202u };\n'
    '        static const ULONG kMk[2]  = { 0u, 200000u };'
)

old_send = (
    '        hfiMsg[0] = 10u; hfiMsg[1] = 3u;\n'
    '        for (ULONG i = 0; i < 10u; i++) {\n'
    '            hfiMsg[2u + 3u * i] = kGv[i]; hfiMsg[3u + 3u * i] = 0xFFFFFFFFu; hfiMsg[4u + 3u * i] = kGk[i];\n'
    '        }\n'
    '        for (ULONG i = 0; i < 3u; i++) { hfiMsg[50u + 2u * i] = kMv[i]; hfiMsg[51u + 2u * i] = kMk[i]; }'
)

new_send = (
    '        hfiMsg[0] = 7u; hfiMsg[1] = 2u;\n'
    '        for (ULONG i = 0; i < 7u; i++) {\n'
    '            hfiMsg[2u + 3u * i] = kGv[i]; hfiMsg[3u + 3u * i] = 0xFFFFFFFFu; hfiMsg[4u + 3u * i] = kGk[i];\n'
    '        }\n'
    '        for (ULONG i = 0; i < 2u; i++) { hfiMsg[50u + 2u * i] = kMv[i]; hfiMsg[51u + 2u * i] = kMk[i]; }'
)

assert txt.count(old_block) == 1, f'old_block count={txt.count(old_block)}'
assert txt.count(old_send) == 1, f'old_send count={txt.count(old_send)}'
txt = txt.replace(old_block, new_block, 1).replace(old_send, new_send, 1)
open(p, 'w', encoding='utf-8').write(txt)
print('PATCHED hw.c (SM8250 A650 OPP tables: 7 GPU 0..587 MHz, 2 GMU 0..200 MHz)')
