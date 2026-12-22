/*
 * a650_preempt.h - Adreno 650 (SM8250 Kona) Hardware 4-Ring CP_PREEMPT State Machine
 *
 * Follows Linux mainline drivers/gpu/drm/msm/adreno/a6xx_preempt.c & a6xx.xml.h
 * for Adreno 650 (chip_id 0x06050002).
 */
#pragma once

#include <ntddk.h>

#define A650_NR_RINGS                       4u
#define A650_RING_SIZE_BYTES                0x8000u     /* 32 KiB = 8192 dwords */
#define A650_RING_WORDS                     (A650_RING_SIZE_BYTES / 4u)
#define A650_RING_PAGES                     (A650_RING_SIZE_BYTES / PAGE_SIZE)

/* Exact Linux A6XX_PREEMPT_RECORD_MAGIC & A6XX_CP_SMMU_INFO_MAGIC */
#define A650_PREEMPT_MAGIC                  0xAE399D6Eu
#define A650_SMMU_INFO_MAGIC                0x241350D5u
#define A650_RB_CNTL_VALUE                  (0x0000020Cu | (1u << 27)) /* 32K ring, NO_UPDATE */
#define A650_RB_CNTL_SHADOW                 0x0000020Cu               /* 32K ring, RPTR shadow write */

/* 1 MiB (256 x 4 KB pages) per ring for Adreno 650 non-secure context save record */
#define A650_PREEMPT_RECORD_SIZE            (1024u * 1024u)
#define A650_PREEMPT_RECORD_PAGES           (A650_PREEMPT_RECORD_SIZE / PAGE_SIZE)

/* Fixed GPU VAs in CB0 Root[0] (0x00000000..0x3FFFFFFF), clear of SQE/Ring0 (0x01000000) and FB (0x30000000) */
#define A650_VA_RING0                       0x01100000ull
#define A650_VA_RING1                       0x02000000ull
#define A650_VA_RING2                       0x02010000ull
#define A650_VA_RING3                       0x02020000ull
#define A650_VA_SMMU_INFO_BASE              0x02040000ull /* 4 x 4 KB */
#define A650_VA_SHADOW_PAGE                 0x02050000ull /* 1 x 4 KB (shadow RPTR + per-ring markers) */
#define A650_VA_PREEMPT_REC_BASE            0x02200000ull /* 4 x 2 MB stride (each 1 MiB mapped) */
#define A650_VA_PREEMPT_REC_STRIDE          0x00200000ull

/* Adreno 650 CP Context Switch / Preemption register dword offsets (a6xx.xml.h) */
#define REG_A650_CP_RB_BASE                 0x0800u
#define REG_A650_CP_RB_BASE_HI              0x0801u
#define REG_A650_CP_RB_CNTL                 0x0802u
#define REG_A650_CP_RB_RPTR_ADDR_LO         0x0804u
#define REG_A650_CP_RB_RPTR_ADDR_HI         0x0805u
#define REG_A650_CP_RB_RPTR                 0x0806u
#define REG_A650_CP_RB_WPTR                 0x0807u
#define REG_A650_CP_CONTEXT_SWITCH_CNTL     0x08A0u
#define REG_A650_CP_CTX_SW_SMMU_INFO_LO     0x08A1u
#define REG_A650_CP_CTX_SW_SMMU_INFO_HI     0x08A2u
#define REG_A650_CP_CTX_SW_PRIV_NS_LO       0x08A3u
#define REG_A650_CP_CTX_SW_PRIV_NS_HI       0x08A4u
#define REG_A650_CP_CTX_SW_PRIV_SEC_LO      0x08A5u
#define REG_A650_CP_CTX_SW_PRIV_SEC_HI      0x08A6u
#define REG_A650_CP_CTX_SW_NON_PRIV_LO      0x08A7u
#define REG_A650_CP_CTX_SW_NON_PRIV_HI      0x08A8u
#define REG_A650_CP_CTX_SW_LEVEL_STATUS     0x08ABu

/* CP_CONTEXT_SWITCH_CNTL bits */
#define A650_CP_CTX_SW_STOP                 (1u << 0)
#define A650_CP_CTX_SW_LEVEL_RING           (0u << 6)
#define A650_CP_CTX_SW_LEVEL_BIN            (1u << 6)
#define A650_CP_CTX_SW_LEVEL_DRAW           (2u << 6)

/* PM4 Type-7 CP_SET_PSEUDO_REG (0x56), CP_SET_AMBLE (0x55), CP_CONTEXT_SWITCH_YIELD (0x6B) */
#define A650_PM4_SET_AMBLE                  0x55u
#define A650_PM4_SET_PSEUDO_REG             0x56u
#define A650_PM4_CTX_SWITCH_YIELD           0x6Bu
#define A650_AMBLE_TYPE_KMD                 (3u << 20)
#define A650_PSEUDO_SMMU_INFO               0u
#define A650_PSEUDO_NON_SECURE_SAVE_ADDR    1u
#define A650_PSEUDO_SECURE_SAVE_ADDR        2u
#define A650_PSEUDO_NON_PRIV_SAVE_ADDR      3u
#define A650_PSEUDO_COUNTER                 4u

#pragma pack(push, 4)
typedef struct _A650_PREEMPT_RECORD {
    ULONG   Magic;
    ULONG   Info;
    ULONG   ErrNo;
    ULONG   Data;
    ULONG   Cntl;
    ULONG   Rptr;
    ULONG   Wptr;
    ULONG   Pad0;
    ULONG64 RptrAddr;
    ULONG64 Rbase;
    ULONG64 Counter;
} A650_PREEMPT_RECORD;

typedef struct _A650_CP_SMMU_INFO {
    ULONG   Magic;
    ULONG   Pad4;
    ULONG64 Ttbr0;
    ULONG   Asid;
    ULONG   ContextIdr;
} A650_CP_SMMU_INFO;
#pragma pack(pop)

typedef enum _A650_PREEMPT_STATE {
    A650_PREEMPT_NONE = 0,
    A650_PREEMPT_TRIGGERED = 1,
    A650_PREEMPT_COMPLETE = 2,
    A650_PREEMPT_FAULTED = 3
} A650_PREEMPT_STATE;

typedef struct _A650_RING_CTX {
    ULONG   RingId;
    ULONG   *RingVa;                /* CPU VA of 32 KiB ringbuffer */
    ULONG64 RingGpuVa;              /* GPU VA in CB0 Root[0] */
    ULONG   Wptr;                   /* Current write pointer (dwords) */
    ULONG   Rptr;                   /* Last observed read pointer */
    ULONG   PendingCount;
    ULONG   LastSubmittedFence;
    ULONG   LastCompletedFence;
    A650_PREEMPT_RECORD *RecordVa;  /* 1 MiB NonCached save record */
    ULONG64 RecordGpuVa;
    A650_CP_SMMU_INFO *SmmuInfoVa;  /* 4 KiB NonCached SMMU info */
    ULONG64 SmmuInfoGpuVa;
    ULONG64 ShadowRptrGpuVa;
    ULONG64 MarkerGpuVa;
} A650_RING_CTX;

typedef struct _A650_PREEMPT_SCHED {
    BOOLEAN         Initialized;
    BOOLEAN         HwActive;       /* TRUE when all 4 rings + save areas mapped & verified */
    BOOLEAN         HwDisabled;     /* Set TRUE if a hardware switch ever times out */
    ULONG           CurRing;
    ULONG           NextRing;
    A650_PREEMPT_STATE State;
    A650_RING_CTX   Rings[A650_NR_RINGS];
    volatile ULONG  *ShadowVa;      /* 4 KiB page: [0..3] RPTR shadow, [16..19] ring markers */
    /* Backing kernel allocations for clean teardown */
    PVOID           RingBufs[A650_NR_RINGS];      /* Rings 1..3 (Ring 0 owned by EgHwAttach) */
    PVOID           RecordBufs[A650_NR_RINGS];
    PVOID           SmmuInfoBufs[A650_NR_RINGS];
    PVOID           L3Tables[6];                  /* 1 for rings/smmu/shadow + 4 for records + 1 spare */
    ULONG           L3TableCount;
    /* Telemetry */
    ULONG           HwSwitches;
    ULONG           FallbackDrains;
    ULONG           SwitchTimeouts;
    ULONG           MaxSwitchUs;
} A650_PREEMPT_SCHED;

typedef VOID (*A650_LOG_FN)(const char *msg, ULONG64 val);

BOOLEAN A650PreemptInit(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    volatile UCHAR *smmuMmio,
    ULONG smmuCbBase,
    ULONG64 *cb0RootVa,
    ULONG *ring0Va,
    ULONG ring0Wptr,
    ULONG64 curTtbr0,
    A650_LOG_FN logFn);

VOID A650PreemptCleanup(A650_PREEMPT_SCHED *sched);

BOOLEAN A650PreemptSwitchRing(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    ULONG targetRing,
    ULONG64 activeTtbr0,
    A650_LOG_FN logFn);

ULONG A650PreemptEmitPseudoReg(
    ULONG *ringVa,
    ULONG wptr,
    ULONG ringWords,
    ULONG64 smmuInfoGpuVa,
    ULONG64 preemptRecGpuVa);

ULONG A650PreemptEmitYield(
    ULONG *ringVa,
    ULONG wptr,
    ULONG ringWords);

BOOLEAN A650PreemptTryEnable(
    A650_PREEMPT_SCHED *sched,
    volatile UCHAR *gpuMmio,
    ULONG64 activeTtbr0,
    A650_LOG_FN logFn);
