// elish: see gmu_run.c.  One attempt at bringing the GMU up, from PASSIVE_LEVEL.
#pragma once

#include "gmu_boot.h"

typedef struct _DBY_GMU_HANDLES {
    BOOLEAN Valid;
    volatile UCHAR *SmmuMmio;
    volatile UCHAR *GmuMmio;
    volatile UCHAR *GmuRscc;
    volatile UCHAR *GmuPdc;
    PVOID TablesVa;
    PHYSICAL_ADDRESS TablesPa;
    PMDL IcacheMdl;
    PVOID IcacheVa;
    PMDL DummyMdl;
    PVOID DummyVa;
    PMDL LogMdl;
    PVOID LogVa;
    PMDL HfiMdl;
    PVOID HfiVa;
} DBY_GMU_HANDLES;

extern DBY_GMU_HANDLES g_DbyGmuHandles;

BOOLEAN GmuRunOnce(GMU_LOG Log, PVOID LogContext);
