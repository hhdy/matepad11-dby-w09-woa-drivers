/*
 * a650_preempt.c - Adreno 650 (SM8250 Kona) Hardware 4-Ring CP_PREEMPT State Machine
 */
#include "a650_preempt.h"
#include "../hw_a650/gmu_regs.h"
#include "../hw_a650/gmu_run.h"

/* 0x0552: Interlock hardware preemption with GMU IFPC (6S Pro HwPreemptKeepaliveDirql parity)
 * so GMU cannot collapse GX power mid-context-switch when both IfpcEnable=1 & HwPreemptEnable=1. */
static VOID A650PreemptKeepalive(BOOLEAN On)
{
    volatile UCHAR *gmu = g_DbyGmuHandles.Valid ? g_DbyGmuHandles.GmuMmio : NULL;
    ULONG t;
    if (gmu == NULL) {
        return;
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(gmu + GMU_PWR_COL_PREEMPT_KEEPALIVE), On ? 1u : 0u);
    KeMemoryBarrier();
    if (On) {
        for (t = 0u; t < 200u; t++) {
            if (READ_REGISTER_ULONG((volatile ULONG *)(gmu + GMU_AO_AHB_FENCE_CTRL)) == 0u) {
                break;
            }
            KeStallExecutionProcessor(1u);
        }
    }
}

#define A650_PTE_TABLE      0x0000000000000003ull
/* L3 leaf: valid page, AttrIndx=0 (NC MAIR0[0]=0x44), AP=RW unpriv, SH=OSH, AF=1, PXN|UXN */
#define A650_PTE_LEAF_NC    0x0060000000000643ull

static __forceinline ULONG A650Rd(volatile UCHAR *gpu, ULONG reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(gpu + (SIZE_T)reg * 4u));
}

static __forceinline VOID A650Wr(volatile UCHAR *gpu, ULONG reg, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(gpu + (SIZE_T)reg * 4u), val);
}

static __forceinline VOID A650Wr64(volatile UCHAR *gpu, ULONG regLo, ULONG64 val)
{
    A650Wr(gpu, regLo, (ULONG)(val & 0xFFFFFFFFull));
    A650Wr(gpu, regLo + 1u, (ULONG)(val >> 32));
}

static __forceinline ULONG A650Pkt7(ULONG op, ULONG cnt)
{
    ULONG p = 0x70000000u | ((op & 0x7Fu) << 16) | (cnt & 0x3FFFu);
    ULONG x = op & 0x7Fu;
    ULONG y = cnt & 0x3FFFu;
    ULONG po = 1u, pc = 1u;
    while (x != 0u) { po ^= (x & 1u); x >>= 1; }
    while (y != 0u) { pc ^= (y & 1u); y >>= 1; }
    return p | (po << 23) | (pc << 15);
}

static PVOID A650AllocNc(SIZE_T bytes, ULONG64 *outPa)
{
    PHYSICAL_ADDRESS lo, hi, bnd;
    PVOID p;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFFull; /* 36-bit SMMU OAS */
    bnd.QuadPart = 0;
    p = MmAllocateContiguousMemorySpecifyCache(bytes, lo, hi, bnd, MmNonCached);
    if (p != NULL) {
        RtlZeroMemory(p, bytes);
        if (outPa != NULL) {
            *outPa = (ULONG64)MmGetPhysicalAddress(p).QuadPart;
        }
    }
    return p;
}

static BOOLEAN A650MapContigL3(
    ULONG64 *l2Table,
    ULONG64 gpuVa,
    ULONG64 physBase,
    ULONG numPages,
    A650_PREEMPT_SCHED *sched)
{
    ULONG l2Idx = (ULONG)((gpuVa >> 21) & 511u);
    ULONG l3Start = (ULONG)((gpuVa >> 12) & 511u);
    ULONG64 *l3Va = NULL;
    ULONG64 l3Pa = 0;
    ULONG i;

    if (l3Start + numPages > 512u) {
        return FALSE;
    }
    if ((l2Table[l2Idx] & 3u) == 3u) {
        /* Reuse existing L3 table if already allocated by us */
        ULONG64 existPa = l2Table[l2Idx] & 0x0000FFFFFFFFF000ull;
        for (i = 0; i < sched->L3TableCount; i++) {
            if ((ULONG64)MmGetPhysicalAddress(sched->L3Tables[i]).QuadPart == existPa) {
                l3Va = (ULONG64 *)sched->L3Tables[i];
                break;
            }
        }
        if (l3Va == NULL) {
            return FALSE;
        }
    } else {
        if (sched->L3TableCount >= 6u) {
            return FALSE;
        }
        l3Va = (ULONG64 *)A650AllocNc(PAGE_SIZE, &l3Pa);
        if (l3Va == NULL) {
            return FALSE;
        }
        sched->L3Tables[sched->L3TableCount++] = l3Va;
        l2Table[l2Idx] = (l3Pa & 0x0000FFFFFFFFF000ull) | A650_PTE_TABLE;
    }

    for (i = 0; i < numPages; i++) {
        ULONG64 pa = physBase + ((ULONG64)i << PAGE_SHIFT);
        l3Va[l3Start + i] = (pa & 0x0000FFFFFFFFF000ull) | A650_PTE_LEAF_NC;
    }
    return TRUE;
}

/* 0x0549 (S-H1): Helper to emit CP_CONTEXT_SWITCH_YIELD (0x6B) at the end of a ring batch
 * when hardware ring-level preemption is explicitly enabled via HwPreemptEnable=1. */
ULONG A650PreemptEmitYield(ULONG *ringVa, ULONG wptr, ULONG ringWords)
{
    ULONG mask = ringWords - 1u;
    ringVa[wptr++ & mask] = A650Pkt7(A650_PM4_CTX_SWITCH_YIELD, 4u);
    ringVa[wptr++ & mask] = 0u;
    ringVa[wptr++ & mask] = 0u;
    ringVa[wptr++ & mask] = 1u;
    ringVa[wptr++ & mask] = 0u;
    return wptr & mask;
}

ULONG A650PreemptEmitPseudoReg(
    ULONG *ringVa,
    ULONG wptr,
    ULONG ringWords,
    ULONG64 smmuInfoGpuVa,
    ULONG64 preemptRecGpuVa)
{
    ULONG mask = ringWords - 1u;
    ringVa[wptr++ & mask] = A650Pkt7(A650_PM4_SET_PSEUDO_REG, 12u);
    ringVa[wptr++ & mask] = A650_PSEUDO_SMMU_INFO;
    ringVa[wptr++ & mask] = (ULONG)(smmuInfoGpuVa & 0xFFFFFFFFull);
    ringVa[wptr++ & mask] = (ULONG)(smmuInfoGpuVa >> 32);
    ringVa[wptr++ & mask] = A650_PSEUDO_NON_SECURE_SAVE_ADDR;
    ringVa[wptr++ & mask] = (ULONG)(preemptRecGpuVa & 0xFFFFFFFFull);
    ringVa[wptr++ & mask] = (ULONG)(preemptRecGpuVa >> 32);
    ringVa[wptr++ & mask] = A650_PSEUDO_NON_PRIV_SAVE_ADDR;
    ringVa[wptr++ & mask] = 0u;
    ringVa[wptr++ & mask] = 0u;
    ringVa[wptr++ & mask] = A650_PSEUDO_COUNTER;
    ringVa[wptr++ & mask] = 0u;
    ringVa[wptr++ & mask] = 0u;
    /* Enable global + local hardware preemption in SQE (adreno_pm4.xml.h: 0x69 / 0x6A) */
    ringVa[wptr++ & mask] = A650Pkt7(0x69u, 1u); /* CP_PREEMPT_ENABLE_GLOBAL */
    ringVa[wptr++ & mask] = 1u;
    ringVa[wptr++ & mask] = A650Pkt7(0x6Au, 1u); /* CP_PREEMPT_ENABLE_LOCAL */
    ringVa[wptr++ & mask] = 1u;
    return wptr & mask;
}

BOOLEAN A650PreemptInit(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    volatile UCHAR *smmuMmio,
    ULONG smmuCbBase,
    ULONG64 *cb0RootVa,
    ULONG *ring0Va,
    ULONG ring0Wptr,
    ULONG64 curTtbr0,
    A650_LOG_FN logFn)
{
    static const ULONG64 kRingVas[A650_NR_RINGS] = {
        A650_VA_RING0, A650_VA_RING1, A650_VA_RING2, A650_VA_RING3
    };
    PHYSICAL_ADDRESS l2Pa;
    ULONG64 *l2Va = NULL;
    ULONG64 shadowPa = 0;
    ULONG r, i;

    if (sched == NULL || gpuMmio == NULL || smmuMmio == NULL ||
        cb0RootVa == NULL || ring0Va == NULL) {
        return FALSE;
    }
    RtlZeroMemory(sched, sizeof(*sched));
    if ((cb0RootVa[0] & 3u) != 3u) {
        return FALSE;
    }

    l2Pa.QuadPart = (LONGLONG)(cb0RootVa[0] & 0x0000FFFFFFFFF000ull);
    l2Va = (ULONG64 *)MmMapIoSpaceEx(l2Pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (l2Va == NULL) {
        return FALSE;
    }

    /* Allocate shadow RPTR + per-ring marker page */
    sched->ShadowVa = (volatile ULONG *)A650AllocNc(PAGE_SIZE, &shadowPa);
    if (sched->ShadowVa == NULL ||
        !A650MapContigL3(l2Va, A650_VA_SHADOW_PAGE, shadowPa, 1u, sched)) {
        goto fail;
    }

    for (r = 0; r < A650_NR_RINGS; r++) {
        A650_RING_CTX *rc = &sched->Rings[r];
        ULONG64 ringPa = 0, recPa = 0, smmuPa = 0;

        rc->RingId = r;
        rc->RingGpuVa = kRingVas[r];
        rc->ShadowRptrGpuVa = A650_VA_SHADOW_PAGE + (ULONG64)r * 4u;
        rc->MarkerGpuVa = A650_VA_SHADOW_PAGE + 64u + (ULONG64)r * 4u;
        rc->SmmuInfoGpuVa = A650_VA_SMMU_INFO_BASE + (ULONG64)r * PAGE_SIZE;
        rc->RecordGpuVa = A650_VA_PREEMPT_REC_BASE + (ULONG64)r * A650_VA_PREEMPT_REC_STRIDE;

        if (r == 0u) {
            rc->RingVa = ring0Va;
            rc->Wptr = ring0Wptr & (A650_RING_WORDS - 1u);
            rc->Rptr = A650Rd(gpuMmio, REG_A650_CP_RB_RPTR) & (A650_RING_WORDS - 1u);
        } else {
            sched->RingBufs[r] = A650AllocNc(A650_RING_SIZE_BYTES, &ringPa);
            if (sched->RingBufs[r] == NULL ||
                !A650MapContigL3(l2Va, rc->RingGpuVa, ringPa, A650_RING_PAGES, sched)) {
                goto fail;
            }
            rc->RingVa = (ULONG *)sched->RingBufs[r];
            rc->Wptr = 0u;
            rc->Rptr = 0u;
        }

        sched->SmmuInfoBufs[r] = A650AllocNc(PAGE_SIZE, &smmuPa);
        if (sched->SmmuInfoBufs[r] == NULL ||
            !A650MapContigL3(l2Va, rc->SmmuInfoGpuVa, smmuPa, 1u, sched)) {
            goto fail;
        }
        rc->SmmuInfoVa = (A650_CP_SMMU_INFO *)sched->SmmuInfoBufs[r];
        rc->SmmuInfoVa->Magic = A650_SMMU_INFO_MAGIC;
        rc->SmmuInfoVa->Pad4 = 0u;
        rc->SmmuInfoVa->Ttbr0 = curTtbr0;
        rc->SmmuInfoVa->Asid = 0xDECAFBADu;
        rc->SmmuInfoVa->ContextIdr = 0u;

        sched->RecordBufs[r] = A650AllocNc(A650_PREEMPT_RECORD_SIZE, &recPa);
        if (sched->RecordBufs[r] == NULL ||
            !A650MapContigL3(l2Va, rc->RecordGpuVa, recPa, A650_PREEMPT_RECORD_PAGES, sched)) {
            goto fail;
        }
        rc->RecordVa = (A650_PREEMPT_RECORD *)sched->RecordBufs[r];
        rc->RecordVa->Magic = A650_PREEMPT_MAGIC;
        rc->RecordVa->Info = 0u;
        rc->RecordVa->ErrNo = 0u;
        rc->RecordVa->Data = 0u;
        rc->RecordVa->Cntl = A650_RB_CNTL_VALUE & ~(1u << 27); /* clear NO_UPDATE for RPTR shadow */
        rc->RecordVa->Rptr = rc->Rptr;
        rc->RecordVa->Wptr = rc->Wptr;
        rc->RecordVa->Pad0 = 0u;
        rc->RecordVa->RptrAddr = rc->ShadowRptrGpuVa;
        rc->RecordVa->Rbase = rc->RingGpuVa;
        rc->RecordVa->Counter = 0ull;
    }

    KeMemoryBarrier();
    /* Flush CB0 SMMU TLB so SQE immediately sees new L3 tables */
    WRITE_REGISTER_ULONG((volatile ULONG *)(smmuMmio + smmuCbBase + 0x618u), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(smmuMmio + smmuCbBase + 0x7F0u), 0u);
    for (i = 0; i < 1000u && (READ_REGISTER_ULONG((volatile ULONG *)(smmuMmio + smmuCbBase + 0x7F4u)) & 1u) != 0u; i++) {
        KeStallExecutionProcessor(1);
    }

    /* 0x0529: Do NOT emit CP_SET_PSEUDO_REG / CP_PREEMPT_ENABLE_GLOBAL(1) into Ring 0:
     * on MatePad 11's a650_sqe.fw that leaves CP_BUSY=100% and suppresses IB draw execution
     * (black screen with backlight). Keep Ring 0 clean and drive 4-ring priority scheduling
     * at DMA-buffer boundaries in EgCompleteOnce. */
    MmUnmapIoSpace(l2Va, PAGE_SIZE);
    sched->CurRing = 0u;
    sched->NextRing = 0u;
    sched->State = A650_PREEMPT_NONE;
    sched->Initialized = TRUE;
    /* 0x0548 (S-H1): Keep HwActive=FALSE honestly until hardware ring-level preempt is enabled
     * and verified by a boot self-test. */
    sched->HwActive = FALSE;
    if (logFn != NULL) {
        logFn("preempt: a650 ring records ready (sw-fifo) / wptr", ((ULONG64)1u << 32) | sched->Rings[0].Wptr);
    }
    return TRUE;

fail:
    if (l2Va != NULL) {
        MmUnmapIoSpace(l2Va, PAGE_SIZE);
    }
    A650PreemptCleanup(sched);
    if (logFn != NULL) {
        logFn("preempt: a650 4-ring init failed (fallback single ring)", 0);
    }
    return FALSE;
}

VOID A650PreemptCleanup(A650_PREEMPT_SCHED *sched)
{
    ULONG i;
    if (sched == NULL) {
        return;
    }
    for (i = 0; i < A650_NR_RINGS; i++) {
        if (sched->RingBufs[i] != NULL) {
            MmFreeContiguousMemorySpecifyCache(sched->RingBufs[i], A650_RING_SIZE_BYTES, MmNonCached);
            sched->RingBufs[i] = NULL;
        }
        if (sched->RecordBufs[i] != NULL) {
            MmFreeContiguousMemorySpecifyCache(sched->RecordBufs[i], A650_PREEMPT_RECORD_SIZE, MmNonCached);
            sched->RecordBufs[i] = NULL;
        }
        if (sched->SmmuInfoBufs[i] != NULL) {
            MmFreeContiguousMemorySpecifyCache(sched->SmmuInfoBufs[i], PAGE_SIZE, MmNonCached);
            sched->SmmuInfoBufs[i] = NULL;
        }
    }
    if (sched->ShadowVa != NULL) {
        MmFreeContiguousMemorySpecifyCache((PVOID)sched->ShadowVa, PAGE_SIZE, MmNonCached);
        sched->ShadowVa = NULL;
    }
    for (i = 0; i < sched->L3TableCount; i++) {
        if (sched->L3Tables[i] != NULL) {
            MmFreeContiguousMemorySpecifyCache(sched->L3Tables[i], PAGE_SIZE, MmNonCached);
            sched->L3Tables[i] = NULL;
        }
    }
    sched->L3TableCount = 0u;
    sched->HwActive = FALSE;
    sched->Initialized = FALSE;
}

BOOLEAN A650PreemptSwitchRing(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    ULONG targetRing,
    ULONG64 activeTtbr0,
    A650_LOG_FN logFn)
{
    A650_RING_CTX *cur, *nxt;
    LARGE_INTEGER freq, t0, t1;
    ULONG i, us = 0u;

    if (sched == NULL || !sched->HwActive || sched->HwDisabled || gpuMmio == NULL) {
        return FALSE;
    }
    if (targetRing >= A650_NR_RINGS) {
        targetRing = A650_NR_RINGS - 1u;
    }
    if (targetRing == sched->CurRing) {
        return TRUE;
    }

    cur = &sched->Rings[sched->CurRing];
    nxt = &sched->Rings[targetRing];

    A650PreemptKeepalive(TRUE);

    /* Save current ring's software WPTR and prepare target ring's restore metadata */
    cur->Rptr = A650Rd(gpuMmio, REG_A650_CP_RB_RPTR) & (A650_RING_WORDS - 1u);
    nxt->SmmuInfoVa->Ttbr0 = activeTtbr0;
    nxt->RecordVa->Wptr = nxt->Wptr & (A650_RING_WORDS - 1u);
    KeMemoryBarrier();

    /* Program A650 CP_CONTEXT_SWITCH restore registers (exact mainline a6xx_preempt.c) */
    A650Wr64(gpuMmio, REG_A650_CP_CTX_SW_SMMU_INFO_LO, nxt->SmmuInfoGpuVa);
    A650Wr64(gpuMmio, REG_A650_CP_CTX_SW_PRIV_NS_LO, nxt->RecordGpuVa);
    A650Wr64(gpuMmio, REG_A650_CP_CTX_SW_PRIV_SEC_LO, 0ull);
    A650Wr64(gpuMmio, REG_A650_CP_CTX_SW_NON_PRIV_LO, 0ull);
    KeMemoryBarrier();

    sched->NextRing = targetRing;
    sched->State = A650_PREEMPT_TRIGGERED;

    t0 = KeQueryPerformanceCounter(&freq);
    /* Trigger hardware preemption at RING boundary (level = 0, STOP = 1) - safe without NON_PRIV_SAVE_ADDR */
    A650Wr(gpuMmio, REG_A650_CP_CONTEXT_SWITCH_CNTL, A650_CP_CTX_SW_STOP | A650_CP_CTX_SW_LEVEL_RING);

    /* Poll CP_CONTEXT_SWITCH_CNTL.STOP == 0 (typically completes in 10..50 us) */
    for (i = 0; i < 400u; i++) {
        if ((A650Rd(gpuMmio, REG_A650_CP_CONTEXT_SWITCH_CNTL) & A650_CP_CTX_SW_STOP) == 0u) {
            break;
        }
        KeStallExecutionProcessor(5);
    }
    t1 = KeQueryPerformanceCounter(NULL);
    if (freq.QuadPart > 0) {
        us = (ULONG)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
    }

    if ((A650Rd(gpuMmio, REG_A650_CP_CONTEXT_SWITCH_CNTL) & A650_CP_CTX_SW_STOP) == 0u) {
        sched->CurRing = targetRing;
        sched->State = A650_PREEMPT_NONE;
        sched->HwSwitches++;
        if (us > sched->MaxSwitchUs) {
            sched->MaxSwitchUs = us;
        }
        /* Update pseudo-reg pointers for newly active ring */
        nxt->Wptr = A650PreemptEmitPseudoReg(
            nxt->RingVa, nxt->Wptr, A650_RING_WORDS, nxt->SmmuInfoGpuVa, nxt->RecordGpuVa);
        KeMemoryBarrier();
        A650Wr(gpuMmio, REG_A650_CP_RB_WPTR, nxt->Wptr);
        if (sched->HwSwitches <= 8u && logFn != NULL) {
            logFn("preempt: hw switch ok ring / us", ((ULONG64)targetRing << 32) | us);
        }
        A650PreemptKeepalive(FALSE);
        return TRUE;
    }

    /* Defensive timeout guard: clear STOP and gracefully fall back so GPU never hangs */
    A650Wr(gpuMmio, REG_A650_CP_CONTEXT_SWITCH_CNTL, 0u);
    A650PreemptKeepalive(FALSE);
    sched->SwitchTimeouts++;
    sched->State = A650_PREEMPT_FAULTED;
    if (sched->SwitchTimeouts >= 3u) {
        sched->HwDisabled = TRUE;
    }
    if (logFn != NULL) {
        logFn("preempt: hw switch timeout, cntl / lvl",
              ((ULONG64)A650Rd(gpuMmio, REG_A650_CP_CONTEXT_SWITCH_CNTL) << 32) |
              A650Rd(gpuMmio, REG_A650_CP_CTX_SW_LEVEL_STATUS));
    }
    return FALSE;
}

/* 0x0549 (S-H1): Opt-in hardware 4-ring CP_PREEMPT activation (Parameters\HwPreemptEnable=1).
 * Emits CP_SET_PSEUDO_REG + CP_PREEMPT_ENABLE + CP_CONTEXT_SWITCH_YIELD on Ring 0, verifies
 * Ring 0 -> Ring 1 -> Ring 0 round-trip switch, and keeps HwActive=FALSE on any failure. */
BOOLEAN A650PreemptTryEnable(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    ULONG64 activeTtbr0,
    A650_LOG_FN logFn)
{
    A650_RING_CTX *r0;
    ULONG i, targetWptr;
    BOOLEAN ok;

    if (sched == NULL || !sched->Initialized || sched->HwDisabled || gpuMmio == NULL) {
        return FALSE;
    }
    r0 = &sched->Rings[0];
    r0->SmmuInfoVa->Ttbr0 = activeTtbr0;
    r0->Wptr = A650Rd(gpuMmio, REG_A650_CP_RB_WPTR) & (A650_RING_WORDS - 1u);
    r0->Wptr = A650PreemptEmitPseudoReg(
        r0->RingVa, r0->Wptr, A650_RING_WORDS, r0->SmmuInfoGpuVa, r0->RecordGpuVa);
    r0->Wptr = A650PreemptEmitYield(r0->RingVa, r0->Wptr, A650_RING_WORDS);
    targetWptr = r0->Wptr;
    KeMemoryBarrier();
    A650Wr(gpuMmio, REG_A650_CP_RB_WPTR, targetWptr);

    ok = FALSE;
    for (i = 0u; i < 2000u; i++) {
        if ((A650Rd(gpuMmio, REG_A650_CP_RB_RPTR) & (A650_RING_WORDS - 1u)) == targetWptr) {
            ok = TRUE;
            break;
        }
        KeStallExecutionProcessor(100);
    }
    if (!ok) {
        sched->HwActive = FALSE;
        sched->HwDisabled = TRUE;
        if (logFn != NULL) {
            logFn("preempt: opt-in enable failed (pseudo_reg timeout), staying sw-fifo", targetWptr);
        }
        return FALSE;
    }

    sched->HwActive = TRUE;
    if (!A650PreemptSwitchRing(sched, gpuMmio, 1u, activeTtbr0, logFn) ||
        !A650PreemptSwitchRing(sched, gpuMmio, 0u, activeTtbr0, logFn)) {
        sched->HwActive = FALSE;
        sched->HwDisabled = TRUE;
        if (logFn != NULL) {
            logFn("preempt: opt-in ring 0<->1 self-test failed, fallback sw-fifo", sched->SwitchTimeouts);
        }
        return FALSE;
    }
    if (logFn != NULL) {
        logFn("preempt: opt-in HW 4-ring CP_PREEMPT verified, switches", sched->HwSwitches);
    }
    return TRUE;
}
