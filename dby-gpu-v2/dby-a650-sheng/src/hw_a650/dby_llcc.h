// SM8250 (Kona) Last Level Cache Controller (LLCC v2.0, 3 MB) activation
// Aligned with Linux mainline:
//   - drivers/soc/qcom/llcc-qcom.c (sm8250_data, llcc_v1_reg_offset, llcc_update_act_ctrl)
//   - drivers/gpu/drm/msm/adreno/a6xx_gpu.c (a6xx_llc_activate for A650 family)
//   - arch/arm64/boot/dts/vendor/qcom/kona.dtsi (cache-controller@9200000, bcast@9600000)
//
// XPU-safe: on SM8250 (need_llcc_cfg = false), XBL/TZ programs the SCT ATTR0/ATTR1
// table in Secure World and XPU-protects 0x21000..0x21FFF (RAZ from HLOS).
// HLOS only activates GPU (slice 9) & GPUHTW (slice 11) via LLCC_TRP_ACT_CTRLn.
#ifndef DBY_LLCC_H
#define DBY_LLCC_H

#include <ntddk.h>
#include "gmu_boot.h"

#define DBY_PA_LLCC0                    0x09200000ULL
#define DBY_PA_LLCC_BCAST               0x09600000ULL
#define DBY_SZ_LLCC_MMIO                0x00040000UL

// SM8250 LLCC v2.0 register offsets (llcc_v1_reg_offset in llcc-qcom.c)
#define DBY_LLCC_COMMON_HW_INFO         0x00030000u
#define DBY_LLCC_COMMON_STATUS0         0x0003000Cu
#define DBY_LLCC_LB_CNT_SHIFT           28u
#define DBY_LLCC_LB_CNT_MASK            0xFu

#define DBY_LLCC_TRP_ACT_CTRLn(n)       ((ULONG)(n) * 0x1000u)
#define DBY_LLCC_TRP_STATUSn(n)         (0x0004u + (ULONG)(n) * 0x1000u)

// Activation control & status bits
#define DBY_LLCC_ACT_CTRL_ACT_TRIG      (1u << 0)
#define DBY_LLCC_ACT_CTRL_OPCODE_ACT    (1u << 1)
#define DBY_LLCC_STATUS_ACTIVE          (1u << 0)
#define DBY_LLCC_STATUS_DEACTIVATE      (1u << 1)

// SM8250 GPU LLCC slice IDs (sm8250_data[] in llcc-qcom.c)
#define SM8250_LLCC_SLICE_GPU           9u
#define SM8250_LLCC_SLICE_GPUHTW        11u

// Adreno A650 GBIF System Cache registers (dword offsets, a6xx.xml)
#define GBIF_SCACHE_CNTL0               0x3C01u
#define GBIF_SCACHE_CNTL1               0x3C02u

static __inline ULONG DbyLlcGbifCntl0Val(ULONG gpuScid)
{
    ULONG s = gpuScid & 0x1Fu;
    return (s << 10) | (1u << 8);
}

static __inline ULONG DbyLlcGbifCntl1Val(ULONG gpuScid)
{
    ULONG s = gpuScid & 0x1Fu;
    return (s << 25) | (s << 20) | (s << 15) | (s << 10) | (s << 5) | s;
}

static __inline ULONG DbyLlcRead(volatile UCHAR *base, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(base + off));
}

static __inline VOID DbyLlcWrite(volatile UCHAR *base, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), val);
}

static BOOLEAN DbyLlcActivateSlice(volatile UCHAR *bcast, ULONG sid)
{
    ULONG actOff = DBY_LLCC_TRP_ACT_CTRLn(sid);
    ULONG stOff  = DBY_LLCC_TRP_STATUSn(sid);
    ULONG st, i;

    st = DbyLlcRead(bcast, stOff);
    if ((st & DBY_LLCC_STATUS_DEACTIVATE) == 0u && (st & DBY_LLCC_STATUS_ACTIVE) != 0u) {
        return TRUE;
    }

    // Pulse ACT_TRIG with OPCODE_ACTIVATE, matching Linux llcc_update_act_ctrl()
    DbyLlcWrite(bcast, actOff, DBY_LLCC_ACT_CTRL_OPCODE_ACT | DBY_LLCC_ACT_CTRL_ACT_TRIG);
    KeMemoryBarrier();
    DbyLlcWrite(bcast, actOff, DBY_LLCC_ACT_CTRL_OPCODE_ACT);
    KeMemoryBarrier();

    for (i = 0; i < 1000u; i++) {
        st = DbyLlcRead(bcast, stOff);
        if ((st & DBY_LLCC_STATUS_DEACTIVATE) == 0u) {
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static BOOLEAN g_DbyLlcGpuActive = FALSE;
static BOOLEAN g_DbyLlcHtwActive = FALSE;

BOOLEAN DbyLlcIsGpuActive(VOID)
{
    return g_DbyLlcGpuActive;
}

static BOOLEAN DbyLlcInitAndActivate(GMU_LOG log, PVOID logContext)
{
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *llcc0 = NULL;
    volatile UCHAR *bcast = NULL;
    ULONG version, numBanks;
    ULONG gpuStBefore, gpuStAfter, htwStBefore, htwStAfter;
    BOOLEAN gpuActive = FALSE;
    BOOLEAN htwActive = FALSE;

    pa.QuadPart = (LONGLONG)DBY_PA_LLCC0;
    llcc0 = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_SZ_LLCC_MMIO, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DBY_PA_LLCC_BCAST;
    bcast = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_SZ_LLCC_MMIO, PAGE_READWRITE | PAGE_NOCACHE);
    if (llcc0 == NULL || bcast == NULL) {
        log(logContext, "llcc map failed", 0);
        goto out;
    }

    version  = DbyLlcRead(bcast, DBY_LLCC_COMMON_HW_INFO);
    numBanks = (DbyLlcRead(llcc0, DBY_LLCC_COMMON_STATUS0) >> DBY_LLCC_LB_CNT_SHIFT) & DBY_LLCC_LB_CNT_MASK;
    log(logContext, "llcc hw_info", version);
    log(logContext, "llcc num_banks", numBanks);

    if (version == 0u || version == 0xFFFFFFFFu || numBanks == 0u || numBanks > 8u) {
        log(logContext, "llcc invalid hw_info/banks, skipping", version);
        goto out;
    }

    gpuStBefore = DbyLlcRead(bcast, DBY_LLCC_TRP_STATUSn(SM8250_LLCC_SLICE_GPU));
    htwStBefore = DbyLlcRead(bcast, DBY_LLCC_TRP_STATUSn(SM8250_LLCC_SLICE_GPUHTW));
    log(logContext, "llcc gpu st_before", gpuStBefore);
    log(logContext, "llcc htw st_before", htwStBefore);

    gpuActive = DbyLlcActivateSlice(bcast, SM8250_LLCC_SLICE_GPU);
    htwActive = DbyLlcActivateSlice(bcast, SM8250_LLCC_SLICE_GPUHTW);

    gpuStAfter = DbyLlcRead(bcast, DBY_LLCC_TRP_STATUSn(SM8250_LLCC_SLICE_GPU));
    htwStAfter = DbyLlcRead(bcast, DBY_LLCC_TRP_STATUSn(SM8250_LLCC_SLICE_GPUHTW));
    log(logContext, "llcc gpu st_after", gpuStAfter);
    log(logContext, "llcc htw st_after", htwStAfter);
    log(logContext, "llcc active (bit0=gpu bit1=htw)",
        (gpuActive ? 1u : 0u) | (htwActive ? 2u : 0u));

out:
    g_DbyLlcGpuActive = gpuActive;
    g_DbyLlcHtwActive = htwActive;
    if (bcast != NULL) MmUnmapIoSpace((PVOID)bcast, DBY_SZ_LLCC_MMIO);
    if (llcc0 != NULL) MmUnmapIoSpace((PVOID)llcc0, DBY_SZ_LLCC_MMIO);
    return gpuActive;
}

#endif /* DBY_LLCC_H */
