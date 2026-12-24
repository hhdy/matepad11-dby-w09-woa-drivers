p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c'
txt = open(p, 'r', encoding='utf-8').read()

reps = [
    ('ULONG sh0Addr = 327684u, mc0Addr = 327680u, acvAddr = 327784u;',
     'ULONG sh0Addr = 0x50004u, mc0Addr = 0x50000u, acvAddr = 0x5007Cu; /* SM8250 BCM addrs (hw_a650/gmu_hfi.c) */'),
    ('hfiMsg[5] = 327736u; hfiMsg[11] = 1073741824u; hfiMsg[17] = 1610612737u;',
     'hfiMsg[5] = 0x500A4u; hfiMsg[11] = 1073741824u; hfiMsg[17] = 1610612737u; /* SM8250 CNOC BCM (hw_a650/gmu_hfi.c) */'),
    ('        hfiMsg[0] = A740_HFI_FEATURE_ACD; hfiMsg[1] = 1u; hfiMsg[2] = 0u;\n        if (HfiSendWait(hfiVa, 3u, A740_HFI_H2F_MSG_FEATURE_CTRL, hfiMsg, 3u, "FEATURE_ACD")) {\n            uint32_t acdPay[A740_HFI_ACD_PAYLOAD_DWORDS];\n            A740BuildSm8550AcdPayload(acdPay);\n            for (ULONG i = 0u; i < A740_HFI_ACD_PAYLOAD_DWORDS; i++) {\n                hfiMsg[i] = acdPay[i];\n            }\n            if (HfiSendWait(hfiVa, 4u, A740_HFI_H2F_MSG_ACD, hfiMsg, A740_HFI_ACD_PAYLOAD_DWORDS, "ACD_TBL")) {\n                acdEnabled = TRUE;\n            } else {\n                LogPrint("hw: HFI ACD_TBL declined by GMU, continuing without ACD\\n");\n            }\n        } else {\n            LogPrint("hw: HFI FEATURE_ACD declined by GMU, continuing without ACD\\n");\n        }',
     '        /* SM8250 A650: Linux sends Acd=0xFFFFFFFFu (no SM8550 ACD table, see hw_a650/gmu_hfi.c:421). */\n        UNREFERENCED_PARAMETER(acdEnabled);\n        LogPrint("hw: SM8250 A650 skipping SM8550 ACD table\\n");'),
    ('    KgslW32(0x0844u, 0x6Eu); /* Exact SM8250 A650 CP_APRIV_CNTL */ KgslW32(0x0AD0u, 0x0Fu); KgslW32(0x0B31u, 0x0Fu);\n    KgslW32(0x0841u, 1u);   KgslW32(0x0ADAu, 1u);   KgslW32(0x0B30u, 1u);\n    KgslW32(0x8E28u, KgslR32(0x8E28u) | 0x800u);\n    KgslW32(0x8E08u, 0x00000816u); KgslW32(0xB604u, 0x00000006u); KgslW32(0xAE02u, 0x00000026u);\n    for (ULONG pipe = 1u; pipe <= 2u; pipe++) {\n        KgslW32(0x0A00u, pipe << 12);\n        KgslW32(0x8602u, 0x00000060u);\n    }\n    KgslW32(0x0A00u, 0u); KgslW32(0x0E01u, 0x00600000u); KgslW32(0x0534u, 1u);',
     '    KgslW32(0x0844u, 0x6Eu); /* Exact SM8250 A650 CP_APRIV_CNTL */\n    /* SM8250 A650 has no A740 Gen7 BV/BR dual-pipe registers (0x0AD0/0x0B31/0x0841/0x0ADA/0x0B30/0x8E28/0x8602). */\n    KgslW32(0x8E08u, 0x00000816u); KgslW32(0xB604u, 0x00000006u); KgslW32(0xAE02u, 0x00000026u);\n    KgslW32(0x0E01u, 0x00600000u); KgslW32(0x0534u, 1u);'),
]

for old, new in reps:
    cnt = txt.count(old)
    assert cnt == 1, f'Expected 1 match for {old[:70]!r}, got {cnt}'
    txt = txt.replace(old, new, 1)

open(p, 'w', encoding='utf-8').write(txt)
print(f'PATCHED hw.c ({len(reps)} HFI/ACD/pipe fixes)')
