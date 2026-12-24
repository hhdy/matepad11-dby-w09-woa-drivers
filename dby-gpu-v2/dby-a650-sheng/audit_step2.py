import re, os

facts_path = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/docs/PORT_HW_FACTS.txt'
hw_path = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c'

for path, pat in [
    (facts_path, r'CMD_DB|cmd.db|0x8086|0x81C6|0x8681|0x03DE|0x0B29'),
    (hw_path, r'PA_TSENS2|PA_ZAP_REGION|PA_CMD_DB|PA_RSCC|PA_GMU_PDC|GMU_RPMH_CTRL|RSCC_SEQ_MEM_0_DRV0|GCC_GPU_MEMNOC_GFX_CBCR'),
]:
    lines = open(path, errors='replace').read().splitlines()
    hits = [(i, l.strip()) for i, l in enumerate(lines, 1) if re.search(pat, l, re.I)]
    print(f'=== {os.path.basename(path)}: {len(hits)} hits ===')
    for ln, s in hits[:20]:
        print(f'  L{ln}: {s[:110]}')
