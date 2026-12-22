/*
 * dby_dp.c - SM8250 (Kona) USB-C DisplayPort Alt-Mode Controller & DPU6 INTF_0
 *
 * Pure ASCII, WDK ARM64 /W4 /WX clean.
 * Safely isolated from internal DSI panel (INTF_1 / CTL_0):
 *   - Strictly clock-gated MMIO: never touches 0x0AE90000 unless DISP_CC_MDSS_AHB_CBCR
 *     and DISP_CC_MDSS_DP_AUX_CBCR report CLK_OFF == 0.
 *   - Supports both hardware HPD polling and Alt-Mode IPC (\Callback\DbyDpAltMode &
 *     \Callback\WinShengDpAltMode) so UCSI/Type-C stacks can signal connect/disconnect.
 *   - Implements DP AUX native + I2C-over-AUX EDID read, DTD timing parser, DPCD
 *     capability parsing, CR+EQ link training, MSA/TU setup, and Source 1 scanout.
 */

#include "dby_dp.h"
#include "dby_blt_fast.h"
#include <ntstrsafe.h>

typedef struct _DBY_DP_STATE {
    BOOLEAN Initialized;
    volatile LONG StopRequested;
    volatile LONG Connected;
    volatile LONG StreamActive;
    volatile LONG LinkTrained;
    volatile LONG HwClocksLive;

    /* MMIO mappings */
    volatile UCHAR *DispCc;
    volatile UCHAR *DpBase;
    volatile UCHAR *QmpBase;
    volatile UCHAR *Intf0Base;
    volatile UCHAR *Ctl2Base;
    volatile UCHAR *Vig2Base;
    volatile LONG DpuActive;
    volatile LONG AudioActive;
    BOOLEAN EdidHasAudio;
    UCHAR AudioChannels;
    ULONG AudioSampleRateHz;

    /* Callback into WDDM adapter */
    PVOID HpdContext;
    PFN_DBY_DP_HPD_CALLBACK HpdCallback;

    /* Alt-Mode IPC callbacks */
    PCALLBACK_OBJECT IpcCb1;
    PVOID IpcReg1;
    PCALLBACK_OBJECT IpcCb2;
    PVOID IpcReg2;
    volatile LONG IpcHpdState;
    volatile ULONG IpcOrientation;
    volatile ULONG IpcPinAssign;

    /* Poll thread */
    PVOID PollThread;
    KEVENT PollWake;

    /* Lock protecting EDID / timing / stream state */
    KSPIN_LOCK StateLock;

    /* Discovered sink state */
    UCHAR Edid[256];
    ULONG EdidLen;
    BOOLEAN EdidValid;
    DBY_DP_TIMING Preferred;
    DBY_DP_TIMING ActiveTiming;
    DBY_DP_TIMING SupportedModes[DBY_DP_MAX_MODES];
    ULONG SupportedModeCount;
    DBY_DP_LINK_CAPS LinkCaps;
    UCHAR ActiveRate;
    UCHAR ActiveLanes;

    /* Optional Source 1 contiguous scanout buffer (lazy-allocated on EnableStream) */
    PUCHAR ScanoutVa;
    PHYSICAL_ADDRESS ScanoutPa;
    ULONG ScanoutSize;
    ULONG ScanoutPitch;
    ULONG ScanoutWidth;
    ULONG ScanoutHeight;

    /* Diagnostics */
    volatile LONG HpdConnectCount;
    volatile LONG HpdDisconnectCount;
    volatile LONG LinkRetrainCount;
    volatile LONG AuxTxCount;
    volatile LONG AuxErrCount;
    volatile LONG TrainOkCount;
    volatile LONG TrainFailCount;
    volatile LONG PresentCount;
} DBY_DP_STATE;

static DBY_DP_STATE g_DbyDp;

static __forceinline ULONG DbyDpRead32(volatile UCHAR *base, ULONG ofs)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(base + ofs));
}

static __forceinline VOID DbyDpWrite32(volatile UCHAR *base, ULONG ofs, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + ofs), val);
}

static VOID DbyDpSetDefaultTiming(DBY_DP_TIMING *t)
{
    /* Standard CEA-861 1920x1080 @ 60 Hz (148.5 MHz pixel clock) */
    t->Width = 1920UL;
    t->Height = 1080UL;
    t->HTotal = 2200UL;
    t->VTotal = 1125UL;
    t->HSyncWidth = 44UL;
    t->VSyncWidth = 5UL;
    t->HBackPorch = 148UL;
    t->VBackPorch = 36UL;
    t->PixelClkKhz = 148500UL;
    t->RefreshHz = 60UL;
    t->HSyncPositive = TRUE;
    t->VSyncPositive = TRUE;
}

/* Verify DISP_CC AHB + DP AUX clocks are un-gated before touching 0x0AE90000. */
static BOOLEAN DbyDpEnsureAuxClocks(VOID)
{
    ULONG ahb, aux, i;
    if (g_DbyDp.DispCc == NULL || g_DbyDp.DpBase == NULL) {
        return FALSE;
    }
    ahb = DbyDpRead32(g_DbyDp.DispCc, DBY_DISPCC_MDSS_AHB_CBCR);
    if ((ahb & DBY_DISPCC_CBCR_CLK_OFF) != 0UL) {
        InterlockedExchange(&g_DbyDp.HwClocksLive, 0);
        return FALSE;
    }
    aux = DbyDpRead32(g_DbyDp.DispCc, DBY_DISPCC_MDSS_DP_AUX_CBCR);
    if ((aux & DBY_DISPCC_CBCR_CLK_OFF) != 0UL) {
        /* Try ungating DP AUX branch clock safely if AHB is already live */
        if ((aux & DBY_DISPCC_CBCR_CLK_ENABLE) == 0UL) {
            DbyDpWrite32(g_DbyDp.DispCc, DBY_DISPCC_MDSS_DP_AUX_CBCR,
                         aux | DBY_DISPCC_CBCR_CLK_ENABLE);
            KeMemoryBarrier();
            for (i = 0; i < 40UL; i++) {
                KeStallExecutionProcessor(5);
                aux = DbyDpRead32(g_DbyDp.DispCc, DBY_DISPCC_MDSS_DP_AUX_CBCR);
                if ((aux & DBY_DISPCC_CBCR_CLK_OFF) == 0UL) {
                    break;
                }
            }
        }
    }
    if ((aux & DBY_DISPCC_CBCR_CLK_OFF) != 0UL) {
        InterlockedExchange(&g_DbyDp.HwClocksLive, 0);
        return FALSE;
    }
    InterlockedExchange(&g_DbyDp.HwClocksLive, 1);
    return TRUE;
}

/* ============================================================================
 * DP AUX Channel Engine (Native DPCD + I2C-over-AUX)
 * ========================================================================== */
static ULONG DbyDpPackAuxHeader(UCHAR cmd, ULONG addr, UCHAR len)
{
    ULONG b0 = (((ULONG)cmd & 0x0FUL) << 4) | ((addr >> 16) & 0x0FUL);
    ULONG b1 = (addr >> 8) & 0xFFUL;
    ULONG b2 = addr & 0xFFUL;
    ULONG b3 = (len > 0U && len <= 16U) ? (ULONG)(len - 1U) : 0UL;
    return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
}

static NTSTATUS DbyDpAuxTransfer(UCHAR cmd, ULONG addr, UCHAR *buf, UCHAR len, BOOLEAN isRead)
{
    volatile UCHAR *aux;
    ULONG hdr, i, poll, intr, ctrl;
    BOOLEAN isI2c = ((cmd & 0x08U) == 0U);

    if (len == 0U || len > 16U || buf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!DbyDpEnsureAuxClocks()) {
        return STATUS_DEVICE_NOT_READY;
    }

    aux = g_DbyDp.DpBase + DBY_DP_AUX_BASE;
    InterlockedIncrement(&g_DbyDp.AuxTxCount);

    /* Clear stale AUX interrupts in AHB INTR_STATUS */
    DbyDpWrite32(g_DbyDp.DpBase, DBY_DP_REG_INTR_STATUS, 0x000001FFUL);
    DbyDpWrite32(aux, DBY_DP_AUX_CTRL, 0x00000001UL); /* AUX_ENABLE */

    /* Write 4-byte header (bit 31 = index reset, bit 0 = 0 for write) */
    hdr = DbyDpPackAuxHeader(cmd, addr, len);
    DbyDpWrite32(aux, DBY_DP_AUX_DATA, (1UL << 31) | ((hdr >> 24) & 0xFFUL) << 8);
    DbyDpWrite32(aux, DBY_DP_AUX_DATA, ((hdr >> 16) & 0xFFUL) << 8);
    DbyDpWrite32(aux, DBY_DP_AUX_DATA, ((hdr >> 8) & 0xFFUL) << 8);
    DbyDpWrite32(aux, DBY_DP_AUX_DATA, (hdr & 0xFFUL) << 8);

    if (!isRead) {
        for (i = 0; i < (ULONG)len; i++) {
            DbyDpWrite32(aux, DBY_DP_AUX_DATA, ((ULONG)buf[i]) << 8);
        }
    }

    /* Trigger AUX transaction: NUM_BYTES = 4 + (!isRead ? len : 0) - 1, GO = bit 9 */
    ctrl = ((isRead ? 3UL : (3UL + (ULONG)len)) & 0x1FUL) | (1UL << 9);
    if (isI2c) {
        ctrl |= (1UL << 8); /* IS_I2C */
    }
    DbyDpWrite32(aux, DBY_DP_AUX_TRANS_CTRL, ctrl);
    KeMemoryBarrier();

    /* Poll completion up to 10 ms */
    for (poll = 0; poll < 200UL; poll++) {
        intr = DbyDpRead32(g_DbyDp.DpBase, DBY_DP_REG_INTR_STATUS);
        if ((intr & 0x00000001UL) != 0UL) {
            /* AUX_DONE */
            DbyDpWrite32(g_DbyDp.DpBase, DBY_DP_REG_INTR_STATUS, intr & 0x000001FFUL);
            if ((intr & 0x000001FEUL) != 0UL) {
                /* NACK / DEFER / TIMEOUT / ERROR */
                InterlockedIncrement(&g_DbyDp.AuxErrCount);
                return STATUS_IO_DEVICE_ERROR;
            }
            if (isRead) {
                /* Read reply bytes from AUX_DATA FIFO (bit 0 = READ, bit 31 = index reset) */
                DbyDpWrite32(aux, DBY_DP_AUX_DATA, (1UL << 31) | 1UL);
                (VOID)DbyDpRead32(aux, DBY_DP_AUX_DATA); /* discard reply header byte */
                for (i = 0; i < (ULONG)len; i++) {
                    ULONG raw = DbyDpRead32(aux, DBY_DP_AUX_DATA);
                    buf[i] = (UCHAR)((raw >> 8) & 0xFFUL);
                }
            }
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(50);
    }

    InterlockedIncrement(&g_DbyDp.AuxErrCount);
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS DbyDpAuxReadDpcd(ULONG addr, UCHAR *buf, UCHAR len)
{
    ULONG retry;
    NTSTATUS st = STATUS_IO_TIMEOUT;
    for (retry = 0; retry < 3UL; retry++) {
        st = DbyDpAuxTransfer(0x09U, addr, buf, len, TRUE);
        if (NT_SUCCESS(st)) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(400);
    }
    return st;
}

static NTSTATUS DbyDpAuxWriteDpcd(ULONG addr, const UCHAR *buf, UCHAR len)
{
    UCHAR tmp[16];
    ULONG retry;
    NTSTATUS st = STATUS_IO_TIMEOUT;
    if (len == 0U || len > 16U) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(tmp, buf, len);
    for (retry = 0; retry < 3UL; retry++) {
        st = DbyDpAuxTransfer(0x08U, addr, tmp, len, FALSE);
        if (NT_SUCCESS(st)) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(400);
    }
    return st;
}

/* ============================================================================
 * EDID Read & Detailed Timing Descriptor (DTD) Parser
 * ========================================================================== */
static BOOLEAN DbyDpVerifyEdidBlock(const UCHAR blk[128], BOOLEAN isBase)
{
    ULONG i, sum = 0;
    if (isBase) {
        if (blk[0] != 0x00U || blk[1] != 0xFFU || blk[2] != 0xFFU || blk[3] != 0xFFU ||
            blk[4] != 0xFFU || blk[5] != 0xFFU || blk[6] != 0xFFU || blk[7] != 0x00U) {
            return FALSE;
        }
    }
    for (i = 0; i < 128UL; i++) {
        sum += blk[i];
    }
    return ((sum & 0xFFUL) == 0UL);
}

static BOOLEAN DbyDpParseDtd18(const UCHAR dtd[18], DBY_DP_TIMING *out)
{
    ULONG pclk10k = (ULONG)dtd[0] | ((ULONG)dtd[1] << 8);
    ULONG hActive, hBlank, vActive, vBlank, hFp, hSync, vFp, vSync, hTot, vTot, hz;
    UCHAR flags;

    if (pclk10k == 0UL) {
        return FALSE;
    }
    hActive = (ULONG)dtd[2] | (((ULONG)(dtd[4] & 0xF0U)) << 4);
    hBlank  = (ULONG)dtd[3] | (((ULONG)(dtd[4] & 0x0FU)) << 8);
    vActive = (ULONG)dtd[5] | (((ULONG)(dtd[7] & 0xF0U)) << 4);
    vBlank  = (ULONG)dtd[6] | (((ULONG)(dtd[7] & 0x0FU)) << 8);
    hFp     = (ULONG)dtd[8] | (((ULONG)((dtd[11] >> 6) & 0x03U)) << 8);
    hSync   = (ULONG)dtd[9] | (((ULONG)((dtd[11] >> 4) & 0x03U)) << 8);
    vFp     = (ULONG)((dtd[10] >> 4) & 0x0FU) | (((ULONG)((dtd[11] >> 2) & 0x03U)) << 4);
    vSync   = (ULONG)(dtd[10] & 0x0FU)        | (((ULONG)(dtd[11] & 0x03U)) << 4);
    flags   = dtd[17];

    hTot = hActive + hBlank;
    vTot = vActive + vBlank;
    if (hActive < 640UL || hActive > 4096UL || vActive < 480UL || vActive > 2160UL ||
        hTot <= hActive || vTot <= vActive) {
        return FALSE;
    }

    hz = (ULONG)(((ULONGLONG)pclk10k * 10000ULL + ((ULONGLONG)hTot * vTot / 2ULL)) /
                 ((ULONGLONG)hTot * vTot));
    if (hz < 24UL || hz > 144UL) {
        hz = 60UL;
    }

    out->Width = hActive;
    out->Height = vActive;
    out->HTotal = hTot;
    out->VTotal = vTot;
    out->HSyncWidth = (hSync > 0UL) ? hSync : 32UL;
    out->VSyncWidth = (vSync > 0UL) ? vSync : 5UL;
    out->HBackPorch = (hBlank > hFp + hSync) ? (hBlank - hFp - hSync) : 48UL;
    out->VBackPorch = (vBlank > vFp + vSync) ? (vBlank - vFp - vSync) : 16UL;
    out->PixelClkKhz = pclk10k * 10UL;
    out->RefreshHz = hz;
    out->HSyncPositive = ((flags & 0x02U) != 0U);
    out->VSyncPositive = ((flags & 0x04U) != 0U);
    return TRUE;
}

static BOOLEAN DbyDpParsePreferredDtd(const UCHAR edid[128], DBY_DP_TIMING *out)
{
    return DbyDpParseDtd18(&edid[54], out);
}

static BOOLEAN DbyDpReadEdidOverAux(UCHAR outEdid[256], ULONG *outLen)
{
    UCHAR ofs = 0;
    ULONG pos;
    NTSTATUS st;

    *outLen = 0;
    /* I2C-over-AUX write offset 0 to 0x50 with MOT=1 (cmd=0x04) */
    st = DbyDpAuxTransfer(0x04U, 0x50UL, &ofs, 1U, FALSE);
    if (!NT_SUCCESS(st)) {
        return FALSE;
    }
    for (pos = 0; pos < 128UL; pos += 16UL) {
        UCHAR cmd = (pos + 16UL < 128UL) ? 0x05U : 0x01U; /* MOT=1 except last */
        st = DbyDpAuxTransfer(cmd, 0x50UL, &outEdid[pos], 16U, TRUE);
        if (!NT_SUCCESS(st)) {
            return FALSE;
        }
    }
    if (!DbyDpVerifyEdidBlock(outEdid, TRUE)) {
        return FALSE;
    }
    *outLen = 128UL;

    /* Read CEA-861 extension block 1 if advertised */
    if (outEdid[126] >= 1U) {
        ofs = 128U;
        if (NT_SUCCESS(DbyDpAuxTransfer(0x04U, 0x50UL, &ofs, 1U, FALSE))) {
            BOOLEAN ok = TRUE;
            for (pos = 0; pos < 128UL; pos += 16UL) {
                UCHAR cmd = (pos + 16UL < 128UL) ? 0x05U : 0x01U;
                if (!NT_SUCCESS(DbyDpAuxTransfer(cmd, 0x50UL, &outEdid[128UL + pos], 16U, TRUE))) {
                    ok = FALSE;
                    break;
                }
            }
            if (ok && DbyDpVerifyEdidBlock(&outEdid[128], FALSE)) {
                *outLen = 256UL;
            }
        }
    }
    return TRUE;
}

/* ============================================================================
 * DPCD Caps, Link Config & Link Training (CR + EQ)
 * ========================================================================== */
static ULONG DbyDpRateKhz(UCHAR rateCode)
{
    switch (rateCode) {
    case DBY_DP_RATE_RBR:  return 162000UL;
    case DBY_DP_RATE_HBR:  return 270000UL;
    case DBY_DP_RATE_HBR2: return 540000UL;
    case DBY_DP_RATE_HBR3: return 810000UL;
    default:               return 0UL;
    }
}

static BOOLEAN DbyDpParseDpcd(const UCHAR dpcd[16], DBY_DP_LINK_CAPS *caps)
{
    UCHAR rev = dpcd[DBY_DPCD_REV];
    UCHAR rate = dpcd[DBY_DPCD_MAX_LINK_RATE];
    UCHAR lanes = dpcd[DBY_DPCD_MAX_LANE_COUNT] & 0x1FU;
    if (rev < 0x10U) {
        return FALSE;
    }
    if (rate > DBY_DP_RATE_HBR3) {
        rate = DBY_DP_RATE_HBR3;
    }
    if (DbyDpRateKhz(rate) == 0UL) {
        return FALSE;
    }
    if (lanes != 1U && lanes != 2U && lanes != 4U) {
        return FALSE;
    }
    caps->DpcdRev = rev;
    caps->MaxLinkRate = rate;
    caps->MaxLaneCount = lanes;
    caps->EnhancedFraming = (dpcd[DBY_DPCD_MAX_LANE_COUNT] & 0x80U) ? 1U : 0U;
    caps->Tps3Supported = (rev >= 0x12U && (dpcd[DBY_DPCD_MAX_LANE_COUNT] & 0x40U)) ? 1U : 0U;
    caps->Tps4Supported = (rev >= 0x14U && (dpcd[DBY_DPCD_MAX_DOWNSPREAD] & 0x80U)) ? 1U : 0U;
    caps->AuxRdInterval = dpcd[DBY_DPCD_TRAINING_AUX_RD] & 0x7FU;
    return TRUE;
}

static BOOLEAN DbyDpSelectLinkConfig(const DBY_DP_LINK_CAPS *caps, const DBY_DP_TIMING *t,
                                     UCHAR *outRate, UCHAR *outLanes)
{
    static const UCHAR kRates[4] = {
        DBY_DP_RATE_RBR, DBY_DP_RATE_HBR, DBY_DP_RATE_HBR2, DBY_DP_RATE_HBR3
    };
    static const UCHAR kLanes[3] = { 1U, 2U, 4U };
    ULONGLONG needKbps = (ULONGLONG)t->PixelClkKhz * 24ULL;
    ULONG li, ri;

    for (li = 0; li < 3UL; li++) {
        UCHAR ln = kLanes[li];
        if (ln > caps->MaxLaneCount) {
            continue;
        }
        for (ri = 0; ri < 4UL; ri++) {
            UCHAR rt = kRates[ri];
            ULONGLONG availKbps;
            if (rt > caps->MaxLinkRate) {
                continue;
            }
            availKbps = (ULONGLONG)DbyDpRateKhz(rt) * 8ULL * (ULONGLONG)ln;
            if (availKbps >= needKbps) {
                *outRate = rt;
                *outLanes = ln;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static VOID DbyDpAppendModeUnique(DBY_DP_TIMING *list, ULONG *count, ULONG maxCount,
                                  const DBY_DP_TIMING *cand, const DBY_DP_LINK_CAPS *caps)
{
    ULONG i;
    UCHAR r, l;
    if (list == NULL || count == NULL || cand == NULL || *count >= maxCount) {
        return;
    }
    if (caps != NULL && !DbyDpSelectLinkConfig(caps, cand, &r, &l)) {
        return;
    }
    for (i = 0; i < *count; i++) {
        if (list[i].Width == cand->Width && list[i].Height == cand->Height &&
            list[i].RefreshHz == cand->RefreshHz) {
            return;
        }
    }
    list[*count] = *cand;
    (*count)++;
}

static ULONG DbyDpBuildSupportedModes(const UCHAR *edid, ULONG edidLen,
                                      const DBY_DP_LINK_CAPS *caps,
                                      DBY_DP_TIMING outModes[DBY_DP_MAX_MODES])
{
    static const DBY_DP_TIMING kStdModes[4] = {
        { 1920UL, 1080UL, 2200UL, 1125UL, 44UL, 5UL, 148UL, 36UL, 148500UL, 60UL, TRUE,  TRUE },
        { 2560UL, 1440UL, 2720UL, 1481UL, 32UL, 5UL,  80UL, 33UL, 241500UL, 60UL, TRUE,  FALSE },
        { 1280UL,  720UL, 1650UL,  750UL, 40UL, 5UL, 220UL, 20UL,  74250UL, 60UL, TRUE,  TRUE },
        { 3840UL, 2160UL, 4400UL, 2250UL, 88UL, 10UL, 296UL, 72UL, 297000UL, 30UL, TRUE, TRUE }
    };
    ULONG count = 0;
    ULONG i;

    if (edid != NULL && edidLen >= 128UL) {
        /* 4 base EDID DTD slots at 54, 72, 90, 108 */
        for (i = 0; i < 4UL; i++) {
            DBY_DP_TIMING t;
            if (DbyDpParseDtd18(&edid[54UL + i * 18UL], &t)) {
                DbyDpAppendModeUnique(outModes, &count, DBY_DP_MAX_MODES, &t, caps);
            }
        }
        /* CEA-861 extension DTDs starting at cta[2] */
        if (edidLen >= 256UL && edid[128] == 0x02U) {
            ULONG dtdStart = edid[130];
            if (dtdStart >= 4UL && dtdStart <= 109UL) {
                ULONG pos;
                for (pos = dtdStart; pos + 18UL <= 127UL; pos += 18UL) {
                    DBY_DP_TIMING t;
                    if (DbyDpParseDtd18(&edid[128UL + pos], &t)) {
                        DbyDpAppendModeUnique(outModes, &count, DBY_DP_MAX_MODES, &t, caps);
                    }
                }
            }
        }
    }
    for (i = 0; i < RTL_NUMBER_OF(kStdModes); i++) {
        DbyDpAppendModeUnique(outModes, &count, DBY_DP_MAX_MODES, &kStdModes[i], caps);
    }
    if (count == 0UL) {
        DbyDpSetDefaultTiming(&outModes[0]);
        count = 1UL;
    }
    return count;
}

/* 0x0551: SM8250 DISP_CC DP Link + Pixel RCG & M/N/D clock programming (clock-gated). */
static VOID DbyDpCalcPixelMnd(ULONG pixelClkKhz, ULONG vcoDivKhz,
                              USHORT *outM, USHORT *outN, USHORT *outD)
{
    ULONG a, b, gcd, m, n;
    if (pixelClkKhz == 0UL || vcoDivKhz == 0UL || pixelClkKhz >= vcoDivKhz) {
        *outM = 1U;
        *outN = 1U;
        *outD = 1U;
        return;
    }
    a = pixelClkKhz;
    b = vcoDivKhz;
    while (b != 0UL) {
        ULONG r = a % b;
        a = b;
        b = r;
    }
    gcd = (a != 0UL) ? a : 1UL;
    m = pixelClkKhz / gcd;
    n = vcoDivKhz / gcd;
    while (n > 0xFFFFUL && m > 1UL) {
        m >>= 1;
        n >>= 1;
    }
    if (m == 0UL) m = 1UL;
    if (n <= m) n = m + 1UL;
    *outM = (USHORT)m;
    *outN = (USHORT)n;
    *outD = (USHORT)n;
}

static VOID DbyDpConfigureDispCcClocks(const DBY_DP_TIMING *t, UCHAR rate)
{
    volatile UCHAR *cc = g_DbyDp.DispCc;
    ULONG ahb, linkKhz, vcoDivKhz, wait;
    USHORT m = 1U, n = 1U, d = 1U;

    if (cc == NULL || t == NULL) {
        return;
    }
    ahb = DbyDpRead32(cc, DBY_DISPCC_MDSS_AHB_CBCR);
    if ((ahb & DBY_DISPCC_CBCR_CLK_OFF) != 0UL) {
        return;
    }

    linkKhz = DbyDpRateKhz(rate);
    /* SM8250 QMP DP VCO div clock = link_rate * 10 / div (RBR/HBR div=2, HBR2/HBR3 div=4) */
    vcoDivKhz = (rate >= DBY_DP_RATE_HBR2) ? ((linkKhz * 10UL) / 4UL) : ((linkKhz * 10UL) / 2UL);
    DbyDpCalcPixelMnd(t->PixelClkKhz, vcoDivKhz, &m, &n, &d);

    /* Configure DP_LINK RCG (src_sel = 1 = dp_phy_pll_link_clk, hid_div = 1) */
    DbyDpWrite32(cc, DBY_DISPCC_DP_LINK_CFG_RCGR, (1UL << 8) | 0x01UL);
    DbyDpWrite32(cc, DBY_DISPCC_DP_LINK_CMD_RCGR, 0x00000001UL);
    for (wait = 0; wait < 200UL; wait++) {
        if ((DbyDpRead32(cc, DBY_DISPCC_DP_LINK_CMD_RCGR) & 1UL) == 0UL) break;
        KeStallExecutionProcessor(5);
    }

    /* Configure DP_PIXEL RCG with dual-edge M/N/D divider (src_sel = 2 = dp_phy_pll_vco_div_clk) */
    if (n > m) {
        ULONG notNMinusM = (~(ULONG)(n - m)) & 0xFFFFUL;
        ULONG not2D = (~(ULONG)(d * 2UL)) & 0xFFFFUL;
        DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_M, (ULONG)m);
        DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_N, notNMinusM);
        DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_D, not2D);
        DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_CFG_RCGR, (2UL << 12) | (2UL << 8) | 0x01UL);
    } else {
        DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_CFG_RCGR, (2UL << 8) | 0x01UL);
    }
    DbyDpWrite32(cc, DBY_DISPCC_DP_PIXEL_CMD_RCGR, 0x00000001UL);
    for (wait = 0; wait < 200UL; wait++) {
        if ((DbyDpRead32(cc, DBY_DISPCC_DP_PIXEL_CMD_RCGR) & 1UL) == 0UL) break;
        KeStallExecutionProcessor(5);
    }

    /* Enable DP Link, Link Intf, and Pixel CBCR branches */
    DbyDpWrite32(cc, DBY_DISPCC_MDSS_DP_LINK_CBCR,
                 DbyDpRead32(cc, DBY_DISPCC_MDSS_DP_LINK_CBCR) | DBY_DISPCC_CBCR_CLK_ENABLE);
    DbyDpWrite32(cc, DBY_DISPCC_MDSS_DP_LINK_INTF,
                 DbyDpRead32(cc, DBY_DISPCC_MDSS_DP_LINK_INTF) | DBY_DISPCC_CBCR_CLK_ENABLE);
    DbyDpWrite32(cc, DBY_DISPCC_MDSS_DP_PIXEL_CBCR,
                 DbyDpRead32(cc, DBY_DISPCC_MDSS_DP_PIXEL_CBCR) | DBY_DISPCC_CBCR_CLK_ENABLE);
    KeMemoryBarrier();
}

static BOOLEAN DbyDpCheckCrDone(const UCHAR st[6], UCHAR lanes)
{
    UCHAR i;
    for (i = 0; i < lanes; i++) {
        UCHAR s = (st[i >> 1] >> ((i & 1U) ? 4U : 0U)) & 0x0FU;
        if ((s & 0x01U) == 0U) {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOLEAN DbyDpCheckEqDone(const UCHAR st[6], UCHAR lanes)
{
    UCHAR i;
    if ((st[2] & 0x01U) == 0U) {
        return FALSE; /* INTERLANE_ALIGN_DONE */
    }
    for (i = 0; i < lanes; i++) {
        UCHAR s = (st[i >> 1] >> ((i & 1U) ? 4U : 0U)) & 0x0FU;
        if ((s & 0x07U) != 0x07U) {
            return FALSE;
        }
    }
    return TRUE;
}

static NTSTATUS DbyDpTrainLink(const DBY_DP_LINK_CAPS *caps, UCHAR rate, UCHAR lanes)
{
    volatile UCHAR *lnk = g_DbyDp.DpBase + DBY_DP_LINK_BASE;
    UCHAR pwr = 0x01U; /* D0 */
    UCHAR cfg[2];
    UCHAR trainSet[4] = { 0, 0, 0, 0 };
    UCHAR status[6];
    UCHAR tps, tpByte, iter, i;
    NTSTATUS st;

    if (!DbyDpEnsureAuxClocks()) {
        return STATUS_DEVICE_NOT_READY;
    }

    (VOID)DbyDpAuxWriteDpcd(DBY_DPCD_SET_POWER, &pwr, 1U);
    KeStallExecutionProcessor(1000);

    cfg[0] = rate;
    cfg[1] = lanes | (caps->EnhancedFraming ? 0x80U : 0x00U);
    st = DbyDpAuxWriteDpcd(DBY_DPCD_LINK_BW_SET, cfg, 2U);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    /* Phase 1: Clock Recovery (TPS1) */
    DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000001UL); /* SEND_TRAIN_PATTERN_1 */
    tpByte = 0x21U; /* Scrambling disable + TPS1 */
    st = DbyDpAuxWriteDpcd(DBY_DPCD_TRAINING_PATTERN, &tpByte, 1U);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    for (iter = 0; iter < 5U; iter++) {
        (VOID)DbyDpAuxWriteDpcd(DBY_DPCD_TRAINING_LANE0, trainSet, lanes);
        KeStallExecutionProcessor(500);
        st = DbyDpAuxReadDpcd(DBY_DPCD_LANE0_1_STATUS, status, 6U);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (DbyDpCheckCrDone(status, lanes)) {
            break;
        }
        for (i = 0; i < lanes; i++) {
            UCHAR adj = (status[4 + (i >> 1)] >> ((i & 1U) ? 4U : 0U)) & 0x0FU;
            UCHAR vs = adj & 0x03U;
            UCHAR pe = (adj >> 2) & 0x03U;
            trainSet[i] = vs | (vs == 3U ? 0x04U : 0U) | (pe << 3) | (pe == 3U ? 0x20U : 0U);
        }
    }
    if (!DbyDpCheckCrDone(status, lanes)) {
        InterlockedIncrement(&g_DbyDp.TrainFailCount);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    /* Phase 2: Channel Equalization (TPS2 / TPS3 / TPS4) */
    if (caps->Tps4Supported && rate == DBY_DP_RATE_HBR3) {
        tps = 0x07U; /* TPS4 (scrambling enabled) */
        DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000008UL);
    } else if (caps->Tps3Supported && rate >= DBY_DP_RATE_HBR2) {
        tps = 0x23U; /* TPS3 */
        DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000004UL);
    } else {
        tps = 0x22U; /* TPS2 */
        DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000002UL);
    }
    (VOID)DbyDpAuxWriteDpcd(DBY_DPCD_TRAINING_PATTERN, &tps, 1U);

    for (iter = 0; iter < 5U; iter++) {
        (VOID)DbyDpAuxWriteDpcd(DBY_DPCD_TRAINING_LANE0, trainSet, lanes);
        KeStallExecutionProcessor(1000);
        st = DbyDpAuxReadDpcd(DBY_DPCD_LANE0_1_STATUS, status, 6U);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (DbyDpCheckEqDone(status, lanes)) {
            break;
        }
        for (i = 0; i < lanes; i++) {
            UCHAR adj = (status[4 + (i >> 1)] >> ((i & 1U) ? 4U : 0U)) & 0x0FU;
            UCHAR vs = adj & 0x03U;
            UCHAR pe = (adj >> 2) & 0x03U;
            trainSet[i] = vs | (vs == 3U ? 0x04U : 0U) | (pe << 3) | (pe == 3U ? 0x20U : 0U);
        }
    }

    /* End training and enter SEND_VIDEO state */
    tpByte = 0x00U;
    (VOID)DbyDpAuxWriteDpcd(DBY_DPCD_TRAINING_PATTERN, &tpByte, 1U);
    if (!DbyDpCheckEqDone(status, lanes)) {
        InterlockedIncrement(&g_DbyDp.TrainFailCount);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000040UL); /* SEND_VIDEO */
    InterlockedIncrement(&g_DbyDp.TrainOkCount);
    InterlockedExchange(&g_DbyDp.LinkTrained, 1);
    return STATUS_SUCCESS;
}

static VOID DbyDpProgramTimingMsa(const DBY_DP_TIMING *t, UCHAR rate, UCHAR lanes)
{
    volatile UCHAR *lnk = g_DbyDp.DpBase + DBY_DP_LINK_BASE;
    ULONG nvid = 0x8000UL;
    ULONG linkKhz = DbyDpRateKhz(rate);
    ULONG mvid = (linkKhz > 0UL)
        ? (ULONG)(((ULONGLONG)t->PixelClkKhz * (ULONGLONG)nvid) / (ULONGLONG)linkKhz)
        : 0x4000UL;
    ULONG hStart = t->HSyncWidth + t->HBackPorch;
    ULONG vStart = t->VSyncWidth + t->VBackPorch;
    ULONG pol = (t->HSyncWidth & 0x7FFFUL) | ((t->VSyncWidth & 0x7FFFUL) << 16);
    ULONG cfg = (1UL << 0) | ((ULONG)(lanes - 1U) << 4) | (1UL << 8); /* synchronous + 8bpc */

    if (!t->HSyncPositive) {
        pol |= (1UL << 15);
    }
    if (!t->VSyncPositive) {
        pol |= (1UL << 31);
    }

    DbyDpWrite32(lnk, DBY_DP_CONFIGURATION_CTRL, cfg);
    DbyDpWrite32(lnk, DBY_DP_SOFTWARE_MVID, mvid);
    DbyDpWrite32(lnk, DBY_DP_SOFTWARE_NVID, nvid);
    DbyDpWrite32(lnk, DBY_DP_TOTAL_HOR_VER, (t->HTotal & 0xFFFFUL) | ((t->VTotal & 0xFFFFUL) << 16));
    DbyDpWrite32(lnk, DBY_DP_START_HOR_VER, (hStart & 0xFFFFUL) | ((vStart & 0xFFFFUL) << 16));
    DbyDpWrite32(lnk, DBY_DP_HSYNC_VSYNC_POL, pol);
    DbyDpWrite32(lnk, DBY_DP_ACTIVE_HOR_VER, (t->Width & 0xFFFFUL) | ((t->Height & 0xFFFFUL) << 16));
    DbyDpWrite32(lnk, DBY_DP_MISC1_MISC0, 0x00000021UL); /* 8bpc RGB, synchronous clock */
    DbyDpWrite32(lnk, DBY_DP_MAINLINK_CTRL, 0x00000001UL);
    KeMemoryBarrier();
}

/* ============================================================================
 * 0x0550: SM8250 QMP v4 Combo PHY, DPU6 INTF_0/CTL_2/VIG_2 & DP Audio
 * ========================================================================== */
static VOID DbyDpPhyConfigure(UCHAR lanes, ULONG orientation)
{
    volatile UCHAR *phy;
    ULONG modeVal;
    if (g_DbyDp.QmpBase == NULL || !DbyDpEnsureAuxClocks()) {
        return;
    }
    phy = g_DbyDp.QmpBase + DBY_QMP_V4_DP_PHY;
    /* Power up DP PHY PLL + lanes (lanes==4: 0x7D, lanes<=2: 0x65) */
    DbyDpWrite32(phy, DBY_QMP_DP_PHY_PD_CTL, (lanes >= 4U) ? 0x0000007DUL : 0x00000065UL);
    modeVal = (lanes >= 4U) ? 0x000000FCUL : 0x0000005CUL;
    if (orientation != 0UL) {
        modeVal |= 0x00000002UL; /* Type-C flipped orientation */
    }
    DbyDpWrite32(phy, DBY_QMP_DP_PHY_MODE, modeVal);
    DbyDpWrite32(phy, DBY_QMP_DP_PHY_CFG, 0x00000001UL);
    DbyDpWrite32(phy, DBY_QMP_DP_PHY_CFG_1, 0x0000000FUL);
    KeMemoryBarrier();
}

static VOID DbyDpPhyPowerOff(VOID)
{
    if (g_DbyDp.QmpBase == NULL || !DbyDpEnsureAuxClocks()) {
        return;
    }
    DbyDpWrite32(g_DbyDp.QmpBase + DBY_QMP_V4_DP_PHY, DBY_QMP_DP_PHY_PD_CTL, 0x00000002UL);
    KeMemoryBarrier();
}

static BOOLEAN DbyDpIsMdpClockLive(VOID)
{
    if (g_DbyDp.DispCc == NULL) {
        return FALSE;
    }
    return ((DbyDpRead32(g_DbyDp.DispCc, DBY_DISPCC_MDSS_MDP_CBCR) & DBY_DISPCC_CBCR_CLK_OFF) == 0UL);
}

static VOID DbyDpDpuEnable(const DBY_DP_TIMING *t, ULONG scanoutPa, ULONG pitch)
{
    ULONG hStart, hEnd, vStart, vEnd, pol;
    if (g_DbyDp.Intf0Base == NULL || g_DbyDp.Ctl2Base == NULL ||
        g_DbyDp.Vig2Base == NULL || !DbyDpIsMdpClockLive() || scanoutPa == 0UL) {
        return;
    }
    /* Configure VIG_2 source surface (ARGB8888, isolated from internal DSI VIG_0/1) */
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC_SIZE, (t->Height << 16) | t->Width);
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC_IMG_SIZE, (t->Height << 16) | t->Width);
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_OUT_SIZE, (t->Height << 16) | t->Width);
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC0_ADDR, scanoutPa);
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC_YSTRIDE0, pitch);
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC_FORMAT, 0x0002243Fu);

    /* Configure INTF_0 timing generator (isolated from internal DSI INTF_1/2) */
    hStart = t->HSyncWidth + t->HBackPorch;
    hEnd = hStart + t->Width - 1UL;
    vStart = (t->VSyncWidth + t->VBackPorch) * t->HTotal;
    vEnd = ((t->VSyncWidth + t->VBackPorch + t->Height) * t->HTotal) - 1UL;
    pol = 0UL;
    if (!t->HSyncPositive) pol |= (1UL << 0);
    if (!t->VSyncPositive) pol |= (1UL << 1);

    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_HSYNC_CTL, (t->HTotal << 16) | t->HSyncWidth);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_VSYNC_PER, t->VTotal * t->HTotal);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_VSYNC_PW, t->VSyncWidth * t->HTotal);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_DISP_HCTL, (hEnd << 16) | hStart);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_DISP_V_START, vStart);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_DISP_V_END, vEnd);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_POLARITY, pol);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_PANEL_FMT, 0x0000213Fu);
    DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_TIMING_EN, 1UL);

    /* Trigger CTL_2 flush for VIG_2 (bit 2) + LM_2 (bit 8) + INTF_0 (bit 31) */
    DbyDpWrite32(g_DbyDp.Ctl2Base, DBY_DPU_CTL_FLUSH, (1UL << 2) | (1UL << 8) | (1UL << 31));
    DbyDpWrite32(g_DbyDp.Ctl2Base, DBY_DPU_CTL_START, 1UL);
    KeMemoryBarrier();
    InterlockedExchange(&g_DbyDp.DpuActive, 1);
}

static VOID DbyDpDpuFlipPa(ULONG scanoutPa)
{
    if (InterlockedCompareExchange(&g_DbyDp.DpuActive, 0, 0) == 0 ||
        g_DbyDp.Vig2Base == NULL || g_DbyDp.Ctl2Base == NULL ||
        !DbyDpIsMdpClockLive() || scanoutPa == 0UL) {
        return;
    }
    DbyDpWrite32(g_DbyDp.Vig2Base, DBY_DPU_SSPP_SRC0_ADDR, scanoutPa);
    DbyDpWrite32(g_DbyDp.Ctl2Base, DBY_DPU_CTL_FLUSH, (1UL << 2));
    KeMemoryBarrier();
}

static VOID DbyDpDpuDisable(VOID)
{
    if (InterlockedExchange(&g_DbyDp.DpuActive, 0) == 0) {
        return;
    }
    if (g_DbyDp.Intf0Base != NULL && DbyDpIsMdpClockLive()) {
        DbyDpWrite32(g_DbyDp.Intf0Base, DBY_DPU_INTF_TIMING_EN, 0UL);
        KeMemoryBarrier();
    }
}

/* Parse CTA-861 extension block 1 Short Audio Descriptor (SAD) for LPCM capability */
static BOOLEAN DbyDpParseEdidAudioSad(const UCHAR *edid, ULONG edidLen, UCHAR *outCh, ULONG *outRateHz)
{
    const UCHAR *cta;
    ULONG dtdOfs, pos;
    if (edid == NULL || edidLen < 256UL) {
        return FALSE;
    }
    cta = &edid[128];
    if (cta[0] != 0x02U || cta[1] < 0x03U) {
        return FALSE;
    }
    dtdOfs = cta[2];
    if (dtdOfs < 4UL || dtdOfs > 127UL) {
        return FALSE;
    }
    pos = 4UL;
    while (pos < dtdOfs) {
        UCHAR hdr = cta[pos];
        UCHAR tag = (hdr >> 5) & 0x07U;
        UCHAR len = hdr & 0x1FU;
        pos++;
        if (pos + len > dtdOfs) {
            break;
        }
        if (tag == 1U && len >= 3U) {
            ULONG i;
            for (i = 0; i + 2UL < len; i += 3UL) {
                UCHAR fmt = (cta[pos + i] >> 3) & 0x0FU;
                if (fmt == 1U) { /* LPCM */
                    UCHAR ch = (cta[pos + i] & 0x07U) + 1U;
                    UCHAR rates = cta[pos + i + 1UL];
                    *outCh = (ch >= 2U && ch <= 8U) ? ch : 2U;
                    *outRateHz = ((rates & 0x04U) != 0U) ? 48000UL : 44100UL;
                    return TRUE;
                }
            }
        }
        pos += len;
    }
    /* Basic Audio bit (CTA byte 3 bit 6) implies 2ch 48 kHz LPCM */
    if ((cta[3] & 0x40U) != 0U) {
        *outCh = 2U;
        *outRateHz = 48000UL;
        return TRUE;
    }
    return FALSE;
}

static UCHAR DbyDpSdpParityByte(ULONG hdr24)
{
    /* Compute DP 1.4 8-bit ECC parity byte for 24-bit SDP header */
    UCHAR p = 0;
    ULONG i;
    for (i = 0; i < 24UL; i++) {
        if ((hdr24 & (1UL << i)) != 0UL) {
            p ^= (UCHAR)(i + 1UL);
        }
    }
    return p;
}

static VOID DbyDpConfigureAudio(UCHAR rate, UCHAR channels, ULONG sampleRateHz)
{
    volatile UCHAR *lnk;
    ULONG linkKhz, naud = 0x8000UL, maud;
    ULONG hdr0, pb0;
    if (!DbyDpEnsureAuxClocks()) {
        return;
    }
    lnk = g_DbyDp.DpBase + DBY_DP_LINK_BASE;
    linkKhz = DbyDpRateKhz(rate);
    if (linkKhz == 0UL) {
        return;
    }
    /* Maud = (512 * Fs * Naud) / (ls_clk_hz) */
    maud = (ULONG)(((ULONGLONG)512ULL * (ULONGLONG)sampleRateHz * (ULONGLONG)naud) /
                   ((ULONGLONG)linkKhz * 1000ULL));
    DbyDpWrite32(lnk, DBY_DP_AUDIO_MAUD, maud);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_NAUD, naud);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_TIMING_GEN, 0x00000001UL);

    /* CTA-861 Audio InfoFrame SDP (HB0=0x00, HB1=0x84, HB2=0x1B, HB3=0x48) */
    hdr0 = 0x00841B48UL;
    pb0 = ((ULONG)(channels > 0U ? (channels - 1U) : 1U) & 0x07UL) |
          ((ULONG)DbyDpSdpParityByte(hdr0) << 24);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_INFOFRAME_0, hdr0);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_INFOFRAME_1, pb0);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_INFOFRAME_2, 0x00000000UL);

    /* Enable Audio Timestamp + Audio Stream + Audio InfoFrame SDPs */
    DbyDpWrite32(lnk, DBY_DP_SDP_CFG, 0x00000007UL);
    DbyDpWrite32(lnk, DBY_DP_SDP_CFG2, 0x00000001UL);
    DbyDpWrite32(lnk, DBY_DP_AUDIO_CFG, 0x00000001UL);
    KeMemoryBarrier();
    InterlockedExchange(&g_DbyDp.AudioActive, 1);
}

static VOID DbyDpDisableAudio(VOID)
{
    if (InterlockedExchange(&g_DbyDp.AudioActive, 0) == 0) {
        return;
    }
    if (DbyDpEnsureAuxClocks()) {
        volatile UCHAR *lnk = g_DbyDp.DpBase + DBY_DP_LINK_BASE;
        DbyDpWrite32(lnk, DBY_DP_AUDIO_CFG, 0x00000000UL);
        DbyDpWrite32(lnk, DBY_DP_SDP_CFG, 0x00000000UL);
        KeMemoryBarrier();
    }
}

/* ============================================================================
 * HPD Detection & Alt-Mode IPC Receiver
 * ========================================================================== */
static BOOLEAN DbyDpProbeHardwareHpd(VOID)
{
    ULONG st2, hpdState;
    if (InterlockedCompareExchange(&g_DbyDp.IpcHpdState, 0, 0) != 0) {
        return TRUE;
    }
    if (!DbyDpEnsureAuxClocks()) {
        return FALSE;
    }
    st2 = DbyDpRead32(g_DbyDp.DpBase + DBY_DP_AUX_BASE, DBY_DP_AUX_HPD_INT_STATUS);
    hpdState = (st2 >> 29) & 0x07UL;
    /* State 3 = CONNECTED (mainline dp_catalog.c HPD_STATE_CONNECTED) */
    return (hpdState == 3UL);
}

static VOID DbyDpHandleConnectTransition(BOOLEAN nowConnected)
{
    KIRQL irql;
    BOOLEAN prev = (InterlockedCompareExchange(&g_DbyDp.Connected, 0, 0) != 0);
    if (nowConnected == prev) {
        return;
    }

    if (nowConnected) {
        UCHAR edidBuf[256];
        ULONG edidLen = 0;
        UCHAR dpcd[16];
        DBY_DP_TIMING pref;
        DBY_DP_LINK_CAPS caps;
        BOOLEAN edidOk = FALSE;
        BOOLEAN dpcdOk = FALSE;

        DbyDpSetDefaultTiming(&pref);
        RtlZeroMemory(&caps, sizeof(caps));
        caps.DpcdRev = 0x12U;
        caps.MaxLinkRate = DBY_DP_RATE_HBR2;
        caps.MaxLaneCount = 4U;
        caps.EnhancedFraming = 1U;

        if (DbyDpEnsureAuxClocks()) {
            if (NT_SUCCESS(DbyDpAuxReadDpcd(0x0000UL, dpcd, 16U))) {
                dpcdOk = DbyDpParseDpcd(dpcd, &caps);
            }
            if (DbyDpReadEdidOverAux(edidBuf, &edidLen)) {
                edidOk = TRUE;
                (VOID)DbyDpParsePreferredDtd(edidBuf, &pref);
            }
        }

        KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
        if (edidOk) {
            UCHAR audCh = 2U;
            ULONG audRate = 48000UL;
            RtlCopyMemory(g_DbyDp.Edid, edidBuf, edidLen);
            g_DbyDp.EdidLen = edidLen;
            g_DbyDp.EdidValid = TRUE;
            g_DbyDp.EdidHasAudio = DbyDpParseEdidAudioSad(edidBuf, edidLen, &audCh, &audRate);
            g_DbyDp.AudioChannels = audCh;
            g_DbyDp.AudioSampleRateHz = audRate;
        } else {
            g_DbyDp.EdidLen = 0;
            g_DbyDp.EdidValid = FALSE;
            g_DbyDp.EdidHasAudio = FALSE;
        }
        g_DbyDp.Preferred = pref;
        if (dpcdOk) {
            g_DbyDp.LinkCaps = caps;
        }
        g_DbyDp.SupportedModeCount = DbyDpBuildSupportedModes(
            edidOk ? edidBuf : NULL, edidOk ? edidLen : 0UL,
            &g_DbyDp.LinkCaps, g_DbyDp.SupportedModes);
        if (g_DbyDp.SupportedModeCount > 0UL && !edidOk) {
            g_DbyDp.Preferred = g_DbyDp.SupportedModes[0];
        }
        KeReleaseSpinLock(&g_DbyDp.StateLock, irql);

        InterlockedExchange(&g_DbyDp.Connected, 1);
        InterlockedIncrement(&g_DbyDp.HpdConnectCount);
    } else {
        DbyDpDisableStream();
        InterlockedExchange(&g_DbyDp.Connected, 0);
        InterlockedExchange(&g_DbyDp.LinkTrained, 0);
        InterlockedIncrement(&g_DbyDp.HpdDisconnectCount);
    }

    if (g_DbyDp.HpdCallback != NULL) {
        g_DbyDp.HpdCallback(g_DbyDp.HpdContext, nowConnected);
    }
}

static VOID DbyDpAltModeIpcCallback(PVOID Context, PVOID Arg1, PVOID Arg2)
{
    ULONG packed = (ULONG)(ULONG_PTR)Arg1;
    UCHAR magic = (UCHAR)((packed >> 24) & 0xFFUL);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg2);

    if (magic != DBY_DP_ALTMODE_MAGIC) {
        return;
    }
    g_DbyDp.IpcOrientation = (packed >> 4) & 0x03UL;
    g_DbyDp.IpcPinAssign   = (packed >> 10) & 0x3FUL;
    InterlockedExchange(&g_DbyDp.IpcHpdState, ((packed >> 16) & 1UL) ? 1 : 0);
    if (g_DbyDp.Initialized) {
        KeSetEvent(&g_DbyDp.PollWake, IO_NO_INCREMENT, FALSE);
    }
}

static VOID DbyDpCheckLinkAndRetrain(ULONG pollTick)
{
    volatile UCHAR *aux;
    ULONG hpdInt;
    BOOLEAN irqHpd;
    UCHAR linkSt[6];
    DBY_DP_LINK_CAPS caps;
    DBY_DP_TIMING timing;
    UCHAR rate, lanes;
    KIRQL irql;

    if (InterlockedCompareExchange(&g_DbyDp.Connected, 0, 0) == 0 ||
        InterlockedCompareExchange(&g_DbyDp.StreamActive, 0, 0) == 0) {
        return;
    }
    if (!DbyDpEnsureAuxClocks()) {
        return;
    }
    aux = g_DbyDp.DpBase + DBY_DP_AUX_BASE;
    hpdInt = DbyDpRead32(aux, DBY_DP_AUX_HPD_INT_STATUS);
    irqHpd = ((hpdInt & 0x02UL) != 0UL);
    if (irqHpd) {
        DbyDpWrite32(aux, DBY_DP_AUX_HPD_INT_ACK, 0x02UL);
    }
    if (!irqHpd && (pollTick & 3UL) != 0UL) {
        return;
    }

    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    caps = g_DbyDp.LinkCaps;
    timing = g_DbyDp.ActiveTiming;
    rate = g_DbyDp.ActiveRate;
    lanes = g_DbyDp.ActiveLanes;
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);

    if (lanes == 0U || lanes > 4U || rate == 0U) {
        return;
    }
    RtlZeroMemory(linkSt, sizeof(linkSt));
    if (!NT_SUCCESS(DbyDpAuxReadDpcd(DBY_DPCD_LANE0_1_STATUS, linkSt, 6U))) {
        return;
    }
    if (DbyDpCheckEqDone(linkSt, lanes)) {
        return;
    }

    /* 0x0554: Link lost (CR/EQ/Interlane align dropped) or IRQ_HPD retrain request. */
    InterlockedIncrement(&g_DbyDp.LinkRetrainCount);
    DbyDpPhyConfigure(lanes, g_DbyDp.IpcOrientation);
    DbyDpConfigureDispCcClocks(&timing, rate);
    if (NT_SUCCESS(DbyDpTrainLink(&caps, rate, lanes))) {
        DbyDpProgramTimingMsa(&timing, rate, lanes);
        if (g_DbyDp.ScanoutVa != NULL && g_DbyDp.ScanoutPa.LowPart != 0UL) {
            DbyDpDpuEnable(&timing, g_DbyDp.ScanoutPa.LowPart, g_DbyDp.ScanoutPitch);
        }
        if (g_DbyDp.EdidHasAudio) {
            DbyDpConfigureAudio(rate, g_DbyDp.AudioChannels, g_DbyDp.AudioSampleRateHz);
        }
    }
}

static VOID DbyDpPollThread(PVOID Context)
{
    LARGE_INTEGER wait;
    ULONG pollTick = 0UL;
    UNREFERENCED_PARAMETER(Context);

    wait.QuadPart = -5000000LL; /* 500 ms */
    while (InterlockedCompareExchange(&g_DbyDp.StopRequested, 0, 0) == 0) {
        BOOLEAN hpd = DbyDpProbeHardwareHpd();
        DbyDpHandleConnectTransition(hpd);
        if (hpd) {
            DbyDpCheckLinkAndRetrain(pollTick);
        }
        pollTick++;
        KeWaitForSingleObject(&g_DbyDp.PollWake, Executive, KernelMode, FALSE, &wait);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ============================================================================
 * Public API
 * ========================================================================== */
NTSTATUS DbyDpStart(PVOID CallbackContext, PFN_DBY_DP_HPD_CALLBACK HpdCallback)
{
    PHYSICAL_ADDRESS pa;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING uCb1, uCb2;
    HANDLE hThread = NULL;
    NTSTATUS st;

    if (g_DbyDp.Initialized) {
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(&g_DbyDp, sizeof(g_DbyDp));
    KeInitializeSpinLock(&g_DbyDp.StateLock);
    KeInitializeEvent(&g_DbyDp.PollWake, SynchronizationEvent, FALSE);
    DbyDpSetDefaultTiming(&g_DbyDp.Preferred);
    g_DbyDp.ActiveTiming = g_DbyDp.Preferred;
    g_DbyDp.SupportedModes[0] = g_DbyDp.Preferred;
    g_DbyDp.SupportedModeCount = 1UL;
    g_DbyDp.LinkCaps.DpcdRev = 0x12U;
    g_DbyDp.LinkCaps.MaxLinkRate = DBY_DP_RATE_HBR2;
    g_DbyDp.LinkCaps.MaxLaneCount = 4U;
    g_DbyDp.LinkCaps.EnhancedFraming = 1U;

    g_DbyDp.HpdContext = CallbackContext;
    g_DbyDp.HpdCallback = HpdCallback;

    pa.QuadPart = (LONGLONG)DBY_DISP_CC_PA;
    g_DbyDp.DispCc = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_DISP_CC_SIZE,
                                                      PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_DP_PA;
    g_DbyDp.DpBase = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_DP_SIZE,
                                                      PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_QMP_COMBO_PA;
    g_DbyDp.QmpBase = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_QMP_COMBO_SIZE,
                                                       PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_DPU_INTF0_PA;
    g_DbyDp.Intf0Base = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_DPU_INTF0_SIZE,
                                                         PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_DPU_CTL2_PA;
    g_DbyDp.Ctl2Base = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_DPU_CTL2_SIZE,
                                                        PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_DPU_VIG2_PA;
    g_DbyDp.Vig2Base = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_DPU_VIG2_SIZE,
                                                        PAGE_READWRITE | PAGE_NOCACHE);

    /* Register Alt-Mode IPC callbacks (\Callback\DbyDpAltMode & \Callback\WinShengDpAltMode) */
    RtlInitUnicodeString(&uCb1, L"\\Callback\\DbyDpAltMode");
    InitializeObjectAttributes(&oa, &uCb1, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&g_DbyDp.IpcCb1, &oa, TRUE, TRUE)) && g_DbyDp.IpcCb1 != NULL) {
        g_DbyDp.IpcReg1 = ExRegisterCallback(g_DbyDp.IpcCb1, DbyDpAltModeIpcCallback, NULL);
    }
    RtlInitUnicodeString(&uCb2, L"\\Callback\\WinShengDpAltMode");
    InitializeObjectAttributes(&oa, &uCb2, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&g_DbyDp.IpcCb2, &oa, TRUE, TRUE)) && g_DbyDp.IpcCb2 != NULL) {
        g_DbyDp.IpcReg2 = ExRegisterCallback(g_DbyDp.IpcCb2, DbyDpAltModeIpcCallback, NULL);
    }

    g_DbyDp.Initialized = TRUE;

    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, DbyDpPollThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(hThread, SYNCHRONIZE, *PsThreadType, KernelMode,
                                  &g_DbyDp.PollThread, NULL);
        ZwClose(hThread);
    }
    return STATUS_SUCCESS;
}

VOID DbyDpStop(VOID)
{
    if (!g_DbyDp.Initialized) {
        return;
    }
    InterlockedExchange(&g_DbyDp.StopRequested, 1);
    KeSetEvent(&g_DbyDp.PollWake, IO_NO_INCREMENT, FALSE);
    if (g_DbyDp.PollThread != NULL) {
        KeWaitForSingleObject(g_DbyDp.PollThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_DbyDp.PollThread);
        g_DbyDp.PollThread = NULL;
    }
    DbyDpDisableStream();

    if (g_DbyDp.IpcReg1 != NULL) { ExUnregisterCallback(g_DbyDp.IpcReg1); g_DbyDp.IpcReg1 = NULL; }
    if (g_DbyDp.IpcReg2 != NULL) { ExUnregisterCallback(g_DbyDp.IpcReg2); g_DbyDp.IpcReg2 = NULL; }
    if (g_DbyDp.IpcCb1 != NULL)  { ObDereferenceObject(g_DbyDp.IpcCb1);   g_DbyDp.IpcCb1 = NULL; }
    if (g_DbyDp.IpcCb2 != NULL)  { ObDereferenceObject(g_DbyDp.IpcCb2);   g_DbyDp.IpcCb2 = NULL; }

    if (g_DbyDp.ScanoutVa != NULL) {
        MmFreeContiguousMemory(g_DbyDp.ScanoutVa);
        g_DbyDp.ScanoutVa = NULL;
        g_DbyDp.ScanoutSize = 0;
    }

    if (g_DbyDp.Vig2Base != NULL)  { MmUnmapIoSpace((PVOID)g_DbyDp.Vig2Base, DBY_DPU_VIG2_SIZE); g_DbyDp.Vig2Base = NULL; }
    if (g_DbyDp.Ctl2Base != NULL)  { MmUnmapIoSpace((PVOID)g_DbyDp.Ctl2Base, DBY_DPU_CTL2_SIZE); g_DbyDp.Ctl2Base = NULL; }
    if (g_DbyDp.Intf0Base != NULL) { MmUnmapIoSpace((PVOID)g_DbyDp.Intf0Base, DBY_DPU_INTF0_SIZE); g_DbyDp.Intf0Base = NULL; }
    if (g_DbyDp.QmpBase != NULL)   { MmUnmapIoSpace((PVOID)g_DbyDp.QmpBase, DBY_QMP_COMBO_SIZE); g_DbyDp.QmpBase = NULL; }
    if (g_DbyDp.DpBase != NULL)    { MmUnmapIoSpace((PVOID)g_DbyDp.DpBase, DBY_DP_SIZE); g_DbyDp.DpBase = NULL; }
    if (g_DbyDp.DispCc != NULL)    { MmUnmapIoSpace((PVOID)g_DbyDp.DispCc, DBY_DISP_CC_SIZE); g_DbyDp.DispCc = NULL; }

    DbyBltPoolStop();
    g_DbyDp.Initialized = FALSE;
}

BOOLEAN DbyDpIsConnected(VOID)
{
    return (g_DbyDp.Initialized && InterlockedCompareExchange(&g_DbyDp.Connected, 0, 0) != 0);
}

BOOLEAN DbyDpIsStreamActive(VOID)
{
    return (g_DbyDp.Initialized && InterlockedCompareExchange(&g_DbyDp.StreamActive, 0, 0) != 0);
}

BOOLEAN DbyDpGetEdid(UCHAR *OutEdid, ULONG MaxBytes, ULONG *OutBytes)
{
    KIRQL irql;
    BOOLEAN ok = FALSE;
    if (OutBytes != NULL) {
        *OutBytes = 0;
    }
    if (!g_DbyDp.Initialized || OutEdid == NULL || MaxBytes < 128UL) {
        return FALSE;
    }
    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    if (g_DbyDp.EdidValid && g_DbyDp.EdidLen >= 128UL) {
        ULONG copyLen = (g_DbyDp.EdidLen <= MaxBytes) ? g_DbyDp.EdidLen : MaxBytes;
        RtlCopyMemory(OutEdid, g_DbyDp.Edid, copyLen);
        if (OutBytes != NULL) {
            *OutBytes = copyLen;
        }
        ok = TRUE;
    }
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);
    return ok;
}

VOID DbyDpGetPreferredMode(DBY_DP_TIMING *OutTiming)
{
    KIRQL irql;
    if (OutTiming == NULL) {
        return;
    }
    if (!g_DbyDp.Initialized) {
        DbyDpSetDefaultTiming(OutTiming);
        return;
    }
    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    *OutTiming = g_DbyDp.Preferred;
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);
}

ULONG DbyDpGetSupportedModes(DBY_DP_TIMING *OutModes, ULONG MaxModes)
{
    KIRQL irql;
    ULONG n = 0;
    if (OutModes == NULL || MaxModes == 0UL) {
        return 0UL;
    }
    if (!g_DbyDp.Initialized) {
        DbyDpSetDefaultTiming(&OutModes[0]);
        return 1UL;
    }
    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    n = g_DbyDp.SupportedModeCount;
    if (n > MaxModes) {
        n = MaxModes;
    }
    if (n > 0UL) {
        RtlCopyMemory(OutModes, g_DbyDp.SupportedModes, (SIZE_T)n * sizeof(DBY_DP_TIMING));
    }
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);
    if (n == 0UL) {
        DbyDpSetDefaultTiming(&OutModes[0]);
        n = 1UL;
    }
    return n;
}

BOOLEAN DbyDpTimingFitsLink(const DBY_DP_TIMING *Timing)
{
    KIRQL irql;
    DBY_DP_LINK_CAPS caps;
    UCHAR r, l;
    if (Timing == NULL || !g_DbyDp.Initialized) {
        return FALSE;
    }
    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    caps = g_DbyDp.LinkCaps;
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);
    return DbyDpSelectLinkConfig(&caps, Timing, &r, &l);
}

NTSTATUS DbyDpEnableStream(ULONG Width, ULONG Height, ULONG RefreshHz)
{
    KIRQL irql;
    DBY_DP_TIMING t;
    DBY_DP_LINK_CAPS caps;
    UCHAR rate = DBY_DP_RATE_HBR, lanes = 2U;
    ULONG needPitch, needSize, mi;
    BOOLEAN matched = FALSE;

    if (!g_DbyDp.Initialized) {
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    t = g_DbyDp.Preferred;
    caps = g_DbyDp.LinkCaps;
    if (Width >= 640UL && Height >= 480UL) {
        for (mi = 0; mi < g_DbyDp.SupportedModeCount; mi++) {
            const DBY_DP_TIMING *sm = &g_DbyDp.SupportedModes[mi];
            if (sm->Width == Width && sm->Height == Height &&
                (RefreshHz == 0UL || sm->RefreshHz == RefreshHz)) {
                t = *sm;
                matched = TRUE;
                break;
            }
        }
    }
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);

    if (!matched && Width >= 640UL && Height >= 480UL && (Width != t.Width || Height != t.Height)) {
        t.Width = Width;
        t.Height = Height;
        t.HTotal = Width + 160UL;
        t.VTotal = Height + 45UL;
        t.HSyncWidth = 32UL;
        t.VSyncWidth = 5UL;
        t.HBackPorch = 80UL;
        t.VBackPorch = 24UL;
        t.RefreshHz = (RefreshHz >= 24UL && RefreshHz <= 144UL) ? RefreshHz : 60UL;
        t.PixelClkKhz = (ULONG)(((ULONGLONG)t.HTotal * t.VTotal * t.RefreshHz) / 1000ULL);
    }

    /* Lazy-allocate contiguous scanout buffer for Source 1 */
    needPitch = ((t.Width * 4UL) + 255UL) & ~255UL;
    needSize = needPitch * t.Height;
    if (needSize > g_DbyDp.ScanoutSize && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        PHYSICAL_ADDRESS highPa;
        PUCHAR newBuf;
        highPa.QuadPart = 0xFFFFFFFFULL;
        newBuf = (PUCHAR)MmAllocateContiguousMemory(needSize, highPa);
        if (newBuf != NULL) {
            RtlZeroMemory(newBuf, needSize);
            if (g_DbyDp.ScanoutVa != NULL) {
                MmFreeContiguousMemory(g_DbyDp.ScanoutVa);
            }
            g_DbyDp.ScanoutVa = newBuf;
            g_DbyDp.ScanoutPa = MmGetPhysicalAddress(newBuf);
            g_DbyDp.ScanoutSize = needSize;
        }
    }
    g_DbyDp.ScanoutPitch = needPitch;
    g_DbyDp.ScanoutWidth = t.Width;
    g_DbyDp.ScanoutHeight = t.Height;

    if (DbyDpEnsureAuxClocks()) {
        if (!DbyDpSelectLinkConfig(&caps, &t, &rate, &lanes)) {
            rate = caps.MaxLinkRate;
            lanes = caps.MaxLaneCount;
        }
        DbyDpPhyConfigure(lanes, g_DbyDp.IpcOrientation);
        DbyDpConfigureDispCcClocks(&t, rate);
        if (NT_SUCCESS(DbyDpTrainLink(&caps, rate, lanes))) {
            DbyDpProgramTimingMsa(&t, rate, lanes);
            if (g_DbyDp.ScanoutVa != NULL && g_DbyDp.ScanoutPa.LowPart != 0UL) {
                DbyDpDpuEnable(&t, g_DbyDp.ScanoutPa.LowPart, g_DbyDp.ScanoutPitch);
            }
            if (g_DbyDp.EdidHasAudio) {
                DbyDpConfigureAudio(rate, g_DbyDp.AudioChannels, g_DbyDp.AudioSampleRateHz);
            }
        }
    }

    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    g_DbyDp.ActiveTiming = t;
    g_DbyDp.ActiveRate = rate;
    g_DbyDp.ActiveLanes = lanes;
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);

    InterlockedExchange(&g_DbyDp.StreamActive, 1);
    return STATUS_SUCCESS;
}

VOID DbyDpDisableStream(VOID)
{
    if (!g_DbyDp.Initialized) {
        return;
    }
    InterlockedExchange(&g_DbyDp.StreamActive, 0);
    DbyDpDisableAudio();
    DbyDpDpuDisable();
    if (DbyDpEnsureAuxClocks()) {
        volatile UCHAR *lnk = g_DbyDp.DpBase + DBY_DP_LINK_BASE;
        DbyDpWrite32(lnk, DBY_DP_MAINLINK_CTRL, 0x00000000UL);
        DbyDpWrite32(lnk, DBY_DP_STATE_CTRL, 0x00000000UL);
        KeMemoryBarrier();
    }
    DbyDpPhyPowerOff();
}

/* 0x0552: Active timing query, staging clear (vis=0 anti-ghost), and INTF_0 scanline query. */
VOID DbyDpGetActiveTiming(DBY_DP_TIMING *OutTiming)
{
    KIRQL irql;
    if (OutTiming == NULL) {
        return;
    }
    RtlZeroMemory(OutTiming, sizeof(*OutTiming));
    if (!g_DbyDp.Initialized) {
        return;
    }
    KeAcquireSpinLock(&g_DbyDp.StateLock, &irql);
    *OutTiming = (g_DbyDp.ActiveTiming.Width >= 640UL && g_DbyDp.ActiveTiming.Height >= 480UL)
        ? g_DbyDp.ActiveTiming : g_DbyDp.Preferred;
    KeReleaseSpinLock(&g_DbyDp.StateLock, irql);
}

VOID DbyDpClearStaging(VOID)
{
    if (!g_DbyDp.Initialized || g_DbyDp.ScanoutVa == NULL || g_DbyDp.ScanoutSize == 0UL) {
        return;
    }
    RtlZeroMemory(g_DbyDp.ScanoutVa, g_DbyDp.ScanoutSize);
    KeMemoryBarrier();
    if (InterlockedCompareExchange(&g_DbyDp.StreamActive, 0, 0) != 0 &&
        g_DbyDp.ScanoutPa.LowPart != 0UL) {
        DbyDpDpuFlipPa(g_DbyDp.ScanoutPa.LowPart);
    }
}

BOOLEAN DbyDpGetScanLine(ULONG *OutLine, BOOLEAN *OutInVblank)
{
    ULONG h = 1080UL;
    ULONG hz = 60UL;
    if (OutLine == NULL || OutInVblank == NULL) {
        return FALSE;
    }
    if (!g_DbyDp.Initialized) {
        *OutLine = 0UL;
        *OutInVblank = FALSE;
        return FALSE;
    }
    if (g_DbyDp.ActiveTiming.Height >= 480UL) {
        h = g_DbyDp.ActiveTiming.Height;
    }
    if (g_DbyDp.ActiveTiming.RefreshHz >= 24UL && g_DbyDp.ActiveTiming.RefreshHz <= 240UL) {
        hz = g_DbyDp.ActiveTiming.RefreshHz;
    }
    if (InterlockedCompareExchange(&g_DbyDp.DpuActive, 0, 0) != 0 &&
        g_DbyDp.Intf0Base != NULL && DbyDpEnsureAuxClocks()) {
        ULONG ln = DbyDpRead32(g_DbyDp.Intf0Base, 0x00B0UL);
        *OutInVblank = (ln >= h) ? TRUE : FALSE;
        *OutLine = (ln < h) ? ln : (h - 1UL);
        return TRUE;
    }
    {
        ULONG64 frame = 10000000ULL / (ULONG64)hz;
        ULONG64 t = KeQueryInterruptTime() % frame;
        *OutInVblank = FALSE;
        *OutLine = (ULONG)((t * (ULONG64)h) / frame);
    }
    return TRUE;
}

VOID DbyDpPresentCpu(const UCHAR *Src, ULONG SrcPitch, ULONG SrcWidth, ULONG SrcHeight)
{
    DbyDpPresentCpuScaled(Src, SrcPitch, SrcWidth, SrcHeight, FALSE);
}

VOID DbyDpPresentCpuScaled(const UCHAR *Src, ULONG SrcPitch, ULONG SrcWidth, ULONG SrcHeight, BOOLEAN SwapRb)
{
    ULONG dstW, dstH;
    if (!g_DbyDp.Initialized || g_DbyDp.ScanoutVa == NULL || Src == NULL || SrcPitch == 0UL ||
        SrcWidth == 0UL || SrcHeight == 0UL) {
        return;
    }
    dstW = g_DbyDp.ScanoutWidth;
    dstH = g_DbyDp.ScanoutHeight;
    if (dstW == 0UL || dstH == 0UL) {
        return;
    }
    if (SrcWidth == dstW && SrcHeight == dstH) {
        DbyBltRectCopy(g_DbyDp.ScanoutVa, g_DbyDp.ScanoutPitch, Src, SrcPitch,
                       dstW, dstH, SwapRb, FALSE, NULL);
    } else {
        /* 0x0551: Aspect-fit scaling for Clone Mode (e.g., 1600x2560 -> 1920x1080) */
        ULONG fitW = dstW, fitH = dstH, offX, offY, dy, dx;
        ULONGLONG lhs = (ULONGLONG)SrcWidth * (ULONGLONG)dstH;
        ULONGLONG rhs = (ULONGLONG)SrcHeight * (ULONGLONG)dstW;
        if (lhs > rhs) {
            fitH = (ULONG)((rhs + (ULONGLONG)SrcWidth / 2ULL) / (ULONGLONG)SrcWidth);
            if (fitH < 2UL) fitH = 2UL;
            if (fitH > dstH) fitH = dstH;
        } else if (rhs > lhs) {
            fitW = (ULONG)((lhs + (ULONGLONG)SrcHeight / 2ULL) / (ULONGLONG)SrcHeight);
            if (fitW < 2UL) fitW = 2UL;
            if (fitW > dstW) fitW = dstW;
        }
        offX = (dstW - fitW) / 2UL;
        offY = (dstH - fitH) / 2UL;
        for (dy = 0UL; dy < dstH; dy++) {
            ULONG *dstRow = (ULONG *)(g_DbyDp.ScanoutVa + (SIZE_T)dy * g_DbyDp.ScanoutPitch);
            if (dy < offY || dy >= offY + fitH) {
                RtlZeroMemory(dstRow, (SIZE_T)dstW * 4UL);
            } else {
                ULONG sy = (ULONG)(((ULONGLONG)(dy - offY) * (ULONGLONG)SrcHeight) / (ULONGLONG)fitH);
                const ULONG *srcRow = (const ULONG *)(Src + (SIZE_T)sy * SrcPitch);
                if (offX > 0UL) {
                    RtlZeroMemory(dstRow, (SIZE_T)offX * 4UL);
                }
                for (dx = 0UL; dx < fitW; dx++) {
                    ULONG sx = (ULONG)(((ULONGLONG)dx * (ULONGLONG)SrcWidth) / (ULONGLONG)fitW);
                    ULONG px = srcRow[sx];
                    if (SwapRb) {
                        px = (px & 0xFF00FF00UL) | ((px & 0x00FF0000UL) >> 16) | ((px & 0x000000FFUL) << 16);
                    }
                    dstRow[offX + dx] = px;
                }
                if (offX + fitW < dstW) {
                    RtlZeroMemory(dstRow + offX + fitW, (SIZE_T)(dstW - (offX + fitW)) * 4UL);
                }
            }
        }
    }
    KeMemoryBarrier();
    if (g_DbyDp.ScanoutPa.LowPart != 0UL) {
        DbyDpDpuFlipPa(g_DbyDp.ScanoutPa.LowPart);
    }
    InterlockedIncrement(&g_DbyDp.PresentCount);
}

ULONG DbyDpGetDebugSummary(CHAR *Buf, ULONG BufSize)
{
    NTSTATUS st;
    SIZE_T len = 0;
    if (Buf == NULL || BufSize < 32UL) {
        return 0UL;
    }
    st = RtlStringCbPrintfA(
        Buf, BufSize,
        "dp[init=%d clk=%d conn=%d strm=%d trn=%d dpu=%d aud=%d %lux%lu@%lu r=0x%x l=%u hpd=%ld/%ld aux=%ld/%ld pres=%ld]",
        g_DbyDp.Initialized ? 1 : 0,
        (int)InterlockedCompareExchange(&g_DbyDp.HwClocksLive, 0, 0),
        (int)InterlockedCompareExchange(&g_DbyDp.Connected, 0, 0),
        (int)InterlockedCompareExchange(&g_DbyDp.StreamActive, 0, 0),
        (int)InterlockedCompareExchange(&g_DbyDp.LinkTrained, 0, 0),
        (int)InterlockedCompareExchange(&g_DbyDp.DpuActive, 0, 0),
        (int)InterlockedCompareExchange(&g_DbyDp.AudioActive, 0, 0),
        g_DbyDp.ActiveTiming.Width,
        g_DbyDp.ActiveTiming.Height,
        g_DbyDp.ActiveTiming.RefreshHz,
        (unsigned)g_DbyDp.ActiveRate,
        (unsigned)g_DbyDp.ActiveLanes,
        (long)g_DbyDp.HpdConnectCount,
        (long)g_DbyDp.HpdDisconnectCount,
        (long)g_DbyDp.AuxTxCount,
        (long)g_DbyDp.AuxErrCount,
        (long)g_DbyDp.PresentCount);
    if (!NT_SUCCESS(st)) {
        return 0UL;
    }
    (VOID)RtlStringCbLengthA(Buf, BufSize, &len);
    return (ULONG)len;
}
