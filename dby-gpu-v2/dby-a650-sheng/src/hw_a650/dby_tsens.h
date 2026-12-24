/*
 * dby_tsens.h - SM8250 (Kona) GPU TSENS v2 Thermal Monitor & DCVS Throttling
 *
 * Verified against Linux upstream arch/arm64/boot/dts/qcom/sm8250.dtsi:
 *   tsens0 TM base: 0x0C263000 (size 0x200), GPUSS.0 = sensor ID 15 (off 0x00DC)
 *   tsens1 TM base: 0x0C265000 (size 0x200), GPUSS.1 = sensor ID 8  (off 0x00C0)
 *   tsens-v2 TM_SN_STATUS_OFF = 0x00A0 + sensor_id * 4
 *   Valid bit = BIT(21), raw = signed 12-bit deci-Celsius (0.1 C), mC = raw * 100
 */
#pragma once

#include <ntddk.h>

#define SM8250_TSENS0_TM_PA          0x0C263000ull
#define SM8250_TSENS1_TM_PA          0x0C265000ull
#define SM8250_TSENS_TM_SIZE         0x200u
#define SM8250_TSENS_SN_STATUS_OFF   0x00A0u
#define SM8250_TSENS0_GPUSS0_ID      15u
#define SM8250_TSENS1_GPUSS1_ID      8u
#define SM8250_TSENS_VALID_BIT       (1u << 21)

#define DBY_GPU_TRIP0_MC             85000   /* 85.0 C passive trip */
#define DBY_GPU_TRIP1_MC             90000   /* 90.0 C hot trip */
#define DBY_GPU_HYST_MC              2000    /* 2.0 C hysteresis */
#define DBY_GPU_TREND_DEADBAND_MC    500     /* 0.5 C ADC deadband */
#define DBY_GPU_MAX_COOL_STATE       4u      /* OPP ceiling: 5 -> 4 -> 3 -> 2 -> 1 */

static volatile UCHAR *g_DbyTsens0Va = NULL;
static volatile UCHAR *g_DbyTsens1Va = NULL;
static volatile LONG   g_DbyTsensPeakMc = 25000;
static volatile LONG   g_DbyTsensPrevMc = 25000;
static volatile LONG   g_DbyTsensCoolState = 0;
static volatile LONG64 g_DbyTsensLastPoll100ns = 0;
static volatile LONG   g_DbyTsensTrip0 = 0;
static volatile LONG   g_DbyTsensTrip1 = 0;

static __inline VOID DbyTsensInit(VOID)
{
    PHYSICAL_ADDRESS pa;
    if (g_DbyTsens0Va == NULL) {
        pa.QuadPart = (LONGLONG)SM8250_TSENS0_TM_PA;
        g_DbyTsens0Va = (volatile UCHAR *)MmMapIoSpaceEx(pa, SM8250_TSENS_TM_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (g_DbyTsens1Va == NULL) {
        pa.QuadPart = (LONGLONG)SM8250_TSENS1_TM_PA;
        g_DbyTsens1Va = (volatile UCHAR *)MmMapIoSpaceEx(pa, SM8250_TSENS_TM_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    }
}

static __inline VOID DbyTsensCleanup(VOID)
{
    if (g_DbyTsens0Va != NULL) {
        MmUnmapIoSpace((PVOID)g_DbyTsens0Va, SM8250_TSENS_TM_SIZE);
        g_DbyTsens0Va = NULL;
    }
    if (g_DbyTsens1Va != NULL) {
        MmUnmapIoSpace((PVOID)g_DbyTsens1Va, SM8250_TSENS_TM_SIZE);
        g_DbyTsens1Va = NULL;
    }
}

static __inline BOOLEAN DbyTsensReadSensorMc(volatile UCHAR *base, ULONG id, LONG *outMc)
{
    ULONG st;
    LONG raw, mc;
    if (base == NULL || id >= 16u || outMc == NULL) {
        return FALSE;
    }
    st = READ_REGISTER_ULONG((volatile ULONG *)(base + SM8250_TSENS_SN_STATUS_OFF + id * 4u));
    if ((st & SM8250_TSENS_VALID_BIT) == 0u) {
        return FALSE;
    }
    raw = (LONG)(st & 0x0FFFu);
    if ((raw & 0x0800) != 0) {
        raw |= ~0x0FFF;
    }
    mc = raw * 100;
    if (mc <= -40000 || mc >= 130000) {
        return FALSE;
    }
    *outMc = mc;
    return TRUE;
}

static __inline VOID DbyTsensPoll(LONG *outPeakMc, ULONG *outCoolState)
{
    ULONGLONG now = KeQueryInterruptTime();
    ULONGLONG last = (ULONGLONG)InterlockedCompareExchange64(&g_DbyTsensLastPoll100ns, 0, 0);
    LONG t0 = 0, t1 = 0, peak = 0;
    BOOLEAN ok0, ok1;

    if (last != 0ull && now >= last && (now - last) < 1000000ull) { /* 100 ms rate limit */
        if (outPeakMc != NULL) *outPeakMc = g_DbyTsensPeakMc;
        if (outCoolState != NULL) *outCoolState = (ULONG)g_DbyTsensCoolState;
        return;
    }
    InterlockedExchange64(&g_DbyTsensLastPoll100ns, (LONG64)now);

    ok0 = DbyTsensReadSensorMc(g_DbyTsens0Va, SM8250_TSENS0_GPUSS0_ID, &t0);
    ok1 = DbyTsensReadSensorMc(g_DbyTsens1Va, SM8250_TSENS1_GPUSS1_ID, &t1);
    if (ok0 && ok1) {
        peak = (t0 >= t1) ? t0 : t1;
    } else if (ok0) {
        peak = t0;
    } else if (ok1) {
        peak = t1;
    } else {
        if (outPeakMc != NULL) *outPeakMc = g_DbyTsensPeakMc;
        if (outCoolState != NULL) *outCoolState = (ULONG)g_DbyTsensCoolState;
        return;
    }

    {
        LONG prev = InterlockedExchange(&g_DbyTsensPrevMc, peak);
        LONG delta = peak - prev;
        LONG cool = g_DbyTsensCoolState;
        LONG trip0 = g_DbyTsensTrip0;
        LONG trip1 = g_DbyTsensTrip1;

        InterlockedExchange(&g_DbyTsensPeakMc, peak);

        if (peak >= DBY_GPU_TRIP1_MC) trip1 = 1;
        else if (peak < (DBY_GPU_TRIP1_MC - DBY_GPU_HYST_MC)) trip1 = 0;

        if (peak >= DBY_GPU_TRIP0_MC) trip0 = 1;
        else if (peak < (DBY_GPU_TRIP0_MC - DBY_GPU_HYST_MC)) trip0 = 0;

        InterlockedExchange(&g_DbyTsensTrip0, trip0);
        InterlockedExchange(&g_DbyTsensTrip1, trip1);

        if (trip1 != 0) {
            if (delta >= -DBY_GPU_TREND_DEADBAND_MC) {
                if (cool < (LONG)DBY_GPU_MAX_COOL_STATE) cool++;
            } else if (cool > 1) {
                cool--;
            }
        } else if (trip0 != 0) {
            if (cool == 0) {
                cool = 1;
            } else if (delta >= DBY_GPU_TREND_DEADBAND_MC && cool < 2) {
                cool++;
            } else if (delta <= -DBY_GPU_TREND_DEADBAND_MC && cool > 1) {
                cool--;
            } else if (cool > 2) {
                cool--;
            }
        } else if (cool > 0) {
            cool--;
        }
        InterlockedExchange(&g_DbyTsensCoolState, cool);
        if (outPeakMc != NULL) *outPeakMc = peak;
        if (outCoolState != NULL) *outCoolState = (ULONG)cool;
    }
}

static __inline LONG DbyTsensGetPeakMc(VOID)
{
    return InterlockedCompareExchange(&g_DbyTsensPeakMc, 0, 0);
}

static __inline ULONG DbyTsensGetCoolState(VOID)
{
    return (ULONG)InterlockedCompareExchange(&g_DbyTsensCoolState, 0, 0);
}

static __inline ULONG DbyTsensGetMaxPerf(ULONG baseMaxPerf)
{
    ULONG cool = DbyTsensGetCoolState();
    if (cool >= baseMaxPerf) return 1u;
    return (baseMaxPerf - cool < 1u) ? 1u : (baseMaxPerf - cool);
}
