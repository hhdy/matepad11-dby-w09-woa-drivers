// elish: see gpu_cp.c.  First CP bring-up on the Adreno 650 once the GMU has GX on.
#pragma once

#include "gmu_boot.h"

// SmmuMmio is the Adreno SMMU mapping the GMU code already uses (bank 0 / SMR 0 are the
// GMU's).  Returns TRUE when the CP executed our CP_MEM_WRITE.
BOOLEAN GpuCpRun(GMU_LOG Log, PVOID LogContext, volatile UCHAR *SmmuMmio);

// 0x054A (G-H4a/b): Program SM8250 A650 HWCG + CP_PROTECT (slot 47 infinite range) on live GPU MMIO.
VOID GpuCpApplyBootTables(volatile UCHAR *GpuMmio);

// 0x0549 (G-C6/TDR): Full hardware GBIF halt + RBBM_SW_RESET + A650 register/SQE/ME_INIT
// re-initialization using the live SMMU CB0 mappings already attached by EgHwAttach.
BOOLEAN GpuCpHardReset(
    GMU_LOG Log,
    PVOID LogContext,
    volatile UCHAR *GpuMmio,
    volatile ULONG *RingVa,
    volatile ULONG *ScratchVa,
    ULONG *OutWptr);
