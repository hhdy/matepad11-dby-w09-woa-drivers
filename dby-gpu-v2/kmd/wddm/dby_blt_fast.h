/*
 * dby_blt_fast.h - MSVC ARM64 NEON 64-byte burst row Blt & 4-thread parallel band pool
 * Ported from Adreno740-KMD eng_blt_fast.h using MSVC <arm64_neon.h> intrinsics.
 * Pure ASCII, /W4 /WX clean.
 */
#ifndef DBY_BLT_FAST_H
#define DBY_BLT_FAST_H

#include <ntddk.h>
#if defined(_M_ARM64)
#include <arm64_neon.h>
#endif

#define DBY_BLT_PARALLEL_MIN_PIXELS  65536u  /* 256 x 256 */
#define DBY_BLT_PARALLEL_MIN_ROWS    16u
#define DBY_BLT_MAX_BANDS            4u
#define DBY_BLT_WORKERS              3u      /* 3 worker threads + caller = 4 bands */

static __forceinline UINT32 DbyBltSwizzlePx(UINT32 px, BOOLEAN swapRb, UINT32 or32)
{
    if (swapRb) {
        return ((px & 0xFF00FF00u) | ((px & 0x00FF0000u) >> 16) | ((px & 0x000000FFu) << 16)) | or32;
    }
    return px | or32;
}

static __inline VOID DbyBltRowFast(
    UINT32 *dst,
    const UINT32 *src,
    ULONG count,
    BOOLEAN swapRb,
    BOOLEAN forceOpaque,
    BOOLEAN neonReady)
{
    ULONG x = 0u;
    const UINT32 or32 = forceOpaque ? 0xFF000000u : 0u;

    if (count == 0u) {
        return;
    }

#if defined(_M_ARM64)
    if (neonReady && count >= 16u) {
        static const UINT8 kRbSwapTbl[16] = {
            2u, 1u, 0u, 3u,   6u, 5u, 4u, 7u,
            10u, 9u, 8u, 11u, 14u, 13u, 12u, 15u
        };
        const uint8x16_t tbl = vld1q_u8(kRbSwapTbl);
        const uint32x4_t om = vdupq_n_u32(0xFF000000u);

        /* Align src to 16 bytes for full 64-byte AXI bursts on WC memory */
        if ((((ULONG_PTR)src) & 3u) == 0u) {
            while (x < count && ((((ULONG_PTR)(src + x)) & 15u) != 0u)) {
                dst[x] = DbyBltSwizzlePx(src[x], swapRb, or32);
                x++;
            }
        }

        if (!swapRb && !forceOpaque) {
            while (x + 16u <= count) {
                uint32x4_t v0 = vld1q_u32(src + x);
                uint32x4_t v1 = vld1q_u32(src + x + 4u);
                uint32x4_t v2 = vld1q_u32(src + x + 8u);
                uint32x4_t v3 = vld1q_u32(src + x + 12u);
                vst1q_u32(dst + x, v0);
                vst1q_u32(dst + x + 4u, v1);
                vst1q_u32(dst + x + 8u, v2);
                vst1q_u32(dst + x + 12u, v3);
                x += 16u;
            }
            while (x + 4u <= count) {
                vst1q_u32(dst + x, vld1q_u32(src + x));
                x += 4u;
            }
        } else if (!swapRb && forceOpaque) {
            while (x + 16u <= count) {
                uint32x4_t v0 = vorrq_u32(vld1q_u32(src + x), om);
                uint32x4_t v1 = vorrq_u32(vld1q_u32(src + x + 4u), om);
                uint32x4_t v2 = vorrq_u32(vld1q_u32(src + x + 8u), om);
                uint32x4_t v3 = vorrq_u32(vld1q_u32(src + x + 12u), om);
                vst1q_u32(dst + x, v0);
                vst1q_u32(dst + x + 4u, v1);
                vst1q_u32(dst + x + 8u, v2);
                vst1q_u32(dst + x + 12u, v3);
                x += 16u;
            }
            while (x + 4u <= count) {
                vst1q_u32(dst + x, vorrq_u32(vld1q_u32(src + x), om));
                x += 4u;
            }
        } else if (swapRb && !forceOpaque) {
            while (x + 16u <= count) {
                uint8x16_t b0 = vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x)), tbl);
                uint8x16_t b1 = vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 4u)), tbl);
                uint8x16_t b2 = vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 8u)), tbl);
                uint8x16_t b3 = vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 12u)), tbl);
                vst1q_u32(dst + x, vreinterpretq_u32_u8(b0));
                vst1q_u32(dst + x + 4u, vreinterpretq_u32_u8(b1));
                vst1q_u32(dst + x + 8u, vreinterpretq_u32_u8(b2));
                vst1q_u32(dst + x + 12u, vreinterpretq_u32_u8(b3));
                x += 16u;
            }
            while (x + 4u <= count) {
                uint8x16_t b0 = vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x)), tbl);
                vst1q_u32(dst + x, vreinterpretq_u32_u8(b0));
                x += 4u;
            }
        } else {
            while (x + 16u <= count) {
                uint32x4_t v0 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x)), tbl)), om);
                uint32x4_t v1 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 4u)), tbl)), om);
                uint32x4_t v2 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 8u)), tbl)), om);
                uint32x4_t v3 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x + 12u)), tbl)), om);
                vst1q_u32(dst + x, v0);
                vst1q_u32(dst + x + 4u, v1);
                vst1q_u32(dst + x + 8u, v2);
                vst1q_u32(dst + x + 12u, v3);
                x += 16u;
            }
            while (x + 4u <= count) {
                uint32x4_t v0 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(src + x)), tbl)), om);
                vst1q_u32(dst + x, v0);
                x += 4u;
            }
        }
    }
#else
    UNREFERENCED_PARAMETER(neonReady);
#endif

    if (!swapRb && !forceOpaque) {
        if (x < count) {
            RtlCopyMemory(dst + x, src + x, (SIZE_T)(count - x) * sizeof(UINT32));
        }
    } else {
        while (x < count) {
            dst[x] = DbyBltSwizzlePx(src[x], swapRb, or32);
            x++;
        }
    }
}

typedef struct _DBY_BLT_JOB {
    PUCHAR DstBase;
    const UCHAR *SrcBase;
    ULONG DstPitch;
    ULONG SrcPitch;
    ULONG WidthPx;
    ULONG HeightRows;
    BOOLEAN SwapRb;
    BOOLEAN ForceOpaque;
    volatile LONG *AbortFlag;
} DBY_BLT_JOB;

static __inline VOID DbyBltRunBand(const DBY_BLT_JOB *job, ULONG bandIdx, ULONG totalBands)
{
    ULONG y0 = (job->HeightRows * bandIdx) / totalBands;
    ULONG y1 = (job->HeightRows * (bandIdx + 1u)) / totalBands;
    ULONG y;
#if defined(_M_ARM64)
    KFLOATING_SAVE fpSave;
    BOOLEAN neonOk = (KeGetCurrentIrql() <= APC_LEVEL) && NT_SUCCESS(KeSaveFloatingPointState(&fpSave));
#else
    BOOLEAN neonOk = FALSE;
#endif

    for (y = y0; y < y1; y++) {
        if (job->AbortFlag != NULL && *job->AbortFlag != 0) {
            break;
        }
        DbyBltRowFast(
            (UINT32 *)(job->DstBase + (SIZE_T)y * job->DstPitch),
            (const UINT32 *)(job->SrcBase + (SIZE_T)y * job->SrcPitch),
            job->WidthPx,
            job->SwapRb,
            job->ForceOpaque,
            neonOk);
    }

#if defined(_M_ARM64)
    if (neonOk) {
        KeRestoreFloatingPointState(&fpSave);
    }
#endif
}

typedef struct _DBY_BLT_POOL {
    volatile LONG State;   /* 0=uninit, 1=ready, 2=stopping */
    FAST_MUTEX Mutex;
    KEVENT StartEvt[DBY_BLT_WORKERS];
    KEVENT DoneEvt[DBY_BLT_WORKERS];
    PVOID Threads[DBY_BLT_WORKERS];
    ULONG WorkerCount;
    DBY_BLT_JOB ActiveJob;
    volatile LONG StopFlag;
} DBY_BLT_POOL;

static DBY_BLT_POOL g_DbyBltPool;

static VOID DbyBltWorkerThread(PVOID ctx)
{
    ULONG idx = (ULONG)(ULONG_PTR)ctx;
    KeSetPriorityThread(KeGetCurrentThread(), HIGH_PRIORITY - 2);
    for (;;) {
        (VOID)KeWaitForSingleObject(&g_DbyBltPool.StartEvt[idx], Executive, KernelMode, FALSE, NULL);
        if (g_DbyBltPool.StopFlag != 0) {
            break;
        }
        DbyBltRunBand(&g_DbyBltPool.ActiveJob, idx + 1u, g_DbyBltPool.WorkerCount + 1u);
        KeSetEvent(&g_DbyBltPool.DoneEvt[idx], IO_NO_INCREMENT, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID DbyBltPoolInit(VOID)
{
    ULONG i;
    OBJECT_ATTRIBUTES oa;

    if (InterlockedCompareExchange(&g_DbyBltPool.State, 1, 0) != 0) {
        return;
    }
    ExInitializeFastMutex(&g_DbyBltPool.Mutex);
    g_DbyBltPool.StopFlag = 0;
    g_DbyBltPool.WorkerCount = 0u;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);

    for (i = 0u; i < DBY_BLT_WORKERS; i++) {
        HANDLE hThread = NULL;
        KeInitializeEvent(&g_DbyBltPool.StartEvt[i], SynchronizationEvent, FALSE);
        KeInitializeEvent(&g_DbyBltPool.DoneEvt[i], SynchronizationEvent, FALSE);
        g_DbyBltPool.Threads[i] = NULL;
        if (NT_SUCCESS(PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                            DbyBltWorkerThread, (PVOID)(ULONG_PTR)i))) {
            PVOID obj = NULL;
            if (NT_SUCCESS(ObReferenceObjectByHandle(hThread, SYNCHRONIZE, *PsThreadType, KernelMode, &obj, NULL))) {
                g_DbyBltPool.Threads[i] = obj;
                g_DbyBltPool.WorkerCount++;
            }
            ZwClose(hThread);
        } else {
            break;
        }
    }
}

static VOID DbyBltPoolStop(VOID)
{
    ULONG i;
    if (InterlockedExchange(&g_DbyBltPool.State, 2) != 1) {
        return;
    }
    InterlockedExchange(&g_DbyBltPool.StopFlag, 1);
    for (i = 0u; i < DBY_BLT_WORKERS; i++) {
        if (g_DbyBltPool.Threads[i] != NULL) {
            KeSetEvent(&g_DbyBltPool.StartEvt[i], IO_NO_INCREMENT, FALSE);
        }
    }
    for (i = 0u; i < DBY_BLT_WORKERS; i++) {
        if (g_DbyBltPool.Threads[i] != NULL) {
            (VOID)KeWaitForSingleObject(g_DbyBltPool.Threads[i], Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(g_DbyBltPool.Threads[i]);
            g_DbyBltPool.Threads[i] = NULL;
        }
    }
    g_DbyBltPool.WorkerCount = 0u;
}

static VOID DbyBltRectCopy(
    PUCHAR dstBase,
    ULONG dstPitch,
    const UCHAR *srcBase,
    ULONG srcPitch,
    ULONG widthPx,
    ULONG heightRows,
    BOOLEAN swapRb,
    BOOLEAN forceOpaque,
    volatile LONG *abortFlag)
{
    DBY_BLT_JOB job;
    ULONG64 pixels = (ULONG64)widthPx * (ULONG64)heightRows;

    if (widthPx == 0u || heightRows == 0u) {
        return;
    }
    job.DstBase = dstBase;
    job.SrcBase = srcBase;
    job.DstPitch = dstPitch;
    job.SrcPitch = srcPitch;
    job.WidthPx = widthPx;
    job.HeightRows = heightRows;
    job.SwapRb = swapRb;
    job.ForceOpaque = forceOpaque;
    job.AbortFlag = abortFlag;

    if (KeGetCurrentIrql() == PASSIVE_LEVEL &&
        g_DbyBltPool.State == 1 &&
        g_DbyBltPool.WorkerCount == DBY_BLT_WORKERS &&
        pixels >= DBY_BLT_PARALLEL_MIN_PIXELS &&
        heightRows >= DBY_BLT_PARALLEL_MIN_ROWS) {
        ULONG i;
        ExAcquireFastMutex(&g_DbyBltPool.Mutex);
        if (g_DbyBltPool.State == 1 && g_DbyBltPool.WorkerCount == DBY_BLT_WORKERS) {
            g_DbyBltPool.ActiveJob = job;
            for (i = 0u; i < DBY_BLT_WORKERS; i++) {
                KeClearEvent(&g_DbyBltPool.DoneEvt[i]);
                KeSetEvent(&g_DbyBltPool.StartEvt[i], IO_NO_INCREMENT, FALSE);
            }
            DbyBltRunBand(&job, 0u, DBY_BLT_WORKERS + 1u);
            for (i = 0u; i < DBY_BLT_WORKERS; i++) {
                (VOID)KeWaitForSingleObject(&g_DbyBltPool.DoneEvt[i], Executive, KernelMode, FALSE, NULL);
            }
            ExReleaseFastMutex(&g_DbyBltPool.Mutex);
            return;
        }
        ExReleaseFastMutex(&g_DbyBltPool.Mutex);
    }

    DbyBltRunBand(&job, 0u, 1u);
}

#endif /* DBY_BLT_FAST_H */
