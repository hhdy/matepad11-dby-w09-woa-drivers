// SM8250 (Kona) EPSS CPU Hardware Frequency Scaling (qcom,sm8250-cpufreq-epss)
// Aligned with Linux mainline drivers/cpufreq/qcom-cpufreq-hw.c & kona.dtsi:
//   - Domain 0 (Silver, CPU 0-3): 0x18591000 (max ~1804 MHz, lval 94)
//   - Domain 1 (Gold,   CPU 4-6): 0x18592000 (max ~2419 MHz, lval 126)
//   - Domain 2 (Prime,  CPU 7)  : 0x18593000 (max ~2841 MHz, lval 148)
// Hardware DCVS / LMh thermal throttling in EPSS remains fully active.
#ifndef DBY_EPSS_H
#define DBY_EPSS_H

#include <ntddk.h>
#include <ntstrsafe.h>
#include "gmu_boot.h"

#define DBY_PA_EPSS_BASE        0x18591000ULL
#define DBY_EPSS_DOMAIN_STRIDE  0x1000ULL
#define DBY_EPSS_DOMAIN_COUNT   3u
#define DBY_EPSS_MMIO_SIZE      0x1000UL

// epss_soc_data offsets (qcom-cpufreq-hw.c)
#define DBY_EPSS_REG_ENABLE         0x000u
#define DBY_EPSS_REG_DOMAIN_STATE   0x020u
#define DBY_EPSS_REG_FREQ_LUT       0x100u
#define DBY_EPSS_REG_PERF_STATE     0x320u
#define DBY_EPSS_LUT_MAX_ENTRIES    40u
#define DBY_EPSS_LUT_ROW_SIZE       4u

static VOID DbyEpssUpdateCpuMhzReg(ULONG domain, ULONG mhz)
{
    static const ULONG kFirstCpu[DBY_EPSS_DOMAIN_COUNT] = { 0u, 4u, 7u };
    static const ULONG kCpuCount[DBY_EPSS_DOMAIN_COUNT] = { 4u, 3u, 1u };
    ULONG c;

    if (domain >= DBY_EPSS_DOMAIN_COUNT) {
        return;
    }
    for (c = 0; c < kCpuCount[domain]; c++) {
        WCHAR path[96];
        if (NT_SUCCESS(RtlStringCchPrintfW(
                path, RTL_NUMBER_OF(path),
                L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\%lu",
                kFirstCpu[domain] + c))) {
            (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, path, L"~MHz",
                                        REG_DWORD, &mhz, sizeof(mhz));
        }
    }
}

static VOID DbyEpssUnlockCpuClocks(GMU_LOG log, PVOID logContext)
{
    ULONG d;

    for (d = 0; d < DBY_EPSS_DOMAIN_COUNT; d++) {
        PHYSICAL_ADDRESS pa;
        volatile UCHAR *base;
        ULONG en, domBefore, perfBefore, domAfter, perfAfter;
        ULONG i, prevLval = 0, maxIdx = 0, maxLval = 0;

        pa.QuadPart = (LONGLONG)(DBY_PA_EPSS_BASE + (ULONGLONG)d * DBY_EPSS_DOMAIN_STRIDE);
        base = (volatile UCHAR *)MmMapIoSpaceEx(pa, DBY_EPSS_MMIO_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (base == NULL) {
            log(logContext, "epss map failed dom", d);
            continue;
        }

        en         = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_ENABLE));
        domBefore  = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_DOMAIN_STATE));
        perfBefore = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_PERF_STATE));

        for (i = 0; i < DBY_EPSS_LUT_MAX_ENTRIES; i++) {
            ULONG raw  = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_FREQ_LUT + i * DBY_EPSS_LUT_ROW_SIZE));
            ULONG lval = raw & 0xFFu;
            if (i == 0u && (lval == 0u || lval == 0xFFu)) {
                maxLval = 0u;
                break;
            }
            if (i > 0u && (lval == 0u || lval == prevLval)) {
                break;
            }
            prevLval = lval;
            maxIdx   = i;
            maxLval  = lval;
        }

        log(logContext, "epss dom (d<<24|en<<16|maxIdx<<8|maxLval)",
            (d << 24) | ((en & 0xFFu) << 16) | ((maxIdx & 0xFFu) << 8) | (maxLval & 0xFFu));
        log(logContext, "epss perf_before / dom_before",
            ((perfBefore & 0xFFFFu) << 16) | (domBefore & 0xFFFFu));

        // Sanity bounds: 40*19.2=768 MHz .. 170*19.2=3264 MHz
        if (maxIdx > 0u && maxIdx < DBY_EPSS_LUT_MAX_ENTRIES && maxLval >= 40u && maxLval <= 170u) {
            ULONG targetMhz = (maxLval * 19200u) / 1000u;
            WRITE_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_PERF_STATE), maxIdx);
            KeMemoryBarrier();
            KeStallExecutionProcessor(1000);
            perfAfter = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_PERF_STATE));
            domAfter  = READ_REGISTER_ULONG((volatile ULONG *)(base + DBY_EPSS_REG_DOMAIN_STATE));
            log(logContext, "epss perf_after / dom_after",
                ((perfAfter & 0xFFFFu) << 16) | (domAfter & 0xFFFFu));
            log(logContext, "epss target_mhz", targetMhz);
            DbyEpssUpdateCpuMhzReg(d, targetMhz);
        } else {
            log(logContext, "epss invalid lut, skipping dom", d);
        }

        MmUnmapIoSpace((PVOID)base, DBY_EPSS_MMIO_SIZE);
    }
}

#endif /* DBY_EPSS_H */
