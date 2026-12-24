/*
 * dp_stub_a650.c - Safe Target 1 (DP) stub for SM8250 DBY-W09 bring-up.
 * Prevents any SM8550 PS5169 / QMPv3 / DISP_CC_SM8550 MMIO access while
 * preserving full disp.c / ddi.c linkage. Can later be swapped for SM8250 dby_dp.c.
 */
#include "adreno740.h"
#include "dp.h"
#include "dp_hw_core.h"

#ifndef PFN_A740_DP_HPD_DEFINED
#define PFN_A740_DP_HPD_DEFINED
typedef VOID (*PFN_A740_DP_HPD)(PVOID Context, BOOLEAN Connected);
#endif

NTSTATUS DpStart(PDXGKRNL_INTERFACE Dxgk)
{
    UNREFERENCED_PARAMETER(Dxgk);
    return STATUS_SUCCESS;
}

VOID DpStop(VOID)
{
}

BOOLEAN DpIsConnected(VOID)
{
    return FALSE;
}

BOOLEAN DpGetEdid(PUCHAR Buf, ULONG Cap, PULONG OutLen)
{
    UNREFERENCED_PARAMETER(Buf);
    UNREFERENCED_PARAMETER(Cap);
    if (OutLen != NULL) *OutLen = 0u;
    return FALSE;
}

BOOLEAN DpGetPreferredTiming(A740_DP_TIMING *OutTiming)
{
    if (OutTiming != NULL) {
        RtlZeroMemory(OutTiming, sizeof(*OutTiming));
        OutTiming->h_active = 1920u;
        OutTiming->v_active = 1080u;
        OutTiming->h_blank  = 280u;
        OutTiming->v_blank  = 45u;
        OutTiming->refresh_hz = 60u;
        OutTiming->pixel_clk_khz = 148500u;
    }
    return FALSE;
}

ULONG DpGetSupportedTimings(A740_DP_TIMING *OutModes, ULONG MaxModes)
{
    UNREFERENCED_PARAMETER(OutModes);
    UNREFERENCED_PARAMETER(MaxModes);
    return 0u;
}

BOOLEAN DpConfigureVideoStream(const A740_DP_TIMING *Timing)
{
    UNREFERENCED_PARAMETER(Timing);
    return FALSE;
}

VOID DpStopVideoStream(VOID)
{
}

BOOLEAN DpIsStreamActive(VOID)
{
    return FALSE;
}

VOID DpGetLiveStatus(ULONG *OutHwVer, ULONG *OutLinkRate, ULONG *OutLaneCount,
                     ULONG *OutHpdEvents, ULONG *OutAuxOk, ULONG *OutAuxFail)
{
    if (OutHwVer)     *OutHwVer     = 0u;
    if (OutLinkRate)  *OutLinkRate  = 0u;
    if (OutLaneCount) *OutLaneCount = 0u;
    if (OutHpdEvents) *OutHpdEvents = 0u;
    if (OutAuxOk)     *OutAuxOk     = 0u;
    if (OutAuxFail)   *OutAuxFail   = 0u;
}

VOID DpSetHpdCallback(PFN_A740_DP_HPD Cb)
{
    UNREFERENCED_PARAMETER(Cb);
}

VOID DpInitAndProbe(VOID)
{
}

NTSTATUS DpStartVideoStream(const A740_DP_TIMING *Timing)
{
    UNREFERENCED_PARAMETER(Timing);
    return STATUS_NOT_SUPPORTED;
}

int a740_dpu9_dp_setup_pipeline(const A740_DP_HW_IO *io, const A740_DP_TIMING *timing,
                                uint32_t fb_pa_32, uint32_t stride_bytes)
{
    UNREFERENCED_PARAMETER(io);
    UNREFERENCED_PARAMETER(timing);
    UNREFERENCED_PARAMETER(fb_pa_32);
    UNREFERENCED_PARAMETER(stride_bytes);
    return -1;
}

void a740_dpu9_dp_flip_dual(const A740_DP_HW_IO *io, uint32_t fb_pa_32, uint32_t stride_bytes,
                            uint32_t active_width, int dual_lm)
{
    UNREFERENCED_PARAMETER(io);
    UNREFERENCED_PARAMETER(fb_pa_32);
    UNREFERENCED_PARAMETER(stride_bytes);
    UNREFERENCED_PARAMETER(active_width);
    UNREFERENCED_PARAMETER(dual_lm);
}

void a740_dpu9_dp_disable(const A740_DP_HW_IO *io)
{
    UNREFERENCED_PARAMETER(io);
}
