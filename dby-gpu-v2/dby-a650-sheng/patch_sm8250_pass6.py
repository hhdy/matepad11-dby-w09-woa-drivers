import pathlib, sys, os

win_p = r"D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\dby-a650-sheng\src\hw.c"
wsl_p = "/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng/src/hw.c"
hw_path = pathlib.Path(win_p if os.path.exists(win_p) else wsl_p)
text = hw_path.read_text(encoding="utf-8")

replacements = [
    # 1. PA_CMD_DB: SM8550 0x81C60000 -> SM8250 sm8250.dtsi cmd_db: memory@80860000
    (
        "#define PA_CMD_DB         0x81C60000ULL",
        "#define PA_CMD_DB         0x80860000ULL /* SM8250 sm8250.dtsi cmd_db */",
    ),
    # 2. BW_TBL: replace SM8550 10-level kBwKbps curve with verified SM8250 5-level BCM curve (hw_a650/gmu_hfi.c:446-478)
    (
        """        /* Mainline sm8550.dtsi opp-peak-kBps + intermediate steps (kBps -> 14-bit BCM vote_x & vote_y) */
        static const ULONG kBwKbps[10] = {
            0u, 2136718u, 3000000u, 6074218u, 6671875u,
            8171875u, 10687500u, 12449218u, 14398437u, 16500000u
        };""",
        """        /* SM8250 A650 5-level BCM curve (verified hw_a650/gmu_hfi.c:446-478 elish cmd-db):
         * 0=off, 1..3=25/50/75% (ACV off), 4=peak (MC0=10690, SH0=7216, ACV=8). */
        static const ULONG kSm8250McPeak = 10690u;
        static const ULONG kSm8250ShPeak = 7216u;""",
    ),
    (
        """        RtlZeroMemory(hfiMsg, sizeof(hfiMsg));
        hfiMsg[0] = 10u; hfiMsg[1] = 1u; hfiMsg[2] = 3u; hfiMsg[3] = 1u; hfiMsg[4] = ddrWaitMask;
        hfiMsg[5] = 0x500A4u; hfiMsg[11] = 1073741824u; hfiMsg[17] = 1610612737u; /* SM8250 CNOC BCM (hw_a650/gmu_hfi.c) */
        hfiMsg[23] = sh0Addr; hfiMsg[24] = mc0Addr; hfiMsg[25] = acvAddr;
        for (ULONG i = 0; i < 10u; i++) {
            uint32_t ddrCmds[3];
            A740BuildDdrBwEntry(kBwKbps[i],
                                sh0Unit, sh0Width, sh0Vcd,
                                mc0Unit, mc0Width, mc0Vcd,
                                acvVcd, ddrCmds);
            hfiMsg[31u + 8u * i + 0u] = ddrCmds[0];
            hfiMsg[31u + 8u * i + 1u] = ddrCmds[1];
            hfiMsg[31u + 8u * i + 2u] = ddrCmds[2];
        }
        if (!HfiSendWait(hfiVa, 2u, 3u, hfiMsg, 159u, "BW_TBL")) return FALSE;""",
        """        UNREFERENCED_PARAMETER(ddrWaitMask);
        RtlZeroMemory(hfiMsg, sizeof(hfiMsg));
        hfiMsg[0] = 5u; hfiMsg[1] = 1u; hfiMsg[2] = 3u; hfiMsg[3] = 1u; hfiMsg[4] = 0x01u;
        hfiMsg[5] = 0x500A4u; hfiMsg[11] = 0x40000000u; hfiMsg[17] = 0x60000001u; /* SM8250 CNOC BCM (hw_a650/gmu_hfi.c) */
        hfiMsg[23] = 0x50000u; hfiMsg[24] = 0x50004u; hfiMsg[25] = 0x5007Cu; /* MC0, SH0, ACV */
        hfiMsg[31u + 0u] = 0x40000000u;
        hfiMsg[31u + 1u] = 0x40000000u;
        hfiMsg[31u + 2u] = 0x40000000u;
        for (ULONG lvl = 1u; lvl <= 4u; lvl++) {
            ULONG mc = (kSm8250McPeak * lvl) / 4u;
            ULONG sh = (kSm8250ShPeak * lvl) / 4u;
            hfiMsg[31u + 8u * lvl + 0u] = (1u << 30) | (1u << 29) | (mc << 14) | mc;
            hfiMsg[31u + 8u * lvl + 1u] = (1u << 30) | (1u << 29) | (sh << 14) | sh;
            hfiMsg[31u + 8u * lvl + 2u] = (lvl == 4u)
                ? ((1u << 30) | (1u << 29) | (8u << 14) | 8u)
                : 0x40000000u;
        }
        if (!HfiSendWait(hfiVa, 2u, 3u, hfiMsg, 159u, "BW_TBL")) return FALSE;""",
    ),
    # 3. DCVS_VOTE_TURBO: (9, 9) is out-of-bounds for SM8250 PERF_TBL (0..6) and BW_TBL (0..4)
    (
        """        hfiMsg[0] = 1u; hfiMsg[1] = 9u; hfiMsg[2] = 9u;
        if (!HfiSendWait(hfiVa, 8u, 30u, hfiMsg, 3u, "DCVS_VOTE_TURBO")) {
            LogPrint("hw: DCVS_VOTE_TURBO(9,9) failed, keeping initial vote\\n");
        }""",
        """        hfiMsg[0] = 1u; hfiMsg[1] = 6u; hfiMsg[2] = 4u; /* SM8250 A650 peak: gpu=6 (587MHz), bw=4 */
        if (!HfiSendWait(hfiVa, 8u, 30u, hfiMsg, 3u, "DCVS_VOTE_TURBO")) {
            LogPrint("hw: DCVS_VOTE_TURBO(6,4) failed, keeping initial vote\\n");
        }""",
    ),
    # 4. Active GPU OPP tables: 8 SM8550 levels (2..9, 220..680 MHz) -> 6 SM8250 A650 levels (1..6, 305..587 MHz)
    (
        """static const ULONG     g_Sm8550GpuOppLvl[8] = { 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u };
/* Keep active DDR bandwidth >= level 3 (6.07 GB/s, ACV=0) so 3048x2032@120Hz compositing never bandwidth-starves;
 * truly idle GPU still drops to 124.8 MHz / bw=1 after A740_INACTIVE_PERIOD_MS! */
static const ULONG     g_Sm8550GpuBwLvl[8]  = { 3u, 3u, 3u, 3u, 3u, 6u, 7u, 9u };
static const ULONGLONG g_Sm8550GpuOppHz[8]  = {
    220000000ULL, 295000000ULL, 348000000ULL, 401000000ULL,
    475000000ULL, 550000000ULL, 615000000ULL, 680000000ULL
};

static volatile LONG          g_DcvsOppIdx = 7; /* initial_freq = gpu->fast_rate (680 MHz) */""",
        """static const ULONG     g_Sm8550GpuOppLvl[6] = { 1u, 2u, 3u, 4u, 5u, 6u }; /* SM8250 A650 PERF_TBL 1..6 */
/* SM8250 A650 5-level BW table mapping (1=25%, 2=50%, 3=75%, 4=peak+ACV) */
static const ULONG     g_Sm8550GpuBwLvl[6]  = { 1u, 2u, 2u, 3u, 3u, 4u };
static const ULONGLONG g_Sm8550GpuOppHz[6]  = {
    305000000ULL, 400000000ULL, 441600000ULL,
    490000000ULL, 525000000ULL, 587000000ULL
};

static volatile LONG          g_DcvsOppIdx = 5; /* initial_freq = SM8250 A650 peak (587 MHz) */""",
    ),
    (
        "    InterlockedExchange(&g_DcvsOppIdx, 7);",
        "    InterlockedExchange(&g_DcvsOppIdx, 5);",
    ),
    (
        "    for (ULONG i = 0u; i < 8u; i++) {",
        "    for (ULONG i = 0u; i < 6u; i++) {",
    ),
    (
        "        desiredHz = g_Sm8550GpuOppHz[7];",
        "        desiredHz = g_Sm8550GpuOppHz[5];",
    ),
    # 5. Idle drop frequency: 124.8 MHz -> SM8250 OPP1 305 MHz
    (
        """                if (HwDcvsSendVoteLocked(1u, 1u, 124800000ULL, "DCVS_IDLE")) {
                    InterlockedExchange(&g_GpuInactive, 1);
                    g_IdleDrops++;
                    if (g_IdleDrops <= 8u || (g_IdleDrops % 64u) == 0u) {
                        LogPrint("hw: GPU inactive (%llums) -> 124MHz bw=1 Tgpu=%dC cool=%u drops=%u\\n",""",
        """                if (HwDcvsSendVoteLocked(1u, 1u, 305000000ULL, "DCVS_IDLE")) {
                    InterlockedExchange(&g_GpuInactive, 1);
                    g_IdleDrops++;
                    if (g_IdleDrops <= 8u || (g_IdleDrops % 64u) == 0u) {
                        LogPrint("hw: GPU inactive (%llums) -> 305MHz bw=1 Tgpu=%dC cool=%u drops=%u\\n",""",
    ),
    # 6. HwSetPowerFState initial gpuLvl/bwLvl
    (
        "    uint32_t gpuLvl = 9u, bwLvl = 9u;",
        "    uint32_t gpuLvl = 6u, bwLvl = 4u;",
    ),
]

for idx, (old, new) in enumerate(replacements, 1):
    cnt = text.count(old)
    if cnt != 1:
        print(f"FAIL replacement #{idx}: expected 1 match, got {cnt}\nOLD: {old[:100]!r}")
        sys.exit(1)
    text = text.replace(old, new, 1)

# 7. Clamp maxAllowedOpp / maxAllowed from 7u -> 5u (3 occurrences)
old_clamp = "(g_GpuCoolState < 7u) ? (7u - g_GpuCoolState) : 0u;"
new_clamp = "(g_GpuCoolState < 5u) ? (5u - g_GpuCoolState) : 0u;"
clamp_cnt = text.count(old_clamp)
if clamp_cnt != 3:
    print(f"FAIL clamp replacement: expected 3 matches, got {clamp_cnt}")
    sys.exit(1)
text = text.replace(old_clamp, new_clamp)

hw_path.write_text(text, encoding="utf-8")
print(f"OK: applied {len(replacements)} unique edits + {clamp_cnt} maxAllowedOpp clamps to {hw_path}")
