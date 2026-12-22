// elish: render-only WDDM 2.0 kernel-mode driver for the Adreno 650 (W1 skeleton).
//
// Goal of W1: the adapter starts under dxgkrnl, so it shows in Device Manager and in Task
// Manager's GPU page (which needs WDDM 2.0 => GPU virtual addressing; we declare GpuMmu).
// Hardware bring-up still lives in the PEP (qcpep8250.sys); this driver touches no GPU
// register yet.  Work submitted to it is completed in software (as Microsoft's render-only
// sample does): a DPC reports DMA_COMPLETED for the newest fence.
//
// GpuMmu layout chosen to match the SMMU format already proven by the PEP (W2 will hand
// dxgkrnl's page tables straight to SMMU context bank 1): 39-bit GPU VA, 4 KB pages,
// three levels of 512 eight-byte entries, ARM LPAE descriptors written by the CPU.
#define DXGKDDI_INTERFACE_VERSION DXGKDDI_INTERFACE_VERSION_WDDM2_7
#include <ntddk.h>
#include <ntstrsafe.h>
#include <dispmprt.h>
#if defined(_M_ARM64)
#include <arm64_neon.h>
#endif
#include "elish_abi.h"
#include "msm_bo_sync.h"
#include "a650_preempt.h"
#include "dpu6_mpo.h"
#include "dby_blt_fast.h"
#include "dby_dp.h"
extern BOOLEAN DbyLlcIsGpuActive(VOID);
extern UCHAR *NTAPI PsGetProcessImageFileName(PEPROCESS Process);

/* DBY-GPU v2 Phase 1: Sharky-compatible MSM Escape / BO / Syncobj state */
static DBY_MSM_STATE g_DbyMsmState;
static KSPIN_LOCK g_DbyMsmLock;
static BOOLEAN g_DbyCrashGuarded = FALSE;
                      // W3: what turnip's tu_knl_wddm hands us
#include "gpu_boot.h"
#include "gpu_cp.h"                         // 0x0549: GpuCpHardReset (real TDR / D3->D0 HW reset)
#include "gmu_hfi.h"                       // B1: GPU bring-up + DDR vote moved here from the PEP

#define EG_TAG              'gGlE'
#define EG_NODE_COUNT       3u              // 0x0549: Node 0=3D, Node 1=Copy/Paging, Node 2=3D Async
#define EG_APERTURE_ID      1u
#define EG_APERTURE_SIZE    (1536u * 1024u * 1024u) // 0x053D: 1.5 GiB UMA aperture (matches Adreno740-KMD floor)
#define EG_PAGING_BUF_SIZE  0x10000u
#define EG_DMA_BUF_SIZE     0x10000u
#define EG_VA_BITS          39u
#define EG_LEVELS           3u

// ---- log -------------------------------------------------------------------------------
// Lock-free: callers at any IRQL claim a slot; a passive thread rewrites the log file.
#define EG_LOG_SLOTS        2048u
#define EG_LOG_KEEP         1280u       // R4b: kept from the start; the other 768 slots are a ring

typedef struct _EG_LOG_ENTRY {
    const CHAR *Tag;
    ULONG64 Value;
    ULONG Tick;
} EG_LOG_ENTRY;

static EG_LOG_ENTRY g_Log[EG_LOG_SLOTS];
static volatile LONG g_LogNext;
static volatile LONG g_LogStop;
static ULONG g_LogEnable;                   // 0x053E: opt-in disk logging (Parameters\LogEnable = 1; default 0 so autochk is never blocked)
static ULONG g_HwPreemptEnable;             // 0x0549: opt-in HW 4-ring CP_PREEMPT (Parameters\HwPreemptEnable = 1; default 0 safe SW-FIFO)
static ULONG g_NativeBrightness = 1u;       // 0x054C: native DXGK_BRIGHTNESS_INTERFACE_2 via \DosDevices\DbyBacklight (default 1)
static ULONG g_PofxEnable = 0u;             // 0x054C: opt-in SupportRuntimePowerManagement (Parameters\PofxEnable = 1; default 0)
static ULONG g_DfpsEnable = 0u;             // 0x054C: opt-in dynamic 60/120 Hz VidPN DFPS mode switch (Parameters\DfpsEnable = 1; default 0)
static ULONG g_DpEnable = 1u;               // 0x054F: USB-C DisplayPort Alt-Mode external display (Parameters\DpEnable, default 1)
static volatile LONG g_BrightnessPct = 70;  // 0x054C: cached panel brightness 0..100%
static volatile LONG g_BrightnessSynced = 0;
static volatile LONG g_DisplayBlank = 0;
static ULONG g_ActiveHz = 120u;             // 0x054C: currently active panel refresh rate (60 or 120)
static volatile LONG g_DfpsFreeze = 0;      // 0x054D: anti-black-flash freeze during 60/120 Hz DFPS switch
static volatile LONG64 g_DfpsFreezeUntilQpc = 0;
static volatile LONG g_DfpsBlackHeld = 0;
static volatile LONG g_ActiveScaling = (LONG)D3DKMDT_VPPS_IDENTITY; // 0x054D: committed VidPN scaling mode
static volatile LONG g_LutActive = 0;       // 0x0550: GammaRamp RGB256x3x16 LUT active (Night Light / ICC)
static ULONG g_LutR[256];
static ULONG g_LutG[256];
static ULONG g_LutB[256];
static VOID EgBlSetPower(ULONG on);
static VOID EgCopyWithGammaLut(volatile UCHAR *dstFb, ULONG dstPitch,
                               const UCHAR *src, ULONG srcPitch,
                               ULONG widthPx, ULONG rows, BOOLEAN swapRb, volatile LONG *abortFlag);
static volatile UCHAR *g_GicdMmio = NULL;   // 0x0551: SM8250 GICD (0x17A00000) for SPI 300 self-healing
static ULONG g_GicGpuSavedPrio = 0x50u;
static volatile LONG g_GicGpuHealCount = 0;
#define SM8250_GICD_PA          0x17A00000ULL
#define SM8250_GICD_SIZE        0x00010000UL
#define SM8250_GIC_INTID_GPU    332u        // SPI 300 = 32 + 300 (GSIV 0x14C)
static HANDLE g_LogThread;
static PVOID g_LogThreadObj;                // W1f: referenced, Unload waits for it to exit
static KEVENT g_LogWake;
static ULONG g_LoadNo;                      // G4b: elishrgpu loads in this boot (volatile registry key)
static PVOID g_AnyAdapter;                  // G4b: last adapter from AddDevice, cleaned up in DriverUnload

static VOID EgLog(const CHAR *tag, ULONG64 value)
{
    LONG i = InterlockedIncrement(&g_LogNext) - 1;
    LARGE_INTEGER t;

    if (i < 0) {
        return;
    }
    // R4b: the first EG_LOG_KEEP entries stay; after that the rest of the slots are a ring (the boot
    // filled all 2048 slots, so nothing from a later rotation attempt ever reached the file).
    if ((ULONG)i >= EG_LOG_SLOTS) {
        i = (LONG)(EG_LOG_KEEP + ((ULONG)(i - (LONG)EG_LOG_KEEP) % (EG_LOG_SLOTS - EG_LOG_KEEP)));
        g_Log[i].Tag = NULL;
        KeMemoryBarrier();
    }
    KeQueryTickCount(&t);
    g_Log[i].Value = value;
    g_Log[i].Tick = t.LowPart;
    KeMemoryBarrier();
    g_Log[i].Tag = tag;
}

// Every DDI logs its first calls: the W1b log showed StartDevice then StopDevice and nothing
// in between, because the early-out paths wrote nothing.
// W1e: the first calls of every DDI are flushed to disk at once (when at PASSIVE_LEVEL):
// W1d's boot bluescreen lost everything after the last once-a-second write.
static VOID EgLogFlushNow(VOID);
static VOID EgStopLogThread(VOID);
#define EG_TRACE(name) do { static volatile LONG c_; LONG n_ = InterlockedIncrement(&c_); \
                            if (n_ <= 8) { EgLog(name, (ULONG)n_); EgLogFlushNow(); } } while (0)

static KEVENT g_LogLock;                    // synchronization event used as a passive lock

// W2c: W2b7's log file was 0 bytes - the user's power-off cut a rewrite (create/overwrite
// every second).  Now a rewrite happens only when something new was logged, and rewrites
// alternate between two files, so the previous complete copy survives a cut one.
static ULONG g_LogWritten = 0xFFFFFFFFu;
static ULONG g_LogFlip;

static VOID EgLogWrite(VOID)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE file;
    CHAR *text;
    ULONG used = 0, n, i, total;
    NTSTATUS status;

    if (g_LogEnable == 0) {
        return;
    }
    n = (ULONG)g_LogNext;               // R4b: the raw count (the ring keeps changing past the end)
    if (n == g_LogWritten) {
        return;                             // nothing new (racy read is fine: next pass)
    }
    text = ExAllocatePool2(POOL_FLAG_NON_PAGED, EG_LOG_SLOTS * 96u, EG_TAG);
    if (text == NULL) {
        return;
    }
    KeWaitForSingleObject(&g_LogLock, Executive, KernelMode, FALSE, NULL);
    total = (ULONG)g_LogNext;
    n = (total > EG_LOG_SLOTS) ? EG_LOG_SLOTS : total;
    for (i = 0; i < n; i++) {
        // R4b: past the end, the ring part is written oldest first
        ULONG s = i;
        const CHAR *tag;
        CHAR line[96];
        size_t len;

        if (total > EG_LOG_SLOTS && i >= EG_LOG_KEEP) {
            s = EG_LOG_KEEP + ((total - EG_LOG_KEEP) + (i - EG_LOG_KEEP)) % (EG_LOG_SLOTS - EG_LOG_KEEP);
        }
        tag = g_Log[s].Tag;
        if (tag == NULL) {
            continue;
        }
        if (!NT_SUCCESS(RtlStringCbPrintfA(line, sizeof(line), "%08x %s = %I64x\r\n",
                                           g_Log[s].Tick, tag, g_Log[s].Value))) {
            continue;
        }
        len = strlen(line);
        RtlCopyMemory(text + used, line, len);
        used += (ULONG)len;
    }
    if (g_LoadNo > 1) {                     // G4b: a reload in the same boot keeps the first load's files
        RtlInitUnicodeString(&path, (g_LogFlip++ & 1u) ? L"\\SystemRoot\\dby-gpu-kmd-rb.log"
                                                         : L"\\SystemRoot\\dby-gpu-kmd-r.log");
    } else {
        RtlInitUnicodeString(&path, (g_LogFlip++ & 1u) ? L"\\SystemRoot\\dby-gpu-kmd-b.log"
                                                         : L"\\SystemRoot\\dby-gpu-kmd.log");
    }
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                          NULL, 0);
    if (NT_SUCCESS(status)) {
        ZwWriteFile(file, NULL, NULL, NULL, &io, text, used, NULL, NULL);
        ZwClose(file);
        g_LogWritten = total;
    }
    KeSetEvent(&g_LogLock, 0, FALSE);
    ExFreePoolWithTag(text, EG_TAG);
}

static VOID EgLogFlushNow(VOID)
{
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        EgLogWrite();
    }
}

static VOID EgLogThread(PVOID context)
{
    LARGE_INTEGER wait;
    ULONG pass;

    UNREFERENCED_PARAMETER(context);
    for (pass = 0; g_LogStop == 0; pass++) {
        // 0.5 s, then every second for 2 minutes (catch the steps before a boot crash), then 30 s.
        // W2b4: every second for the whole run (W2b2/W2b3 crashed > 2 min after boot, when
        // this was every 30 s, and the last events never reached the file).
        wait.QuadPart = (pass < 1800 ? -1000000LL : -10000000LL);   // G4b: 100 ms for 3 minutes
        KeWaitForSingleObject(&g_LogWake, Executive, KernelMode, FALSE, &wait);
        EgLogWrite();
    }
    EgLogWrite();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// ---- W2a: hardware state ---------------------------------------------------------------
// The PEP (v0.41) still boots the GMU, powers GX, loads SQE + zap, leaves secure mode and runs
// two test fills, then leaves everything up.  This driver attaches to what it left: the CP
// ring at GPU VA 0x01100000 and SMMU context bank 0's page tables (found through TTBR0).
#define EG_PT_SLOTS         32u

typedef struct _EG_PT_SLOT {
    ULONG64 Root[4];
    LONG PagingGen;
    LONG ProcGen;
    USHORT Asid;
    ULONG LastSeq;
} EG_PT_SLOT;

typedef struct _EG_HW {
    volatile UCHAR *Gpu, *Smmu, *Gpucc;
    ULONG CbBase;                           // context bank 0 registers, offset inside the SMMU
    ULONG64 *Root;                          // bank 0 level 1 table (the PEP's page)
    ULONG64 RootPa;                         // 0x0522: initial CB0 L1 root PA
    PMDL RootMdl;
    ULONG64 *PtPoolVa;                      // 0x0522: EG_PT_SLOTS x 4 KB NonCached L1 pool
    ULONG64 PtPoolPa;
    EG_PT_SLOT PtSlots[EG_PT_SLOTS];
    USHORT NextAsid;                        // 0x0522: rotating ASID 16..65535
    ULONG ActiveSlot;                       // 0x0525: currently bound L1 slot on CB0
    ULONG NextSlot;                         // 0x0525: round-robin eviction cursor
    BOOLEAN SmmuSwitchOk;                   // 0x0522: verified CP_SMMU_TABLE_UPDATE on CB0
    ULONG WinHwSwitches;                    // 0x0522: in-ring zero-drain SMMU switches
    ULONG WinCpuDrains;                     // 0x0522: CPU-drained SMMU switches (fallback/wrap)
    ULONG WinSmmuHits;                      // 0x053C: warm PtSlot/ASID reuse hits
    ULONG WinSmmuMisses;                    // 0x053C: cold PtSlot/ASID allocations
    ULONG64 TestSlot0Pa, TestTtbrNow;       // 0x0523: persistent boot self-test diagnostics
    ULONG TestMark, TestFsr, TestFault;
    ULONG *Ring;                            // the PEP's 32 KB ring
    PMDL RingMdl;
    volatile ULONG *Scratch;                // the PEP's scratch page (GPU VA 0x01200000)
    PMDL ScratchMdl;
    ULONG Wptr;
    ULONG Polls, ReadyPolls;
    ULONG64 LastPoll;
    ULONG Seq;                              // W2b: marker written by the CP after each batch
    ULONG Runs, Logged;
    BOOLEAN Done, Attached, SelfTestOk, Broken, RptrShadowOk;
    // D1b-5: the framebuffer as 2 MB blocks in the PEP's level 2 table (GPU VA ELISH_FB_GPU_VA),
    // kept mapped so the bugcheck path can pull the blocks at any IRQL.
    volatile ULONG64 *FbL2;
    PMDL FbL2Mdl;
    volatile LONG FbMapped;
    // G2 (2026-12-08): batch completion waits on a high-resolution timer (callback sets WaitEvent)
    // instead of stall-polling a CPU core for up to 12 ms.  Created at the first wait.
    PEX_TIMER WaitTimer;
    KEVENT WaitEvent;
    BOOLEAN WaitTried;
    BOOLEAN HasIrq;                         // 0x0538: ACPI GIC_SPI 300 (GSIV 332) IRQ present
    BOOLEAN IrqArmed;                       // 0x0538: EG_RBBM_INT_CP_CACHE_FLUSH_TS armed
    BOOLEAN IrqCtrlSent;                    // 0x0548: sent initial IrqCtrlCb(1) + log
    volatile LONG IrqCount;                 // 0x0538: hardware CACHE_FLUSH_TS interrupts handled
    PCALLBACK_OBJECT IrqNotifyCb;           // 0x0539: \Callback\DbyGpuIrqNotify (dbygpu_irq.sys)
    PCALLBACK_OBJECT IrqCtrlCb;             // 0x0539: \Callback\DbyGpuIrqCtrl (arm/disarm/probe)
    PVOID IrqNotifyReg;
    PVOID IrqCtrlReg;
    ULONG64 WaitSpins, WaitSleeps;          // totals, logged now and then
    // G3 (2026-12-09): measurement only.  GPU performance counters read by the CPU through MMIO
    // (no packets added to the ring): CP_ALWAYS_ON_COUNTER (19.2 MHz), CP0 = GPU core clock
    // cycles, CP1 = CP busy cycles, RBBM0 = GPU busy (RBBM status masked: the counter Linux
    // devfreq uses), RBBM1 = VBIF (memory interface) busy, RBBM2 = UCHE busy.  Totals per
    // 10 s window are logged by EgPerfWindow.
    BOOLEAN PerfOn;
    ULONG64 PerfBase[6];                    // counter values at the window start
    ULONG64 PerfWinStart;                   // KeQueryInterruptTime at the window start
    ULONG64 PerfQpcFreq;
    ULONG PerfResets;                       // windows dropped: a counter went backwards
    ULONG WinRuns, WinSleepRuns, WinFails;
    ULONG64 WinRunQpc, WinMaxRunQpc;        // EgHwRun wall time (TLB flush .. marker seen)
    ULONG64 WinBusyCyc, WinMaxBusyCyc;      // GPU busy cycles inside a batch (RBBM0 delta)
    ULONG64 LoadStart, LoadRunQpc;          // G4: batch wall time per >= 100 ms, for the PEP's DDR vote
    ULONG64 LoadLastQpc, LoadLastPm;        // G4b: last batch end QPC & last reported permille for fast wake-boost
    ULONG64 LoadBoostUntilQpc;              // G4c: hold high DDR OPP during 120 Hz UI animation bursts (1.5 s)
    ULONG WinHist[6];                       // batches by busy cycles: <100k <250k <500k <1M <2M >=2M
    ULONG64 LastRoot[4];                    // K2: skip redundant TLBIALL when root & paging gen unchanged
    LONG LastPagingGen;
    LONG LastProcGen;
    volatile LONG PagingGen;
    A650_PREEMPT_SCHED Preempt;             // 0x0528: Adreno 650 hardware 4-ring CP_PREEMPT
} EG_HW;

struct _EG_PROCESS;                     // 0x0558: forward (defined with the process table below)

// W2b: one submission waiting for the worker.  Root[] is the submitting process's level 1
// entries for GPU VA 1-4 GB at submit time (the process may be gone when the worker runs).
typedef struct _EG_SUBMIT {
    UINT Fence;
    UINT Node;                              // 0x0549: WDDM NodeOrdinal (0=3D, 1=Copy/Paging, 2=3D Async)
    UINT RenderSeq;                         // 0x0549: Adapter-wide monotonic sequence for cross-node display/BO sync
    ULONG RingId;                           // 0x0528: target hardware ring (0=sys, 1=dwm/gdi, 2=3d, 3=async)
    BOOLEAN Virtual, RootOk;
    BOOLEAN IsCompositor;                   // 0x0558: submitted by the DWM process (owner snapshot at enqueue)
    LONG ProcGen;                           // 0x053C: per-process TLB generation snapshot
    ULONG64 Va;
    UINT Size;
    ULONG64 Root[4];
    ULONG64 Time;                           // W2b4: KeQueryInterruptTime at submit (100 ns)
    // W3: turnip's IB list (elish_abi.h), copied from the submission's private data into
    // pool (freed when the submission runs or is dropped).  NULL: run Va/Size as one IB.
    struct elish_ib *Ibs;
    ULONG IbCount;
    // 0x0558: ONLY valid during EgQueueSubmit() (synchronous owner bookkeeping: per-process
    // LastSubmittedRenderSeq + DWM submit state).  Cleared in the queued copy; never retained.
    struct _EG_PROCESS *OwnerProc;
} EG_SUBMIT;

// W2b4: dxgmms2 22621 VidSchiSendToExecutionQueue calls DxgkDdiSubmitCommand(Virtual) and only
// afterwards (ETW, profiling, then the ring slot at node+0x580) records the packet as running.
// A DMA_COMPLETED that arrives before that finds no packet and is lost; the packet then never
// completes, dxgkrnl's TDR fires 2 s later and VidSchiResetEngine bugchecks 0x119 (0x800, ring
// index, packets in flight 3, 0) - exactly W2b2/W2b3, whose GPU finished in microseconds.
// So no completion is reported earlier than this after its submission.
// W2c: that theory was wrong (W2b6: DxgkCbSynchronizeExecution never ran the routine); the
// delay is gone.
#define EG_COMPLETE_DELAY   0ull
#define EG_QUEUE            64u
#define EG_INFLIGHT_MAX     16u

typedef struct _EG_INFLIGHT {
    ULONG Seq;
    UINT Fence;
    UINT Node;                              // 0x0549: WDDM NodeOrdinal
    UINT RenderSeq;                         // 0x0549: Adapter-wide monotonic sequence
    LONG Epoch;
    LONG NodeEpoch;                         // 0x0549: Per-node TDR epoch
    ULONG64 SubmitTime;
    ULONG64 QpcStart;
    struct elish_ib *Ibs;
    BOOLEAN IsCompositor;                   // 0x0558: advance g_DwmLastCompletedRenderSeq on retire (integer only)
} EG_INFLIGHT;

// ---- adapter state ---------------------------------------------------------------------
typedef struct _EG_ADAPTER {
    EG_HW Hw;
    PDEVICE_OBJECT Pdo;
    DXGKRNL_INTERFACE Dxgk;
    DXGK_START_INFO StartInfo;
    BOOLEAN Started;
    KDPC CompleteDpc;                       // unused since W1e (completion runs in Worker)
    KEVENT WorkEvent;
    PVOID WorkerThread;                     // W1f: referenced KTHREAD, StopDevice waits for it
    volatile LONG WorkerStop;
    volatile LONG Completions;
#define EG_PREEMPT_QUEUE    8u              // 0x0548 (S-C2): FIFO for concurrent PreemptCommand

    volatile LONG LastSubmittedFence[EG_NODE_COUNT];
    volatile LONG LastCompletedFence[EG_NODE_COUNT];
    volatile LONG RenderSeqSubmitted;       // 0x0549: cross-node monotonic submit counter
    volatile LONG RenderSeqCompleted;       // 0x0549: cross-node contiguous completed watermark
    UINT PreemptFences[EG_NODE_COUNT][EG_PREEMPT_QUEUE];
    ULONG PreemptHead[EG_NODE_COUNT], PreemptTail[EG_NODE_COUNT];
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Notify;
    ULONG64 RootPageTable;
    volatile LONG Submissions;
    volatile LONG PagingOps;
    KSPIN_LOCK QueueLock;                   // W2b
    EG_SUBMIT Queue[EG_NODE_COUNT][EG_QUEUE];
    ULONG QueueHead[EG_NODE_COUNT], QueueTail[EG_NODE_COUNT];
    ULONG NodePickCursor;                   // 0x0549: round-robin cursor across 3D/Async nodes
    ULONG PagingBurst;                      // 0x0549: prevent Node 1 paging burst starvation
    ULONG DwmBurst;                         // 0x055E: prioritize Node 0 (DWM) over Node 2 (App)
    EG_INFLIGHT Inflight[EG_INFLIGHT_MAX];
    ULONG InflightHead, InflightTail;
    volatile LONG PteLogged, PteErrors, MapLogged;
    volatile LONG Epoch, SeenEpoch;         // W2b3: bumped by ResetFromTimeout
    volatile LONG NodeEpoch[EG_NODE_COUNT], NodeSeenEpoch[EG_NODE_COUNT]; // 0x0549: per-node ResetEngine
    volatile LONG NeedHwReset;              // 0x0549: worker-serialized GpuCpHardReset request
    volatile LONG TdrCount, TdrRecovered;   // Phase 5: hardware TDR recovery counters
    volatile LONG Overflow[EG_NODE_COUNT];
    // ---- D1b: display (only when the registry value DisplayEnable = 1 at driver load) ----
    BOOLEAN Display;                        // one VidPN source + target reported
    volatile UCHAR *Fb;                     // the boot framebuffer, write-combined
    PVOID DisplayThread;                    // referenced KTHREAD (copy + software vsync)
    volatile LONG DisplayStop;
    KEVENT DisplayWake;
    PEX_TIMER DisplayTimer;                 // K1: high-resolution vsync wake-up
    // Primary snapshot written by SetVidPnSourceAddress (any IRQL, one writer): seqlock - odd
    // while being written.  Geometry is copied, the allocation may be destroyed later.
    volatile LONG PrimarySeq;
    volatile UINT PrimarySegment;
    volatile LONGLONG PrimaryAddress;
    volatile ULONG PrimaryPitch, PrimaryWidth, PrimaryHeight;
    volatile ULONG64 PrimarySize;
    volatile LONG PrimaryNoCopy;            // D1b-4a: the shown allocation is an escape-fed primary
    volatile LONG PrimarySwapRb;            // 0x0551: D3DDDIFMT_A8B8G8R8 / X8B8G8R8 R/B swap copy
    volatile LONG Flips;                    // D1b-4a: SetVidPnSourceAddress calls
    volatile LONG CopiedSeq;
    volatile LONG SystemDisplay;            // bugcheck screen owns the framebuffer
    volatile LONG Visible;
    volatile LONG VsyncOn;                  // ControlInterrupt(CRTC_VSYNC)
    volatile LONG VsyncMpoMode;             // 0x0527: WDDM 2.7 MPO3 VSync2 notification mode
    volatile LONG MpoActive;                // 0x0527: SetVidPnSourceAddressWithMultiPlaneOverlay3 seen
    volatile ULONG MpoPlaneCount;           // 0x0528: active MPO plane count (1..DPU6_MPO_MAX_PLANES)
    volatile ULONG MpoLayerIndices[DPU6_MPO_MAX_PLANES];
    volatile LONG64 MpoPendingPresentIds[DPU6_MPO_MAX_PLANES];
    volatile LONG64 MpoLatchedPresentIds[DPU6_MPO_MAX_PLANES];
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 VsyncMpoInfo[DPU6_MPO_MAX_PLANES];
    volatile LONG PowerSuspended;           // 0x0527: clean D3/D0 sleep-wake state
    HANDLE PowerDeviceHandle;
    PVOID ConsolePowerCbReg;                // 0x0553: PoRegisterPowerSettingCallback(GUID_CONSOLE_DISPLAY_STATE)
    volatile LONG Committed;
    volatile LONG Tgt0Detached;             // 0x0552: Target 0 has no active VidPN path ("Second screen only")
    volatile LONG DispRotation;             // R1: committed path rotation (D3DKMDT_VPPR_*, 0/1 = identity)
    volatile LONG DpPrimarySeq;             // 0x054F: Source 1 (USB-C DP) primary tracking
    volatile UINT DpPrimarySegment;
    volatile LONGLONG DpPrimaryAddress;
    volatile ULONG DpPrimaryPitch, DpPrimaryWidth, DpPrimaryHeight;
    volatile ULONG64 DpPrimarySize;
    volatile LONG DpVisible;
    volatile LONG DpVsyncOn;
    volatile LONG DpCommitted;
    volatile LONG DpCloneMode;              // 0x0551: Source 0 -> Target 1 Clone Mode active
    volatile LONG DpCopiedSeq;              // 0x0550: last copied Source 1 seq
    volatile LONG DpVsyncs;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA VsyncNotify;   // own buffer: the worker owns Notify
    volatile LONG Copies, CopyFails, Vsyncs;
    // G3: worker-side window totals (see EG_HW.Perf*): dxgkrnl's view of the engine (time with a
    // submitted, not yet completed packet: what Task Manager's GPU % is built from), time packets
    // waited in our queue, preemptions, and the counters at the window start.
    ULONG64 PerfLastDone;                   // interrupt time of the last completion reported
    ULONG64 WinInflight, WinQueueWait;
    ULONG WinCompleted, WinPreempts, WinDropped;
    LONG WinSubmitBase, WinFlipBase, WinVsyncBase;
    volatile LONG PreemptLogs;
} EG_ADAPTER;

static BOOLEAN EgDpDisplayCopy(EG_ADAPTER *a, LONG *outSeq);

/* 0x0551: SM8250 GICv3 Distributor (GICD) SPI 300 self-healing (6S Pro HwHealGicSpiDirql parity). */
static VOID EgGicInit(VOID)
{
    PHYSICAL_ADDRESS pa;
    if (g_GicdMmio != NULL) {
        return;
    }
    pa.QuadPart = (LONGLONG)SM8250_GICD_PA;
    g_GicdMmio = (volatile UCHAR *)MmMapIoSpaceEx(pa, SM8250_GICD_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_GicdMmio != NULL) {
        ULONG preg = (SM8250_GIC_INTID_GPU & ~3u);
        ULONG psh = (SM8250_GIC_INTID_GPU & 3u) * 8u;
        ULONG p = (READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0400u + preg)) >> psh) & 0xFFu;
        if (p > 0u && p < 0xF0u) {
            g_GicGpuSavedPrio = p;
        }
    }
}

static VOID EgGicCleanup(VOID)
{
    if (g_GicdMmio != NULL) {
        MmUnmapIoSpace((PVOID)g_GicdMmio, SM8250_GICD_SIZE);
        g_GicdMmio = NULL;
    }
}

static VOID EgGicWaitRwpDirql(VOID)
{
    ULONG i;
    if (g_GicdMmio == NULL) {
        return;
    }
    for (i = 0; i < 1000u; i++) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)g_GicdMmio) & (1u << 31)) == 0u) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
}

static VOID EgHealGicSpiDirql(ULONG intId)
{
    ULONG reg, mask, grp, creg, csh, icfg, preg, psh, prw, curp, roff;
    ULONG64 curRt;
    if (g_GicdMmio == NULL || intId < 32u || intId >= 1020u) {
        return;
    }
    reg = (intId >> 5) * 4u;
    mask = 1u << (intId & 31u);

    WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0180u + reg), mask);
    EgGicWaitRwpDirql();

    grp = READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0080u + reg));
    if ((grp & mask) == 0u) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0080u + reg), grp | mask);
    }

    creg = (intId >> 4) * 4u;
    csh = (intId & 15u) * 2u;
    icfg = READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0C00u + creg));
    if (((icfg >> csh) & 3u) != 0u) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0C00u + creg), icfg & ~(3u << csh));
    }

    preg = (intId & ~3u);
    psh = (intId & 3u) * 8u;
    prw = READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0400u + preg));
    curp = (prw >> psh) & 0xFFu;
    if (curp >= 0xF0u) {
        ULONG targetP = (g_GicGpuSavedPrio > 0u && g_GicGpuSavedPrio < 0xF0u) ? g_GicGpuSavedPrio : 0x50u;
        prw = (prw & ~(0xFFu << psh)) | (targetP << psh);
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0400u + preg), prw);
    }

    WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0280u + reg), mask);
    if ((READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0300u + reg)) & mask) != 0u) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0380u + reg), mask);
    }
    EgGicWaitRwpDirql();

    roff = 0x6000u + intId * 8u;
    curRt = ((ULONG64)READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + roff + 4u)) << 32) |
            (ULONG64)READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + roff));
    if (curRt != 0ULL) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + roff), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + roff + 4u), 0u);
        EgGicWaitRwpDirql();
    }

    WRITE_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0100u + reg), mask);
    (VOID)READ_REGISTER_ULONG((volatile ULONG *)(g_GicdMmio + 0x0100u + reg));
    KeMemoryBarrier();
    InterlockedIncrement(&g_GicGpuHealCount);
}

static BOOLEAN EgGicHealSyncCb(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    EgHealGicSpiDirql(SM8250_GIC_INTID_GPU);
    return TRUE;
}

typedef struct _EG_PROCESS {
    HANDLE hDxgkProcess;
    ULONG64 Root[4];                        // W2b: encoded level 1 entries 0-3 (0 unused)
    volatile LONG RootBad;                  // an entry could not be resolved
    volatile LONG PagingGen;                // 0x053C: per-process TLB generation (unmap/overwrite/FLUSH_TLB)
    PEPROCESS OwnerEProc;                   // 0x0545: owning user EPROCESS for CB7 cleanup on exit
    BOOLEAN IsVmProcess;                    // 0x054E: SetVirtualMachineData (WSL2 / GPU-PV)
    BOOLEAN IsLinuxVm;
    GUID VmGuid;
    /* 0x0558: per-process RenderSeq + compositor marker.  Only integers are kept here; queued
     * and in-flight submissions never hold an EG_PROCESS pointer (no UAF after DestroyProcess). */
    ULONG ProcessId;                        // owning PID (fallback match when OwnerEProc is NULL)
    BOOLEAN IsCompositor;                   // image name is exactly "dwm.exe"
    volatile LONG LastSubmittedRenderSeq;   // last RenderSeq enqueued by this process (0 = none yet)
} EG_PROCESS;

typedef struct _EG_DEVICE {
    EG_ADAPTER *Adapter;
    HANDLE hRtDevice;
    EG_PROCESS *Process;
} EG_DEVICE;

// W2b: frame number behind each page of the aperture segment (0 = nothing mapped), kept from
// MAP_APERTURE_SEGMENT.  Page tables and allocations are addressed as aperture offsets.
#define EG_APERTURE_PAGES   (EG_APERTURE_SIZE >> PAGE_SHIFT)
static ULONG *g_Aperture;

typedef struct _EG_CONTEXT {
    EG_DEVICE *Device;
    UINT Node;
    DXGK_CREATECONTEXTFLAGS Flags;
} EG_CONTEXT;

typedef struct _EG_ALLOCATION {
    SIZE_T Size;
    volatile LONG Refs;                     // 0x0548 (W-H1): refcount (Create=1, Open++, Close/Destroy--)
    // D1b: standard allocations (shared primary / shadow / staging / GDI) describe themselves
    // through EG_STDALLOC; Pitch 0 = unknown (treated as the framebuffer pitch).
    ULONG StdType, Width, Height, Pitch, Format;
    // D1b-3a: lets DxgkDdiPresent check a device-specific allocation handle before using it.
    ULONG Magic;
    // D1b-3a: where MAP_APERTURE_SEGMENT put the allocation (page 0 of the allocation at aperture
    // page ApBase), valid while ApMapped != 0.
    volatile LONG ApMapped;
    ULONG ApBase;
    // D1b-4a: a runtime primary made by elishumd (struct elish_primary_info); its own pages are
    // never shown (the frame comes by escape), so the display copy skips it.
    BOOLEAN NoCopy;
    ULONG Rotation;                         // R9: D3DDDI_ROTATION of the mode the primary was made for
    BOOLEAN IsTopaz;                        // Phase 4: created via TOPAZGPU_ALLOC_MAGIC ('TPGA')
    BOOLEAN IsVidMmBo;                      // 0x054E: TOPAZGPU_ALLOC_VIDMM_BO
    volatile LONG Resident;                 // 0x054E: tracked via NOTIFY_RESIDENCY
    struct topazgpu_alloc Topaz;
    // 0x0544: CB7 direct-scanout binding (populated by DPIN escape, consumed ONLY in MPO3)
    volatile LONG DirectSlot;
    volatile LONG DirectIova;
    volatile LONG DirectGen;
    volatile LONG DirectFence;
    /* 0x0558: compositor handoff tracking (RedirectedFlip -> WAIT_SCANOUT_IDLE, 6S Pro parity). */
    volatile LONG PresentedDwmSubmitSeq;    // g_DwmSubmitSeq snapshot when handed to DWM
    volatile LONG RedirectedActive;         // 1 = handed to DWM, app must wait for DWM compose idle
    volatile LONG DirectDwm;                // DirectFence is the compositor's own RenderSeq (not global)
    volatile LONG DirectSubSeq;             /* 0x055H: g_DwmSubmitSeq snapshot at DPIN time */
    volatile LONG ConsumerRenderSeq;        /* 0x055I: snapshotted DWM RenderSeq once released (6S Pro ConsumerFence parity) */
    BOOLEAN IsDwmOwned;                     // created by the compositor process (MPO layer DWM tag)
    BOOLEAN IsScanout;                      // 0x055A (1.3): CPU/GPU scanout allocation -> leaf PTEs NC
} EG_ALLOCATION;
#define EG_ALLOC_MAGIC 0x434c4145u          // 'EALC'
// D1b-3a: a handle dxgkrnl passes back is one of our allocations (kernel address + magic).
static __inline EG_ALLOCATION *EgAsAlloc(HANDLE h)
{
    EG_ALLOCATION *al = (EG_ALLOCATION *)h;
    if ((ULONG_PTR)al < 0xFFFF800000000000ull || ((ULONG_PTR)al & 7) != 0) {
        return NULL;
    }
    return (al->Magic == EG_ALLOC_MAGIC) ? al : NULL;
}

// D1b: private driver data of standard allocations (DxgkDdiGetStandardAllocationDriverData ->
// DxgkDdiCreateAllocation).  Size first: EgCreateAllocation reads every allocation's size there.
#define EG_STDALLOC_MAGIC   0x44545345u     // 'ESTD'
typedef struct _EG_STDALLOC {
    ULONG64 Size;
    ULONG Magic;
    ULONG StdType, Width, Height, Pitch, Format;
} EG_STDALLOC;

// D1b: the boot framebuffer (UEFI GOP, scanned out by DPU VIG0+VIG1; D1a probe + PEP FB_*).
#define EG_FB_PA            0x9C000000ull
#define EG_FB_W             1600u
#define EG_FB_H             2560u
#define EG_FB_PITCH         6400u
#define EG_FB_SIZE          (EG_FB_PITCH * EG_FB_H)     // 0xFA0000
static ULONG g_FbHz = 120u;                 // K1: Parameters\RefreshHz (60 / 120), read in DriverEntry
#define EG_FB_HZ            g_FbHz

typedef struct _EG_ADAPTERINFO {          // DXGKQAITYPE_UMDRIVERPRIVATE, for the future UMD
    ULONG Magic;                          // 'ELGP'
    ULONG Version;
    ULONG ChipId;
} EG_ADAPTERINFO;

// ---- W2a: attach to the GPU the PEP left running, then one fill of our own --------------
#define EG_GPU_PA           0x03D00000ull
#define EG_GPU_LEN          0x40000u
#define EG_SMMU_PA          0x03DA0000ull
#define EG_SMMU_LEN         0x10000u
#define EG_GPUCC_PA         0x03D90000ull
#define EG_GPUCC_LEN        0x2000u
// D1a (2026-11-17): MDSS / DPU 6.0 (SM8250) for a read-only probe of the display UEFI left on.
// DPU = MDSS + 0x1000; SSPP VIG0-3 0x4000/0x6000/0x8000/0xA000, DMA0-3 0x24000-0x2A000, CTL0
// 0x16000 (CTL n at + n*0x1000), INTF1 (DSI) 0x6B800 (Linux dpu_hw_catalog sm8250).
#define EG_MDSS_PA          0x0AE00000ull
#define EG_MDSS_LEN         0x80000u
#define EG_DPU              0x1000u
#define EG_GX_GDSCR         0x100Cu         // bit 31: GX rail on
#define EG_SMMU_SIDR1       0x024u
#define EG_CB_TTBR0_LO      0x020u
#define EG_CB_TTBR0_HI      0x024u
#define EG_CB_FSR           0x058u
#define EG_CB_FAR_LO        0x060u
#define EG_CB_FAR_HI        0x064u
#define EG_CB_FSYNR0        0x068u
#define EG_CB_FSYNR1        0x06Cu

#define EG_RBBM_INT_CLEAR_CMD         0x0037u
#define EG_RBBM_INT_0_MASK            0x0038u
#define EG_RBBM_INT_0_STATUS          0x0201u
#define EG_RBBM_INT_AHB_ERROR         (1u << 6)
#define EG_RBBM_INT_CP_SW             (1u << 8)
#define EG_RBBM_INT_CP_HW_ERROR       (1u << 9)
#define EG_RBBM_INT_CP_PROTECTED_ERR  (1u << 10)
#define EG_RBBM_INT_CP_AHB_ERROR      (1u << 11)
#define EG_RBBM_INT_CP_CACHE_FLUSH_TS 0x00100000u
#define EG_RBBM_INT_FAULT_MASK        (EG_RBBM_INT_AHB_ERROR | EG_RBBM_INT_CP_HW_ERROR | \
                                       EG_RBBM_INT_CP_PROTECTED_ERR | EG_RBBM_INT_CP_AHB_ERROR)
#define EG_RBBM_INT_ARM_MASK          (EG_RBBM_INT_CP_CACHE_FLUSH_TS | EG_RBBM_INT_FAULT_MASK)
#define EG_RBBM_STATUS                0x0210u
#define EG_RBBM_STATUS_SHADER_ACTIVE  0x001FFC00u
#define EG_CP_RB_BASE                 0x0800u
#define EG_CP_RB_RPTR                 0x0806u
#define EG_CP_RB_WPTR                 0x0807u
#define EG_CP_HW_FAULT                0x0821u
#define EG_CP_IB1_BASE_LO             0x08B2u
#define EG_CP_IB1_BASE_HI             0x08B3u
#define EG_CP_IB1_REM_SIZE            0x08B4u
#define EG_UCHE_CLIENT_PF             0x0E19u

#define EG_PEP_RING_VA      0x01100000u
#define EG_PEP_SCRATCH_VA   0x01200000u
#define EG_PEP_FINAL_WPTR   0x67u           // after the PEP's two fills (v0.41 log)
#define EG_RING_DWORDS      0x2000u
#define EG_TEST_VA          0x40000000u     // level 1 index 1: the PEP only uses index 0
#define EG_TEST_BYTES       0x4000u         // 64 x 64 RGBA8
#define EG_PM4_ME_INIT      0x70C80008u     // first dword of the PEP's ring

#define EG_PTE_TABLE        0x3ull
#define EG_PTE_PAGE         0x3ull
#define EG_PTE_AP_UNPRIV    (1ull << 6)
#define EG_PTE_AF           (1ull << 10)

static ULONG EgGpuRead(EG_HW *hw, ULONG reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(hw->Gpu + reg * 4u));
}

static VOID EgGpuWrite(EG_HW *hw, ULONG reg, ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Gpu + reg * 4u), value);
}

static ULONG EgCbRead(EG_HW *hw, ULONG reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + reg));
}

static ULONG EgPm4Parity(ULONG v)
{
    return (0x9669u >> (0xFu & (v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^ (v >> 16) ^
                               (v >> 20) ^ (v >> 24) ^ (v >> 28)))) & 1u;
}

static ULONG EgPkt7(ULONG opcode, ULONG count)
{
    return 0x70000000u | count | (EgPm4Parity(count) << 15) | ((opcode & 0x7Fu) << 16) |
           (EgPm4Parity(opcode) << 23);
}

static ULONG EgPkt4(ULONG reg, ULONG count)
{
    return 0x40000000u | count | (EgPm4Parity(count) << 7) | ((reg & 0x3FFFFu) << 8) |
           (EgPm4Parity(reg) << 27);
}

static VOID EgRingPut(EG_HW *hw, ULONG value)
{
    hw->Ring[hw->Wptr] = value;
    hw->Wptr = (hw->Wptr + 1u) & (EG_RING_DWORDS - 1u);
}

// Map pages that belong to someone else (the PEP's tables and ring) by frame number.
// Uncached, as the PEP mapped them.
static PVOID EgMapPfns(const PFN_NUMBER *pfns, ULONG count, PMDL *mdlOut)
{
    PMDL mdl = IoAllocateMdl(NULL, count * PAGE_SIZE, FALSE, FALSE, NULL);
    PVOID va;

    if (mdl == NULL) {
        return NULL;
    }
    RtlCopyMemory(MmGetMdlPfnArray(mdl), pfns, count * sizeof(PFN_NUMBER));
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    va = MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmNonCached, NULL, FALSE, NormalPagePriority);
    if (va == NULL) {
        IoFreeMdl(mdl);
        return NULL;
    }
    *mdlOut = mdl;
    return va;
}

static VOID EgUnmapPfns(PVOID va, PMDL mdl)
{
    MmUnmapLockedPages(va, mdl);
    IoFreeMdl(mdl);
}

// W2b7: dxgkrnl writes the GPU page tables through cached CPU mappings, but the SMMU's table
// walk reads DRAM.  W2b6: the leaf PTE of the render target was not seen by the walk
// (translation fault, level 3, write, FAR 0x40001140) although the entry had been written
// before the submission; earlier runs got lucky.  Every written PTE range is now cleaned to
// DRAM.  Exported by ntoskrnl (dxgmms2 imports it too); not in the WDK headers.
NTKERNELAPI VOID KeInvalidateRangeAllCaches(PVOID BaseAddress, ULONG Length);

// The last leaf table written (cached CPU view), for the fault dump in EgHwRun.
static volatile ULONG64 *g_LeafCpu;
static ULONG64 g_LeafVaBase;

// One table entry of someone else's table page: maps the page, reads, unmaps.
static BOOLEAN EgReadTableEntries(ULONG64 tablePa, ULONG index, ULONG count, ULONG64 *out)
{
    PFN_NUMBER pfn = (PFN_NUMBER)(tablePa >> PAGE_SHIFT);
    PMDL mdl = NULL;
    ULONG64 *t = (ULONG64 *)EgMapPfns(&pfn, 1, &mdl);
    ULONG i;

    if (t == NULL) {
        return FALSE;
    }
    for (i = 0; i < count; i++) {
        out[i] = t[index + i];
    }
    EgUnmapPfns(t, mdl);
    return TRUE;
}

// Is the GPU in the state the PEP leaves it in?  GPU registers are read only when the GX
// rail is on (an unpowered read would hang the bus).
static BOOLEAN EgHwReady(EG_HW *hw, BOOLEAN talk)
{
    ULONG gx = READ_REGISTER_ULONG((volatile ULONG *)(hw->Gpucc + EG_GX_GDSCR));
    ULONG base, rptr, wptr, status;

    if (talk) {
        EgLog("hw: gx gdscr", gx);
    }
    if ((gx & 0x80000000u) == 0) {
        return FALSE;
    }
    base = EgGpuRead(hw, EG_CP_RB_BASE);
    rptr = EgGpuRead(hw, EG_CP_RB_RPTR);
    wptr = EgGpuRead(hw, EG_CP_RB_WPTR);
    status = EgGpuRead(hw, EG_RBBM_STATUS);
    if (talk) {
        EgLog("hw: cp rb base", base);
        EgLog("hw: cp rptr", rptr);
        EgLog("hw: cp wptr", wptr);
        EgLog("hw: rbbm status", status);
    }
    return base == EG_PEP_RING_VA && rptr == wptr && wptr == EG_PEP_FINAL_WPTR && status == 1;
}

static BOOLEAN EgHwAttach(EG_HW *hw)
{
    ULONG64 ttbr, e1 = 0, e2 = 0, e3[8];
    PFN_NUMBER pfn, ringPfns[8];
    ULONG i;

    hw->CbBase = (1u << (((READ_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + EG_SMMU_SIDR1)) >> 28) & 7u) + 1u)) *
                 PAGE_SIZE;
    ttbr = EgCbRead(hw, EG_CB_TTBR0_LO) | ((ULONG64)EgCbRead(hw, EG_CB_TTBR0_HI) << 32);
    EgLog("hw: bank 0 ttbr0", ttbr);
    EgLog("hw: bank 0 fsr", EgCbRead(hw, EG_CB_FSR));
    EgLogFlushNow();
    ttbr &= 0x0000FFFFFFFFF000ull;
    if (ttbr == 0) {
        return FALSE;
    }
    hw->RootPa = ttbr;
    pfn = (PFN_NUMBER)(ttbr >> PAGE_SHIFT);
    hw->Root = (ULONG64 *)EgMapPfns(&pfn, 1, &hw->RootMdl);
    if (hw->Root == NULL) {
        EgLog("hw: root table map failed", 0);
        return FALSE;
    }
    e1 = hw->Root[0];
    EgLog("hw: root[0]", e1);
    EgLog("hw: root[1]", hw->Root[1]);
    EgLogFlushNow();
    if ((e1 & 3u) != 3u ||
        !EgReadTableEntries(e1 & 0x0000FFFFFFFFF000ull, (EG_PEP_RING_VA >> 21) & 511u, 1, &e2) ||
        (e2 & 3u) != 3u ||
        !EgReadTableEntries(e2 & 0x0000FFFFFFFFF000ull, (EG_PEP_RING_VA >> 12) & 511u, 8, e3)) {
        EgLog("hw: ring walk failed, level 2 entry", e2);
        return FALSE;
    }
    for (i = 0; i < 8; i++) {
        if ((e3[i] & 3u) != 3u) {
            EgLog("hw: ring page not mapped", i);
            return FALSE;
        }
        ringPfns[i] = (PFN_NUMBER)((e3[i] & 0x0000FFFFFFFFF000ull) >> PAGE_SHIFT);
    }
    EgLog("hw: ring first page entry", e3[0]);
    hw->Ring = (ULONG *)EgMapPfns(ringPfns, 8, &hw->RingMdl);
    if (hw->Ring == NULL) {
        EgLog("hw: ring map failed", 0);
        return FALSE;
    }
    EgLog("hw: ring dword 0", hw->Ring[0]);
    if (hw->Ring[0] != EG_PM4_ME_INIT) {
        return FALSE;                       // not the PEP's ring: do not write into it
    }
    // W2b: the PEP's scratch page, where the CP writes our end-of-batch marker.
    if (!EgReadTableEntries(e1 & 0x0000FFFFFFFFF000ull, (EG_PEP_SCRATCH_VA >> 21) & 511u, 1, &e2) ||
        (e2 & 3u) != 3u ||
        !EgReadTableEntries(e2 & 0x0000FFFFFFFFF000ull, (EG_PEP_SCRATCH_VA >> 12) & 511u, 1, e3) ||
        (e3[0] & 3u) != 3u) {
        EgLog("hw: scratch walk failed", e2);
        return FALSE;
    }
    pfn = (PFN_NUMBER)((e3[0] & 0x0000FFFFFFFFF000ull) >> PAGE_SHIFT);
    hw->Scratch = (volatile ULONG *)EgMapPfns(&pfn, 1, &hw->ScratchMdl);
    if (hw->Scratch == NULL) {
        EgLog("hw: scratch map failed", 0);
        return FALSE;
    }
    EgLog("hw: scratch word 0 (PEP magic)", hw->Scratch[0]);
    // W2b2: the PEP set bank 1 to 32-bit physical output (TCR2.PASIZE 0).  Windows hands us
    // memory anywhere in RAM (up to 0x280000000 on 8 GB), so widen it to 36 bits, the SMMU's
    // limit (IDR2 OAS = 1).  The GPU is idle here; existing translations stay valid.
    {
        ULONG tcr2 = EgCbRead(hw, 0x010u);
        EgLog("hw: bank 1 tcr2 before", tcr2);
        EgLog("hw: smmu idr2", READ_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + 0x028u)));
        EgLogFlushNow();
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x010u), (tcr2 & ~7u) | 1u);
        // SM8250 LLCC: MAIR0[0]=0x44 (NC, for ring/scratch/DPU scanout), MAIR0[1]=0xF4 (INC_OWBRWA / IOMMU_LLC)
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x038u), 0x0000F444u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x618u), 0);    // TLBIALL
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x7F0u), 0);    // TLBSYNC
        for (i = 0; i < 1000 && (EgCbRead(hw, 0x7F4u) & 1u) != 0; i++) {
            KeStallExecutionProcessor(1);
        }
        EgLog("hw: bank 1 tcr2 now", EgCbRead(hw, 0x010u));
        EgLog("hw: bank 1 mair0 now", EgCbRead(hw, 0x038u));
    }
    hw->Wptr = EgGpuRead(hw, EG_CP_RB_WPTR);
    // Ensure UCHE GMEM window, CMDQ config, and GBIF SCACHE (SM8250 3 MB LLCC) are intact
    // after a650_zap.elf / CP_SET_SECURE_MODE(0).
    EgGpuWrite(hw, 0x0E0Bu, 0x00100000u);   // UCHE_GMEM_RANGE_MIN_LO
    EgGpuWrite(hw, 0x0E0Cu, 0x00000000u);   // UCHE_GMEM_RANGE_MIN_HI
    EgGpuWrite(hw, 0x0E0Du, 0x001FFFFFu);   // UCHE_GMEM_RANGE_MAX_LO
    EgGpuWrite(hw, 0x0E0Eu, 0x00000000u);   // UCHE_GMEM_RANGE_MAX_HI
    EgGpuWrite(hw, 0x0E3Cu, 0x00066906u);   // UCHE_CMDQ_CONFIG (A650)
    /* 0x0547 (G-H7): Only program GBIF_SCACHE when LLCC slice 9 is active (verified by DbyLlcInitAndActivate). */
    {
        if (DbyLlcIsGpuActive()) {
            ULONG sc0 = EgGpuRead(hw, 0x3C01u);
            ULONG sc1 = EgGpuRead(hw, 0x3C02u);
            EgLog("hw: gbif_scache_cntl0 pre", sc0);
            EgLog("hw: gbif_scache_cntl1 pre", sc1);
            if (sc1 != 0x1294A529u || (sc0 & ((0x1Fu << 10) | (1u << 8))) != 0x2500u) {
                EgGpuWrite(hw, 0x3C02u, 0x1294A529u);
                EgGpuWrite(hw, 0x3C01u, (sc0 & ~((0x1Fu << 10) | (1u << 8))) | 0x2500u);
                EgLog("hw: gbif_scache_cntl0 post", EgGpuRead(hw, 0x3C01u));
                EgLog("hw: gbif_scache_cntl1 post", EgGpuRead(hw, 0x3C02u));
            }
        } else {
            EgLog("hw: llcc slice 9 inactive, skipping gbif_scache write", 0);
        }
    }
    EgLog("hw: uche_gmem_min readback", EgGpuRead(hw, 0x0E0Bu));
    EgLog("hw: uche_gmem_max readback", EgGpuRead(hw, 0x0E0Du));
    EgLog("hw: uche_cmdq_cfg readback", EgGpuRead(hw, 0x0E3Cu));
    /* 0x054A/0x054B (G-H4a/b): Program SM8250 A650 HWCG + CP_PROTECT (infinite range in slot 47) while idle,
     * then emit CP_SET_PROTECTED_MODE(0) ONCE in the ringbuffer (exact 6S Pro hw.c:2562 parity so kernel
     * ring packets like CP_SMMU_TABLE_UPDATE run privileged while CP_APRIV_CNTL enforces CP_PROTECT in IB1/IB2). */
    GpuCpApplyBootTables(hw->Gpu);
    EgLog("hw: rbbm_clock_cntl post", EgGpuRead(hw, 0x00AEu));
    EgLog("hw: cp_protect[47] post", EgGpuRead(hw, 0x0850u + 47u));
    EgRingPut(hw, EgPkt7(0x5Fu, 1u));       // CP_SET_PROTECTED_MODE
    EgRingPut(hw, 0u);                      // 0 = disable protected mode for kernel ringbuffer
    KeMemoryBarrier();
    EgGpuWrite(hw, EG_CP_RB_WPTR, hw->Wptr);
    for (i = 0; i < 500u; i++) {
        if ((EgGpuRead(hw, EG_CP_RB_RPTR) & (EG_RING_DWORDS - 1u)) == hw->Wptr) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    EgLog("hw: cp_set_protected_mode(0) rptr/prot",
          ((ULONG64)EgGpuRead(hw, EG_CP_RB_RPTR) << 32) | (ULONG64)EgGpuRead(hw, 0x084Du));
    /* 0x054A (G-H2): Wire live GPU/GPUCC MMIO into GMU simple_ondemand DCVS thread. */
    GmuDcvsSetGpuMmio(hw->Gpu, hw->Gpucc);
    /* 0x054A/0x054B (S-H2): Record RPTR shadow status (active ring still reads MMIO CP_RB_RPTR like 6S Pro). */
    hw->RptrShadowOk = (EgGpuRead(hw, 0x0804u) == (EG_PEP_SCRATCH_VA + 0x040u)) &&
                       ((EgGpuRead(hw, 0x0802u) & (1u << 27)) == 0u);
    EgLog("hw: rptr shadow active", hw->RptrShadowOk ? 1u : 0u);
    hw->Attached = TRUE;
    EgLog("HW ATTACHED: ring and bank 0 tables found, wptr", hw->Wptr);
    EgLogFlushNow();
    return TRUE;
}

// D1b-5: hang the framebuffer (EG_FB_PA, 16 MiB = 8 x 2 MB) into the PEP's level 2 table
// (level 1 entry 0, which every submission keeps: EgHwRun only swaps entries 1-3) as block
// entries at GPU VA ELISH_FB_GPU_VA.  Only if those 8 entries are still empty.  Same attributes as
// our leaf PTEs (AttrIndx 0, unprivileged, no execute).
#define EG_FB_L2_FIRST      ((ULONG)((ELISH_FB_GPU_VA >> 21) & 511u))
// D1b-6b: 32 MiB = 2 scanout buffers (0x9C000000, 0x9D000000).
// Triple-buffer UEFI carves a 3rd 16 MiB scanout buffer (Display FB2 @ 0x9B000000..0x9C000000)
// from HLOS 3 -> 48 MiB (24 x 2 MiB L2 blocks) when verified outside OS usable RAM.
#define EG_FB_L2_COUNT_2    16u
#define EG_FB_L2_COUNT_3    24u
#define EG_FB2_PA           0x9B000000ull
#define EG_PTE_BLOCK        0x1ull
#define EG_PTE_XN_BLOCK     (1ull << 54)
static ULONG g_DisplayEnable;               // D1b: registry DisplayEnable (read in DriverEntry)
static ULONG g_FbTriple;                    // 1 if 0x9B000000..0x9C000000 is reserved outside OS RAM
static ULONG EgFbL2Count(VOID)
{
    return g_FbTriple ? EG_FB_L2_COUNT_3 : EG_FB_L2_COUNT_2;
}
static BOOLEAN EgFb2Reserved(VOID)
{
    PPHYSICAL_MEMORY_RANGE ranges;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    ranges = MmGetPhysicalMemoryRanges();
    if (ranges == NULL) {
        return FALSE;
    }
    for (i = 0; ranges[i].BaseAddress.QuadPart != 0 || ranges[i].NumberOfBytes.QuadPart != 0; i++) {
        ULONG64 start = (ULONG64)ranges[i].BaseAddress.QuadPart;
        ULONG64 end = start + (ULONG64)ranges[i].NumberOfBytes.QuadPart;
        if (start < (EG_FB2_PA + 0x1000000ull) && end > EG_FB2_PA) {
            ExFreePool(ranges);
            return FALSE;
        }
    }
    ExFreePool(ranges);
    return TRUE;
}
static ULONG64 EgFbBlock(ULONG i)
{
    ULONG64 pa = (i < EG_FB_L2_COUNT_2) ? (EG_FB_PA + ((ULONG64)i << 21))
                                        : (EG_FB2_PA + ((ULONG64)(i - EG_FB_L2_COUNT_2) << 21));
    return pa | EG_PTE_BLOCK | EG_PTE_AF | EG_PTE_AP_UNPRIV | EG_PTE_XN_BLOCK;
}

static VOID EgHwTlbFlush(EG_HW *hw)
{
    ULONG i;

    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x618u), 0);    // TLBIALL
    WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x7F0u), 0);    // TLBSYNC
    for (i = 0; i < 1000 && (EgCbRead(hw, 0x7F4u) & 1u) != 0; i++) {
        KeStallExecutionProcessor(1);
    }
}

static VOID EgHwMapFb(EG_HW *hw)
{
    ULONG64 e1;
    PFN_NUMBER pfn;
    ULONG i;

    if (!hw->Attached || hw->Root == NULL || g_DisplayEnable == 0) {
        return;
    }
    e1 = hw->Root[0];
    if ((e1 & 3u) != 3u) {
        EgLog("fbmap: root[0] not a table", e1);
        return;
    }
    pfn = (PFN_NUMBER)((e1 & 0x0000FFFFFFFFF000ull) >> PAGE_SHIFT);
    hw->FbL2 = (volatile ULONG64 *)EgMapPfns(&pfn, 1, &hw->FbL2Mdl);
    if (hw->FbL2 == NULL) {
        EgLog("fbmap: level 2 map failed", 0);
        return;
    }
    g_FbTriple = EgFb2Reserved() ? 1u : 0u;
    for (i = 0; i < EgFbL2Count(); i++) {
        if (hw->FbL2[EG_FB_L2_FIRST + i] != 0) {
            if (g_FbTriple && i >= EG_FB_L2_COUNT_2) {
                EgLog("fbmap: FB2 L2 entry in use, falling back to 2-buffer, index", EG_FB_L2_FIRST + i);
                g_FbTriple = 0u;
                break;
            }
            EgLog("fbmap: level 2 entry in use, index", EG_FB_L2_FIRST + i);
            EgLog("fbmap:   entry", hw->FbL2[EG_FB_L2_FIRST + i]);
            EgUnmapPfns((PVOID)hw->FbL2, hw->FbL2Mdl);
            hw->FbL2 = NULL;
            return;
        }
    }
    for (i = 0; i < EgFbL2Count(); i++) {
        hw->FbL2[EG_FB_L2_FIRST + i] = EgFbBlock(i);
    }
    EgHwTlbFlush(hw);
    InterlockedExchange(&hw->FbMapped, 1);
    EgLog("FBMAP: framebuffer mapped for the GPU at va", ELISH_FB_GPU_VA);
    EgLog("fbmap:   first block entry", EgFbBlock(0));
    EgLog("fbmap:   triple buffer active (0x9B000000)", g_FbTriple);
}

// Still in place?  (Nobody else should touch these entries; checked before each answer.)
static BOOLEAN EgHwFbOk(EG_HW *hw)
{
    ULONG i;

    if (!hw->FbMapped || hw->FbL2 == NULL) {
        return FALSE;
    }
    for (i = 0; i < EgFbL2Count(); i++) {
        if (hw->FbL2[EG_FB_L2_FIRST + i] != EgFbBlock(i)) {
            return FALSE;
        }
    }
    return TRUE;
}

// Bugcheck / display handed back: pull the blocks so no GPU work can draw over the screen.
static VOID EgHwUnmapFb(EG_HW *hw)
{
    ULONG i;

    if (InterlockedExchange(&hw->FbMapped, 0) == 0 || hw->FbL2 == NULL) {
        return;
    }
    for (i = 0; i < EgFbL2Count(); i++) {
        hw->FbL2[EG_FB_L2_FIRST + i] = 0;
    }
    EgHwTlbFlush(hw);
}

// D1b-6b: double buffering.  elishumd blits a frame into the buffer that is NOT scanned out, then
// asks for a flip: both source pipes of the boot screen (VIG0 = left half, VIG1 = right half; same
// base address, VIG1 offset by its SRC_XY) get the other buffer's address and the active CTL(s)
// get CTL_FLUSH = VIG0|VIG1 (bits 0, 1); the DPU latches the double-buffered SSPP registers at the
// next frame start and clears the flush bits - that is "flip done" (Linux dpu_encoder_phys_vid
// wait_for_commit_done polls CTL_FLUSH == 0).  Register map: Linux dpu_6_0_sm8250.h / dpu_hw_ctl.c /
// dpu_hw_sspp.c; DPU = MDSS 0x0AE00000 + 0x1000; CTL_n at 0x1000 + n * 0x200, VIG0 0x4000, VIG1
// 0x6000; SSPP_SRC0_ADDR 0x14; CTL_TOP 0x14, CTL_FLUSH 0x18, CTL_INTF_ACTIVE 0xF4,
// CTL_FETCH_PIPE_ACTIVE 0xFC.  Buffer 0 is the boot framebuffer every CPU path (escape present,
// primary copy, Present blt, bugcheck screen) writes, so they flip back to it first.
#define EG_FB1_PA           (EG_FB_PA + 0x1000000ull)
#define EG_DPU_CTL_PAGE_PA  0x0AE02000ull           // DPU + 0x1000
#define EG_DPU_VIG0_PAGE_PA 0x0AE05000ull           // DPU + 0x4000
#define EG_DPU_VIG1_PAGE_PA 0x0AE07000ull           // DPU + 0x6000
#define EG_SSPP_SRC0_ADDR   0x14u
#define EG_CTL_TOP          0x14u
#define EG_CTL_FLUSH        0x18u
#define EG_CTL_INTF_ACTIVE  0xF4u
#define EG_CTL_FETCH_ACTIVE 0xFCu
#define EG_FLIP_FLUSH_BITS  0x3u                    // SSPP VIG0 | VIG1
static volatile UCHAR *g_DpuCtl, *g_DpuVig0, *g_DpuVig1;
static ULONG g_FlipCtl[2];                          // offsets of the active CTLs in the CTL page
static ULONG g_FlipCtls;
static volatile LONG g_FlipState;                   // 0 untried, 2 setting up, 1 ok, -1 refused
static volatile LONG g_FbFront;                     // buffer programmed last (latched or pending)
static volatile LONG g_FlipTimeouts;
static volatile LONG g_Flips;
static PEX_TIMER g_FlipTimer;
static KEVENT g_FlipEv;

static VOID EgFlipTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    UNREFERENCED_PARAMETER(Context);
    KeSetEvent(&g_FlipEv, IO_NO_INCREMENT, FALSE);
}

#define DPU_RD(b, o)        READ_REGISTER_ULONG((volatile ULONG *)((b) + (o)))
#define DPU_WR(b, o, v)     WRITE_REGISTER_ULONG((volatile ULONG *)((b) + (o)), (v))

static DPU6_MPO_HW g_Dpu6Mpo;

static BOOLEAN EgFlipInit(VOID)
{
    PHYSICAL_ADDRESS pa;
    ULONG n, v0, v1;

    if (g_FlipState == 1) {
        return TRUE;
    }
    if (g_FlipState != 0 || InterlockedCompareExchange(&g_FlipState, 2, 0) != 0) {
        return FALSE;
    }
    pa.QuadPart = (LONGLONG)EG_DPU_CTL_PAGE_PA;
    g_DpuCtl = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)EG_DPU_VIG0_PAGE_PA;
    g_DpuVig0 = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)EG_DPU_VIG1_PAGE_PA;
    g_DpuVig1 = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_DpuCtl == NULL || g_DpuVig0 == NULL || g_DpuVig1 == NULL) {
        EgLog("flip: dpu map failed", 0);
        InterlockedExchange(&g_FlipState, -1);
        return FALSE;
    }
    v0 = DPU_RD(g_DpuVig0, EG_SSPP_SRC0_ADDR);
    v1 = DPU_RD(g_DpuVig1, EG_SSPP_SRC0_ADDR);
    EgLog("flip: vig0 / vig1 src0 addr", ((ULONG64)v0 << 32) | v1);
    EgLogFlushNow();
    g_FlipCtls = 0;
    for (n = 0; n < 6; n++) {
        ULONG o = n * 0x200u;
        ULONG intf = DPU_RD(g_DpuCtl, o + EG_CTL_INTF_ACTIVE);
        ULONG fetch = DPU_RD(g_DpuCtl, o + EG_CTL_FETCH_ACTIVE);
        ULONG top = DPU_RD(g_DpuCtl, o + EG_CTL_TOP);
        ULONG flush = DPU_RD(g_DpuCtl, o + EG_CTL_FLUSH);
        EgLog("flip: ctl", n);
        EgLog("flip:   intf active / fetch active", ((ULONG64)intf << 32) | fetch);
        EgLog("flip:   top / flush", ((ULONG64)top << 32) | flush);
        if ((intf & 0x6u) != 0 && g_FlipCtls < 2) {      // INTF_1 / INTF_2 (the two DSI links)
            g_FlipCtl[g_FlipCtls++] = o;
        }
    }
    EgLog("flip: active ctls", g_FlipCtls);
    EgLogFlushNow();
    if (v0 != (ULONG)EG_FB_PA || v1 != (ULONG)EG_FB_PA || g_FlipCtls == 0) {
        EgLog("flip: not the expected boot screen setup, double buffering refused", 0);
        InterlockedExchange(&g_FlipState, -1);
        return FALSE;
    }
    KeInitializeEvent(&g_FlipEv, NotificationEvent, FALSE);
    g_FlipTimer = ExAllocateTimer(EgFlipTimerCb, NULL, EX_TIMER_HIGH_RESOLUTION);
    Dpu6MpoInit(&g_Dpu6Mpo, g_DpuCtl, g_FlipCtl, g_FlipCtls,
                g_DpuVig0, g_DpuVig1, EG_FB_W, EG_FB_H, EgLog);
    InterlockedExchange(&g_FbFront, 0);
    InterlockedExchange(&g_FlipState, 1);
    return TRUE;
}

static BOOLEAN EgFlipPending(VOID)
{
    ULONG i;
    /* 0x0545 (C3): Check ONLY the flush bits actually written (0x3 for single-plane VIG0|VIG1,
     * DPU6_FLUSH_ALL_MPO only when multi-plane is engaged). Reading unused DMA/LM/CTL bits left
     * single-plane flips stuck pending until timeout. */
    ULONG mask = g_Dpu6Mpo.MultiPlaneEngaged ? DPU6_FLUSH_ALL_MPO : EG_FLIP_FLUSH_BITS;

    for (i = 0; i < g_FlipCtls; i++) {
        if ((DPU_RD(g_DpuCtl, g_FlipCtl[i] + EG_CTL_FLUSH) & mask) != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

// any IRQL (also the bugcheck path): program buffer b, latched at the next frame start
static VOID EgFlipWrite(ULONG b)
{
    ULONG i;
    ULONG addr = (ULONG)((b == 2u && g_FbTriple) ? EG_FB2_PA : (b ? EG_FB1_PA : EG_FB_PA));

    if (g_Dpu6Mpo.MultiPlaneEngaged) {
        Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, addr);
        InterlockedExchange(&g_FbFront, (LONG)b);
        InterlockedIncrement(&g_Flips);
        return;
    }
    DPU_WR(g_DpuVig0, EG_SSPP_SRC0_ADDR, addr);
    DPU_WR(g_DpuVig1, EG_SSPP_SRC0_ADDR, addr);
    KeMemoryBarrier();
    for (i = 0; i < g_FlipCtls; i++) {
        DPU_WR(g_DpuCtl, g_FlipCtl[i] + EG_CTL_FLUSH, EG_FLIP_FLUSH_BITS);
    }
    InterlockedExchange(&g_FbFront, (LONG)b);
    InterlockedIncrement(&g_Flips);
}

// wait until the last flip latched; sleeps with 250us high-res timer at PASSIVE_LEVEL (0% CPU spin)
static ULONG EgFlipWait(ULONG maxUs)
{
    LARGE_INTEGER freq, t0, t1;
    ULONG elapsed = 0;

    if (!EgFlipPending()) {
        return 0;
    }
    t0 = KeQueryPerformanceCounter(&freq);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && g_FlipTimer != NULL) {
        EXT_SET_PARAMETERS params;
        ExInitializeSetTimerParameters(&params);
        while (EgFlipPending()) {
            t1 = KeQueryPerformanceCounter(NULL);
            elapsed = (ULONG)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
            if (elapsed >= maxUs) {
                InterlockedIncrement(&g_FlipTimeouts);
                return ~0u;
            }
            KeClearEvent(&g_FlipEv);
            ExSetTimer(g_FlipTimer, -5000LL, 0, &params);   // 0x0520: 500 us high-res sleep (5x fewer IRQs)
            KeWaitForSingleObject(&g_FlipEv, Executive, KernelMode, FALSE, NULL);
        }
        t1 = KeQueryPerformanceCounter(NULL);
        return (ULONG)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
    }
    while (EgFlipPending()) {
        if (elapsed >= maxUs) {
            InterlockedIncrement(&g_FlipTimeouts);
            return ~0u;
        }
        KeStallExecutionProcessor(25);
        elapsed += 25;
    }
    return elapsed;
}

// CPU paths write buffer 0: make sure it is the one on screen (passive callers)
static VOID EgFbFront0(VOID)
{
    if (g_FlipState != 1) {
        return;
    }
    if (g_FbFront != 0) {
        EgFlipWait(20000);
        EgFlipWrite(0);
        EgFlipWait(20000);
        EgLog("flip: back to buffer 0 for a CPU write", 0);
    }
}

// D1b-6a / Stage 1: shared DPU INTF_1 (DSI 0) hardware timing & frame/line counters.
// Absolute address = MDSS 0x0AE00000 + DPU 0x1000 + INTF_1 0x6A800 (INTF_2 0x6B000).
// Only INTF_1 / INTF_2 are touched, and only after their timing engines read as enabled.
#define EG_INTF1_PAGE_PA     0x0AE6B000ull
#define EG_INTF1_OFS         0x800u
#define EG_INTF2_PAGE_PA     0x0AE6C000ull
#define EG_INTF2_OFS         0x000u
#define EG_DSI0_PAGE_PA      0x0AE94000ull
#define EG_DSI1_PAGE_PA      0x0AE96000ull
#define EG_DSI6G_CTRL        0x0004u
#define EG_DSI6G_STATUS      0x0008u
#define EG_DSI6G_FIFO_STATUS 0x000Cu
#define EG_DSI6G_VID_TOTAL   0x002Cu
#define EG_DSI6G_CMD_DMA     0x003Cu
#define EG_DSI6G_DMA_LEN     0x004Cu
#define EG_DSI6G_TRIG_CTRL   0x0084u
#define EG_DSI6G_SW_TRIG     0x0090u
#define EG_DSI6G_SCHED_CTRL  0x0100u
#define EG_DSI6G_SCHED_CTRL2 0x0104u
#define EG_DSI6G_INT_CTRL    0x0110u
#define EG_DSI6G_TPG_CTRL    0x015Cu
#define EG_DSI6G_TPG_INIT    0x017Cu
#define EG_DSI6G_TPG_STATUS  0x01DCu
#define EG_DSI6G_TIMING_FL   0x01E4u
#define EG_DSI6G_TIMING_DB   0x01E8u
#define EG_DSI6G_TPG_RESET   0x01ECu
#define EG_CTL_INTF_FLUSH    0x0110u
#define EG_INTF_TE_EN        0x000u
#define EG_INTF_HSYNC_CTL    0x008u
#define EG_INTF_VSYNC_PERIOD 0x00Cu
#define EG_INTF_V_START      0x01Cu
#define EG_INTF_V_END        0x024u
#define EG_INTF_FLC_EN       0x0A8u
#define EG_INTF_FRAME_COUNT  0x0ACu
#define EG_INTF_LINE_COUNT   0x0B0u
#define EG_INTF_PROG_FETCH   0x170u

static volatile UCHAR *g_Intf1;
static volatile UCHAR *g_Intf2;
static volatile LONG g_Intf1State;          // 0 untried, 2 setting up, 1 ok, -1 refused
static ULONG g_Intf1Htotal, g_Intf1Vtotal, g_Intf1Vstart, g_Intf1Vend;

static __forceinline VOID EgIntf1ReadPos(ULONG *outFrame, ULONG *outLine);

static VOID EgDsiResetCmdFifo(volatile UCHAR *dsi)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi + EG_DSI6G_TPG_CTRL), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi + EG_DSI6G_TPG_RESET), 1u);
    KeStallExecutionProcessor(5);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi + EG_DSI6G_TPG_RESET), 0u);
}

static BOOLEAN EgDsiSendBroadcastHsDcs(volatile UCHAR *dsi0, volatile UCHAR *dsi1,
                                       const ULONG *pkt, ULONG dwordCount, ULONG schedLine)
{
    volatile UCHAR *ctrls[2] = { dsi1, dsi0 }; // slave first, master second
    ULONG origCtrl0, origCtrl1, origTrig0, origTrig1, origInt0, origInt1;
    ULONG byteLen = dwordCount * 4u, c, k, poll, ln = 0, fr = 0;
    BOOLEAN done = FALSE;

    origCtrl0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_CTRL));
    origCtrl1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_CTRL));
    origTrig0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TRIG_CTRL));
    origTrig1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TRIG_CTRL));
    origInt0  = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_INT_CTRL));
    origInt1  = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_INT_CTRL));
    EgLog("hz120: dsi0/1 ctrl", ((ULONG64)origCtrl0 << 32) | origCtrl1);

    // Ensure CMD_MODE_EN (bit 2) is enabled for in-VFP HS DCS transmission
    if ((origCtrl0 & 4u) == 0) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_CTRL), origCtrl0 | 4u);
    }
    if ((origCtrl1 & 4u) == 0) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_CTRL), origCtrl1 | 4u);
    }
    // SW DMA trigger (DMA_TRIGGER = 4) and clear stale CMD_DMA_DONE (bit 0)
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TRIG_CTRL), (origTrig0 & ~7u) | 4u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TRIG_CTRL), (origTrig1 & ~7u) | 4u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_INT_CTRL), (origInt0 & ~0x01110101u) | 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_INT_CTRL), (origInt1 & ~0x01110101u) | 1u);

    for (c = 0; c < 2u; c++) {
        volatile UCHAR *d = ctrls[c];
        BOOLEAN isMaster = (d == dsi0);
        ULONG dma;
        EgDsiResetCmdFifo(d);
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_SCHED_CTRL2), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_SCHED_CTRL), (1u << 28) | (schedLine & 0xFFFFu));
        // CMD_DMA_TPG_EN (bit 1) | TPG_DMA_FIFO_MODE (bit 2) | CMD_DMA_PATTERN_SEL=3 (bits 17:16)
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_TPG_CTRL), (1u << 1) | (1u << 2) | (3u << 16));
        for (k = 0; k < dwordCount; k++) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_TPG_INIT), pkt[k]);
        }
        if ((dwordCount & 1u) != 0) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_TPG_INIT), 0u);
        }
        dma = READ_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_CMD_DMA));
        dma |= (1u << 31);                                     // BROADCAST_EN
        if (isMaster) dma |= (1u << 30); else dma &= ~(1u << 30); // IS_MASTER
        dma &= ~(1u << 29);                                    // WC_SEL = 0
        dma |= (1u << 28);                                     // EMBEDDED_MODE
        dma &= ~(1u << 26);                                    // LOW_POWER = 0 (HS mode)
        dma &= ~(1u << 24);                                    // PACKET_TYPE = 0
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_CMD_DMA), dma);
        WRITE_REGISTER_ULONG((volatile ULONG *)(d + EG_DSI6G_DMA_LEN), byteLen);
    }
    KeMemoryBarrier();

    // Dual-DSI broadcast trigger order: slave (DSI1) first, then master (DSI0)
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_SW_TRIG), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_SW_TRIG), 1u);

    for (poll = 0; poll < 5000u; poll++) {
        ULONG ic0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_INT_CTRL));
        ULONG ic1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_INT_CTRL));
        ULONG st0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_STATUS));
        ULONG st1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_STATUS));
        if ((ic0 & 1u) != 0 && (ic1 & 1u) != 0 && (st0 & 2u) == 0 && (st1 & 2u) == 0) {
            done = TRUE;
            break;
        }
        KeStallExecutionProcessor(10);
    }
    EgIntf1ReadPos(&fr, &ln);
    EgLog("hz120: dsi dcs done / line", ((ULONG64)(done ? 1u : 0u) << 32) | ln);
    EgLog("hz120: dsi dcs st0 / st1",
          ((ULONG64)READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_STATUS)) << 32) |
          READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_STATUS)));

    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_SCHED_CTRL), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_SCHED_CTRL), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_INT_CTRL), (origInt0 & ~0x01110101u) | 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_INT_CTRL), (origInt1 & ~0x01110101u) | 1u);
    EgDsiResetCmdFifo(dsi0);
    EgDsiResetCmdFifo(dsi1);
    return done;
}

// Seamless hardware 60 Hz -> 120 Hz DFPS switch (SM8550-style dual-DSI6G + DPU two-level CTL flush
// + DBY-W09 NT36523 HS-mode MIPI DCS 0x2A/0x23=0x0D broadcast on VFP line 1). Does not touch the clock tree.
static VOID EgIntfTryPanel120Hz(ULONG hs1, ULONG vp1)
{
    // Stock DBY-W09 NT36523 120 Hz switch (Page 0x2A, reg 0x23 = 0x0D; 60 Hz = 0x0C):
    // { 0xFF, 0x2A }, { 0xFB, 0x01 }, { 0x23, 0x0D }, { 0xFF, 0x10 }
    static const ULONG kDbyCmd120[8] = {
        0x40390002u, 0xFFFF2AFFu,
        0x40390002u, 0xFFFF01FBu,
        0x40390002u, 0xFFFF0D23u,
        0xC0390002u, 0xFFFF10FFu
    };
    PHYSICAL_ADDRESS pa2, dpa0, dpa1, cpa;
    volatile UCHAR *dsi0 = NULL, *dsi1 = NULL, *ctl = NULL;
    BOOLEAN unmapCtl = FALSE, dcsDone = FALSE;
    ULONG te2, hs2, vp2, vpNew, newVtotal, pf1, pf2, pfNew;
    ULONG dsiTot0, dsiTot1, newDsiTot, f0, ln0, f1, ln1, tries, n, flushApplied = 0;
    LARGE_INTEGER delay;

    if (g_FbHz != 120u || g_DbyCrashGuarded || g_Intf1Vtotal < 5000u || g_Intf1Vtotal > 6200u) {
        return;
    }
    newVtotal = g_Intf1Vtotal / 2u;
    vpNew = newVtotal * g_Intf1Htotal;
    if (newVtotal <= g_Intf1Vend + 8u) {
        EgLog("hz120: target vtotal too small for active end, skipped", newVtotal);
        return;
    }
    pa2.QuadPart = (LONGLONG)EG_INTF2_PAGE_PA;
    g_Intf2 = (volatile UCHAR *)MmMapIoSpaceEx(pa2, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_Intf2 == NULL) {
        EgLog("hz120: intf2 map failed", 0);
        return;
    }
    g_Intf2 += EG_INTF2_OFS;
    te2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_TE_EN));
    hs2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_HSYNC_CTL));
    vp2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_VSYNC_PERIOD));
    pf1 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_PROG_FETCH));
    pf2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_PROG_FETCH));
    EgLog("hz120: intf2 te / hsync", ((ULONG64)te2 << 32) | hs2);
    EgLog("hz120: intf1/2 prog_fetch", ((ULONG64)pf1 << 32) | pf2);
    if (hs2 != hs1 || vp2 != vp1) {
        EgLog("hz120: intf2 mismatch, skipped", 0);
        return;
    }
    dpa0.QuadPart = (LONGLONG)EG_DSI0_PAGE_PA;
    dpa1.QuadPart = (LONGLONG)EG_DSI1_PAGE_PA;
    dsi0 = (volatile UCHAR *)MmMapIoSpaceEx(dpa0, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    dsi1 = (volatile UCHAR *)MmMapIoSpaceEx(dpa1, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (dsi0 == NULL || dsi1 == NULL) {
        EgLog("hz120: dsi0/1 map failed", 0);
        if (dsi0) MmUnmapIoSpace((PVOID)dsi0, PAGE_SIZE);
        if (dsi1) MmUnmapIoSpace((PVOID)dsi1, PAGE_SIZE);
        return;
    }
    dsiTot0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL));
    dsiTot1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL));
    EgLog("hz120: dsi0/1 vid_total", ((ULONG64)dsiTot0 << 32) | dsiTot1);
    EgLogFlushNow();
    if (((dsiTot0 >> 16) + 1u) != g_Intf1Vtotal || ((dsiTot1 >> 16) + 1u) != g_Intf1Vtotal) {
        EgLog("hz120: dsi vid_total mismatch, skipped", dsiTot0);
        MmUnmapIoSpace((PVOID)dsi0, PAGE_SIZE);
        MmUnmapIoSpace((PVOID)dsi1, PAGE_SIZE);
        return;
    }
    newDsiTot = ((newVtotal - 1u) << 16) | (dsiTot0 & 0xFFFFu);
    pfNew = ((g_Intf1Vend + 1u) * g_Intf1Htotal) + 1u;

    ctl = g_DpuCtl;
    if (ctl == NULL) {
        cpa.QuadPart = (LONGLONG)EG_DPU_CTL_PAGE_PA;
        ctl = (volatile UCHAR *)MmMapIoSpaceEx(cpa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        unmapCtl = (ctl != NULL);
    }

    // Step 1: Wait until scanout is safely inside the active area (far from VBlank boundary)
    for (tries = 0; tries < 200; tries++) {
        EgIntf1ReadPos(&f0, &ln0);
        if (ln0 >= g_Intf1Vstart + 100u && ln0 <= g_Intf1Vend - 400u) {
            break;
        }
        KeStallExecutionProcessor(100);
    }

    // Step 2: Arm double-buffered DSI0/DSI1 VID_TOTAL for the upcoming VSync
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL), newDsiTot);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_FL), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL), newDsiTot);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_FL), 1u);

    // Step 3: Program INTF_1 / INTF_2 timing + SM8250 DPU v6.0 two-level CTL_INTF_FLUSH + BIT(31)
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD), vpNew);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_VSYNC_PERIOD), vpNew);
    if (pf1 != 0 && pf1 >= vpNew) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_PROG_FETCH), pfNew);
    }
    if (pf2 != 0 && pf2 >= vpNew) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_PROG_FETCH), pfNew);
    }
    KeMemoryBarrier();
    if (ctl != NULL) {
        for (n = 0; n < 6; n++) {
            ULONG o = n * 0x200u;
            ULONG intf = DPU_RD(ctl, o + EG_CTL_INTF_ACTIVE);
            if ((intf & 0x6u) != 0) {
                DPU_WR(ctl, o + EG_CTL_INTF_FLUSH, intf & 0x6u);
                DPU_WR(ctl, o + EG_CTL_FLUSH, (1u << 31));
                flushApplied |= (intf & 0x6u);
            }
        }
        KeMemoryBarrier();
    }

    // Step 3.5: Broadcast NT36523 120 Hz HS-mode DCS command on VFP line 1 (activeEnd + 1 = 2802)
    // so DDIC latches 120 Hz internal timing on the exact same VSync edge as DSI0/1 + DPU INTF1/2.
    dcsDone = EgDsiSendBroadcastHsDcs(dsi0, dsi1, kDbyCmd120, 8u, g_Intf1Vend + 1u);

    // Step 4: Wait for Frame 1 VSync wrap (line < 200) then clear DSI TIMING_DB_MODE
    for (tries = 0; tries < 250; tries++) {
        EgIntf1ReadPos(&f1, &ln1);
        if (f1 != f0 && ln1 >= 1u && ln1 < 200u) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 0u);
    KeMemoryBarrier();

    // Step 5: Measure real frame rate over 100 ms (~12 frames at 120 Hz, ~6 at 60 Hz)
    EgIntf1ReadPos(&f0, &ln0);
    delay.QuadPart = -1000000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    EgIntf1ReadPos(&f1, &ln1);
    {
        ULONG df = f1 - f0;
        ULONG rbDsi0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL));
        EgLog("hz120: ctl intf_flush / dframe(100ms)", ((ULONG64)flushApplied << 32) | df);
        EgLog("hz120: dsi0 vid_total rb", rbDsi0);
        EgLogFlushNow();
        if (!dcsDone || df == 0) {
            // Revert immediately if DCS failed or timing engine stalled (prevents black screen)
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 1u);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL), dsiTot0);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_FL), 1u);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 1u);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL), dsiTot1);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_FL), 1u);
            WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD), vp1);
            WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_VSYNC_PERIOD), vp1);
            if (pf1 != 0) WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_PROG_FETCH), pf1);
            if (pf2 != 0) WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_PROG_FETCH), pf2);
            if (ctl != NULL && flushApplied != 0) {
                for (n = 0; n < 6; n++) {
                    ULONG o = n * 0x200u;
                    ULONG intf = DPU_RD(ctl, o + EG_CTL_INTF_ACTIVE);
                    if ((intf & 0x6u) != 0) {
                        DPU_WR(ctl, o + EG_CTL_INTF_FLUSH, intf & 0x6u);
                        DPU_WR(ctl, o + EG_CTL_FLUSH, (1u << 31));
                    }
                }
            }
            KeMemoryBarrier();
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 0u);
            WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 0u);
            EgLog("hz120: REVERTED due to stalled frame count", vp1);
            EgLogFlushNow();
        } else if (df >= 9u) {
            g_Intf1Vtotal = newVtotal;
            g_ActiveHz = 120u;
            EgLog("hz120: TRUE 120Hz ACTIVE! vtotal", g_Intf1Vtotal);
            EgLogFlushNow();
        } else {
            g_ActiveHz = 60u;
            EgLog("hz120: stayed at 60Hz (dframe<9), keeping vtotal", g_Intf1Vtotal);
            EgLogFlushNow();
        }
    }
    if (unmapCtl && ctl != NULL) {
        MmUnmapIoSpace((PVOID)ctl, PAGE_SIZE);
    }
    MmUnmapIoSpace((PVOID)dsi0, PAGE_SIZE);
    MmUnmapIoSpace((PVOID)dsi1, PAGE_SIZE);
}

// 0x054C: Dynamic 60 Hz <-> 120 Hz hardware DFPS switch for DBY-W09 NT36523 (gated by DfpsEnable).
static BOOLEAN EgIntfSwitchPanelHz(ULONG targetHz)
{
    static const ULONG kDbyCmd120[8] = {
        0x40390002u, 0xFFFF2AFFu,
        0x40390002u, 0xFFFF01FBu,
        0x40390002u, 0xFFFF0D23u,
        0xC0390002u, 0xFFFF10FFu
    };
    static const ULONG kDbyCmd60[8] = {
        0x40390002u, 0xFFFF2AFFu,
        0x40390002u, 0xFFFF01FBu,
        0x40390002u, 0xFFFF0C23u,
        0xC0390002u, 0xFFFF10FFu
    };
    PHYSICAL_ADDRESS dpa0, dpa1, cpa;
    volatile UCHAR *dsi0 = NULL, *dsi1 = NULL, *ctl = NULL;
    BOOLEAN unmapCtl = FALSE, dcsDone = FALSE;
    ULONG newVtotal, vpOld, vpNew, pf1, pf2, pfNew;
    ULONG dsiTot0, dsiTot1, newDsiTot, f0, ln0, f1, ln1, tries, n, flushApplied = 0;

    if (g_DbyCrashGuarded || g_Intf1 == NULL || g_Intf2 == NULL ||
        g_Intf1Htotal == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    if (targetHz == 120u) {
        if (g_Intf1Vtotal >= 2500u && g_Intf1Vtotal <= 3100u) {
            g_ActiveHz = 120u;
            return TRUE;
        }
        if (g_Intf1Vtotal < 5000u || g_Intf1Vtotal > 6200u) {
            return FALSE;
        }
        newVtotal = g_Intf1Vtotal / 2u;
    } else if (targetHz == 60u) {
        if (g_Intf1Vtotal >= 5000u && g_Intf1Vtotal <= 6200u) {
            g_ActiveHz = 60u;
            return TRUE;
        }
        if (g_Intf1Vtotal < 2500u || g_Intf1Vtotal > 3100u) {
            return FALSE;
        }
        newVtotal = g_Intf1Vtotal * 2u;
    } else {
        return FALSE;
    }
    if (newVtotal <= g_Intf1Vend + 8u) {
        return FALSE;
    }

    dpa0.QuadPart = (LONGLONG)EG_DSI0_PAGE_PA;
    dpa1.QuadPart = (LONGLONG)EG_DSI1_PAGE_PA;
    dsi0 = (volatile UCHAR *)MmMapIoSpaceEx(dpa0, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    dsi1 = (volatile UCHAR *)MmMapIoSpaceEx(dpa1, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (dsi0 == NULL || dsi1 == NULL) {
        if (dsi0 != NULL) MmUnmapIoSpace((PVOID)dsi0, PAGE_SIZE);
        if (dsi1 != NULL) MmUnmapIoSpace((PVOID)dsi1, PAGE_SIZE);
        return FALSE;
    }
    dsiTot0 = READ_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL));
    dsiTot1 = READ_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL));
    vpOld = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD));
    pf1 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_PROG_FETCH));
    pf2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_PROG_FETCH));
    vpNew = newVtotal * g_Intf1Htotal;
    newDsiTot = ((newVtotal - 1u) << 16) | (dsiTot0 & 0xFFFFu);
    pfNew = ((g_Intf1Vend + 1u) * g_Intf1Htotal) + 1u;

    ctl = g_DpuCtl;
    if (ctl == NULL) {
        cpa.QuadPart = (LONGLONG)EG_DPU_CTL_PAGE_PA;
        ctl = (volatile UCHAR *)MmMapIoSpaceEx(cpa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        unmapCtl = (ctl != NULL);
    }

    for (tries = 0; tries < 200; tries++) {
        EgIntf1ReadPos(&f0, &ln0);
        if (ln0 >= g_Intf1Vstart + 100u && ln0 <= g_Intf1Vend - 400u) {
            break;
        }
        KeStallExecutionProcessor(100);
    }

    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL), newDsiTot);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_FL), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 1u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL), newDsiTot);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_FL), 1u);

    WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD), vpNew);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_VSYNC_PERIOD), vpNew);
    if (pf1 != 0 && pf1 >= vpNew) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_PROG_FETCH), pfNew);
    }
    if (pf2 != 0 && pf2 >= vpNew) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_PROG_FETCH), pfNew);
    }
    KeMemoryBarrier();
    if (ctl != NULL) {
        for (n = 0; n < 6; n++) {
            ULONG o = n * 0x200u;
            ULONG intf = DPU_RD(ctl, o + EG_CTL_INTF_ACTIVE);
            if ((intf & 0x6u) != 0) {
                DPU_WR(ctl, o + EG_CTL_INTF_FLUSH, intf & 0x6u);
                DPU_WR(ctl, o + EG_CTL_FLUSH, (1u << 31));
                flushApplied |= (intf & 0x6u);
            }
        }
        KeMemoryBarrier();
    }

    dcsDone = EgDsiSendBroadcastHsDcs(
        dsi0, dsi1, (targetHz == 120u) ? kDbyCmd120 : kDbyCmd60, 8u, g_Intf1Vend + 1u);

    for (tries = 0; tries < 250; tries++) {
        EgIntf1ReadPos(&f1, &ln1);
        if (f1 != f0 && ln1 >= 1u && ln1 < 200u) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 0u);
    KeMemoryBarrier();

    if (dcsDone) {
        g_Intf1Vtotal = newVtotal;
        g_ActiveHz = targetHz;
        EgLog("dfps: switched panel Hz / vtotal", ((ULONG64)targetHz << 32) | newVtotal);
    } else {
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 1u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_VID_TOTAL), dsiTot0);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_FL), 1u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 1u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_VID_TOTAL), dsiTot1);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_FL), 1u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD), vpOld);
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf2 + EG_INTF_VSYNC_PERIOD), vpOld);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi0 + EG_DSI6G_TIMING_DB), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dsi1 + EG_DSI6G_TIMING_DB), 0u);
        EgLog("dfps: switch reverted (dcs failed), targetHz", targetHz);
    }
    if (unmapCtl && ctl != NULL) {
        MmUnmapIoSpace((PVOID)ctl, PAGE_SIZE);
    }
    MmUnmapIoSpace((PVOID)dsi0, PAGE_SIZE);
    MmUnmapIoSpace((PVOID)dsi1, PAGE_SIZE);
    return dcsDone;
}

// Stage 3A (SM8550-style apps_smmu Stage-1 scatter-gather CB for MDSS):
// Atomically switches MDSS SMR[slot] (SM8250: SMR[4] = 0x84020820 -> CB4) during VBlank
// to a clean unused Context Bank with AArch64 4KB Stage-1 translation:
//   L1[0,2,3]: 1 GiB NC identity blocks (keeps 0x99/9A/9B000000 3-buffer scanout 1:1 glitch-free)
//   L1[1]:     1 GiB dynamic scatter-gather aperture (0x40000000..0x7FFFFFFF) for zero-copy Primaries
// Automatically rolls back to ABL's original S2CR if CB_FSR reports any fault.
#define EG_APPS_SMMU_PA         0x15000000ull
#define EG_APPS_SMMU_SZ         0x00100000u
#define EG_MDSS_PTE_L1_BLOCK_NC 0x0060000000000641ull
#define EG_MDSS_PTE_L3_PAGE_NC  0x0060000000000643ull
#define EG_MDSS_SMMU_TCR_39B_NC 0x80802019u
#define EG_MDSS_SMMU_TCR2_36B   0x00038011u
#define EG_MDSS_SMMU_SCTLR_S1   0x00001167u
#define EG_MDSS_DIRECT_SLOTS    4u
#define EG_MDSS_DIRECT_L2_COUNT 8u              // 8 x 2 MiB = 16 MiB (4096 pages, covers 1600x2560x4)

typedef struct _EG_MDSS_DIRECT_ENTRY {
    PEPROCESS Process;
    ULONGLONG CpuVa;
    ULONG     Pages;
    PMDL      Mdl;
    ULONG64   LastUsedSeq;
    volatile LONG PinGen;
    BOOLEAN   InUse;
} EG_MDSS_DIRECT_ENTRY;

static volatile UCHAR *g_AppsSmmu;
static ULONG g_MdssSmmuCbOff;
static ULONG g_MdssSmmuSlot;
static ULONG g_MdssSmmuOrigS2cr;
static ULONG g_MdssSmmuCbIdx;
static ULONG g_MdssSmmuPgSize;
static ULONGLONG *g_MdssL1Va;
static ULONGLONG g_MdssL1Pa;
static ULONGLONG *g_MdssL2Va;
static ULONGLONG g_MdssL2Pa;
static ULONGLONG *g_MdssL3Va[EG_MDSS_DIRECT_SLOTS][EG_MDSS_DIRECT_L2_COUNT];
static ULONGLONG g_MdssL3Pa[EG_MDSS_DIRECT_SLOTS][EG_MDSS_DIRECT_L2_COUNT];
/* 0x0528/0x054A (D-C2b): Double-buffered 3-plane CB7 MPO L3 pools at IOVA 0x50000000 / 0x52000000 / 0x54000000 */
static ULONGLONG *g_MdssMpoL3Va[DPU6_MPO_MAX_PLANES][2][EG_MDSS_DIRECT_L2_COUNT];
static ULONGLONG g_MdssMpoL3Pa[DPU6_MPO_MAX_PLANES][2][EG_MDSS_DIRECT_L2_COUNT];
static ULONG g_MdssMpoL3Bank[DPU6_MPO_MAX_PLANES];
static BOOLEAN g_MdssMpoL3Ready;
static ULONG g_MdssDirectSlot;
static volatile LONG g_MdssDirectFlips;
static volatile LONG g_MdssSmmuStage1;
static EG_MDSS_DIRECT_ENTRY g_MdssDirectCache[EG_MDSS_DIRECT_SLOTS];
static ULONG64 g_MdssDirectSeq;
static LONG g_MdssDirectActiveSlot = -1;
static KEVENT g_MdssDirectLock;
static volatile LONG g_MdssDirectUserFlips;
static volatile LONG g_MdssDirectUserMisses;
static volatile LONG g_MdssDirectUserFails;
static volatile LONG g_MdssDirectLastErr;
static volatile LONG g_EflpFlips;
/* 0x0557: WAIT_SCANOUT_IDLE WDDM-allocation path counters (packed into one perf line). */
static volatile LONG g_WaitScanCalls;
static volatile LONG g_WaitScanAllocs;
static volatile LONG g_WaitScanWaited;
static volatile LONG g_WaitScanTimeouts;

static VOID EgMdssSmmuTlbiCb(VOID)
{
    ULONG n;
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x618u), 0); // CB_TLBIASID / TLBIALL
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x7F0u), 0); // CB_TLBSYNC
    for (n = 0; n < 100000u; n++) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x7F4u)) & 1u) == 0) {
            break;
        }
    }
}

static VOID EgSetupMdssSmmuStage1(VOID)
{
    PHYSICAL_ADDRESS pa, lo, hi, bound;
    ULONG idr0, idr1, numSmr, numCb, pgSize, numPage, cbBase;
    ULONG cbUsed[4] = { 0, 0, 0, 0 };
    ULONG mdssSlot = 0xFFFFFFFFu, origS2cr = 0, cbIdx = 0xFFFFFFFFu;
    ULONG i, n, tries, f0, ln0, cbFsr, gfsr;
    LARGE_INTEGER delay;

    if (g_DbyCrashGuarded || g_MdssSmmuStage1 != 0) {
        return;
    }
    pa.QuadPart = (LONGLONG)EG_APPS_SMMU_PA;
    g_AppsSmmu = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_APPS_SMMU_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_AppsSmmu == NULL) {
        EgLog("msmmu: map failed", 0);
        return;
    }
    idr0 = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x020u));
    idr1 = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x024u));
    numSmr = idr0 & 0xFFu;
    numCb = idr1 & 0xFFu;
    pgSize = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    numPage = 1u << (((idr1 >> 28) & 7u) + 1u);
    cbBase = numPage * pgSize;
    EgLog("msmmu: idr0 / idr1", ((ULONG64)idr0 << 32) | idr1);
    if (idr0 == 0 || idr0 == 0xFFFFFFFFu || (idr0 & (1u << 30)) == 0 ||
        numSmr == 0 || numSmr > 128u || numCb < 4u || numCb > 128u ||
        cbBase + pgSize > EG_APPS_SMMU_SZ) {
        EgLog("msmmu: unsupported geom", cbBase);
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
        return;
    }
    for (i = 0; i < numSmr; i++) {
        ULONG smr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0800u + 4u * i));
        ULONG s2cr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * i));
        if ((smr & 0x80000000u) != 0) {
            ULONG id = smr & 0x7FFFu;
            ULONG mask = (smr >> 16) & 0x7FFFu;
            if (((s2cr >> 16) & 3u) == 0) {
                ULONG cb = s2cr & 0xFFu;
                if (cb < 128u) {
                    cbUsed[cb >> 5] |= (1u << (cb & 31u));
                }
            }
            if (mdssSlot == 0xFFFFFFFFu &&
                ((((0x0820u ^ id) & ~(mask | 0x0402u)) == 0) ||
                 (((0x0821u ^ id) & ~(mask | 0x0400u)) == 0))) {
                mdssSlot = i;
                origS2cr = s2cr;
                EgLog("msmmu: found mdss slot / smr", ((ULONG64)i << 32) | smr);
                EgLog("msmmu:   orig s2cr / cb", ((ULONG64)s2cr << 32) | (s2cr & 0xFFu));
            }
        }
    }
    if (mdssSlot == 0xFFFFFFFFu) {
        EgLog("msmmu: mdss smr not found", 0);
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
        return;
    }
    for (i = 1u; i < numCb; i++) {
        ULONG off, sctlr, fsr, cbar, cba2r;
        if ((cbUsed[i >> 5] & (1u << (i & 31u))) != 0) {
            continue;
        }
        if (cbBase + (i + 1u) * pgSize > EG_APPS_SMMU_SZ) {
            break;
        }
        off = cbBase + i * pgSize;
        sctlr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + off + 0x00u));
        fsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + off + 0x58u));
        cbar = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + pgSize + 4u * i));
        cba2r = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + pgSize + 0x800u + 4u * i));
        if ((sctlr & 0x61u) == 0 && (fsr & ~0x400u) == 0 && cbar == 0 && cba2r == 0) {
            cbIdx = i;
            break;
        }
    }
    if (cbIdx == 0xFFFFFFFFu) {
        EgLog("msmmu: no free CB found", numCb);
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
        return;
    }
    lo.QuadPart = 0x80000000LL;
    hi.QuadPart = 0xFFFFFFFFLL;
    bound.QuadPart = 0;
    g_MdssL1Va = (ULONGLONG *)MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bound, MmWriteCombined);
    g_MdssL2Va = (ULONGLONG *)MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bound, MmWriteCombined);
    if (g_MdssL1Va == NULL || g_MdssL2Va == NULL) {
        EgLog("msmmu: L1/L2 alloc failed", 0);
        if (g_MdssL1Va) { MmFreeContiguousMemory(g_MdssL1Va); g_MdssL1Va = NULL; }
        if (g_MdssL2Va) { MmFreeContiguousMemory(g_MdssL2Va); g_MdssL2Va = NULL; }
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
        return;
    }
    g_MdssL1Pa = (ULONGLONG)MmGetPhysicalAddress(g_MdssL1Va).QuadPart;
    g_MdssL2Pa = (ULONGLONG)MmGetPhysicalAddress(g_MdssL2Va).QuadPart;
    RtlZeroMemory(g_MdssL1Va, PAGE_SIZE);
    RtlZeroMemory(g_MdssL2Va, PAGE_SIZE);
    g_MdssL1Va[0] = 0x00000000ull | EG_MDSS_PTE_L1_BLOCK_NC;
    g_MdssL1Va[1] = g_MdssL2Pa    | 0x3ull;
    g_MdssL1Va[2] = 0x80000000ull | EG_MDSS_PTE_L1_BLOCK_NC;
    g_MdssL1Va[3] = 0xC0000000ull | EG_MDSS_PTE_L1_BLOCK_NC;
    KeMemoryBarrier();

    g_MdssSmmuSlot = mdssSlot;
    g_MdssSmmuOrigS2cr = origS2cr;
    g_MdssSmmuCbOff = cbBase + cbIdx * pgSize;
    g_MdssSmmuCbIdx = cbIdx;
    g_MdssSmmuPgSize = pgSize;

    // Program our clean Stage-1 CB before switching S2CR
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x00u), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x04u), 0); // 0x054A (D-H10): CB_ACTLR=0 (no speculative prefetch)
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + pgSize + 0x800u + 4u * cbIdx), 1u); // CBA2R = AArch64
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + pgSize + 4u * cbIdx), 0x0001F300u | (cbIdx & 0xFFu));
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x10u), EG_MDSS_SMMU_TCR2_36B);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x20u), (ULONG)(g_MdssL1Pa & 0xFFFFFFFFull));
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x24u), (ULONG)(g_MdssL1Pa >> 32));
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x28u), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x2Cu), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x30u), EG_MDSS_SMMU_TCR_39B_NC);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x34u), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x38u), 0x0000FF44u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x3Cu), 0);
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u), 0xFFFFFFFFu);
    EgMdssSmmuTlbiCb();
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x00u), EG_MDSS_SMMU_SCTLR_S1);
    KeMemoryBarrier();

    // Wait for VBlank (zero SSPP DMA in flight) before atomically switching S2CR[mdssSlot]
    for (tries = 0; tries < 250; tries++) {
        EgIntf1ReadPos(&f0, &ln0);
        if (ln0 >= g_Intf1Vend + 20u && ln0 + 50u < g_Intf1Vtotal) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * mdssSlot), cbIdx);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x007Cu), 0);  // TLBIALLNSNH
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0070u), 0);  // TLBGSYNC
    for (n = 0; n < 100000u; n++) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0074u)) & 1u) == 0) {
            break;
        }
    }

    // Let live MDP scan out at least 1 full frame through our Stage-1 page table
    delay.QuadPart = -250000LL;             // 25 ms (~1.5 frames at 60 Hz)
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    gfsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x048u));
    cbFsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u));
    if ((cbFsr & ~0x400u) != 0) {
        ULONG farLo = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x60u));
        ULONG farHi = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x64u));
        // Roll back immediately to ABL's original CB
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * mdssSlot), origS2cr);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x007Cu), 0);
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0070u), 0);
        for (n = 0; n < 100000u; n++) {
            if ((READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0074u)) & 1u) == 0) {
                break;
            }
        }
        EgLog("msmmu: STAGE1 FAULT -> ROLLED BACK cb / fsr", ((ULONG64)cbIdx << 32) | cbFsr);
        EgLog("msmmu:   far", ((ULONG64)farHi << 32) | farLo);
        EgLogFlushNow();
        MmFreeContiguousMemory(g_MdssL1Va); g_MdssL1Va = NULL;
        MmFreeContiguousMemory(g_MdssL2Va); g_MdssL2Va = NULL;
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
        return;
    }
    // Pre-allocate 2 ping-pong L3 page-table pools (2 x 8 x 4 KB = 64 KB) for zero-copy 16 MB Primary scanout
    {
        ULONG sl, l2i;
        BOOLEAN l3Ok = TRUE;
        for (sl = 0; sl < EG_MDSS_DIRECT_SLOTS && l3Ok; sl++) {
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                g_MdssL3Va[sl][l2i] = (ULONGLONG *)MmAllocateContiguousMemorySpecifyCache(
                    PAGE_SIZE, lo, hi, bound, MmWriteCombined);
                if (g_MdssL3Va[sl][l2i] == NULL) {
                    l3Ok = FALSE;
                    break;
                }
                g_MdssL3Pa[sl][l2i] = (ULONGLONG)MmGetPhysicalAddress(g_MdssL3Va[sl][l2i]).QuadPart;
                RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                // Slot 0: L2[0..7] -> IOVA 0x40000000..0x40FFFFFF
                // Slot 1: L2[16..23] -> IOVA 0x42000000..0x42FFFFFF
                g_MdssL2Va[sl * 16u + l2i] = g_MdssL3Pa[sl][l2i] | 0x3ull;
            }
        }
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();
        EgLog("msmmu: direct zero-copy L3 pools ready", l3Ok ? 1u : 0u);
    }
    // 0x0528/0x054A/0x0555: Double-buffered 3-plane CB7 MPO L3 pools with DISTINCT IOVA banks:
    //   Bank 0: L2[128..135], L2[144..151], L2[160..167] -> IOVA 0x50000000, 0x52000000, 0x54000000
    //   Bank 1: L2[176..183], L2[192..199], L2[208..215] -> IOVA 0x56000000, 0x58000000, 0x5A000000
    // Permanently mapping both banks ensures populating the inactive bank NEVER mutates live scanout IOVA!
    {
        ULONG pl, bk, l2i;
        BOOLEAN mpoOk = TRUE;
        for (pl = 0; pl < DPU6_MPO_MAX_PLANES && mpoOk; pl++) {
            g_MdssMpoL3Bank[pl] = 0u;
            for (bk = 0; bk < 2u && mpoOk; bk++) {
                for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                    g_MdssMpoL3Va[pl][bk][l2i] = (ULONGLONG *)MmAllocateContiguousMemorySpecifyCache(
                        PAGE_SIZE, lo, hi, bound, MmWriteCombined);
                    if (g_MdssMpoL3Va[pl][bk][l2i] == NULL) {
                        mpoOk = FALSE;
                        break;
                    }
                    g_MdssMpoL3Pa[pl][bk][l2i] = (ULONGLONG)MmGetPhysicalAddress(g_MdssMpoL3Va[pl][bk][l2i]).QuadPart;
                    RtlZeroMemory(g_MdssMpoL3Va[pl][bk][l2i], PAGE_SIZE);
                }
            }
            if (mpoOk) {
                for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                    g_MdssL2Va[128u + pl * 16u + l2i] = g_MdssMpoL3Pa[pl][0][l2i] | 0x3ull;
                    g_MdssL2Va[176u + pl * 16u + l2i] = g_MdssMpoL3Pa[pl][1][l2i] | 0x3ull;
                }
            }
        }
        g_MdssMpoL3Ready = mpoOk;
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();
        EgLog("msmmu: mpo3 double-buffered L3 pools ready", mpoOk ? 1u : 0u);
    }
    InterlockedExchange(&g_MdssSmmuStage1, 1);
    EgLog("msmmu: STAGE1 ACTIVE cb / vblank_line", ((ULONG64)cbIdx << 32) | ln0);
    EgLog("msmmu:   l1Pa", g_MdssL1Pa);
    EgLog("msmmu:   gfsr / cbFsr", ((ULONG64)gfsr << 32) | cbFsr);
    EgLogFlushNow();
}

// 0x053F: Verify/restore apps_smmu CB7 and INTF_1 counters after S0ix / D0 wake
static VOID EgMdssSmmuEnsureActive(VOID)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (g_AppsSmmu != NULL && g_MdssSmmuStage1 != 0 && g_MdssL1Pa != 0 && g_MdssSmmuPgSize != 0) {
        KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
        if (g_AppsSmmu != NULL && g_MdssSmmuStage1 != 0) {
            ULONG sctlr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x00u));
            ULONG s2cr  = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * g_MdssSmmuSlot));
            if (sctlr != 0xFFFFFFFFu && s2cr != 0xFFFFFFFFu &&
                ((sctlr & 1u) == 0 || (s2cr & 0xFFu) != g_MdssSmmuCbIdx || ((s2cr >> 16) & 3u) != 0)) {
                ULONG n, tries, f0, ln0;
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x00u), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x04u), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuPgSize + 0x800u + 4u * g_MdssSmmuCbIdx), 1u);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuPgSize + 4u * g_MdssSmmuCbIdx),
                                     0x0001F300u | (g_MdssSmmuCbIdx & 0xFFu));
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x10u), EG_MDSS_SMMU_TCR2_36B);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x20u), (ULONG)(g_MdssL1Pa & 0xFFFFFFFFull));
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x24u), (ULONG)(g_MdssL1Pa >> 32));
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x28u), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x2Cu), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x30u), EG_MDSS_SMMU_TCR_39B_NC);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x34u), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x38u), 0x0000FF44u);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x3Cu), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u), 0xFFFFFFFFu);
                EgMdssSmmuTlbiCb();
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x00u), EG_MDSS_SMMU_SCTLR_S1);
                KeMemoryBarrier();
                /* 0x054A (D-H10): Wait for VBlank before switching S2CR on D0 wake to avoid mid-line DMA fault. */
                if (g_Intf1State == 1 && g_Intf1 != NULL && g_Intf1Vtotal > g_Intf1Vend) {
                    for (tries = 0; tries < 250; tries++) {
                        EgIntf1ReadPos(&f0, &ln0);
                        if (ln0 >= g_Intf1Vend + 20u && ln0 + 50u < g_Intf1Vtotal) {
                            break;
                        }
                        KeStallExecutionProcessor(100);
                    }
                }
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * g_MdssSmmuSlot), g_MdssSmmuCbIdx);
                KeMemoryBarrier();
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x007Cu), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0070u), 0);
                for (n = 0; n < 100000u; n++) {
                    if ((READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0074u)) & 1u) == 0) {
                        break;
                    }
                }
                EgLog("msmmu: D0 restored CB7 sctlr/s2cr", ((ULONG64)sctlr << 32) | s2cr);
            }
        }
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
    }
    if (g_Intf1State == 1 && g_Intf1 != NULL) {
        ULONG te = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_TE_EN));
        if (te != 0xFFFFFFFFu && (te & 1u) != 0) {
            ULONG flc = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FLC_EN));
            if (flc != 0xFFFFFFFFu && (flc & 3u) != 3u) {
                WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FLC_EN), flc | 3u);
                EgLog("scan: D0 re-enabled intf1 flc, was", flc);
            }
        }
    }
}

// Stage 3B: zero-copy scatter-gather MDP scanout of a 1600x2560 aperture Primary directly via
// apps_smmu Stage-1 (IOVA 0x40000000 / 0x42000000), eliminating the 16 MB CPU RtlCopyMemory.
static volatile LONG g_MdssDirectMode = 0;
static volatile LONG g_DfpBusy = 0;     /* atomic try-lock around DPU arm MMIO */
static BOOLEAN EgMdssDirectIsSlotProtected(LONG sl);

static BOOLEAN EgMdssDirectScanout(ULONG firstPage, ULONG pages)
{
    ULONG sl, i, l2i, iova, cbFsr;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_MdssSmmuStage1 == 0 || g_AppsSmmu == NULL || pages == 0 ||
        pages > EG_MDSS_DIRECT_L2_COUNT * 512u || g_MdssL3Va[0][0] == NULL ||
        g_MdssL3Va[1][0] == NULL || !EgFlipInit()) {
        return FALSE;
    }
    /* 0x0547 (D-C7): Coordinate with user DirectFlip slots 0/1 under g_MdssDirectLock + g_DfpBusy
     * and wait for CTL_FLUSH latch BEFORE overwriting L3 PTEs. */
    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    sl = g_MdssDirectSlot ^ 1u;
    if (EgMdssDirectIsSlotProtected((LONG)sl) || EgFlipWait(20000) == ~0u) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return FALSE;
    }
    if (InterlockedCompareExchange(&g_DfpBusy, 1, 0) != 0) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return FALSE;
    }
    if (g_MdssDirectCache[sl].InUse) {
        InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
        if (g_MdssDirectCache[sl].Mdl != NULL) {
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssL3Va[sl][l2i] != NULL) {
                    RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                }
            }
            KeMemoryBarrier();
            EgMdssSmmuTlbiCb();
            MmUnlockPages(g_MdssDirectCache[sl].Mdl);
            IoFreeMdl(g_MdssDirectCache[sl].Mdl);
            g_MdssDirectCache[sl].Mdl = NULL;
        }
        g_MdssDirectCache[sl].InUse = FALSE;
        g_MdssDirectCache[sl].Process = NULL;
        g_MdssDirectCache[sl].CpuVa = 0;
        g_MdssDirectCache[sl].Pages = 0;
    }
    for (i = 0; i < pages; i++) {
        PFN_NUMBER pfn = g_Aperture[firstPage + i];
        if (pfn == 0) {
            InterlockedExchange(&g_DfpBusy, 0);
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            return FALSE;
        }
        g_MdssL3Va[sl][i >> 9][i & 511u] = ((ULONG64)pfn << PAGE_SHIFT) | EG_MDSS_PTE_L3_PAGE_NC;
    }
    for (i = pages; i < EG_MDSS_DIRECT_L2_COUNT * 512u; i++) {
        g_MdssL3Va[sl][i >> 9][i & 511u] = 0ull;
    }
    KeMemoryBarrier();
    EgMdssSmmuTlbiCb();
    iova = 0x40000000u + sl * 0x02000000u;
    DPU_WR(g_DpuVig0, EG_SSPP_SRC0_ADDR, iova);
    DPU_WR(g_DpuVig1, EG_SSPP_SRC0_ADDR, iova);
    KeMemoryBarrier();
    for (i = 0; i < g_FlipCtls; i++) {
        DPU_WR(g_DpuCtl, g_FlipCtl[i] + EG_CTL_FLUSH, EG_FLIP_FLUSH_BITS);
    }
    InterlockedExchange(&g_FbFront, -1);
    g_MdssDirectSlot = sl;
    InterlockedExchange(&g_MdssDirectMode, 0);
    InterlockedExchange(&g_DfpBusy, 0);
    cbFsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u));
    if ((cbFsr & ~0x400u) != 0) {
        EgLog("msmmu: direct scanout fault, disabling! fsr", cbFsr);
        EgLogFlushNow();
        InterlockedExchange(&g_MdssSmmuStage1, 0);
        EgFlipWrite(0);
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return FALSE;
    }
    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
    if (InterlockedIncrement(&g_MdssDirectFlips) <= 4) {
        EgLog("msmmu: zero-copy direct primary flip iova", iova);
        EgLogFlushNow();
    }
    return TRUE;
}

/* 0x0541: Hardware-latched WDDM VSync flip tracking (strictly aligned with Xiaomi Adreno740-KMD
 * disp.c + disp_flip_sync.h: snapshot PresentIds + INTF_1 frame counter + CTL_FLUSH mask at arm
 * time, never overwrite the active scanout slot, and never hold g_MdssDirectLock across EgFlipWait). */
static volatile LONG g_MdssDirectArmed = 0;
static volatile LONG g_MdssDirectPending = 0;
/* 0x055H: g_MdssDirectHoldTicks replaced by g_MdssDirectArmHoldTicks / g_MdssDirectPendHoldTicks */
static LONGLONG      g_MdssDirectArmedAddr = 0;
static LONGLONG      g_MdssDirectLatchedAddr = 0;
static LONG          g_MdssDirectQueuedSlot = -1;
static LONG          g_MdssDirectPrevActiveSlot = -1;
static LONG          g_MdssDirectSuperseded[4] = { -1, -1, -1, -1 };
static ULONG         g_MdssDirectSupCount = 0;
static volatile LONG g_MdssDirectArmedFrame = 0;
static volatile LONG g_MdssDirectArmedFlushMask = 0;
static volatile LONG g_MdssDirectArmSeq = 0;
static volatile LONG g_MdssDirectArmSeqGen = 0;
static LONG64        g_MdssDirectArmedPresentIds[DPU6_MPO_MAX_PLANES];
static volatile LONG g_MdssDirectArmedPidCount = 0;
static volatile LONG g_MdssDirectArmedPidValid = 0;
static volatile LONG g_MdssDirectArmedPidLayer = 0;
/* 0x0558: 1 = the currently armed flip belongs to the compositor (DWM); consumed only when
 * EgVsyncLatchedAddress() confirms that armed snapshot was latched by hardware. */
static volatile LONG g_MdssDirectArmedDwm = 0;
/* 0x0558: g_DwmSubmitSeq snapshot taken when a compositor flip is ARMED.  The latch-confirm
 * path publishes THIS value as g_DwmLastFlipSubmitSeq (not the then-current submit seq), so a
 * DWM submit that happened after the arm is never mis-attributed to the older latched flip. */
static volatile LONG g_MdssDirectArmedDwmSeq = 0;
static volatile LONG g_MdssDirectArmedDwmRenderSeq = 0; /* 0x055I: armed DWM frame RenderSeq */
static volatile LONG64 g_DwmFlipSnapshot = 0;           /* 0x055I: high32=subSeq, low32=dwmRenderSeq */
static volatile LONG g_RedirectedProducerWatermark = 0; /* 0x055I: highest App RenderSeq already handed to DWM */
static volatile LONG g_CausalBarrierHits = 0;           /* 0x055I: times Node 2 overtook Node 0 to preserve App->DWM order */

static __forceinline BOOLEAN EgConsumerReleased(LONG baseline, LONG64 flipSnap)
{
    UINT fSeq = (UINT)((ULONGLONG)flipSnap >> 32);
    UINT fRender = (UINT)((ULONGLONG)flipSnap & 0xFFFFFFFFull);
    return (fRender != 0u && (LONG)(fSeq - (UINT)baseline) > 0) ? TRUE : FALSE;
}

static __forceinline VOID EgAdvanceRedirectedWatermark(LONG prodSeq)
{
    LONG cur;
    if (prodSeq == 0) {
        return;
    }
    for (;;) {
        cur = InterlockedCompareExchange(&g_RedirectedProducerWatermark, 0, 0);
        if (cur != 0 && (LONG)((UINT)prodSeq - (UINT)cur) <= 0) {
            return;
        }
        if (InterlockedCompareExchange(&g_RedirectedProducerWatermark, prodSeq, cur) == cur) {
            return;
        }
    }
}

/* 0x0545/0x0547 (C1/C2/C5/W-C1): Serialized odd/even seqlock g_DfpGen + atomic g_DfpJobId +
 * atomic g_DfpBusy try-lock so writers NEVER interleave or leave g_DfpGen odd. */
static KSPIN_LOCK    g_DfpWriteLock;
static volatile LONG g_DfpWriteLockInit = 0;
static volatile LONG g_DfpInit = 0;
static volatile LONG g_DfpStop = 0;
static volatile LONG g_DfpHasJob = 0;
static volatile LONG g_DfpGen = 0;      /* even = stable, odd = writer active */
static volatile LONG g_DfpJobId = 0;
static volatile LONG g_DfpJobIdGen = 0;
static ULONG         g_DfpSlot = 0;
static ULONG         g_DfpIova = 0;
static UINT          g_DfpFence = 0;
static volatile LONG g_DfpFenceDwm = 0;     /* 0x0558: g_DfpFence is DWM's own RenderSeq */
static LONG          g_DfpDwmSubSeq = 0;    /* 0x055H: frame-owned g_DwmSubmitSeq snapshot */
static LONG          g_DfpEpoch = 0;
static LONGLONG      g_DfpPrimAddr = 0;
static PEPROCESS     g_DfpProc = NULL;
static ULONGLONG     g_DfpCpuVa = 0;
static EG_ADAPTER   *g_DfpAdapter = NULL;
static KEVENT        g_DfpWakeEvent;
static KDPC          g_DfpWakeDpc;
static volatile LONG g_DfpWakeQueued, g_DfpWakeDelivered;
static KDEFERRED_ROUTINE EgDfpWakeDpcRoutine;
static VOID EgDfpWakeDpcRoutine(PKDPC dpc, PVOID ctx, PVOID arg1, PVOID arg2)
{
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(arg1);
    UNREFERENCED_PARAMETER(arg2);
    if (g_DfpInit && !g_DfpStop && g_DfpHasJob) {
        InterlockedIncrement(&g_DfpWakeDelivered);
        KeSetEvent(&g_DfpWakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID EgDfpKickPublishedJob(VOID)
{
    if (!g_DfpInit || g_DfpStop) return;
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        KeSetEvent(&g_DfpWakeEvent, IO_NO_INCREMENT, FALSE);
    } else if (KeInsertQueueDpc(&g_DfpWakeDpc, NULL, NULL)) {
        InterlockedIncrement(&g_DfpWakeQueued);
    }
}
static PVOID         g_DfpThread = NULL;
static volatile LONG g_DfpAsyncFlips = 0;
static volatile LONG g_DfpAsyncTimeouts = 0;
static volatile LONG g_DfpAsyncSuperseded = 0;
static volatile LONG g_DfpLatchTimeouts = 0;
static volatile LONG g_DfpMpoImmediate = 0;
static volatile LONG g_DfpMpoDeferred = 0;
static volatile LONG g_DfpPinMode = 0;
static volatile LONG64 g_DfpPresentId = 0;
static volatile LONG g_DfpHasPresentId = 0;
static volatile LONG g_DfpExpectPinGen = 0;

/* 0x055H (Defense 1): Dedicated high-res timer for VBlank 160-line PROG_FETCH avoidance
 * inside EgDirectFlipThreadProc (mirrors 6S Pro disp.c:8773 g_MpoFlushTimer / g_MpoFlushEvt). */
static KEVENT        g_DfpVblankEvent;
static PEX_TIMER     g_DfpVblankTimer = NULL;
static volatile LONG g_DfpVblankDefers = 0;
static volatile LONG g_DfpVblankBypasses = 0;
static volatile LONG g_VsyncArmedPromotedWhilePending = 0;
static volatile LONG g_MdssDirectArmHoldTicks = 0;
static volatile LONG g_MdssDirectPendHoldTicks = 0;

static EXT_CALLBACK EgDfpVblankTimerCb;
static VOID EgDfpVblankTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    UNREFERENCED_PARAMETER(Context);
    KeSetEvent(&g_DfpVblankEvent, IO_NO_INCREMENT, FALSE);
}

/* ===================== 0x0558: compositor (DWM) sync state =============================
 * Port of the 6S Pro msm.c:92-272 DWM compose state machine:
 *  - g_DwmSubmitSeq: bumps for every DWM 3D/async submission that carries an IB list.
 *  - g_DwmLastFlipSubmitSeq: snapshot of g_DwmSubmitSeq taken when a DWM flip is CONFIRMED
 *    hardware-latched (EgVsyncLatchedAddress -> EgDpuIsFlipLatched true -> promote).
 *  - g_DwmLastRenderSeq / g_DwmLastCompletedRenderSeq: DWM's latest 3D submit RenderSeq and its
 *    own completion watermark, advanced when that exact inflight slot retires -- NOT when the
 *    global contiguous RenderSeqCompleted catches up with older/later App submissions.
 *  - g_DwmLastSubmitQpc / g_DwmLastFlipQpc: 150 ms "DWM is active" gate.
 *  - g_DwmComposeEvent: NotificationEvent slept on by non-DWM WAIT_SCANOUT_IDLE waiters and
 *    woken by EgDwmNotifyCompositorFlip (directly at <= DISPATCH_LEVEL, via DPC above it).
 * IRQL rules: the event is only ever set at <= DISPATCH_LEVEL (DPC or direct).  No waiter
 * touches any spinlock above DISPATCH_LEVEL; waits happen at PASSIVE_LEVEL with a timeout. */
static KSPIN_LOCK        g_DwmComposeLock;
static KEVENT            g_DwmComposeEvent;
static KDPC              g_DwmComposeWakeDpc;
static volatile LONG     g_DwmComposeReady = 0;
static volatile LONG     g_DwmComposeInited = 0;
static volatile LONG     g_DwmSubmitSeq = 1;
static volatile LONG     g_DwmLastFlipSubmitSeq = 1;
static volatile LONG     g_DwmLastRenderSeq = 0;
static volatile LONG     g_DwmLastCompletedRenderSeq = 0;
static volatile LONG64   g_DwmLastSubmitQpc = 0;
static volatile LONG64   g_DwmLastFlipQpc = 0;
static volatile LONG     g_DwmLastRing0Fence = 0;   /* latest DWM GPU submit RenderSeq (ring0 fence surrogate) */

/* 0x0558: diagnostics for the new sync paths (packed into perf lines). */
static volatile LONG g_DwmWaitCalls = 0;        /* EgWaitDwmComposeIdle entries for a redirected alloc */
static volatile LONG g_DwmWaitWaited = 0;       /* entries that actually slept on g_DwmComposeEvent */
static volatile LONG g_DwmWaitTimeouts = 0;     /* entries that hit the timeout budget */
static volatile LONG g_DwmWaitSeqDelta = 0;     /* sum of positive (flipSeq - baseline) observed */
static volatile LONG g_DwmPresentMarks = 0;     /* EgPresent(RedirectedFlip) handoff marks */
static volatile LONG g_DwmProduceWaits = 0;     /* EgPresent waited for the producer's own RenderSeq */
static volatile LONG g_DwmProduceTmos = 0;      /* ... and that wait returned FALSE */

/* 0x0558: per-process registry used ONLY to look up the CURRENT process's EG_PROCESS from
 * DPIN / RedirectedFlip / CreateAllocation.  EG_PROCESS pointers live here (added in
 * EgCreateProcess, removed under the same spinlock in EgDestroyProcess before the pool is freed);
 * lookups copy integers under the lock and never hand a pointer out.  Queued/in-flight
 * submissions keep only RenderSeq/IsCompositor integers -> no UAF after process exit. */
/* 0x0559: ring-safe diagnostics.  All are cumulative; take deltas between the 30 s perf
 * windows.  They go into perf: lines so they survive the KEEP/ring log split. */
static volatile LONG g_CreateProcCalls = 0;        /* DxgkDdiCreateProcess entries */
static volatile LONG g_DestroyProcCalls = 0;       /* DxgkDdiDestroyProcess entries */
static volatile LONG g_ProcTableUsed = 0;          /* live entries in g_ProcTable */
static volatile LONG g_ProcTableFull = 0;          /* EgProcTableAdd had no free slot */
static volatile LONG g_CompositorPid = 0;          /* PID of the last IsCompositor process */
static volatile LONG g_NonDwmGpuSubmits = 0;       /* IbCount>0, owner is not the compositor */
static volatile LONG g_DwmSubmitsNode[EG_NODE_COUNT];   /* DWM IbCount>0 submits per node */
static volatile LONG g_WaitScanCallerDwm = 0;      /* WAIT_SCANOUT_IDLE escapes from dwm.exe */
static volatile LONG g_WaitScanCallerNonDwm = 0;   /* WAIT_SCANOUT_IDLE escapes from others */
static volatile LONG g_DfpImmFail[5] = { 0, 0, 0, 0, 0 }; /* why single-plane MPO3 missed immediate:
                                                      * 0 fence, 1 EgFlipPending, 2 nearVblank,
                                                      * 3 g_DfpHasJob, 4 g_DfpBusy */
/* 0x055A: MARK_REDIRECTED handoff (UMD escape) + 1.3 scanout-hint / NC-PTE counters. */
static volatile LONG g_MarkRedirectCalls = 0;    /* MARK_REDIRECTED escapes received */
static volatile LONG g_MarkRedirectOk = 0;       /* allocation resolved, PresentedDwmSubmitSeq+Active set */
static volatile LONG g_MarkRedirectSkipped = 0;  /* DWM itself, or allocation not resolvable */
static volatile LONG g_ScanoutHintTid = 0;       /* thread that got SCANOUT_HINT(1) */
static volatile LONG g_ScanoutHintOn = 0;        /* SCANOUT_HINT window is open */
static volatile LONG g_ScanoutAllocs = 0;        /* allocations marked IsScanout */
static volatile LONG g_ScanoutNcPtes = 0;        /* leaf PTEs forced to NC (MAIR0[0]=0x44) */

/* 0x055A (1.3): true while the current thread is inside a UMD SCANOUT_HINT(1)..(0) window. */
static BOOLEAN EgScanoutHintActive(VOID)
{
    if (InterlockedCompareExchange(&g_ScanoutHintOn, 0, 0) == 0) {
        return FALSE;
    }
    return (InterlockedCompareExchange(&g_ScanoutHintTid, 0, 0) ==
            (LONG)(ULONG_PTR)PsGetCurrentThreadId()) ? TRUE : FALSE;
}
#define EG_PROC_TABLE_MAX 128u
static KSPIN_LOCK   g_ProcTableLock;
static volatile LONG g_ProcTableInit = 0;
static EG_PROCESS  *g_ProcTable[EG_PROC_TABLE_MAX];

static BOOLEAN EgAsciiEqI(const CHAR *a, const CHAR *b);
static BOOLEAN EgIsCriticalSystemProcess(VOID);
static BOOLEAN EgWaitDwmRenderSeq(UINT targetSeq, ULONG timeoutMs);

static VOID EgProcTableEnsure(VOID)
{
    if (InterlockedCompareExchange(&g_ProcTableInit, 1, 0) == 0) {
        KeInitializeSpinLock(&g_ProcTableLock);
    }
}

static VOID EgProcTableAdd(EG_PROCESS *p)
{
    KIRQL irql;
    ULONG i, freeIdx = EG_PROC_TABLE_MAX;
    if (p == NULL) {
        return;
    }
    EgProcTableEnsure();
    KeAcquireSpinLock(&g_ProcTableLock, &irql);
    for (i = 0u; i < EG_PROC_TABLE_MAX; i++) {
        if (g_ProcTable[i] == p) {
            freeIdx = i;
            break;
        }
        if (g_ProcTable[i] == NULL && freeIdx == EG_PROC_TABLE_MAX) {
            freeIdx = i;
        }
    }
    if (freeIdx < EG_PROC_TABLE_MAX) {
        if (g_ProcTable[freeIdx] != p) {
            g_ProcTable[freeIdx] = p;
            InterlockedIncrement(&g_ProcTableUsed);
        }
    } else {
        InterlockedIncrement(&g_ProcTableFull);
    }
    KeReleaseSpinLock(&g_ProcTableLock, irql);
}

static VOID EgProcTableRemove(EG_PROCESS *p)
{
    KIRQL irql;
    ULONG i;
    BOOLEAN found = FALSE;
    if (p == NULL) {
        return;
    }
    EgProcTableEnsure();
    KeAcquireSpinLock(&g_ProcTableLock, &irql);
    for (i = 0u; i < EG_PROC_TABLE_MAX; i++) {
        if (g_ProcTable[i] == p) {
            g_ProcTable[i] = NULL;
            found = TRUE;
        }
    }
    if (found) {
        InterlockedDecrement(&g_ProcTableUsed);
    }
    KeReleaseSpinLock(&g_ProcTableLock, irql);
}

/* 0x0558: snapshot the CURRENT process's compositor flag and last submitted RenderSeq.
 * Returns TRUE when the current process has a registered EG_PROCESS (values copied under the
 * registry spinlock; the EG_PROCESS pointer is never returned). */
static BOOLEAN EgProcCurrentSnapshot(BOOLEAN *pIsCompositor, LONG *pLastSubmitSeq)
{
    PEPROCESS cur = PsGetCurrentProcess();
    ULONG curPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    KIRQL irql;
    ULONG i;
    BOOLEAN found = FALSE;
    BOOLEAN comp = FALSE;
    LONG seq = 0;

    if (pIsCompositor != NULL) {
        *pIsCompositor = FALSE;
    }
    if (pLastSubmitSeq != NULL) {
        *pLastSubmitSeq = 0;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    EgProcTableEnsure();
    KeAcquireSpinLock(&g_ProcTableLock, &irql);
    for (i = 0u; i < EG_PROC_TABLE_MAX; i++) {
        EG_PROCESS *p = g_ProcTable[i];
        if (p == NULL) {
            continue;
        }
        /* 0x0559: require BOTH the EPROCESS pointer and the PID to match.  If DestroyProcess
         * is never called (0x0558 logs showed 0 ddi DestroyProcess), a stale entry whose
         * EPROCESS address was recycled for a new process can no longer alias a normal
         * process onto the old compositor entry. */
        if (p->OwnerEProc == cur && p->ProcessId == curPid) {
            comp = (p->IsCompositor != FALSE);
            seq = InterlockedCompareExchange(&p->LastSubmittedRenderSeq, 0, 0);
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&g_ProcTableLock, irql);
    if (pIsCompositor != NULL) {
        *pIsCompositor = comp;
    }
    if (pLastSubmitSeq != NULL) {
        *pLastSubmitSeq = seq;
    }
    return found;
}

/* 0x0558: TRUE when the calling process is the compositor (dwm.exe), via the EG_PROCESS table. */
static BOOLEAN EgProcCurrentIsCompositor(VOID)
{
    BOOLEAN comp = FALSE;
    (VOID)EgProcCurrentSnapshot(&comp, NULL);
    return comp;
}

static BOOLEAN EgIsDwmImage(PEPROCESS proc)
{
    const CHAR *name;
    if (proc == NULL) {
        return FALSE;
    }
    name = (const CHAR *)PsGetProcessImageFileName(proc);
    return (name != NULL && EgAsciiEqI(name, "dwm.exe")) ? TRUE : FALSE;
}

/* 0x0558: max-update the compositor's own completion watermark.  Called when a submission
 * enqueued by DWM retires (normal completion, software fallback, drop or reset discard). */
static VOID EgDwmNoteCompleted(LONG seq)
{
    LONG cur, prev;
    BOOLEAN advanced = FALSE;

    if (seq == 0) {
        return;
    }
    cur = InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0);
    while ((LONG)(seq - cur) > 0) {
        prev = InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, seq, cur);
        if (prev == cur) {
            advanced = TRUE;
            break;
        }
        cur = prev;
    }
    /* Wake the direct-flip worker if it is polling the DWM watermark (same event as 0x0549). */
    if (advanced && InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_DfpInit, 0, 0) != 0 &&
        KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        KeSetEvent(&g_DfpWakeEvent, 0, FALSE);
    }
}

/* 0x0558: DPC-safe wake used only when a compositor flip is confirmed above DISPATCH_LEVEL. */
static VOID EgDwmComposeWakeDpcRoutine(PKDPC Dpc, PVOID ctx, PVOID arg1, PVOID arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(arg1);
    UNREFERENCED_PARAMETER(arg2);
    if (InterlockedCompareExchange(&g_DwmComposeReady, 0, 0) == 0) {
        return;
    }
    KeAcquireSpinLockAtDpcLevel(&g_DwmComposeLock);
    KeSetEvent(&g_DwmComposeEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLockFromDpcLevel(&g_DwmComposeLock);
}

/* 0x0558/0x055I: mirror of 6S Pro V2 MsmNotifyCompositorFlip(): atomically and monotonically
 * publish (subSeq, dwmRenderSeq) into g_DwmFlipSnapshot, stamp the flip QPC, and wake waiters. */
static VOID EgDwmNotifyCompositorFlip(LONG flipSubmitSeq, UINT flipRenderSeq)
{
    LONG subSeq;
    UINT renderSeq;
    LONG64 newSnap, oldSnap;
    BOOLEAN advanced = FALSE;
    LARGE_INTEGER now;

    if (InterlockedCompareExchange(&g_DwmComposeReady, 0, 0) == 0) {
        return;
    }
    subSeq = flipSubmitSeq;
    if (subSeq == 0) {
        subSeq = InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0);
        if (subSeq == 0) {
            subSeq = 1;
        }
    }
    renderSeq = (flipRenderSeq != 0u)
        ? flipRenderSeq
        : (UINT)InterlockedCompareExchange(&g_DwmLastRenderSeq, 0, 0);

    newSnap = (LONG64)(((ULONGLONG)(ULONG)subSeq << 32) | (ULONGLONG)renderSeq);
    for (;;) {
        UINT oldSub, oldRen;
        oldSnap = InterlockedCompareExchange64(&g_DwmFlipSnapshot, 0, 0);
        oldSub = (UINT)((ULONGLONG)oldSnap >> 32);
        oldRen = (UINT)((ULONGLONG)oldSnap & 0xFFFFFFFFull);
        if (oldSnap != 0 &&
            ((LONG)((UINT)subSeq - oldSub) < 0 ||
             ((UINT)subSeq == oldSub && (LONG)(renderSeq - oldRen) <= 0))) {
            break;
        }
        if (InterlockedCompareExchange64(&g_DwmFlipSnapshot, newSnap, oldSnap) == oldSnap) {
            advanced = TRUE;
            break;
        }
    }
    if (advanced) {
        for (;;) {
            LONG curFlip = InterlockedCompareExchange(&g_DwmLastFlipSubmitSeq, 0, 0);
            if (curFlip != 0 && (LONG)((UINT)subSeq - (UINT)curFlip) <= 0) {
                break;
            }
            if (InterlockedCompareExchange(&g_DwmLastFlipSubmitSeq, subSeq, curFlip) == curFlip) {
                break;
            }
        }
    }
    now = KeQueryPerformanceCounter(NULL);
    InterlockedExchange64(&g_DwmLastFlipQpc, now.QuadPart);
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        KIRQL irql;
        KeAcquireSpinLock(&g_DwmComposeLock, &irql);
        KeSetEvent(&g_DwmComposeEvent, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&g_DwmComposeLock, irql);
    } else {
        (VOID)KeInsertQueueDpc(&g_DwmComposeWakeDpc, NULL, NULL);
    }
}

/* 0x0558: initialize the compose state exactly once (DriverEntry); a later display restart only
 * re-arms g_DwmComposeReady and must NOT re-initialize a spinlock/event/DPC that may be in use. */
static VOID EgDwmComposeInit(VOID)
{
    if (InterlockedCompareExchange(&g_DwmComposeInited, 1, 0) == 0) {
        KeInitializeSpinLock(&g_DwmComposeLock);
        KeInitializeEvent(&g_DwmComposeEvent, NotificationEvent, FALSE);
        KeInitializeDpc(&g_DwmComposeWakeDpc, EgDwmComposeWakeDpcRoutine, NULL);
        InterlockedExchange(&g_DwmSubmitSeq, 1);
        InterlockedExchange(&g_DwmLastFlipSubmitSeq, 1);
        InterlockedExchange(&g_DwmLastRenderSeq, 0);
        InterlockedExchange(&g_DwmLastCompletedRenderSeq, 0);
        InterlockedExchange(&g_DwmLastRing0Fence, 0);
        InterlockedExchange64(&g_DwmLastSubmitQpc, 0);
        InterlockedExchange64(&g_DwmLastFlipQpc, 0);
        InterlockedExchange64(&g_DwmFlipSnapshot, 0);
        InterlockedExchange(&g_RedirectedProducerWatermark, 0);
    }
    KeClearEvent(&g_DwmComposeEvent);
    InterlockedExchange(&g_DwmComposeReady, 1);
}

/* 0x0558: display stop: stop waking and flush any queued compose-wake DPC before unload. */
static VOID EgDwmComposeStop(VOID)
{
    if (InterlockedCompareExchange(&g_DwmComposeInited, 0, 0) == 0) {
        return;
    }
    InterlockedExchange(&g_DwmComposeReady, 0);
    (VOID)KeRemoveQueueDpc(&g_DwmComposeWakeDpc);
    KeFlushQueuedDpcs();
}

/* 0x0558: 6S Pro "DWM active" gate (msm.c:206-213): a compositor submit OR flip within 150 ms. */
static BOOLEAN EgDwmIsActive(LARGE_INTEGER *pFreqOut, LONG64 *pNowOut)
{
    LARGE_INTEGER freq = { 0 };
    LONG64 now = KeQueryPerformanceCounter(&freq).QuadPart;
    LONG64 lastFlip, lastSub, win;

    if (pFreqOut != NULL) {
        *pFreqOut = freq;
    }
    if (pNowOut != NULL) {
        *pNowOut = now;
    }
    if (freq.QuadPart <= 0) {
        return FALSE;
    }
    lastFlip = InterlockedCompareExchange64(&g_DwmLastFlipQpc, 0, 0);
    lastSub = InterlockedCompareExchange64(&g_DwmLastSubmitQpc, 0, 0);
    win = (freq.QuadPart * 150LL) / 1000LL;
    return ((lastFlip > 0 && (now - lastFlip) <= win) ||
            (lastSub > 0 && (now - lastSub) <= win)) ? TRUE : FALSE;
}

/* 0x0558/0x055I (R1): 6S Pro V2 snapshot semantics for RedirectedFlip handoff.
 * Releases as soon as g_DwmFlipSnapshot advances strictly past baseline (no curSubSeq-curFlipSeq
 * deadlock!) and latches that exact DWM RenderSeq into al->ConsumerRenderSeq so later DWM frames
 * can never extend this buffer's wait.  Lock-free; PASSIVE_LEVEL callers. */
static BOOLEAN EgDwmComposePending(EG_ALLOCATION *al)
{
    LONG baseline;
    LONG64 snap;
    UINT cSeq;

    if (al == NULL) {
        return FALSE;
    }
    if (EgIsCriticalSystemProcess()) {
        return FALSE;                   /* DWM / critical processes are never held back */
    }
    if (InterlockedCompareExchange(&al->RedirectedActive, 0, 0) != 0) {
        baseline = InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, 0);
        if (baseline == 0) {
            InterlockedExchange(&al->RedirectedActive, 0);
        } else if (!EgDwmIsActive(NULL, NULL)) {
            if (InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, baseline) == baseline) {
                InterlockedExchange(&al->ConsumerRenderSeq, 0);
                KeMemoryBarrier();
                InterlockedExchange(&al->RedirectedActive, 0);
            }
            return FALSE;
        } else {
            snap = InterlockedCompareExchange64(&g_DwmFlipSnapshot, 0, 0);
            if (!EgConsumerReleased(baseline, snap)) {
                return TRUE;
            }
            if (InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, baseline) != baseline) {
                return TRUE;            /* newer handoff replaced the baseline: re-check */
            }
            InterlockedExchange(&al->ConsumerRenderSeq, (LONG)(UINT)((ULONGLONG)snap & 0xFFFFFFFFull));
            KeMemoryBarrier();
            InterlockedExchange(&al->RedirectedActive, 0);
        }
    }
    cSeq = (UINT)InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, 0);
    if (cSeq != 0u) {
        if ((LONG)(cSeq - (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)) > 0) {
            return TRUE;
        }
        (VOID)InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, (LONG)cSeq);
    }
    return FALSE;
}

/* 0x0555: Persistent per-layer MPO3 state + async multi-plane commit queue (6S Pro disp.c parity).
 * Preserves active layers across partial single-layer Independent Flips and defers multi-plane
 * commits to EgDirectFlipThreadProc when GPU RenderSeq or DPU6 CTL_FLUSH is still in flight. */
typedef struct _EG_MPO_LAYER_STATE {
    BOOLEAN   Enabled;
    BOOLEAN   AlphaBlend;
    BOOLEAN   IsNoCopy;
    BOOLEAN   IsSysmem;
    BOOLEAN   IsCompositor;                 /* 0x0558: owned by DWM (compositor flip notification) */
    ULONG     DirectFence;                  /* 0x0559: snapshot of the layer allocation's DirectFence */
    BOOLEAN   DirectDwm;                    /* 0x0559: that fence is the compositor's own RenderSeq */
    LONG      DirectSubSeq;                 /* 0x055H: snapshot of al->DirectSubSeq */
    ULONG     LayerIndex;
    ULONG     SegmentId;
    LONGLONG  SegmentAddress;
    ULONG64   Size;
    ULONG     Format;
    ULONG     Pitch;
    ULONG     Height;
    ULONG     ColorSpaceType;
    RECT      SrcRect;
    RECT      DstRect;
    RECT      ClipRect;
    ULONGLONG PresentId;
} EG_MPO_LAYER_STATE;

static EG_MPO_LAYER_STATE g_MpoLayers[DPU6_MPO_MAX_PLANES];
static volatile LONG      g_DfpIsMpoMulti = 0;
static ULONG              g_DfpMpoCount = 0;
static EG_MPO_LAYER_STATE g_DfpMpoLayers[DPU6_MPO_MAX_PLANES];
static volatile LONG      g_DfpMpoMultiImmediate = 0;
static volatile LONG      g_DfpMpoMultiDeferred = 0;

static BOOLEAN EgCommitMpoLayersLocked(EG_ADAPTER *a, const EG_MPO_LAYER_STATE *layers, ULONG count);

static BOOLEAN EgMdssDirectIsSlotProtected(LONG sl)
{
    ULONG i;
    if (sl == g_MdssDirectActiveSlot || sl == g_MdssDirectPrevActiveSlot ||
        sl == g_MdssDirectQueuedSlot) {
        return TRUE;
    }
    if (g_MdssDirectSupCount > 4u) {
        return TRUE;
    }
    for (i = 0u; i < g_MdssDirectSupCount; i++) {
        if (g_MdssDirectSuperseded[i] == sl) {
            return TRUE;
        }
    }
    return FALSE;
}

static VOID EgMdssDirectClearSuperseded(VOID)
{
    ULONG i;
    g_MdssDirectPrevActiveSlot = -1;
    g_MdssDirectSupCount = 0u;
    for (i = 0u; i < 4u; i++) {
        g_MdssDirectSuperseded[i] = -1;
    }
}

static VOID EgMdssDirectRecordSuperseded(LONG oldSlot)
{
    ULONG i;
    if (oldSlot < 0) {
        return;
    }
    for (i = 0u; i < g_MdssDirectSupCount && i < 4u; i++) {
        if (g_MdssDirectSuperseded[i] == oldSlot) {
            return;
        }
    }
    if (g_MdssDirectSupCount < 4u) {
        g_MdssDirectSuperseded[g_MdssDirectSupCount] = oldSlot;
    }
    g_MdssDirectSupCount++; /* > 4 means conservative pin-all until CTL_FLUSH clears */
}

static __forceinline VOID EgDfpEnsureWriteLock(VOID)
{
    if (InterlockedCompareExchange(&g_DfpWriteLockInit, 1, 0) == 0) {
        KeInitializeSpinLock(&g_DfpWriteLock);
    }
}

/* 0x0556: WDDM calls SetVidPnSourceAddress / MPO3 at DIRQL (> DISPATCH_LEVEL)!
 * Calling KeAcquireSpinLock above DISPATCH_LEVEL bugchecks with IRQL_NOT_LESS_OR_EQUAL. */
static __forceinline BOOLEAN EgDfpLockSafe(KIRQL *oldIrql)
{
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
        EgDfpEnsureWriteLock();
        KeAcquireSpinLock(&g_DfpWriteLock, oldIrql);
        return TRUE;
    }
    *oldIrql = PASSIVE_LEVEL;
    return FALSE;
}

static __forceinline VOID EgDfpUnlockSafe(BOOLEAN locked, KIRQL oldIrql)
{
    if (locked) {
        KeReleaseSpinLock(&g_DfpWriteLock, oldIrql);
    }
}

static __forceinline VOID EgDfpSeqBegin(VOID)
{
    LONG s = InterlockedIncrement(&g_DfpGen);
    if ((s & 1) == 0) {
        (VOID)InterlockedIncrement(&g_DfpGen);
    }
    KeMemoryBarrier();
}

static __forceinline VOID EgDfpSeqEnd(VOID)
{
    KeMemoryBarrier();
    (VOID)InterlockedIncrement(&g_DfpGen);
}

static __forceinline LONG EgDfpNextJobId(VOID)
{
    LONG jid = InterlockedIncrement(&g_DfpJobIdGen);
    if (jid == 0) {
        jid = InterlockedIncrement(&g_DfpJobIdGen);
    }
    InterlockedExchange(&g_DfpJobId, jid);
    return jid;
}

static BOOLEAN EgIsNearVblankDeadline(VOID)
{
    if (InterlockedCompareExchange(&g_Intf1State, 0, 0) == 1 && g_Intf1 != NULL &&
        g_Intf1Vtotal >= 1000u) {
        ULONG ln = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_LINE_COUNT));
        if (ln >= g_Intf1Vtotal - 160u) {
            return TRUE;
        }
    }
    return FALSE;
}

/* 0x055H (Defense 1): Sleep cleanly past INTF_1 VBlank (to line ~20 of next frame) when
 * EgDirectFlipThreadProc is about to program VIG0/VIG1 + CTL_FLUSH inside the last 160 lines.
 * Caller MUST NOT hold g_MdssDirectLock.  Returns FALSE if aborted/superseded. */
static BOOLEAN EgDfpWaitClearOfVblank(EG_ADAPTER *ad, LONG jobId, LONG epoch)
{
    ULONG ln, vtotal, remLines;
    LONGLONG basePeriod100ns, delay100ns;
    LARGE_INTEGER cap;
    EXT_SET_PARAMETERS tp;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        InterlockedCompareExchange(&g_Intf1State, 0, 0) != 1 ||
        g_Intf1 == NULL || g_Intf1Vtotal < 1000u) {
        return TRUE;
    }
    vtotal = g_Intf1Vtotal;
    ln = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_LINE_COUNT));
    if (ln < vtotal - 160u) {
        return TRUE;
    }

    InterlockedIncrement(&g_DfpVblankDefers);
    basePeriod100ns = (g_FbHz >= 100u) ? 83333LL : 166667LL;
    remLines = (ln < vtotal) ? ((vtotal - ln) + 20u) : 20u;
    delay100ns = ((LONGLONG)remLines * basePeriod100ns) / (LONGLONG)vtotal;
    if (delay100ns < 2500LL) {
        delay100ns = 2500LL;        /* 0.25 ms floor */
    } else if (delay100ns > 25000LL) {
        delay100ns = 25000LL;       /* 2.5 ms ceiling (160 lines @ 120Hz is ~0.5 ms) */
    }

    if (g_DfpVblankTimer != NULL) {
        ExInitializeSetTimerParameters(&tp);
        tp.NoWakeTolerance = 0;
        KeClearEvent(&g_DfpVblankEvent);
        (VOID)ExSetTimer(g_DfpVblankTimer, -delay100ns, 0, &tp);
        cap.QuadPart = -(delay100ns + 20000LL);
        (VOID)KeWaitForSingleObject(&g_DfpVblankEvent, Executive, KernelMode, FALSE, &cap);
        (VOID)ExCancelTimer(g_DfpVblankTimer, NULL);
    } else {
        ULONG k;
        for (k = 0u; k < 60u; k++) {
            if (!EgIsNearVblankDeadline()) {
                break;
            }
            KeStallExecutionProcessor(10u);
        }
    }

    if (InterlockedCompareExchange(&g_DfpStop, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_DfpJobId, 0, 0) != jobId ||
        InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) != 0 ||
        g_MdssSmmuStage1 == 0 ||
        ad->Epoch != epoch) {
        return FALSE;
    }
    return TRUE;
}

static ULONG EgReadCtlFlushOr(VOID)
{
    ULONG i, acc = 0u;
    if (g_DpuCtl == NULL) {
        return 0u;
    }
    for (i = 0; i < g_FlipCtls; i++) {
        acc |= DPU_RD(g_DpuCtl, g_FlipCtl[i] + EG_CTL_FLUSH);
    }
    return acc;
}

static ULONG EgReadIntf1FrameSafe(VOID)
{
    if (InterlockedCompareExchange(&g_Intf1State, 0, 0) == 1 && g_Intf1 != NULL) {
        return READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FRAME_COUNT));
    }
    return 0u;
}

/* Mirrors Adreno740-KMD disp_flip_sync.h:a740_dpu_is_flip_latched().
 * On Video-Mode DSI, CTL_FLUSH non-zero means DPU is still scanning the OLD front buffer even if
 * INTF_1 FRAME_COUNT incremented -- NEVER override a non-zero CTL_FLUSH with FRAME_COUNT. */
static BOOLEAN EgDpuIsFlipLatched(ULONG flushMask, ULONG flipFrame)
{
    /* 0x0545 (C3/C4): Match Adreno740-KMD disp_flip_sync.h:a740_scan_latch() -- NEVER promote
     * DMA ownership on a synthetic VSync timeout! Only cleared CTL_FLUSH proves hardware latched
     * the switch (with INTF_1 frame counter fallback only when flushMask == 0). */
    if (flushMask != 0u) {
        return ((EgReadCtlFlushOr() & flushMask) == 0u) ? TRUE : FALSE;
    }
    if (InterlockedCompareExchange(&g_Intf1State, 0, 0) == 1 && g_Intf1 != NULL) {
        ULONG curFrame = EgReadIntf1FrameSafe();
        if (curFrame != flipFrame) {
            return TRUE;
        }
    }
    return FALSE;
}

static VOID EgPromoteArmedPresentIds(EG_ADAPTER *a)
{
    ULONG k, cnt;
    if (a == NULL) {
        return;
    }
    if (InterlockedCompareExchange(&g_MdssDirectArmedPidValid, 0, 0) != 0) {
        cnt = (ULONG)InterlockedCompareExchange(&g_MdssDirectArmedPidCount, 0, 0);
        if (cnt == 1u) {
            ULONG lyr = (ULONG)InterlockedCompareExchange(&g_MdssDirectArmedPidLayer, 0, 0);
            if (lyr >= DPU6_MPO_MAX_PLANES) lyr = 0u;
            InterlockedExchange64(&a->MpoLatchedPresentIds[lyr], g_MdssDirectArmedPresentIds[lyr]);
        } else {
            if (cnt == 0u || cnt > DPU6_MPO_MAX_PLANES) {
                cnt = 1u;
            }
            for (k = 0; k < cnt; k++) {
                InterlockedExchange64(&a->MpoLatchedPresentIds[k], g_MdssDirectArmedPresentIds[k]);
            }
        }
        InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
    } else {
        for (k = 0; k < DPU6_MPO_MAX_PLANES; k++) {
            LONG64 pend = InterlockedCompareExchange64(&a->MpoPendingPresentIds[k], 0, 0);
            InterlockedExchange64(&a->MpoLatchedPresentIds[k], pend);
        }
    }
}

/* 0x0558: isDwm = the flip being armed is the compositor's own flip.  Recorded in the armed
 * snapshot (g_MdssDirectArmedDwm) and consumed only when hardware latch is confirmed. */
static VOID EgDirectFlipArmLocked(EG_ADAPTER *ad, ULONG sl, ULONG iova, LONGLONG curPrim,
                                  BOOLEAN hasExplicitPid, LONG64 explicitPid,
                                  BOOLEAN isDwm, LONG dwmSubSeq, UINT dwmRenderSeq)
{
    ULONG i, cbFsr, frameBefore, flushMask;
    LONG prevSlot = g_MdssDirectActiveSlot;

    frameBefore = EgReadIntf1FrameSafe();
    /* 0x0545 (C3): Track the EXACT flush mask written by this commit. */
    flushMask = g_Dpu6Mpo.MultiPlaneEngaged ? DPU6_FLUSH_ALL_MPO : EG_FLIP_FLUSH_BITS;

    if (g_Dpu6Mpo.MultiPlaneEngaged) {
        /* 0x0547 (D-C6): Keep the EXACT flushMask returned by Dpu6MpoRestoreSinglePlane. */
        flushMask = Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, iova);
        if (flushMask == 0u) {
            flushMask = DPU6_FLUSH_ALL_MPO;
        }
    } else {
        DPU_WR(g_DpuVig0, EG_SSPP_SRC0_ADDR, iova);
        DPU_WR(g_DpuVig1, EG_SSPP_SRC0_ADDR, iova);
        KeMemoryBarrier();
        for (i = 0; i < g_FlipCtls; i++) {
            DPU_WR(g_DpuCtl, g_FlipCtl[i] + EG_CTL_FLUSH, EG_FLIP_FLUSH_BITS);
        }
        flushMask = EG_FLIP_FLUSH_BITS;
    }
    InterlockedExchange(&g_FbFront, -1);
    if (prevSlot != (LONG)sl && prevSlot >= 0) {
        if (g_MdssDirectPrevActiveSlot >= 0 && g_MdssDirectPrevActiveSlot != prevSlot) {
            EgMdssDirectRecordSuperseded(g_MdssDirectPrevActiveSlot);
        }
        g_MdssDirectPrevActiveSlot = prevSlot;
    }
    g_MdssDirectActiveSlot = (LONG)sl;
    g_MdssDirectArmedAddr = curPrim;
    LONG armSubSeq = isDwm
        ? ((dwmSubSeq != 0) ? dwmSubSeq : InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0))
        : 0;
    UINT armRenderSeq = isDwm
        ? ((dwmRenderSeq != 0u) ? dwmRenderSeq : (UINT)InterlockedCompareExchange(&g_DwmLastRenderSeq, 0, 0))
        : 0u;
    InterlockedExchange(&g_MdssDirectArmedDwm, isDwm ? 1 : 0);
    InterlockedExchange(&g_MdssDirectArmedDwmSeq, armSubSeq);
    InterlockedExchange(&g_MdssDirectArmedDwmRenderSeq, (LONG)armRenderSeq);
    InterlockedExchange(&g_MdssDirectArmedFrame, (LONG)frameBefore);
    InterlockedExchange(&g_MdssDirectArmedFlushMask, (LONG)flushMask);
    if (hasExplicitPid) {
        ULONG lyr = 0u;
        g_MdssDirectArmedPresentIds[lyr] = explicitPid;
        InterlockedExchange(&g_MdssDirectArmedPidLayer, (LONG)lyr);
        InterlockedExchange(&g_MdssDirectArmedPidCount, 1);
        KeMemoryBarrier();
        InterlockedExchange(&g_MdssDirectArmedPidValid, 1);
    } else if (ad != NULL) {
        ULONG cnt = ad->MpoPlaneCount;
        ULONG k;
        if (cnt == 0u || cnt > DPU6_MPO_MAX_PLANES) {
            cnt = 1u;
        }
        for (k = 0; k < cnt; k++) {
            g_MdssDirectArmedPresentIds[k] = InterlockedCompareExchange64(&ad->MpoPendingPresentIds[k], 0, 0);
        }
        InterlockedExchange(&g_MdssDirectArmedPidLayer, 0);
        InterlockedExchange(&g_MdssDirectArmedPidCount, (LONG)cnt);
        KeMemoryBarrier();
        InterlockedExchange(&g_MdssDirectArmedPidValid, 1);
    }
    {
        LONG aseq = InterlockedIncrement(&g_MdssDirectArmSeqGen);
        if (aseq == 0) {
            aseq = InterlockedIncrement(&g_MdssDirectArmSeqGen);
        }
        InterlockedExchange(&g_MdssDirectArmSeq, aseq);
    }
    InterlockedExchange(&g_MdssDirectArmed, 1);
    InterlockedExchange(&g_MdssDirectMode, 1);
    InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
    if (isDwm) {
        /* 0x055I (R2): notify at ARM time (consumer shader has already finished reading app BO). */
        EgDwmNotifyCompositorFlip(armSubSeq, armRenderSeq);
    }

    cbFsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u));
    if ((cbFsr & ~0x400u) != 0) {
        ULONG farLo = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x60u));
        EgLog("msmmu: direct CB7 user fault, disabling! fsr / far_lo", ((ULONG64)cbFsr << 32) | farLo);
        EgLogFlushNow();
        InterlockedExchange(&g_MdssSmmuStage1, 0);
        InterlockedExchange(&g_MdssDirectMode, 0);
        InterlockedExchange(&g_MdssDirectArmed, 0);
        InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
        EgFlipWrite(0);
        g_MdssDirectActiveSlot = -1;
        g_MdssDirectPrevActiveSlot = -1;
    }
}

static VOID EgMdssDirectReleaseProcess(PEPROCESS proc, ULONGLONG cpuVa);

static VOID EgDirectFlipThreadProc(PVOID context)
{
    LARGE_INTEGER waitTmo;
    LARGE_INTEGER qf = { 0 };
    LONG lastVbJobId = 0;
    ULONG vbRetries = 0u;
    UNREFERENCED_PARAMETER(context);
    (VOID)KeQueryPerformanceCounter(&qf);
    if (qf.QuadPart <= 0) {
        qf.QuadPart = 19200000LL;
    }
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    waitTmo.QuadPart = -20000LL; // 2 ms safety fallback while waiting on GPU fence

    while (InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0) {
        if (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) == 0) {
            (VOID)KeWaitForSingleObject(&g_DfpWakeEvent, Executive, KernelMode, FALSE, NULL);
            continue;
        }
        KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
        if (InterlockedCompareExchange(&g_DfpStop, 0, 0) != 0) {
            InterlockedExchange(&g_DfpHasJob, 0);
            g_MdssDirectQueuedSlot = -1;
            InterlockedExchange(&g_MdssDirectPending, 0);
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            break;
        }
        if (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) == 0) {
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            continue;
        }
        {
            LONG gen = 0;
            LONG jobId = 0;
            ULONG sl = 0;
            ULONG iova = 0;
            UINT fence = 0;
            LONG epoch = 0;
            LONGLONG primAddr = 0;
            PEPROCESS proc = NULL;
            ULONGLONG cpuVa = 0;
            EG_ADAPTER *ad = NULL;
            BOOLEAN isPinMode = FALSE;
            LONG expectPinGen = 0;
            BOOLEAN hasPid = FALSE;
            LONG64 explicitPid = 0;
            BOOLEAN isMpoMulti = FALSE;
            ULONG mpoCount = 0u;
            EG_MPO_LAYER_STATE mpoLayers[DPU6_MPO_MAX_PLANES];
            ULONG64 deadline;
            BOOLEAN aborted = FALSE;
            ULONG flipWaited = 0u;
            BOOLEAN fenceIsDwm = FALSE;
            LONG dwmSubSeq = 0;

            RtlZeroMemory(mpoLayers, sizeof(mpoLayers));

            /* 0x0545 (C2): Strict even/odd seqlock snapshot (rejects odd = writer active). */
            do {
                gen = InterlockedCompareExchange(&g_DfpGen, 0, 0);
                if ((gen & 1) != 0) {
                    YieldProcessor();
                    continue;
                }
                KeMemoryBarrier();
                jobId = InterlockedCompareExchange(&g_DfpJobId, 0, 0);
                sl = g_DfpSlot;
                iova = g_DfpIova;
                fence = g_DfpFence;
                fenceIsDwm = (InterlockedCompareExchange(&g_DfpFenceDwm, 0, 0) != 0);
                dwmSubSeq = g_DfpDwmSubSeq;
                epoch = g_DfpEpoch;
                primAddr = g_DfpPrimAddr;
                proc = g_DfpProc;
                cpuVa = g_DfpCpuVa;
                ad = g_DfpAdapter;
                isPinMode = (InterlockedCompareExchange(&g_DfpPinMode, 0, 0) != 0);
                expectPinGen = InterlockedCompareExchange(&g_DfpExpectPinGen, 0, 0);
                hasPid = (InterlockedCompareExchange(&g_DfpHasPresentId, 0, 0) != 0);
                explicitPid = InterlockedCompareExchange64(&g_DfpPresentId, 0, 0);
                isMpoMulti = (InterlockedCompareExchange(&g_DfpIsMpoMulti, 0, 0) != 0);
                mpoCount = g_DfpMpoCount;
                if (isMpoMulti && mpoCount > 0u && mpoCount <= DPU6_MPO_MAX_PLANES) {
                    RtlCopyMemory(mpoLayers, g_DfpMpoLayers, mpoCount * sizeof(EG_MPO_LAYER_STATE));
                }
                KeMemoryBarrier();
            } while ((gen & 1) != 0 || InterlockedCompareExchange(&g_DfpGen, 0, 0) != gen);

            deadline = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart +
                       (ULONG64)(qf.QuadPart * 200LL) / 1000ULL;

            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);

            /* 0x0544/0x0549: ALWAYS wait for producer GPU RenderSeq (cross-node safe, mirrors Xiaomi Pad 6S Pro)
             * because VidSch calls MPO3 BEFORE the GPU batch finishes executing!
             * 0x0558: a compositor-owned fence is checked against DWM's OWN completion watermark
             * (g_DwmLastCompletedRenderSeq) so older/later Edge batches can no longer hold DWM's
             * flip in the deferred path; App direct-scan fences keep the global contiguous
             * RenderSeqCompleted.  (fenceIsDwm is only 1 when the snapshot came from DWM's own
             * per-process LastSubmittedRenderSeq.) */
            for (;;) {
                UINT doneSeq = fenceIsDwm
                    ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
                    : (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
                if ((LONG)(fence - doneSeq) <= 0) {
                    break;
                }
                if (InterlockedCompareExchange(&g_DfpStop, 0, 0) != 0 ||
                    InterlockedCompareExchange(&g_DfpJobId, 0, 0) != jobId ||
                    InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) != 0 ||
                    g_MdssSmmuStage1 == 0 ||
                    ad->Epoch != epoch) {
                    aborted = TRUE;
                    break;
                }
                if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart >= deadline) {
                    InterlockedIncrement(&g_DfpAsyncTimeouts);
                    aborted = TRUE;
                    break;
                }
                (VOID)KeWaitForSingleObject(&g_DfpWakeEvent, Executive, KernelMode, FALSE, &waitTmo);
            }

            /* 0x0541: Wait for prior DPU CTL_FLUSH latch OUTSIDE g_MdssDirectLock (mirrors
             * Adreno740-KMD DispRunScanout) so DWM DdiEscape never stalls on an 8-20 ms latch wait. */
            if (!aborted &&
                InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0 &&
                InterlockedCompareExchange(&g_DfpJobId, 0, 0) == jobId &&
                InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) == 0 &&
                ad->Epoch == epoch &&
                g_MdssSmmuStage1 != 0 &&
                EgFlipInit()) {
                flipWaited = EgFlipWait(20000);
                if (flipWaited == ~0u) {
                    InterlockedIncrement(&g_DfpLatchTimeouts);
                    aborted = TRUE;
                }
            }

            KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
            if (InterlockedCompareExchange(&g_DfpJobId, 0, 0) != jobId) {
                InterlockedIncrement(&g_DfpAsyncSuperseded);
                KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                continue;
            }
            if (!aborted &&
                InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0 &&
                InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) == 0 &&
                ad->Epoch == epoch &&
                g_MdssSmmuStage1 != 0 &&
                isMpoMulti && mpoCount > 0u && mpoCount <= DPU6_MPO_MAX_PLANES &&
                EgFlipInit()) {
                if (EgFlipPending()) {
                    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                    (VOID)KeWaitForSingleObject(&g_DfpWakeEvent, Executive, KernelMode, FALSE, &waitTmo);
                    continue;
                }
                if (jobId != lastVbJobId) {
                    lastVbJobId = jobId;
                    vbRetries = 0u;
                }
                if (EgIsNearVblankDeadline()) {
                    if (vbRetries < 4u) {
                        vbRetries++;
                        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                        (VOID)EgDfpWaitClearOfVblank(ad, jobId, epoch);
                        continue;
                    }
                    InterlockedIncrement(&g_DfpVblankBypasses);
                }
                if (InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
                    if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
                        g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
                        EgPromoteArmedPresentIds(ad);
                        { LONG prevDwmSeq0559 = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
                          UINT prevDwmRen055I = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
                          if (prevDwmSeq0559 != 0) EgDwmNotifyCompositorFlip(prevDwmSeq0559, prevDwmRen055I); }
                        InterlockedExchange(&g_MdssDirectArmed, 0);
                        InterlockedExchange(&g_MdssDirectArmSeq, 0);
                        EgMdssDirectClearSuperseded();
                    }
                    (VOID)EgCommitMpoLayersLocked(ad, mpoLayers, mpoCount);
                    InterlockedExchange(&g_DfpBusy, 0);
                    InterlockedIncrement(&g_DfpAsyncFlips);
                } else {
                    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                    YieldProcessor();
                    continue;
                }
            } else if (!aborted &&
                InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0 &&
                InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) == 0 &&
                ad->Epoch == epoch &&
                g_MdssSmmuStage1 != 0 &&
                !isMpoMulti &&
                sl < EG_MDSS_DIRECT_SLOTS &&
                g_MdssDirectCache[sl].InUse &&
                (isPinMode
                    ? (g_MdssDirectCache[sl].PinGen == expectPinGen && expectPinGen != 0)
                    : (g_MdssDirectCache[sl].Process == proc && g_MdssDirectCache[sl].CpuVa == cpuVa)) &&
                EgFlipInit()) {
                /* 0x0547 (D-H1): If an immediate flip armed CTL_FLUSH in the gap, retry wait
                 * instead of silently dropping this frame! And yield if g_DfpBusy is held. */
                if (EgFlipPending()) {
                    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                    (VOID)KeWaitForSingleObject(&g_DfpWakeEvent, Executive, KernelMode, FALSE, &waitTmo);
                    continue;
                }
                if (jobId != lastVbJobId) {
                    lastVbJobId = jobId;
                    vbRetries = 0u;
                }
                if (EgIsNearVblankDeadline()) {
                    if (vbRetries < 4u) {
                        vbRetries++;
                        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                        (VOID)EgDfpWaitClearOfVblank(ad, jobId, epoch);
                        continue;
                    }
                    InterlockedIncrement(&g_DfpVblankBypasses);
                }
                if (InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
                    if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
                        g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
                        EgPromoteArmedPresentIds(ad);
                        { LONG prevDwmSeq0559 = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
                          UINT prevDwmRen055I = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
                          if (prevDwmSeq0559 != 0) EgDwmNotifyCompositorFlip(prevDwmSeq0559, prevDwmRen055I); }
                        InterlockedExchange(&g_MdssDirectArmed, 0);
                        InterlockedExchange(&g_MdssDirectArmSeq, 0);
                        EgMdssDirectClearSuperseded();
                    }
                    EgDirectFlipArmLocked(ad, sl, iova, primAddr, hasPid, explicitPid, fenceIsDwm, dwmSubSeq, fence);
                    InterlockedExchange(&g_DfpBusy, 0);
                    InterlockedIncrement(&g_DfpAsyncFlips);
                } else {
                    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                    YieldProcessor();
                    continue;
                }
            }
            /* 0x0545 (C1): Only clear pending/hasJob if NO newer job superseded us while arming. */
            if (InterlockedCompareExchange(&g_DfpJobId, 0, 0) == jobId) {
                InterlockedExchange(&g_DfpHasJob, 0);
                g_MdssDirectQueuedSlot = -1;
                InterlockedExchange(&g_MdssDirectPending, 0);
            }
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            if (g_MdssSmmuStage1 == 0) {
                EgMdssDirectReleaseProcess(NULL, 0);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID EgDirectFlipStart(VOID)
{
    HANDLE h = NULL;
    OBJECT_ATTRIBUTES oa;
    if (g_DfpThread != NULL) {
        return;
    }
    KeInitializeEvent(&g_DfpWakeEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_DfpVblankEvent, NotificationEvent, FALSE);
    if (g_DfpVblankTimer == NULL) {
        g_DfpVblankTimer = ExAllocateTimer(EgDfpVblankTimerCb, NULL, EX_TIMER_HIGH_RESOLUTION);
    }
    KeInitializeDpc(&g_DfpWakeDpc, EgDfpWakeDpcRoutine, NULL);
    EgDwmComposeInit();                     /* 0x0558: (re-)arm compositor sync state before the worker */
    InterlockedExchange(&g_DfpStop, 0);
    InterlockedExchange(&g_DfpHasJob, 0);
    InterlockedExchange(&g_MdssDirectPending, 0);
    g_MdssDirectQueuedSlot = -1;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                        EgDirectFlipThreadProc, NULL))) {
        if (NT_SUCCESS(ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode,
                                                 &g_DfpThread, NULL))) {
            InterlockedExchange(&g_DfpInit, 1);
        }
        ZwClose(h);
    }
}

static VOID EgDirectFlipStop(VOID)
{
    KIRQL irql;
    EgDfpEnsureWriteLock();
    InterlockedExchange(&g_DfpInit, 0);
    InterlockedExchange(&g_DfpStop, 1);
    KeAcquireSpinLock(&g_DfpWriteLock, &irql);
    EgDfpSeqBegin();
    (VOID)EgDfpNextJobId();
    InterlockedExchange(&g_DfpHasJob, 0);
    g_MdssDirectQueuedSlot = -1;
    InterlockedExchange(&g_MdssDirectPending, 0);
    EgDfpSeqEnd();
    KeReleaseSpinLock(&g_DfpWriteLock, irql);
    if (g_DfpThread != NULL) {
        KeSetEvent(&g_DfpWakeEvent, 0, FALSE);
        KeWaitForSingleObject(g_DfpThread, Executive, KernelMode, FALSE, NULL);
        (VOID)KeRemoveQueueDpc(&g_DfpWakeDpc);
        KeFlushQueuedDpcs();
        ObDereferenceObject(g_DfpThread);
        g_DfpThread = NULL;
    }
    if (g_DfpVblankTimer != NULL) {
        (VOID)ExDeleteTimer(g_DfpVblankTimer, TRUE, TRUE, NULL);
        g_DfpVblankTimer = NULL;
    }
    EgDwmComposeStop();                     /* 0x0558: drop queued compose-wake DPCs before unload */
}

/* 0x0531: Per-plane CB7 MPO3 pin cache (3 planes -> 0x50/0x52/0x54M IOVA pools) + DDI telemetry */
static PEPROCESS     g_MdssMpoProc[DPU6_MPO_MAX_PLANES];
static ULONGLONG     g_MdssMpoVa[DPU6_MPO_MAX_PLANES];
static ULONG         g_MdssMpoPages[DPU6_MPO_MAX_PLANES];
static PMDL          g_MdssMpoMdl[DPU6_MPO_MAX_PLANES];
static volatile LONG g_MpoCapsCalls = 0;
static volatile LONG g_MpoCheckCalls = 0;
static volatile LONG g_MpoCheckOk = 0;
static volatile LONG g_MpoPresentCalls = 0;
static volatile LONG g_MpoEscCalls = 0;

static VOID EgMdssDirectReleaseProcess(PEPROCESS proc, ULONGLONG cpuVa)
{
    ULONG sl, l2i;
    BOOLEAN needTlbi = FALSE;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    for (sl = 0; sl < EG_MDSS_DIRECT_SLOTS; sl++) {
        EG_MDSS_DIRECT_ENTRY *e = &g_MdssDirectCache[sl];
        if (!e->InUse) {
            continue;
        }
        if (proc != NULL && e->Process != proc) {
            continue;
        }
        if (cpuVa != 0 && e->CpuVa != cpuVa) {
            continue;
        }
        if ((LONG)sl == g_MdssDirectQueuedSlot) {
            KIRQL dfpIrql;
            EgDfpEnsureWriteLock();
            KeAcquireSpinLock(&g_DfpWriteLock, &dfpIrql);
            EgDfpSeqBegin();
            (VOID)EgDfpNextJobId();
            InterlockedExchange(&g_DfpHasJob, 0);
            g_MdssDirectQueuedSlot = -1;
            InterlockedExchange(&g_MdssDirectPending, 0);
            EgDfpSeqEnd();
            KeReleaseSpinLock(&g_DfpWriteLock, dfpIrql);
        }
        if ((LONG)sl == g_MdssDirectActiveSlot) {
            if (EgFlipInit()) {
                EgFlipWrite(0);
                EgFlipWait(20000);
            }
            g_MdssDirectActiveSlot = -1;
            g_MdssDirectPrevActiveSlot = -1;
            InterlockedExchange(&g_MdssDirectMode, 0);
            InterlockedExchange(&g_MdssDirectArmed, 0);
            InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
            InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
            InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
            g_MdssDirectArmedAddr = 0;
            g_MdssDirectLatchedAddr = 0;
        } else if ((LONG)sl == g_MdssDirectPrevActiveSlot) {
            if (EgFlipInit()) {
                EgFlipWait(20000);
            }
            g_MdssDirectPrevActiveSlot = -1;
        }
        for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
            if (g_MdssL3Va[sl][l2i] != NULL) {
                RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                needTlbi = TRUE;
            }
        }
        if (e->Mdl != NULL) {
            MmUnlockPages(e->Mdl);
            IoFreeMdl(e->Mdl);
            e->Mdl = NULL;
        }
        InterlockedIncrement(&e->PinGen);
        e->InUse = FALSE;
        e->Process = NULL;
        e->CpuVa = 0;
        e->Pages = 0;
        e->LastUsedSeq = 0;
    }
    for (sl = 0; sl < DPU6_MPO_MAX_PLANES; sl++) {
        if (g_MdssMpoMdl[sl] == NULL && g_MdssMpoProc[sl] == NULL) {
            continue;
        }
        if (proc != NULL && g_MdssMpoProc[sl] != proc) {
            continue;
        }
        if (cpuVa != 0 && g_MdssMpoVa[sl] != cpuVa) {
            continue;
        }
        if (g_Dpu6Mpo.Initialized && g_Dpu6Mpo.MultiPlaneEngaged) {
            Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, (ULONG)EG_FB_PA);
            if (EgFlipInit()) {
                EgFlipWrite(0);
                EgFlipWait(20000);
            }
        }
        for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
            ULONG bk;
            for (bk = 0; bk < 2u; bk++) {
                if (g_MdssMpoL3Va[sl][bk][l2i] != NULL) {
                    RtlZeroMemory(g_MdssMpoL3Va[sl][bk][l2i], PAGE_SIZE);
                    needTlbi = TRUE;
                }
            }
        }
        if (g_MdssMpoMdl[sl] != NULL) {
            MmUnlockPages(g_MdssMpoMdl[sl]);
            IoFreeMdl(g_MdssMpoMdl[sl]);
            g_MdssMpoMdl[sl] = NULL;
        }
        g_MdssMpoProc[sl] = NULL;
        g_MdssMpoVa[sl] = 0;
        g_MdssMpoPages[sl] = 0;
    }
    if (needTlbi && g_AppsSmmu != NULL && g_MdssSmmuStage1 != 0) {
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();
    }
    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS EgMdssDirectFlipUser(EG_ADAPTER *ad, struct elish_escape_direct_flip *q)
{
    PEPROCESS curProc = PsGetCurrentProcess();
    ULONG pages = (ULONG)((EG_FB_SIZE + PAGE_SIZE - 1u) >> PAGE_SHIFT);
    ULONG sl = EG_MDSS_DIRECT_SLOTS, i, iova, w;
    BOOLEAN hit = FALSE;
    BOOLEAN curIsDwm = FALSE;               /* 0x0558: caller is the compositor process */
    LONG curLastSeq = 0;                    /* 0x0558: caller's own LastSubmittedRenderSeq */

    q->status = 0;
    q->iova = 0;
    q->slot = 0;
    q->cache_hit = 0;
    q->waited_us = 0;

    if ((q->flags & ELISH_DFLP_FLAG_RELEASE) != 0) {
        EgMdssDirectReleaseProcess(curProc, q->cpu_va);
        q->status = 1u;
        return STATUS_SUCCESS;
    }

    if (ad != NULL && InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) != 0) {
        // 0x053F: Drop direct flips while panel/adapter is in D3 without disabling UMD DirectFlip.
        q->status = 1u;
        return STATUS_SUCCESS;
    }

    if (ad == NULL || !ad->Display || ad->SystemDisplay != 0 || !g_DisplayEnable ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || g_MdssSmmuStage1 == 0 || g_AppsSmmu == NULL ||
        g_MdssL3Va[0][0] == NULL || g_MdssL3Va[EG_MDSS_DIRECT_SLOTS - 1u][0] == NULL ||
        !EgFlipInit()) {
        return STATUS_SUCCESS;
    }
    if (q->width != EG_FB_W || q->height != EG_FB_H || q->pitch != EG_FB_PITCH ||
        q->cpu_va == 0 || (q->cpu_va & (PAGE_SIZE - 1u)) != 0 ||
        q->size < EG_FB_SIZE || pages > EG_MDSS_DIRECT_L2_COUNT * 512u) {
        return STATUS_SUCCESS;
    }
    (VOID)EgProcCurrentSnapshot(&curIsDwm, &curLastSeq);

    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    if (g_MdssSmmuStage1 == 0) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }

    for (i = 0; i < EG_MDSS_DIRECT_SLOTS; i++) {
        if (g_MdssDirectCache[i].InUse &&
            g_MdssDirectCache[i].Process == curProc &&
            g_MdssDirectCache[i].CpuVa == q->cpu_va &&
            g_MdssDirectCache[i].Pages == pages) {
            sl = i;
            hit = TRUE;
            break;
        }
    }

    if (!hit) {
        ULONG64 bestSeq = ~0ull;
        ULONG victim = EG_MDSS_DIRECT_SLOTS;
        PMDL mdl = NULL;
        PPFN_NUMBER pfns;

        for (i = 0; i < EG_MDSS_DIRECT_SLOTS; i++) {
            if (!g_MdssDirectCache[i].InUse) {
                victim = i;
                break;
            }
            if ((LONG)i != g_MdssDirectActiveSlot && !EgMdssDirectIsSlotProtected((LONG)i) &&
                g_MdssDirectCache[i].LastUsedSeq < bestSeq) {
                bestSeq = g_MdssDirectCache[i].LastUsedSeq;
                victim = i;
            }
        }
        if (victim >= EG_MDSS_DIRECT_SLOTS) {
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            return STATUS_SUCCESS;
        }
        sl = victim;

        if (g_MdssDirectCache[sl].InUse) {
            ULONG l2i;
            InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
            if (EgFlipWait(20000) == ~0u) {
                /* 0x0547 (D-C5): Do NOT unmap/unlock MDL while CTL_FLUSH is still pending. */
                KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                return STATUS_SUCCESS;
            }
            /* 0x0545 (C9): Zero L3 PTEs and TLBI BEFORE unlocking MDL so DPU never DMAs freed pages. */
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssL3Va[sl][l2i] != NULL) {
                    RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                }
            }
            KeMemoryBarrier();
            EgMdssSmmuTlbiCb();
            if (g_MdssDirectCache[sl].Mdl != NULL) {
                MmUnlockPages(g_MdssDirectCache[sl].Mdl);
                IoFreeMdl(g_MdssDirectCache[sl].Mdl);
                g_MdssDirectCache[sl].Mdl = NULL;
            }
            g_MdssDirectCache[sl].InUse = FALSE;
        }

        mdl = IoAllocateMdl((PVOID)(ULONG_PTR)q->cpu_va, EG_FB_SIZE, FALSE, FALSE, NULL);
        if (mdl != NULL) {
            __try {
                MmProbeAndLockPages(mdl, UserMode, IoReadAccess);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                IoFreeMdl(mdl);
                mdl = NULL;
            }
        }
        if (mdl != NULL) {
            pfns = MmGetMdlPfnArray(mdl);
            for (i = 0; i < pages; i++) {
                g_MdssL3Va[sl][i >> 9][i & 511u] = ((ULONG64)pfns[i] << PAGE_SHIFT) | EG_MDSS_PTE_L3_PAGE_NC;
            }
            InterlockedExchange(&g_MdssDirectLastErr, 0x01);
        } else {
            // D3DKMTLock2 maps WC VadPhysicalMapping pages that are already pinned by dxgkrnl;
            // MmProbeAndLockPages rejects them with STATUS_ACCESS_VIOLATION, so probe readability
            // and resolve each locked 4 KB page's PA directly from the current process's page tables.
            BOOLEAN vaOk = TRUE;
            __try {
                for (i = 0; i < pages; i++) {
                    const UCHAR *va = (const UCHAR *)(ULONG_PTR)(q->cpu_va + ((ULONG64)i << PAGE_SHIFT));
                    volatile UCHAR touch = *va;
                    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress((PVOID)va);
                    UNREFERENCED_PARAMETER(touch);
                    if (pa.QuadPart == 0 || (pa.QuadPart & (PAGE_SIZE - 1u)) != 0) {
                        vaOk = FALSE;
                        break;
                    }
                    g_MdssL3Va[sl][i >> 9][i & 511u] = ((ULONG64)pa.QuadPart) | EG_MDSS_PTE_L3_PAGE_NC;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                vaOk = FALSE;
            }
            if (!vaOk) {
                ULONG l2i;
                for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                    if (g_MdssL3Va[sl][l2i] != NULL) {
                        RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                    }
                }
                KeMemoryBarrier();
                EgMdssSmmuTlbiCb();
                InterlockedIncrement(&g_MdssDirectUserFails);
                InterlockedExchange(&g_MdssDirectLastErr, 0x05);
                KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                return STATUS_SUCCESS;
            }
            InterlockedExchange(&g_MdssDirectLastErr, 0x10);
        }
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();

        g_MdssDirectCache[sl].Process = curProc;
        g_MdssDirectCache[sl].CpuVa = q->cpu_va;
        g_MdssDirectCache[sl].Pages = pages;
        g_MdssDirectCache[sl].Mdl = mdl;
        {
            LONG pg = InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
            if (pg == 0) {
                InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
            }
        }
        KeMemoryBarrier();
        g_MdssDirectCache[sl].InUse = TRUE;

        if (InterlockedIncrement(&g_MdssDirectUserMisses) <= 8) {
            EgLog("msmmu: direct CB7 pinned slot / va_lo", ((ULONG64)sl << 32) | (ULONG)(q->cpu_va & 0xFFFFFFFFull));
            EgLogFlushNow();
        }
    }

    g_MdssDirectCache[sl].LastUsedSeq = ++g_MdssDirectSeq;
    iova = 0x40000000u + sl * 0x02000000u;

    /* 0x0541: Async direct-flip path matching Adreno740-KMD DispRunScanout.
     * Never queue an async overwrite of the currently active or previously-latched scanout slot.
     * Only reset g_MdssDirectHoldTicks on the 0->1 Pending transition so superseding bursts cannot
     * starve the emergency hang timeout. */
    if ((q->flags & ELISH_DFLP_FLAG_ASYNC_FENCE) != 0 &&
        !EgMdssDirectIsSlotProtected((LONG)sl) &&
        InterlockedCompareExchange(&g_DfpInit, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0) {
        /* 0x0558: prefer the caller's own per-process RenderSeq (DWM is decoupled from App
         * batches); fall back to the adapter-wide sequence when the process is unknown. */
        UINT targetFence;
        BOOLEAN fenceDwm = FALSE;
        UINT doneForFence;
        if (curIsDwm && curLastSeq != 0) {
            targetFence = (UINT)curLastSeq;
            fenceDwm = TRUE;
        } else {
            targetFence = (UINT)InterlockedCompareExchange(&ad->RenderSeqSubmitted, 0, 0);
        }
        doneForFence = fenceDwm
            ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
            : (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
        if ((LONG)(targetFence - doneForFence) > 0) {
            KIRQL dfpIrql;
            BOOLEAN wasPending = (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0);
            EgDfpEnsureWriteLock();
            KeAcquireSpinLock(&g_DfpWriteLock, &dfpIrql);
            EgDfpSeqBegin();
            g_DfpSlot = sl;
            g_DfpIova = iova;
            g_DfpFence = targetFence;
            InterlockedExchange(&g_DfpFenceDwm, fenceDwm ? 1 : 0);
            g_DfpDwmSubSeq = fenceDwm ? InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0) : 0;
            g_DfpEpoch = ad->Epoch;
            g_DfpPrimAddr = ad->PrimaryAddress;
            g_DfpProc = curProc;
            g_DfpCpuVa = q->cpu_va;
            g_DfpAdapter = ad;
            InterlockedExchange(&g_DfpIsMpoMulti, 0);
            InterlockedExchange(&g_DfpPinMode, 0);
            InterlockedExchange(&g_DfpHasPresentId, 0);
            InterlockedExchange(&g_DfpExpectPinGen, 0);
            (VOID)EgDfpNextJobId();
            g_MdssDirectQueuedSlot = (LONG)sl;
            EgDfpSeqEnd();
            KeReleaseSpinLock(&g_DfpWriteLock, dfpIrql);
            InterlockedExchange(&g_DfpHasJob, 1);
            InterlockedExchange(&g_MdssDirectPending, 1);
            InterlockedExchange(&g_MdssDirectMode, 1);
            if (!wasPending) {
                InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
            }
            KeSetEvent(&g_DfpWakeEvent, 0, FALSE);
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            q->status = 1u;
            q->iova = iova;
            q->slot = sl;
            q->cache_hit = hit ? 1u : 0u;
            q->waited_us = 0u;
            return STATUS_SUCCESS;
        }
    }

    /* Inline arming cancels any older queued async frame so it can never overwrite this newer one. */
    if (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) != 0) {
        KIRQL dfpIrql;
        EgDfpEnsureWriteLock();
        KeAcquireSpinLock(&g_DfpWriteLock, &dfpIrql);
        EgDfpSeqBegin();
        (VOID)EgDfpNextJobId();
        InterlockedExchange(&g_DfpHasJob, 0);
        g_MdssDirectQueuedSlot = -1;
        InterlockedExchange(&g_MdssDirectPending, 0);
        EgDfpSeqEnd();
        KeReleaseSpinLock(&g_DfpWriteLock, dfpIrql);
    }

    w = EgFlipWait(20000);
    if (w != ~0u && InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
        g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
        EgPromoteArmedPresentIds(ad);
        { LONG prevDwmSeq0559 = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
          UINT prevDwmRen055I = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
          if (prevDwmSeq0559 != 0) EgDwmNotifyCompositorFlip(prevDwmSeq0559, prevDwmRen055I); }
        InterlockedExchange(&g_MdssDirectArmed, 0);
        InterlockedExchange(&g_MdssDirectArmSeq, 0);
        EgMdssDirectClearSuperseded();
    }
    if (InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
        EgDirectFlipArmLocked(ad, sl, iova, ad->PrimaryAddress, FALSE, 0LL, curIsDwm,
                              curIsDwm ? InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0) : 0,
                              curIsDwm ? (UINT)curLastSeq : 0u);
        InterlockedExchange(&g_DfpBusy, 0);
    } else {
        /* 0x0547 (D-H9): Never report status=1 if DPU arm was skipped due to contention! */
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        q->status = 0u;
        return STATUS_SUCCESS;
    }
    if (g_MdssSmmuStage1 == 0) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        EgMdssDirectReleaseProcess(NULL, 0);
        return STATUS_SUCCESS;
    }

    if ((q->flags & ELISH_DFLP_FLAG_WAIT_AFTER) != 0) {
        EgFlipWait(20000);
    }
    if (InterlockedIncrement(&g_MdssDirectUserFlips) <= 6) {
        EgLog("msmmu: direct CB7 flip iova / hit", ((ULONG64)iova << 32) | (hit ? 1u : 0u));
        EgLogFlushNow();
    }
    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);

    q->status = 1u;
    q->iova = iova;
    q->slot = sl;
    q->cache_hit = hit ? 1u : 0u;
    q->waited_us = w;
    return STATUS_SUCCESS;
}

/* 0x0542: Xiaomi Pad 6S Pro aligned CB7 pin-only escape.
 * Pins user cpu_va into a CB7 slot and binds (slot, iova, pinGen) to EG_ALLOCATION.
 * NEVER writes DPU SRC0_ADDR or CTL_FLUSH here; only VidSch-ordered MPO3 flips hardware. */
static NTSTATUS EgMdssDirectPinUser(EG_ADAPTER *ad, struct elish_escape_direct_pin *q)
{
    PEPROCESS curProc = PsGetCurrentProcess();
    ULONG pages = (ULONG)((EG_FB_SIZE + PAGE_SIZE - 1u) >> PAGE_SHIFT);
    ULONG sl = EG_MDSS_DIRECT_SLOTS, i, iova;
    LONG pinGen = 0;
    BOOLEAN hit = FALSE;
    EG_ALLOCATION *al = NULL;
    BOOLEAN curFound = FALSE;               /* 0x0558: current process has an EG_PROCESS */
    BOOLEAN curIsDwm = FALSE;               /* 0x0558: current process is the compositor */
    LONG curLastSeq = 0;                    /* 0x0558: current process's LastSubmittedRenderSeq */

    q->status = 0;
    q->iova = 0;
    q->slot = 0;
    q->cache_hit = 0;
    q->reserved = 0;

    if (ad == NULL || !ad->Display || ad->SystemDisplay != 0 || !g_DisplayEnable ||
        InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) != 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || g_MdssSmmuStage1 == 0 || g_AppsSmmu == NULL ||
        g_MdssL3Va[0][0] == NULL || g_MdssL3Va[EG_MDSS_DIRECT_SLOTS - 1u][0] == NULL ||
        (ad->Dxgk.DxgkCbAcquireHandleData == NULL && ad->Dxgk.DxgkCbGetHandleData == NULL) ||
        !EgFlipInit()) {
        return STATUS_SUCCESS;
    }
    if (q->km_alloc == 0u || q->width != EG_FB_W || q->height != EG_FB_H || q->pitch != EG_FB_PITCH ||
        q->cpu_va == 0 || (q->cpu_va & (PAGE_SIZE - 1u)) != 0 ||
        q->size < EG_FB_SIZE || pages > EG_MDSS_DIRECT_L2_COUNT * 512u) {
        return STATUS_SUCCESS;
    }
    curFound = EgProcCurrentSnapshot(&curIsDwm, &curLastSeq);
    DXGKARG_RELEASE_HANDLE pinRelHandle = NULL;
    {
        /* 0x0543/0x0545 (C8): WDDM 2.0+ forbids legacy DxgkCbGetHandleData. Keep relHandle alive
         * until AFTER al->DirectSlot/Iova/Fence/Gen are written (zero UAF window). */
        DXGKARGCB_GETHANDLEDATA gh;
        PVOID rawAl = NULL;
        RtlZeroMemory(&gh, sizeof(gh));
        gh.hObject = q->km_alloc;
        gh.Type = DXGK_HANDLE_ALLOCATION;
        if (ad->Dxgk.DxgkCbAcquireHandleData != NULL &&
            ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
            rawAl = ad->Dxgk.DxgkCbAcquireHandleData(&gh, &pinRelHandle);
            al = EgAsAlloc(rawAl);
            if (al == NULL && pinRelHandle != NULL) {
                DXGKARGCB_RELEASEHANDLEDATA rel;
                rel.ReleaseHandle = pinRelHandle;
                rel.Type = DXGK_HANDLE_ALLOCATION;
                ad->Dxgk.DxgkCbReleaseHandleData(rel);
                pinRelHandle = NULL;
            }
        } else if (ad->Dxgk.DxgkCbGetHandleData != NULL) {
            rawAl = ad->Dxgk.DxgkCbGetHandleData(&gh);
            al = EgAsAlloc(rawAl);
        }
    }
    if (al == NULL) {
        if (InterlockedIncrement(&g_MdssDirectUserFails) <= 4) {
            EgLog("msmmu: DPIN handle resolve failed km_alloc", q->km_alloc);
            EgLogFlushNow();
        }
        return STATUS_SUCCESS;
    }

    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    if (g_MdssSmmuStage1 == 0) {
        /* 0x0547 (D-C4): Release pinRelHandle on early return! */
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        if (pinRelHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
            DXGKARGCB_RELEASEHANDLEDATA rel;
            rel.ReleaseHandle = pinRelHandle;
            rel.Type = DXGK_HANDLE_ALLOCATION;
            ad->Dxgk.DxgkCbReleaseHandleData(rel);
        }
        return STATUS_SUCCESS;
    }

    for (i = 0; i < EG_MDSS_DIRECT_SLOTS; i++) {
        if (g_MdssDirectCache[i].InUse &&
            g_MdssDirectCache[i].Process == curProc &&
            g_MdssDirectCache[i].CpuVa == q->cpu_va &&
            g_MdssDirectCache[i].Pages == pages) {
            sl = i;
            hit = TRUE;
            break;
        }
    }

    if (!hit) {
        ULONG64 bestSeq = ~0ull;
        ULONG victim = EG_MDSS_DIRECT_SLOTS;
        PMDL mdl = NULL;
        PPFN_NUMBER pfns;

        for (i = 0; i < EG_MDSS_DIRECT_SLOTS; i++) {
            if (!g_MdssDirectCache[i].InUse) {
                victim = i;
                break;
            }
            if ((LONG)i != g_MdssDirectActiveSlot && !EgMdssDirectIsSlotProtected((LONG)i) &&
                g_MdssDirectCache[i].LastUsedSeq < bestSeq) {
                bestSeq = g_MdssDirectCache[i].LastUsedSeq;
                victim = i;
            }
        }
        if (victim >= EG_MDSS_DIRECT_SLOTS) {
            /* 0x0547 (D-C4): Release pinRelHandle on early return! */
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            if (pinRelHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
                DXGKARGCB_RELEASEHANDLEDATA rel;
                rel.ReleaseHandle = pinRelHandle;
                rel.Type = DXGK_HANDLE_ALLOCATION;
                ad->Dxgk.DxgkCbReleaseHandleData(rel);
            }
            return STATUS_SUCCESS;
        }
        sl = victim;

        if (g_MdssDirectCache[sl].InUse) {
            ULONG l2i;
            InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
            if (EgFlipWait(20000) == ~0u) {
                /* 0x0547 (D-C5/D-C4): Do not unlock live DMA MDL on timeout; release handle lock. */
                KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                if (pinRelHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
                    DXGKARGCB_RELEASEHANDLEDATA rel;
                    rel.ReleaseHandle = pinRelHandle;
                    rel.Type = DXGK_HANDLE_ALLOCATION;
                    ad->Dxgk.DxgkCbReleaseHandleData(rel);
                }
                return STATUS_SUCCESS;
            }
            /* 0x0545 (C9): Zero L3 PTEs and TLBI BEFORE unlocking MDL so DPU never DMAs freed pages. */
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssL3Va[sl][l2i] != NULL) {
                    RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                }
            }
            KeMemoryBarrier();
            EgMdssSmmuTlbiCb();
            if (g_MdssDirectCache[sl].Mdl != NULL) {
                MmUnlockPages(g_MdssDirectCache[sl].Mdl);
                IoFreeMdl(g_MdssDirectCache[sl].Mdl);
                g_MdssDirectCache[sl].Mdl = NULL;
            }
            g_MdssDirectCache[sl].InUse = FALSE;
        }

        mdl = IoAllocateMdl((PVOID)(ULONG_PTR)q->cpu_va, EG_FB_SIZE, FALSE, FALSE, NULL);
        if (mdl != NULL) {
            __try {
                MmProbeAndLockPages(mdl, UserMode, IoReadAccess);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                IoFreeMdl(mdl);
                mdl = NULL;
            }
        }
        if (mdl != NULL) {
            pfns = MmGetMdlPfnArray(mdl);
            for (i = 0; i < pages; i++) {
                g_MdssL3Va[sl][i >> 9][i & 511u] = ((ULONG64)pfns[i] << PAGE_SHIFT) | EG_MDSS_PTE_L3_PAGE_NC;
            }
            InterlockedExchange(&g_MdssDirectLastErr, 0x01);
        } else {
            /* 0x0555: Never fall back to unpinned MmGetPhysicalAddress (risks DPU6 DMAing freed
             * user pages during high-frequency window resizes). Cleanly fail the pin instead. */
            ULONG l2i;
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssL3Va[sl][l2i] != NULL) {
                    RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
                }
            }
            KeMemoryBarrier();
            EgMdssSmmuTlbiCb();
            InterlockedIncrement(&g_MdssDirectUserFails);
            InterlockedExchange(&g_MdssDirectLastErr, 0x05);
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            if (pinRelHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
                DXGKARGCB_RELEASEHANDLEDATA rel;
                rel.ReleaseHandle = pinRelHandle;
                rel.Type = DXGK_HANDLE_ALLOCATION;
                ad->Dxgk.DxgkCbReleaseHandleData(rel);
            }
            return STATUS_SUCCESS;
        }
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();

        g_MdssDirectCache[sl].Process = curProc;
        g_MdssDirectCache[sl].CpuVa = q->cpu_va;
        g_MdssDirectCache[sl].Pages = pages;
        g_MdssDirectCache[sl].Mdl = mdl;
        pinGen = InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
        if (pinGen == 0) {
            pinGen = InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
        }
        KeMemoryBarrier();
        g_MdssDirectCache[sl].InUse = TRUE;
        if (InterlockedIncrement(&g_MdssDirectUserMisses) <= 8) {
            EgLog("msmmu: DPIN bound CB7 slot / va_lo", ((ULONG64)sl << 32) | (ULONG)(q->cpu_va & 0xFFFFFFFFull));
            EgLogFlushNow();
        }
    } else {
        pinGen = InterlockedCompareExchange(&g_MdssDirectCache[sl].PinGen, 0, 0);
        if (pinGen == 0) {
            pinGen = InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
        }
    }

    g_MdssDirectCache[sl].LastUsedSeq = ++g_MdssDirectSeq;
    iova = 0x40000000u + sl * 0x02000000u;

    InterlockedExchange(&al->DirectSlot, (LONG)sl);
    InterlockedExchange(&al->DirectIova, (LONG)iova);
    /* 0x0544/0x0549: Snapshot cross-node RenderSeq submitted right before DPIN (ExecuteFlush completed)
     * so MPO3 never scans out a buffer while the GPU is still rendering into it!
     * 0x0558: snapshot the CALLING PROCESS's own LastSubmittedRenderSeq when known (DWM is no
     * longer coupled to Edge/App submissions); fall back to the adapter-wide sequence when the
     * process is unknown or has not submitted yet.  DirectDwm records which watermark applies. */
    if (curFound && curLastSeq != 0) {
        InterlockedExchange(&al->DirectFence, curLastSeq);
        InterlockedExchange(&al->DirectDwm, curIsDwm ? 1 : 0);
        InterlockedExchange(&al->DirectSubSeq,
                            curIsDwm ? InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0) : 0);
    } else {
        InterlockedExchange(&al->DirectFence, InterlockedCompareExchange(&ad->RenderSeqSubmitted, 0, 0));
        InterlockedExchange(&al->DirectDwm, 0);
        InterlockedExchange(&al->DirectSubSeq, 0);
    }
    KeMemoryBarrier();
    InterlockedExchange(&al->DirectGen, pinGen);
    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
    if (pinRelHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
        DXGKARGCB_RELEASEHANDLEDATA rel;
        rel.ReleaseHandle = pinRelHandle;
        rel.Type = DXGK_HANDLE_ALLOCATION;
        ad->Dxgk.DxgkCbReleaseHandleData(rel);
    }

    q->status = 1u;
    q->iova = iova;
    q->slot = sl;
    q->cache_hit = hit ? 1u : 0u;
    return STATUS_SUCCESS;
}

static VOID EgMdssDirectReleaseSlot(LONG sl, LONG expectPinGen)
{
    ULONG l2i;
    if (sl < 0 || sl >= (LONG)EG_MDSS_DIRECT_SLOTS || expectPinGen == 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    if (!g_MdssDirectCache[sl].InUse ||
        InterlockedCompareExchange(&g_MdssDirectCache[sl].PinGen, 0, 0) != expectPinGen) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return;
    }
    if (sl == g_MdssDirectQueuedSlot) {
        KIRQL dfpIrql;
        EgDfpEnsureWriteLock();
        KeAcquireSpinLock(&g_DfpWriteLock, &dfpIrql);
        EgDfpSeqBegin();
        (VOID)EgDfpNextJobId();
        InterlockedExchange(&g_DfpHasJob, 0);
        g_MdssDirectQueuedSlot = -1;
        InterlockedExchange(&g_MdssDirectPending, 0);
        EgDfpSeqEnd();
        KeReleaseSpinLock(&g_DfpWriteLock, dfpIrql);
    }
    if (sl == g_MdssDirectActiveSlot) {
        if (EgFlipInit()) {
            EgFlipWrite(0);
            (VOID)EgFlipWait(20000);
        }
        g_MdssDirectActiveSlot = -1;
        g_MdssDirectPrevActiveSlot = -1;
        InterlockedExchange(&g_MdssDirectMode, 0);
        InterlockedExchange(&g_MdssDirectArmed, 0);
        InterlockedExchange(&g_MdssDirectArmSeq, 0);
        InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
        InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
        InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
        g_MdssDirectArmedAddr = 0;
        g_MdssDirectLatchedAddr = 0;
        EgMdssDirectClearSuperseded();
    } else if (sl == g_MdssDirectPrevActiveSlot) {
        if (EgFlipInit()) {
            (VOID)EgFlipWait(20000);
        }
        g_MdssDirectPrevActiveSlot = -1;
    }
    for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
        if (g_MdssL3Va[sl][l2i] != NULL) {
            RtlZeroMemory(g_MdssL3Va[sl][l2i], PAGE_SIZE);
        }
    }
    if (g_AppsSmmu != NULL && g_MdssSmmuStage1 != 0) {
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();
    }
    if (g_MdssDirectCache[sl].Mdl != NULL) {
        MmUnlockPages(g_MdssDirectCache[sl].Mdl);
        IoFreeMdl(g_MdssDirectCache[sl].Mdl);
        g_MdssDirectCache[sl].Mdl = NULL;
    }
    InterlockedIncrement(&g_MdssDirectCache[sl].PinGen);
    g_MdssDirectCache[sl].InUse = FALSE;
    g_MdssDirectCache[sl].Process = NULL;
    g_MdssDirectCache[sl].CpuVa = 0;
    g_MdssDirectCache[sl].Pages = 0;
    g_MdssDirectCache[sl].LastUsedSeq = 0;
    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS EgMdssMpo3CommitUser(EG_ADAPTER *ad, struct elish_escape_mpo3 *q)
{
    PEPROCESS curProc = PsGetCurrentProcess();
    DPU6_MPO_PLANE hwPlanes[DPU6_MPO_MAX_PLANES];
    ULONG p, i, cbFsr;
    BOOLEAN needTlbi = FALSE;

    q->status = 0u;
    InterlockedIncrement(&g_MpoEscCalls);

    if (ad != NULL && InterlockedCompareExchange(&ad->PowerSuspended, 0, 0) != 0) {
        q->status = 1u;
        return STATUS_SUCCESS;
    }

    if (ad == NULL || !ad->Display || ad->SystemDisplay != 0 || !g_DisplayEnable ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || !g_Dpu6Mpo.Initialized ||
        g_MdssSmmuStage1 == 0 || g_AppsSmmu == NULL || !g_MdssMpoL3Ready ||
        q->plane_count == 0u || q->plane_count > DPU6_MPO_MAX_PLANES || !EgFlipInit()) {
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(hwPlanes, sizeof(hwPlanes));
    KeWaitForSingleObject(&g_MdssDirectLock, Executive, KernelMode, FALSE, NULL);
    if (g_MdssSmmuStage1 == 0 || !g_Dpu6Mpo.Initialized) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }

    /* Wait for any pending CTL_FLUSH before modifying MPO L3 PTEs */
    if (EgFlipWait(20000) == ~0u) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }

    for (p = 0u; p < q->plane_count; p++) {
        const struct elish_escape_mpo3_plane *pl = &q->planes[p];
        ULONG pages = (ULONG)((pl->size + PAGE_SIZE - 1u) >> PAGE_SHIFT);
        LONG sw = pl->src_r - pl->src_l;
        LONG sh = pl->src_b - pl->src_t;
        LONG dw = pl->dst_r - pl->dst_l;
        LONG dh = pl->dst_b - pl->dst_t;

        if (pl->cpu_va == 0u || (pl->cpu_va & (PAGE_SIZE - 1u)) != 0u ||
            pl->size == 0u || pl->pitch == 0u || pages == 0u ||
            pages > EG_MDSS_DIRECT_L2_COUNT * 512u ||
            sw <= 0 || sh <= 0 || sw != dw || sh != dh ||
            pl->dst_l < 0 || pl->dst_t < 0 ||
            pl->dst_r > (LONG)EG_FB_W || pl->dst_b > (LONG)EG_FB_H) {
            KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
            return STATUS_SUCCESS;
        }

        if (!(g_MdssMpoProc[p] == curProc && g_MdssMpoVa[p] == pl->cpu_va && g_MdssMpoPages[p] == pages)) {
            PMDL mdl = NULL;
            ULONG l2i;
            ULONG nb = g_MdssMpoL3Bank[p] ^ 1u;
            ULONG ob = g_MdssMpoL3Bank[p];
            /* 0x054A (D-C2b): Populate inactive L3 bank first, then atomically swap L2 PDEs + TLBI
             * so DPU never fetches a zeroed or half-updated L3 table mid-scanout. */
            for (l2i = 0u; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssMpoL3Va[p][nb][l2i] != NULL) {
                    RtlZeroMemory(g_MdssMpoL3Va[p][nb][l2i], PAGE_SIZE);
                }
            }
            mdl = IoAllocateMdl((PVOID)(ULONG_PTR)pl->cpu_va, (ULONG)pl->size, FALSE, FALSE, NULL);
            if (mdl != NULL) {
                __try {
                    MmProbeAndLockPages(mdl, UserMode, IoReadAccess);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    IoFreeMdl(mdl);
                    mdl = NULL;
                }
            }
            if (mdl != NULL) {
                PPFN_NUMBER pfns = MmGetMdlPfnArray(mdl);
                for (i = 0u; i < pages; i++) {
                    g_MdssMpoL3Va[p][nb][i >> 9][i & 511u] = ((ULONG64)pfns[i] << PAGE_SHIFT) | EG_MDSS_PTE_L3_PAGE_NC;
                }
            } else {
                BOOLEAN vaOk = TRUE;
                __try {
                    for (i = 0u; i < pages; i++) {
                        const UCHAR *va = (const UCHAR *)(ULONG_PTR)(pl->cpu_va + ((ULONG64)i << PAGE_SHIFT));
                        volatile UCHAR touch = *va;
                        PHYSICAL_ADDRESS pa = MmGetPhysicalAddress((PVOID)va);
                        UNREFERENCED_PARAMETER(touch);
                        if (pa.QuadPart == 0 || (pa.QuadPart & (PAGE_SIZE - 1u)) != 0) {
                            vaOk = FALSE;
                            break;
                        }
                        g_MdssMpoL3Va[p][nb][i >> 9][i & 511u] = ((ULONG64)pa.QuadPart) | EG_MDSS_PTE_L3_PAGE_NC;
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    vaOk = FALSE;
                }
                if (!vaOk) {
                    for (l2i = 0u; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                        if (g_MdssMpoL3Va[p][nb][l2i] != NULL) {
                            RtlZeroMemory(g_MdssMpoL3Va[p][nb][l2i], PAGE_SIZE);
                        }
                    }
                    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
                    return STATUS_SUCCESS;
                }
            }
            KeMemoryBarrier();
            for (l2i = 0u; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                g_MdssL2Va[128u + p * 16u + l2i] = g_MdssMpoL3Pa[p][nb][l2i] | 0x3ull;
            }
            KeMemoryBarrier();
            EgMdssSmmuTlbiCb();
            g_MdssMpoL3Bank[p] = nb;
            for (l2i = 0u; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssMpoL3Va[p][ob][l2i] != NULL) {
                    RtlZeroMemory(g_MdssMpoL3Va[p][ob][l2i], PAGE_SIZE);
                }
            }
            if (g_MdssMpoMdl[p] != NULL) {
                MmUnlockPages(g_MdssMpoMdl[p]);
                IoFreeMdl(g_MdssMpoMdl[p]);
                g_MdssMpoMdl[p] = NULL;
            }
            g_MdssMpoProc[p] = curProc;
            g_MdssMpoVa[p] = pl->cpu_va;
            g_MdssMpoPages[p] = pages;
            g_MdssMpoMdl[p] = mdl;
            needTlbi = FALSE;
        }

        hwPlanes[p].Enabled = TRUE;
        hwPlanes[p].AlphaBlend = (pl->alpha_blend != 0u) ? TRUE : FALSE;
        hwPlanes[p].LayerIndex = pl->layer_index;
        hwPlanes[p].Format = (pl->format != 0u) ? pl->format : DPU6_FMT_A8R8G8B8;
        hwPlanes[p].Iova = 0x50000000u + p * 0x02000000u;
        hwPlanes[p].Pitch = pl->pitch;
        hwPlanes[p].SrcL = pl->src_l;
        hwPlanes[p].SrcT = pl->src_t;
        hwPlanes[p].SrcR = pl->src_r;
        hwPlanes[p].SrcB = pl->src_b;
        hwPlanes[p].DstL = pl->dst_l;
        hwPlanes[p].DstT = pl->dst_t;
        hwPlanes[p].DstR = pl->dst_r;
        hwPlanes[p].DstB = pl->dst_b;
    }

    if (needTlbi) {
        KeMemoryBarrier();
        EgMdssSmmuTlbiCb();
    }

    if (!Dpu6MpoCommitPlanes(&g_Dpu6Mpo, hwPlanes, q->plane_count)) {
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }

    InterlockedExchange(&g_FbFront, -1);
    InterlockedExchange(&g_MdssDirectMode, 1);

    cbFsr = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x58u));
    if ((cbFsr & ~0x400u) != 0) {
        ULONG farLo = READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + g_MdssSmmuCbOff + 0x60u));
        EgLog("msmmu: mpo3 CB7 fault, falling back to single-plane! fsr / far_lo", ((ULONG64)cbFsr << 32) | farLo);
        EgLogFlushNow();
        Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, (ULONG)EG_FB_PA);
        g_Dpu6Mpo.Initialized = FALSE;
        KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }

    KeSetEvent(&g_MdssDirectLock, IO_NO_INCREMENT, FALSE);
    q->status = 1u;
    return STATUS_SUCCESS;
}

static BOOLEAN EgIntf1Init(VOID)
{
    PHYSICAL_ADDRESS pa;
    ULONG te, hs, vp, vs, ve, flc;

    if (g_Intf1State == 1) {
        return TRUE;
    }
    if (g_Intf1State != 0 || InterlockedCompareExchange(&g_Intf1State, 2, 0) != 0) {
        return FALSE;
    }
    pa.QuadPart = (LONGLONG)EG_INTF1_PAGE_PA;
    g_Intf1 = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_Intf1 == NULL) {
        EgLog("scan: intf1 map failed", 0);
        InterlockedExchange(&g_Intf1State, -1);
        return FALSE;
    }
    g_Intf1 += EG_INTF1_OFS;
    te = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_TE_EN));
    EgLog("scan: intf1 timing engine en", te);
    EgLogFlushNow();
    if ((te & 1u) == 0) {
        InterlockedExchange(&g_Intf1State, -1);
        return FALSE;
    }
    hs = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_HSYNC_CTL));
    vp = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_VSYNC_PERIOD));
    vs = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_V_START));
    ve = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_V_END));
    flc = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FLC_EN));
    EgLog("scan: intf1 hsync ctl", hs);
    EgLog("scan: intf1 vsync period (pclk)", vp);
    EgLog("scan: intf1 v start / v end (pclk)", ((ULONG64)vs << 32) | ve);
    EgLog("scan: intf1 frame/line count en", flc);
    g_Intf1Htotal = hs >> 16;
    if (g_Intf1Htotal < 500 || g_Intf1Htotal > 8000) {
        EgLog("scan: implausible htotal, refused", g_Intf1Htotal);
        InterlockedExchange(&g_Intf1State, -1);
        return FALSE;
    }
    g_Intf1Vtotal = vp / g_Intf1Htotal;
    g_Intf1Vstart = vs / g_Intf1Htotal;
    g_Intf1Vend = (ve + 1u) / g_Intf1Htotal;
    EgLog("scan: htotal / vtotal", ((ULONG64)g_Intf1Htotal << 32) | g_Intf1Vtotal);
    EgLog("scan: active lines start / end", ((ULONG64)g_Intf1Vstart << 32) | g_Intf1Vend);
    if (g_Intf1Vtotal < 1000 || g_Intf1Vtotal > 8000 ||
        g_Intf1Vend <= g_Intf1Vstart || g_Intf1Vend > g_Intf1Vtotal) {
        EgLog("scan: implausible timing, refused", 0);
        InterlockedExchange(&g_Intf1State, -1);
        return FALSE;
    }
    if ((flc & 3u) != 3u) {
        // the counters are off (Linux sets 0x3 when it programs the timing engine); counters only
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FLC_EN), flc | 3u);
        EgLog("scan: frame/line counters enabled, was", flc);
    }
    EgIntfTryPanel120Hz(hs, vp);
    EgSetupMdssSmmuStage1();
    EgLogFlushNow();
    InterlockedExchange(&g_Intf1State, 1);
    return TRUE;
}

static __forceinline VOID EgIntf1ReadPos(ULONG *outFrame, ULONG *outLine)
{
    ULONG f1 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FRAME_COUNT));
    ULONG ln = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_LINE_COUNT));
    ULONG f2 = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_FRAME_COUNT));
    if (f2 != f1) {
        ln = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_LINE_COUNT));
        f1 = f2;
    }
    *outFrame = f1;
    *outLine = ln;
}

static __forceinline ULONG64 EgQpcTo100ns(ULONG64 ticks, ULONG64 freq)
{
    return (ticks / freq) * 10000000ull + ((ticks % freq) * 10000000ull) / freq;
}

/* 0x054B (S-H2): Match 6S Pro hw.c -- always read live MMIO CP_RB_RPTR on the active ring
 * (shadow DMA only flushes every RB_BLKSZ=4 dwords and can lag behind WPTR by 1-3 dwords). */
static __forceinline ULONG EgHwReadRptr(EG_HW *hw)
{
    return EgGpuRead(hw, EG_CP_RB_RPTR);
}

// Wait until the CP has read everything up to our write pointer.
static BOOLEAN EgHwWaitIdle(EG_HW *hw, ULONG ms)
{
    LARGE_INTEGER step;
    ULONG i;

    step.QuadPart = -10000;                 // 1 ms
    for (i = 0; i < ms; i++) {
        if (EgHwReadRptr(hw) == hw->Wptr) {
            EgLog("hw: rptr reached wptr after ms", i);
            return TRUE;
        }
        KeDelayExecutionThread(KernelMode, FALSE, &step);
    }
    return FALSE;
}

// The PEP's 64x64 solid fill (turnip r2d path), submitted by this driver into memory this
// driver mapped: target at GPU VA 0x40000000 through our own level 2 / level 3 tables hung
// on the PEP's level 1 table.  Bank 1 outputs 32-bit physical addresses, so all of it is
// allocated below 4 GB.  Nothing is freed afterwards (the GPU keeps the mappings).
static VOID EgHwSelfTest(EG_HW *hw)
{
    PHYSICAL_ADDRESS low, high, skip;
    PMDL mdl;
    PPFN_NUMBER pfn;
    volatile ULONG *pix;
    ULONG64 *tables, tablesPa;
    const ULONG c = 0x21, expect = 0x54433221u, seqno = EG_PEP_SCRATCH_VA + 0x100u;
    ULONG i, good = 0;
    LARGE_INTEGER ms1;

    if (hw->Root[1] != 0) {
        EgLog("selftest: root[1] already used, skipped", hw->Root[1]);
        return;
    }
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFull;
    skip.QuadPart = 0;
    mdl = MmAllocatePagesForMdlEx(low, high, skip, EG_TEST_BYTES, MmNonCached, MM_ALLOCATE_FULLY_REQUIRED);
    if (mdl == NULL) {
        EgLog("selftest: target alloc failed", 0);
        return;
    }
    pix = (volatile ULONG *)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmNonCached, NULL, FALSE,
                                                         NormalPagePriority);
    tables = (ULONG64 *)MmAllocateContiguousMemorySpecifyCache(2 * PAGE_SIZE, low, high, skip, MmNonCached);
    if (pix == NULL || tables == NULL) {
        EgLog("selftest: map or table alloc failed", 0);
        return;
    }
    for (i = 0; i < EG_TEST_BYTES / 4u; i++) {
        pix[i] = 0xDEADBEEFu;
    }
    RtlZeroMemory(tables, 2 * PAGE_SIZE);
    tablesPa = (ULONG64)MmGetPhysicalAddress(tables).QuadPart;
    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < EG_TEST_BYTES / PAGE_SIZE; i++) {       // level 3: second page of 'tables'
        tables[512 + i] = ((ULONG64)pfn[i] << PAGE_SHIFT) | EG_PTE_PAGE | EG_PTE_AP_UNPRIV | EG_PTE_AF;
    }
    tables[0] = (tablesPa + PAGE_SIZE) | EG_PTE_TABLE;      // level 2 entry 0 -> level 3
    KeMemoryBarrier();
    EgLog("selftest: target first page pa", (ULONG64)pfn[0] << PAGE_SHIFT);
    EgLog("selftest: tables pa, about to link root[1]", tablesPa);
    EgLogFlushNow();
    hw->Root[1] = tablesPa | EG_PTE_TABLE;                  // was invalid: no TLB entry to flush
    KeMemoryBarrier();

    EgRingPut(hw, EgPkt4(0x8C01, 1));       // RB_A2D_PIXEL_CNTL
    EgRingPut(hw, 0);
    EgRingPut(hw, EgPkt4(0x8C00, 1));       // RB_A2D_BLT_CNTL: solid, RGBA8, mask f
    EgRingPut(hw, 0x00F03080u);
    EgRingPut(hw, EgPkt4(0x8400, 1));       // GRAS_A2D_BLT_CNTL
    EgRingPut(hw, 0x00F03080u);
    EgRingPut(hw, EgPkt4(0xACC0, 1));       // SP_A2D_OUTPUT_INFO
    EgRingPut(hw, 0x0000F180u);
    EgRingPut(hw, EgPkt4(0x8C17, 4));       // RB_A2D_DEST_BUFFER_INFO / BASE / PITCH
    EgRingPut(hw, 0x00000030u);
    EgRingPut(hw, EG_TEST_VA);
    EgRingPut(hw, 0);
    EgRingPut(hw, 256u >> 6);
    EgRingPut(hw, EgPkt4(0x8405, 2));       // GRAS_A2D_DEST_TL / BR
    EgRingPut(hw, 0);
    EgRingPut(hw, 63u | (63u << 16));
    EgRingPut(hw, EgPkt4(0x8C2C, 4));       // RB_A2D_CLEAR_COLOR_DW0..3
    EgRingPut(hw, c);
    EgRingPut(hw, c + 0x11u);
    EgRingPut(hw, c + 0x22u);
    EgRingPut(hw, c + 0x33u);
    EgRingPut(hw, EgPkt7(0x2C, 1));         // CP_BLIT
    EgRingPut(hw, 3);                       // BLIT_OP_SCALE
    EgRingPut(hw, EgPkt7(0x46, 4));         // CP_EVENT_WRITE PC_CCU_FLUSH_COLOR_TS
    EgRingPut(hw, 0x1D);
    EgRingPut(hw, seqno);
    EgRingPut(hw, 0);
    EgRingPut(hw, 0);
    EgRingPut(hw, EgPkt7(0x46, 4));         // CACHE_FLUSH_TS
    EgRingPut(hw, 0x04);
    EgRingPut(hw, seqno + 8u);
    EgRingPut(hw, 0);
    EgRingPut(hw, 0xE1150000u | c);
    EgRingPut(hw, EgPkt7(0x26, 0));         // CP_WAIT_FOR_IDLE
    KeMemoryBarrier();
    EgLog("selftest: about to write wptr", hw->Wptr);
    EgLogFlushNow();
    EgGpuWrite(hw, EG_CP_RB_WPTR, hw->Wptr);
    if (!EgHwWaitIdle(hw, 1000)) {
        EgLog("selftest: commands not consumed, rptr", EgGpuRead(hw, EG_CP_RB_RPTR));
    }
    ms1.QuadPart = -10000;
    for (i = 0; i < 200 && pix[4095] != expect; i++) {
        KeDelayExecutionThread(KernelMode, FALSE, &ms1);
    }
    for (i = 0; i < 4096; i++) {
        if (pix[i] == expect) {
            good++;
        }
    }
    EgLog("selftest: rbbm status", EgGpuRead(hw, EG_RBBM_STATUS));
    EgLog("selftest: cp hw fault", EgGpuRead(hw, EG_CP_HW_FAULT));
    EgLog("selftest: bank 1 fsr", EgCbRead(hw, EG_CB_FSR));
    EgLog("selftest: bank 1 far lo", EgCbRead(hw, EG_CB_FAR_LO));
    EgLog("selftest: bank 1 fsynr0", EgCbRead(hw, EG_CB_FSYNR0));
    EgLog("selftest: pixel 0", pix[0]);
    EgLog("selftest: pixel 4095", pix[4095]);
    EgLog("selftest: pixels correct (of 0x1000)", good);
    hw->SelfTestOk = (good == 4096);
    EgLog(hw->SelfTestOk ? "KMD RENDERED: 64x64 FILL CORRECT" : "selftest: fill not complete", good);
    EgLogFlushNow();
}

// ---- W2b: run one submission on the GPU -------------------------------------------------
#define EG_CB_TLBIALL       0x618u
#define EG_CB_TLBSYNC       0x7F0u
#define EG_CB_TLBSTATUS     0x7F4u
#define EG_MARK_VA          (EG_PEP_SCRATCH_VA + 0x200u)
#define EG_MARK_INDEX       (0x200u / 4u)

// 0x0522: Per-process L1 root table pool + in-ring CP_SMMU_TABLE_UPDATE (opcode 0x53) on CB0.
// Verified at boot with a self-test; falls back safely to CPU TTBR0/Root[1..3] switch on failure.
static VOID EgHwInitSmmuSwitch(EG_HW *hw)
{
    PHYSICAL_ADDRESS low = { 0 }, high, skip = { 0 };
    ULONG64 *pool, slot0Pa, ttbrNow;
    ULONG i, mark, fsr, fault;

    hw->SmmuSwitchOk = FALSE;
    if (!hw->Attached || !hw->SelfTestOk || hw->Root == NULL || hw->RootPa == 0) {
        return;
    }
    high.QuadPart = 0xFFFFFFFFFull;         // 36-bit physical limit (SMMU PASIZE=1)
    pool = (ULONG64 *)MmAllocateContiguousMemorySpecifyCache(
        EG_PT_SLOTS * PAGE_SIZE, low, high, skip, MmNonCached);
    if (pool == NULL) {
        EgLog("smmu switch: L1 pool alloc failed, using CPU fallback", 0);
        return;
    }
    RtlZeroMemory(pool, EG_PT_SLOTS * PAGE_SIZE);
    RtlZeroMemory(hw->PtSlots, sizeof(hw->PtSlots));
    for (i = 0; i < EG_PT_SLOTS; i++) {
        pool[i * 512u] = hw->Root[0];
        hw->PtSlots[i].Root[0] = hw->Root[0];
        hw->PtSlots[i].PagingGen = -1;
        hw->PtSlots[i].ProcGen = -1;
    }
    KeMemoryBarrier();
    hw->PtPoolVa = pool;
    hw->PtPoolPa = (ULONG64)MmGetPhysicalAddress(pool).QuadPart;
    slot0Pa = hw->PtPoolPa;

    // Self-test CP_SMMU_TABLE_UPDATE (0x53, 4 dwords) on CB0 with ASID 16.
    hw->Scratch[EG_MARK_INDEX] = 0;
    KeMemoryBarrier();
    EgRingPut(hw, EgPkt7(0x26, 0));         // CP_WAIT_FOR_IDLE
    EgRingPut(hw, EgPkt7(0x53, 4));         // CP_SMMU_TABLE_UPDATE
    EgRingPut(hw, (ULONG)(slot0Pa & 0xFFFFFFFFull));
    EgRingPut(hw, (ULONG)(slot0Pa >> 32) | (16u << 16));
    EgRingPut(hw, 0u);                      // CONTEXTIDR
    EgRingPut(hw, 0u);                      // unused on A6xx
    EgRingPut(hw, EgPkt7(0x46, 1));         // CP_EVENT_WRITE
    EgRingPut(hw, 0x31u);                   // CACHE_INVALIDATE
    EgRingPut(hw, EgPkt7(0x26, 0));         // CP_WAIT_FOR_IDLE
    EgRingPut(hw, EgPkt7(0x13, 0));         // CP_WAIT_FOR_ME
    EgRingPut(hw, EgPkt7(0x46, 4));         // CP_EVENT_WRITE CACHE_FLUSH_TS
    EgRingPut(hw, 0x04u);
    EgRingPut(hw, EG_MARK_VA);
    EgRingPut(hw, 0u);
    EgRingPut(hw, 0xE1530001u);
    EgRingPut(hw, EgPkt7(0x26, 0));         // CP_WAIT_FOR_IDLE
    KeMemoryBarrier();
    EgGpuWrite(hw, EG_CP_RB_WPTR, hw->Wptr);

    (VOID)EgHwWaitIdle(hw, 500);
    mark = hw->Scratch[EG_MARK_INDEX];
    ttbrNow = EgCbRead(hw, EG_CB_TTBR0_LO) | ((ULONG64)EgCbRead(hw, EG_CB_TTBR0_HI) << 32);
    fsr = EgCbRead(hw, EG_CB_FSR);
    fault = EgGpuRead(hw, EG_CP_HW_FAULT);
    hw->TestSlot0Pa = slot0Pa;
    hw->TestTtbrNow = ttbrNow;
    hw->TestMark = mark;
    hw->TestFsr = fsr;
    hw->TestFault = fault;

    EgLog("smmu switch test: slot0 pa", slot0Pa);
    EgLog("smmu switch test: cb0 ttbr0 now", ttbrNow);
    EgLog("smmu switch test: mark / fsr", ((ULONG64)mark << 32) | fsr);
    if (mark == 0xE1530001u &&
        (ttbrNow & 0x0000FFFFFFFFF000ull) == slot0Pa &&
        ((ttbrNow >> 48) & 0xFFFFu) == 16u &&
        (fsr & ~0x400u) == 0u && fault == 0) {
        hw->SmmuSwitchOk = TRUE;
        hw->NextAsid = 17u;
        hw->ActiveSlot = 0u;
        hw->NextSlot = 1u;
        hw->PtSlots[0].Asid = 16u;
        hw->LastRoot[1] = hw->LastRoot[2] = hw->LastRoot[3] = 0;
        hw->LastPagingGen = -1;
        hw->LastProcGen = -1;
        EgLog("SMMU HW SWITCH: CP_SMMU_TABLE_UPDATE VERIFIED ON CB0", 1);
    } else {
        EgLog("SMMU HW SWITCH: selftest failed (cp_hw_fault), CPU fallback", fault);
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TTBR0_LO),
                             (ULONG)(hw->RootPa & 0xFFFFFFFFull));
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TTBR0_HI),
                             (ULONG)(hw->RootPa >> 32));
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBIALL), 0);
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0);
        for (i = 0; i < 1000 && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0; i++) {
            KeStallExecutionProcessor(1);
        }
        hw->SmmuSwitchOk = FALSE;
    }
    EgLogFlushNow();
}

// ---- G3: performance counters (read only through MMIO by the CPU) ---------------------------
// Register offsets: Mesa a6xx.xml / a6xx_perfcntrs.xml (A6XX variants).  RBBM_PERFCTR_CNTL = 1 and
// RBBM_PERFCTR_GPU_BUSY_MASKED = ~0 are already written by the PEP (gpu_cp.c, as Linux hw_init).
#define EG_CP_ALWAYS_ON     0x0980u         // 64-bit, 19.2 MHz
#define EG_PERF_CP0         0x0400u         // RBBM_PERFCTR_CP(0), 64-bit
#define EG_PERF_CP1         0x0402u
#define EG_PERF_RBBM0       0x041Cu         // RBBM_PERFCTR_RBBM(0)
#define EG_PERF_RBBM1       0x041Eu
#define EG_PERF_RBBM2       0x0420u
#define EG_CP_PERF_SEL0     0x08D0u         // CP_PERFCTR_CP_SEL(0)
#define EG_RBBM_PERF_SEL0   0x0507u         // RBBM_PERFCTR_RBBM_SEL(0)
#define EG_RBBM_PERFCTR_CNTL 0x0500u
#define EG_PERF_WINDOW      300000000ull    // G4: 30 s (100 ns units; G3 10 s - the log ring kept only 80 s)

static ULONG64 EgGpuRead64(EG_HW *hw, ULONG reg)
{
    ULONG hi, lo, hi2, n;

    hi = EgGpuRead(hw, reg + 1u);
    for (n = 0; n < 4; n++) {
        lo = EgGpuRead(hw, reg);
        hi2 = EgGpuRead(hw, reg + 1u);
        if (hi2 == hi) {
            break;
        }
        hi = hi2;
    }
    return ((ULONG64)hi << 32) | lo;
}

// v[0] always-on, v[1] gpu cycles, v[2] cp busy, v[3] gpu busy, v[4] vbif busy, v[5] uche busy
static VOID EgPerfRead(EG_HW *hw, ULONG64 v[6])
{
    v[0] = EgGpuRead64(hw, EG_CP_ALWAYS_ON);
    v[1] = EgGpuRead64(hw, EG_PERF_CP0);
    v[2] = EgGpuRead64(hw, EG_PERF_CP1);
    v[3] = EgGpuRead64(hw, EG_PERF_RBBM0);
    v[4] = EgGpuRead64(hw, EG_PERF_RBBM1);
    v[5] = EgGpuRead64(hw, EG_PERF_RBBM2);
}

static VOID EgPerfStart(EG_HW *hw)
{
    LARGE_INTEGER f;

    hw->PerfOn = TRUE;
    (VOID)KeQueryPerformanceCounter(&f);
    hw->PerfQpcFreq = (ULONG64)f.QuadPart;
    EgLog("perf: G3 counters, qpc frequency", hw->PerfQpcFreq);
    EgLog("perf:   perfctr cntl (PEP wrote 1)", EgGpuRead(hw, EG_RBBM_PERFCTR_CNTL));
    EgLog("perf:   cp sel 0 / 1 before", ((ULONG64)EgGpuRead(hw, EG_CP_PERF_SEL0) << 32) |
                                         EgGpuRead(hw, EG_CP_PERF_SEL0 + 1u));
    EgLog("perf:   rbbm sel 0 / 1 / 2 before", ((ULONG64)EgGpuRead(hw, EG_RBBM_PERF_SEL0) << 40) |
                                              ((ULONG64)EgGpuRead(hw, EG_RBBM_PERF_SEL0 + 1u) << 20) |
                                              EgGpuRead(hw, EG_RBBM_PERF_SEL0 + 2u));
    EgGpuWrite(hw, EG_CP_PERF_SEL0, 0);             // PERF_CP_ALWAYS_COUNT: core clock cycles
    EgGpuWrite(hw, EG_CP_PERF_SEL0 + 1u, 2);        // PERF_CP_BUSY_CYCLES
    EgGpuWrite(hw, EG_RBBM_PERF_SEL0, 6);           // PERF_RBBM_STATUS_MASKED: GPU busy
    EgGpuWrite(hw, EG_RBBM_PERF_SEL0 + 1u, 9);      // PERF_RBBM_VBIF_BUSY
    EgGpuWrite(hw, EG_RBBM_PERF_SEL0 + 2u, 12);     // PERF_RBBM_UCHE_BUSY
    KeMemoryBarrier();
    EgPerfRead(hw, hw->PerfBase);
    hw->PerfWinStart = KeQueryInterruptTime();
    EgLog("perf:   always-on at start", hw->PerfBase[0]);
    EgLog("perf:   gpu cycles at start", hw->PerfBase[1]);
    EgLogFlushNow();
}

static VOID EgHwState(EG_HW *hw)
{
    EgLog("  hw rptr", EgGpuRead(hw, EG_CP_RB_RPTR));
    EgLog("  hw wptr", hw->Wptr);
    EgLog("  hw rbbm status", EgGpuRead(hw, EG_RBBM_STATUS));
    EgLog("  hw cp hw fault", EgGpuRead(hw, EG_CP_HW_FAULT));
    EgLog("  hw bank 1 fsr", EgCbRead(hw, EG_CB_FSR));
    EgLog("  hw bank 1 far lo", EgCbRead(hw, EG_CB_FAR_LO));
    EgLog("  hw bank 1 fsynr0", EgCbRead(hw, EG_CB_FSYNR0));
}

// The process's level 1 entries for 1-4 GB go into the hardware's level 1 table (entry 0,
// below 1 GB, stays the PEP's: SQE, ring, scratch), the bank's TLB is flushed, and the
// command buffer runs as an indirect buffer.  Only one submission runs at a time, and the
// GPU is idle whenever the tables change.  A batch that does not finish in 2 s marks the
// hardware broken; later submissions are then completed in software again.
// G2: high-resolution timer expiry (DISPATCH_LEVEL) wakes the batch wait in EgHwRun.
_Function_class_(EXT_CALLBACK)
static VOID EgWaitTimerCallback(PEX_TIMER timer, PVOID context)
{
    UNREFERENCED_PARAMETER(timer);
    KeSetEvent(&((EG_HW *)context)->WaitEvent, 0, FALSE);
}

// G4: GPU load for the PEP (qcpep f525g4), which votes DDR bandwidth from it.  Permille of batch
// wall time over windows of >= 200 ms, sent through the named callback object both drivers create.
static PCALLBACK_OBJECT g_LoadCb;
static BOOLEAN g_LoadTried;

static VOID EgLoadSend(EG_HW *hw, ULONG64 pm)
{
    if (!g_LoadTried && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\ElishGpuLoad");
        OBJECT_ATTRIBUTES oa;
        NTSTATUS st;

        g_LoadTried = TRUE;
        InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        st = ExCreateCallback(&g_LoadCb, &oa, TRUE, TRUE);
        if (!NT_SUCCESS(st)) {
            g_LoadCb = NULL;
        }
        EgLog("load: callback object for the pep ddr vote, status", (ULONG)st);
    }
    if (g_LoadCb != NULL) {
        ULONG64 clamped = pm > 1000u ? 1000u : pm;
        hw->LoadLastPm = clamped;
        ExNotifyCallback(g_LoadCb, (PVOID)(ULONG_PTR)clamped, NULL);
    }
}

// G4c: Pre-submit DDR wake-boost before Frame 1 hits VBIF so waking from idle never runs
// a 2560x1600 Acrylic/XAML frame on cold low-speed LPDDR.
static VOID EgLoadPreBoost(EG_HW *hw, ULONG64 qpc0)
{
    ULONG64 idleGap;

    if (hw->PerfQpcFreq == 0) {
        return;
    }
    idleGap = (hw->LoadLastQpc != 0 && qpc0 > hw->LoadLastQpc) ? (qpc0 - hw->LoadLastQpc) : 0u;
    if (hw->LoadStart == 0 || idleGap >= hw->PerfQpcFreq / 20u ||
        (qpc0 <= hw->LoadBoostUntilQpc && hw->LoadLastPm < 850u)) {
        hw->LoadStart = qpc0;
        hw->LoadRunQpc = 0;
        hw->LoadBoostUntilQpc = qpc0 + (hw->PerfQpcFreq * 3ULL) / 2ULL; // 1.5 s hold
        EgLoadSend(hw, 850u);
    }
}

static VOID EgLoadReport(EG_HW *hw, ULONG64 qpc0, ULONG64 qpc1)
{
    ULONG64 pm;
    ULONG64 batchQpc = (qpc1 >= qpc0) ? (qpc1 - qpc0) : 0u;
    ULONG64 idleGap = (hw->LoadLastQpc != 0 && qpc0 > hw->LoadLastQpc) ? (qpc0 - hw->LoadLastQpc) : 0u;
    BOOLEAN wakeBoost = FALSE;

    if (hw->PerfQpcFreq == 0) {
        return;
    }
    hw->LoadLastQpc = qpc1;
    if (hw->LoadStart == 0 || idleGap >= hw->PerfQpcFreq / 20u) {
        // Waking from >= 50 ms idle gap: reset window and hold high DDR OPP for 1.5 s.
        hw->LoadStart = qpc0;
        hw->LoadRunQpc = 0;
        hw->LoadBoostUntilQpc = qpc1 + (hw->PerfQpcFreq * 3ULL) / 2ULL;
        wakeBoost = TRUE;
    } else if (batchQpc >= hw->PerfQpcFreq / 667u) {
        // Any non-trivial UI/Acrylic batch (>= 1.5 ms): extend the 1.5 s DDR hold window so
        // 15-25% GPU-busy 120 Hz shell animations (95% memory-bound) never drop DDR mid-flight.
        hw->LoadBoostUntilQpc = qpc1 + (hw->PerfQpcFreq * 3ULL) / 2ULL;
        if (hw->LoadLastPm < 850u) {
            hw->LoadStart = qpc1;
            hw->LoadRunQpc = 0;
            wakeBoost = TRUE;
        }
    }
    hw->LoadRunQpc += batchQpc;
    if (wakeBoost) {
        pm = 850u;
    } else {
        if (qpc1 <= hw->LoadStart || qpc1 - hw->LoadStart < hw->PerfQpcFreq / 10u) {
            return;
        }
        pm = hw->LoadRunQpc * 1000u / (qpc1 - hw->LoadStart);
        if (qpc1 < hw->LoadBoostUntilQpc && pm < 850u) {
            pm = 850u;
        }
        hw->LoadStart = qpc1;
        hw->LoadRunQpc = 0;
    }
    EgLoadSend(hw, pm);
}

static BOOLEAN EgHwRun(EG_HW *hw, const EG_SUBMIT *s)
{
    LARGE_INTEGER ms1;
    ULONG i, seq;
    BOOLEAN talk = hw->Logged < 12;
    ULONG64 busy0, qpc0, sleeps0;

    if (!hw->Attached || !hw->SelfTestOk || hw->Broken || !s->Virtual || !s->RootOk) {
        return FALSE;
    }
    if (s->Ibs == NULL &&                   // W3: an IB list is checked entry by entry
        (s->Size < 4 || (s->Size & 3u) != 0 || s->Size > 0x100000u ||
         s->Va < 0x40000000ull || s->Va + s->Size > 0x100000000ull)) {
        return FALSE;
    }
    if ((READ_REGISTER_ULONG((volatile ULONG *)(hw->Gpucc + EG_GX_GDSCR)) & 0x80000000u) == 0) {
        EgLog("hw run: gx is off", 0);
        hw->Broken = TRUE;
        return FALSE;
    }
    // G3: GX is on (checked just above), so the counters can be read
    if (!hw->PerfOn) {
        EgPerfStart(hw);
    }
    busy0 = EgGpuRead64(hw, EG_PERF_RBBM0);
    qpc0 = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    EgLoadPreBoost(hw, qpc0);
    sleeps0 = hw->WaitSleeps;
    if (talk) {
        hw->Logged++;
        EgLog("hw run: va", s->Va);
        EgLog("hw run: bytes", s->Size);
        EgLog("hw run: root[1]", s->Root[1]);
        EgLogFlushNow();
    }
    BOOLEAN ptSwitched = FALSE;
    {
        LONG pgen = hw->PagingGen;
        if (hw->LastRoot[1] != s->Root[1] || hw->LastRoot[2] != s->Root[2] ||
            hw->LastRoot[3] != s->Root[3] || hw->LastPagingGen != pgen ||
            hw->LastProcGen != s->ProcGen) {
            ptSwitched = TRUE;
            hw->Root[1] = s->Root[1];
            hw->Root[2] = s->Root[2];
            hw->Root[3] = s->Root[3];
            KeMemoryBarrier();
            WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBIALL), 0);
            WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0);
            for (i = 0; i < 1000 && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0; i++) {
                KeStallExecutionProcessor(1);
            }
            hw->LastRoot[1] = s->Root[1];
            hw->LastRoot[2] = s->Root[2];
            hw->LastRoot[3] = s->Root[3];
            hw->LastPagingGen = pgen;
            hw->LastProcGen = s->ProcGen;
        }
    }

    seq = ++hw->Seq | 0xE1000000u;
    // D1b-6c: start every submission with clean GPU caches, as Linux msm does (a6xx_set_pagetable:
    // CACHE_INVALIDATE after every page table switch, "to be sure there isn't anything lingering";
    // a6xx_submit: PC_CCU_INVALIDATE_DEPTH + _COLOR before the IBs).  turnip relies on it (its own
    // start-of-command-buffer invalidates are only "pending" and emitted lazily).  Without them the
    // GPU could read UCHE / CCU lines left by the previous submission - another process's data at
    // the same GPU VA (every process allocates from the same 1-4 GB range), or stale texture lines of
    // GDI surfaces that win32k rewrote on the CPU: suspected cause of the colour blocks, offset /
    // ghost tiles and stale window contents on the desktop.
    // Only invalidate UCHE/CCU when switching page tables / paging generation (matches Linux
    // msm a6xx_set_pagetable). Back-to-back same-process batches (e.g. DWM animation/blur)
    // keep warm cache lines instead of thrashing DDR on every submission.
    if (ptSwitched) {
        EgRingPut(hw, EgPkt7(0x46, 1));         // CP_EVENT_WRITE
        EgRingPut(hw, 0x31u);                   // CACHE_INVALIDATE (UCHE)
        EgRingPut(hw, EgPkt7(0x46, 1));
        EgRingPut(hw, 0x18u);                   // PC_CCU_INVALIDATE_DEPTH
        EgRingPut(hw, EgPkt7(0x46, 1));
        EgRingPut(hw, 0x19u);                   // PC_CCU_INVALIDATE_COLOR
    }
    if (s->Ibs != NULL) {
        // W3: turnip's command streams, each as IB1 (they call their own IB2s).
        ULONG k;
        for (k = 0; k < s->IbCount; k++) {
            ULONG64 va = s->Ibs[k].iova;
            ULONG dw = s->Ibs[k].dwords;
            if (dw == 0 || dw > 0x100000u || va < ELISH_GPU_VA_MIN ||
                va + (ULONG64)dw * 4u > ELISH_GPU_VA_MAX) {
                EgLog("hw run: ib outside 1-4 GB, skipped, index", k);
                EgLog("  ib va", va);
                continue;
            }
            EgRingPut(hw, EgPkt7(0x3F, 3)); // CP_INDIRECT_BUFFER
            EgRingPut(hw, (ULONG)va);
            EgRingPut(hw, (ULONG)(va >> 32));
            EgRingPut(hw, dw);
        }
    } else {
        EgRingPut(hw, EgPkt7(0x3F, 3));     // CP_INDIRECT_BUFFER
        EgRingPut(hw, (ULONG)s->Va);
        EgRingPut(hw, (ULONG)(s->Va >> 32));
        EgRingPut(hw, s->Size / 4u);
    }
    EgRingPut(hw, EgPkt7(0x26, 0));         // CP_WAIT_FOR_IDLE
    // W3: CP_EVENT_WRITE CACHE_FLUSH_TS (as Linux msm's fence write): flushes the GPU's
    // caches to memory, then writes the marker, so the CPU sees the batch's results.
    EgRingPut(hw, EgPkt7(0x46, 4));
    EgRingPut(hw, 0x04u);                   // CACHE_FLUSH_TS
    EgRingPut(hw, EG_MARK_VA);
    EgRingPut(hw, 0);
    EgRingPut(hw, seq);
    KeMemoryBarrier();
    EgGpuWrite(hw, EG_CP_RB_WPTR, hw->Wptr);
    ms1.QuadPart = -10000;
    // W2b3: given up (and the hardware path switched off) before dxgkrnl's 2 s TDR resets
    // the engine.  W3: 1.5 s (real Vulkan batches are longer than the W2 fills).
    // D1b-6z9 (2026-11-28): D1b-6z8 measured ~4.4 ms per pipe->flush with 3 per frame: a batch longer
    // than the 1 ms stall phase slept in KeDelayExecutionThread, whose 1 ms request ends on the next
    // timer tick (up to 15.6 ms).  Stall-poll in 25 us steps for up to 12 ms (desktop batches take
    // 1-5 ms on the GPU), only then sleep.  Same ~1.5 s total before the batch is given up.
    // G2 (2026-12-08): the 12 ms stall phase kept one core busy for as long as the GPU worked
    // (desktop batches 1-5 ms each, several per frame).  Now: stall 300 us (short batches), then
    // sleep in 250 us steps on a high-resolution timer; ~1.5 s total as before.  Without the
    // timer (allocation failed): the D1b-6z9 loop.
    if (!hw->WaitTried) {
        hw->WaitTried = TRUE;
        KeInitializeEvent(&hw->WaitEvent, SynchronizationEvent, FALSE);
        hw->WaitTimer = ExAllocateTimer(EgWaitTimerCallback, hw, EX_TIMER_HIGH_RESOLUTION);
        EgLog("hw wait: high resolution timer", (ULONG64)(ULONG_PTR)hw->WaitTimer);
    }
    if (hw->WaitTimer != NULL) {
        // Stage 2 (SM8550-style low-latency wait without GIC IRQ):
        // Spin briefly (up to ~600 us) for fast desktop batches to avoid timer-wakeup jitter,
        // then sleep in 50 us high-res timer steps with an exact QPC deadline (~1.5 s).
        LARGE_INTEGER qf = { 0 };
        ULONG64 qStart = (ULONG64)KeQueryPerformanceCounter(&qf).QuadPart;
        ULONG64 qDeadline = qStart + (ULONG64)(qf.QuadPart * 3LL) / 2ULL;
        for (i = 0; hw->Scratch[EG_MARK_INDEX] != seq; i++) {
            if (i < 40) {
                if (i < 8) {
                    YieldProcessor();
                } else {
                    KeStallExecutionProcessor(15);
                }
                hw->WaitSpins++;
            } else {
                EXT_SET_PARAMETERS tp;
                ExInitializeSetTimerParameters(&tp);
                tp.NoWakeTolerance = 0;
                KeClearEvent(&hw->WaitEvent);
                ExSetTimer(hw->WaitTimer, -500LL, 0, &tp);   // 50 us high-res step, no coalescing
                (VOID)KeWaitForSingleObject(&hw->WaitEvent, Executive, KernelMode, FALSE, &ms1);
                hw->WaitSleeps++;
            }
            if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart > qDeadline) {
                break;
            }
        }
        if ((hw->Runs & 0x3FFFu) == 0) {
            EgLog("hw wait: runs", hw->Runs);
            EgLog("  stall steps", hw->WaitSpins);
            EgLog("  timer sleeps", hw->WaitSleeps);
        }
    } else {
        for (i = 0; i < 1980 && hw->Scratch[EG_MARK_INDEX] != seq; i++) {
            if (i < 480) {
                KeStallExecutionProcessor(25);
            } else {
                KeDelayExecutionThread(KernelMode, FALSE, &ms1);
            }
        }
    }
    hw->Runs++;
    {
        // G3: per batch: wall time of the run, and GPU busy cycles in it (the GPU is idle
        // before the run - one batch at a time - and after its marker)
        ULONG64 qpc1 = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
        ULONG64 busy1 = EgGpuRead64(hw, EG_PERF_RBBM0);
        ULONG64 d = busy1 >= busy0 ? busy1 - busy0 : 0;
        ULONG64 w = qpc1 - qpc0;

        hw->WinRuns++;
        if (hw->WaitSleeps != sleeps0) {
            hw->WinSleepRuns++;
        }
        if (hw->Scratch[EG_MARK_INDEX] != seq) {
            hw->WinFails++;
        }
        hw->WinRunQpc += w;
        if (w > hw->WinMaxRunQpc) {
            hw->WinMaxRunQpc = w;
        }
        hw->WinBusyCyc += d;
        if (d > hw->WinMaxBusyCyc) {
            hw->WinMaxBusyCyc = d;
        }
        hw->WinHist[d < 100000 ? 0 : d < 250000 ? 1 : d < 500000 ? 2 : d < 1000000 ? 3 : d < 2000000 ? 4 : 5]++;
        EgLoadReport(hw, qpc0, qpc1);
    }
    if (hw->Scratch[EG_MARK_INDEX] != seq) {
        EgLog("hw run: BATCH DID NOT FINISH, hardware path off; seq", seq);
        EgHwState(hw);
        {
            // W2b7: the translation of the fault address as the SMMU sees it (DRAM, uncached
            // reads) next to the CPU's cached view of the last leaf table written.
            ULONG64 fva = EgCbRead(hw, EG_CB_FAR_LO);
            ULONG64 e1, e2 = 0, e3 = 0;
            const ULONG64 mask = 0x0000FFFFFFFFF000ull;

            e1 = (fva >> 30) < 4 ? hw->Root[fva >> 30] : 0;
            EgLog("  fault walk: level 1 entry", e1);
            if ((e1 & 3u) == 3u && EgReadTableEntries(e1 & mask, (ULONG)((fva >> 21) & 511u), 1, &e2)) {
                EgLog("  fault walk: level 2 entry (dram)", e2);
                if ((e2 & 3u) == 3u && EgReadTableEntries(e2 & mask, (ULONG)((fva >> 12) & 511u), 1, &e3)) {
                    EgLog("  fault walk: leaf entry (dram)", e3);
                }
            }
            if (g_LeafCpu != NULL && fva >= g_LeafVaBase && fva < g_LeafVaBase + 0x200000ull) {
                EgLog("  fault walk: leaf entry (cpu cached view)",
                      g_LeafCpu[(fva - g_LeafVaBase) >> 12]);
            }
        }
        EgLogFlushNow();
        hw->Broken = TRUE;
        return FALSE;
    }
    if (talk) {
        EgLog("hw run: finished, wait steps", i);
        EgHwState(hw);
        EgLogFlushNow();
    }
    return TRUE;
}

// D1a (2026-11-17): read-only probe of the display state UEFI left (the screen is on, so the MDSS
// AHB/core clocks run).  Logs the boot framebuffer pipe (address, size, stride, format), CTL /
// INTF1 state and every interrupt enable/status the D1 display takeover must handle (W1: binding a
// driver to GPU0 reset the SoC ~1 s later, most likely a storm on level interrupt GSIV 115 MDSS).
// Nothing is written.  Runs once, at the first poll.
// D1b: compiled out (it bugchecked 0x124: CTL0/1 or INTF1 unclocked).  Kept for reference.
#if 0
static VOID EgDisplayProbe(VOID)
{
    static const ULONG sspp[8] = { 0x4000, 0x6000, 0x8000, 0xA000, 0x24000, 0x26000, 0x28000, 0x2A000 };
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *m;
    ULONG i, o;

    pa.QuadPart = (LONGLONG)EG_MDSS_PA;
    m = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_MDSS_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (m == NULL) {
        EgLog("disp: mdss map failed", 0);
        return;
    }
#define RD(off) READ_REGISTER_ULONG((volatile ULONG *)(m + (off)))
    EgLog("disp: mdss hw version", RD(0x0));
    EgLog("disp: mdss hw intr status", RD(0x10));
    EgLogFlushNow();
    // DPU top: first 32 registers (hw version, split / clock control, interrupt en/status/clear).
    for (o = 0; o < 0x80; o += 4) {
        EgLog("disp: top reg", o);
        EgLog("disp:   value", RD(EG_DPU + o));
    }
    EgLogFlushNow();
    for (i = 0; i < 8; i++) {
        ULONG b = EG_DPU + sspp[i];
        ULONG addr = RD(b + 0x14);
        EgLog("disp: sspp (0-3 vig, 4-7 dma)", i);
        EgLog("disp:   src size (h<<16|w)", RD(b + 0x00));
        EgLog("disp:   src img size", RD(b + 0x04));
        EgLog("disp:   out size", RD(b + 0x0C));
        EgLog("disp:   src0 addr", addr);
        EgLog("disp:   ystride0", RD(b + 0x24));
        EgLog("disp:   src format", RD(b + 0x30));
        EgLog("disp:   unpack pattern", RD(b + 0x34));
        EgLog("disp:   op mode", RD(b + 0x38));
    }
    EgLogFlushNow();
    for (i = 0; i < 2; i++) {
        ULONG b = EG_DPU + 0x16000 + i * 0x1000;
        EgLog("disp: ctl", i);
        EgLog("disp:   layer lm0", RD(b + 0x00));
        EgLog("disp:   top", RD(b + 0x14));
        EgLog("disp:   flush", RD(b + 0x18));
        EgLog("disp:   start", RD(b + 0x1C));
    }
    // INTF1 (DSI): timing engine enable, config, sizes, interrupt en/status (0x1C0 / 0x1C4).
    for (o = 0; o < 0x40; o += 4) {
        EgLog("disp: intf1 reg", o);
        EgLog("disp:   value", RD(EG_DPU + 0x6B800 + o));
    }
    EgLog("disp: intf1 intr en", RD(EG_DPU + 0x6B800 + 0x1C0));
    EgLog("disp: intf1 intr status", RD(EG_DPU + 0x6B800 + 0x1C4));
#undef RD
    EgLogFlushNow();
    MmUnmapIoSpace((PVOID)m, EG_MDSS_LEN);
}
#endif

// Called by the worker once a second until the GPU is found (or 10 minutes have passed).
// The PEP starts its GMU run 30 s or more after boot and takes a while; its ring pointer
// must sit at the final value, idle, for five polls in a row before anything is written.
static VOID EgHwPoll(EG_ADAPTER *a)
{
    EG_HW *hw = &a->Hw;
    BOOLEAN talk, ready;

    hw->Polls++;
    // B1: the PEP no longer powers the GPU AHB clock / CX domain at boot; a GPUCC read before
    // gpu_boot.c has done it would hang the bus.  Wait (the 10 minute limit still applies).
    if (!EgBootGpuccSafe()) {
        if (hw->Polls == 1 || hw->Polls == 60) {
            EgLog("hw: waiting for the GPU power-up (gpu_boot)", hw->Polls);
        }
        if (hw->Polls >= 600) {
            EgLog("hw: GPU never powered up, giving up", hw->Polls);
            hw->Done = TRUE;
        }
        return;
    }
    if (hw->Gpucc == NULL) {
        PHYSICAL_ADDRESS pa;

        pa.QuadPart = (LONGLONG)EG_GPUCC_PA;
        hw->Gpucc = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_GPUCC_LEN, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)EG_SMMU_PA;
        hw->Smmu = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_SMMU_LEN, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)EG_GPU_PA;
        hw->Gpu = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_GPU_LEN, PAGE_READWRITE | PAGE_NOCACHE);
        if (hw->Gpucc == NULL || hw->Smmu == NULL || hw->Gpu == NULL) {
            EgLog("hw: register map failed", 0);
            hw->Done = TRUE;
            return;
        }
        EgLog("hw: registers mapped, about to read gx gdscr", 1);
        EgLogFlushNow();
    }
#if 0
    // D1a probe: bugchecked 0x124 on every boot (CTL0/1 or INTF1 unclocked).  NEVER re-enable.
    if (hw->Polls == 1) {
        EgDisplayProbe();
    }
#endif
    talk = hw->Polls == 1 || hw->Polls == 60 || hw->Polls == 600;
    ready = EgHwReady(hw, talk);
    if (talk) {
        EgLogFlushNow();
    }
    if (!ready) {
        hw->ReadyPolls = 0;
        if (hw->Polls >= 600) {
            EgLog("hw: gpu never reached the PEP's final state, giving up", hw->Polls);
            EgLogFlushNow();
            hw->Done = TRUE;
        }
        return;
    }
    if (++hw->ReadyPolls < 5) {
        return;
    }
    hw->Done = TRUE;
    EgLog("hw: gpu idle in the PEP's final state, poll", hw->Polls);
    (VOID)EgHwReady(hw, TRUE);
    EgLogFlushNow();
    if (EgHwAttach(hw)) {
        EgHwSelfTest(hw);
        EgHwMapFb(hw);                      // D1b-5
        EgHwInitSmmuSwitch(hw);             // 0x0522: in-ring CP_SMMU_TABLE_UPDATE on CB0
        if (A650PreemptInit(&hw->Preempt, hw->Gpu, hw->Smmu, hw->CbBase,
                            hw->Root, hw->Ring, hw->Wptr, hw->RootPa, EgLog)) {
            if (g_HwPreemptEnable != 0u) {
                (VOID)A650PreemptTryEnable(&hw->Preempt, hw->Gpu, hw->RootPa, EgLog);
            }
            hw->Wptr = hw->Preempt.Rings[0].Wptr;
        }
    } else {
        EgLog("hw: attach failed", 0);
    }
    EgLogFlushNow();
}

// ---- software completion ---------------------------------------------------------------
typedef struct _EG_NOTIFY_CTX {
    EG_ADAPTER *Adapter;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    BOOLEAN IsCompleted;
    BOOLEAN IsAborted;
} EG_NOTIFY_CTX;

static __forceinline BOOLEAN EgFenceIsNewer(UINT f, UINT prev)
{
    return (prev == 0u || (LONG)(f - prev) > 0) ? TRUE : FALSE;
}

static VOID EgGmuLogShim(PVOID ctx, const CHAR *name, ULONG val)
{
    UNREFERENCED_PARAMETER(ctx);
    EgLog(name, val);
}

static BOOLEAN EgSyncNotify(PVOID context)
{
    EG_NOTIFY_CTX *nc = (EG_NOTIFY_CTX *)context;
    EG_ADAPTER *a = nc->Adapter;
    static volatile LONG calls;
    BOOLEAN queued;
    LONG n = InterlockedIncrement(&calls);

    if (nc->IsCompleted) {
        UINT node = nc->Data.DmaCompleted.NodeOrdinal;
        UINT f = nc->Data.DmaCompleted.SubmissionFenceId;
        UINT prev;
        if (node >= EG_NODE_COUNT) {
            node = 0u;
        }
        prev = (UINT)InterlockedCompareExchange(&a->LastCompletedFence[node], 0, 0);
        if (!EgFenceIsNewer(f, prev)) {
            return TRUE;
        }
        InterlockedExchange(&a->LastCompletedFence[node], (LONG)f);
    } else if (nc->IsAborted) {
        UINT node = nc->Data.DmaCompleted.NodeOrdinal;
        UINT f = nc->Data.DmaCompleted.SubmissionFenceId;
        UINT prev;
        if (node >= EG_NODE_COUNT) {
            node = 0u;
        }
        prev = (UINT)InterlockedCompareExchange(&a->LastCompletedFence[node], 0, 0);
        if (EgFenceIsNewer(f, prev)) {
            InterlockedExchange(&a->LastCompletedFence[node], (LONG)f);
        }
        return TRUE;
    }
    if (n <= 12) {
        EgLog("isr-sync: irql", KeGetCurrentIrql());
        EgLog("isr-sync: interrupt type", nc->Data.InterruptType);
        EgLog("isr-sync: fence", nc->Data.DmaCompleted.SubmissionFenceId);
    }
    a->Dxgk.DxgkCbNotifyInterrupt(a->Dxgk.DeviceHandle, &nc->Data);
    queued = a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    if (n <= 12) {
        EgLog("isr-sync: queue dpc returned", queued);
    }
    return TRUE;
}

static KSPIN_LOCK g_SyncFallbackLock;
static volatile LONG g_SyncCalls;

static VOID EgSyncCtx(EG_NOTIFY_CTX *nc)
{
    EG_ADAPTER *a = nc->Adapter;
    BOOLEAN ret = FALSE;
    NTSTATUS st;
    LONG n = InterlockedIncrement(&g_SyncCalls);

    st = a->Dxgk.DxgkCbSynchronizeExecution(a->Dxgk.DeviceHandle, EgSyncNotify, nc, 0, &ret);
    if (n <= 8) {
        EgLog("sync execution status", (ULONG)st);
        EgLog("  routine returned", ret);
    }
    if (!NT_SUCCESS(st)) {
        KIRQL irql;
        if (n <= 8) {
            EgLog("sync execution failed: fallback at dispatch level", (ULONG)st);
        }
        KeAcquireSpinLock(&g_SyncFallbackLock, &irql);
        (VOID)EgSyncNotify(nc);
        KeReleaseSpinLock(&g_SyncFallbackLock, irql);
    }
}

static VOID EgSync(EG_ADAPTER *a)
{
    EG_NOTIFY_CTX nc;
    RtlZeroMemory(&nc, sizeof(nc));
    nc.Adapter = a;
    nc.Data = a->Notify;
    nc.IsCompleted = (a->Notify.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED);
    EgSyncCtx(&nc);
}

static VOID EgAdvanceAbortedFenceSync(EG_ADAPTER *a, UINT node, UINT fence)
{
    EG_NOTIFY_CTX nc;
    if (node >= EG_NODE_COUNT) {
        node = 0u;
    }
    RtlZeroMemory(&nc, sizeof(nc));
    nc.Adapter = a;
    nc.Data.DmaCompleted.SubmissionFenceId = fence;
    nc.Data.DmaCompleted.NodeOrdinal = node;
    nc.IsAborted = TRUE;
    EgSyncCtx(&nc);
}

/* 0x0549: Recompute contiguous RenderSeqCompleted across all 3 WDDM nodes so display/BO
 * waiters never observe completion while any older submission on any node is still pending. */
static VOID EgAdvanceRenderSeqCompleted(EG_ADAPTER *a)
{
    KIRQL irql;
    UINT minPending = 0u;
    BOOLEAN havePending = FALSE;
    ULONG idx, n;
    UINT target, prev;

    KeAcquireSpinLock(&a->QueueLock, &irql);
    for (idx = a->InflightHead; idx != a->InflightTail; idx++) {
        UINT rs = a->Inflight[idx % EG_INFLIGHT_MAX].RenderSeq;
        if (rs != 0u && (!havePending || (LONG)(rs - minPending) < 0)) {
            minPending = rs;
            havePending = TRUE;
        }
    }
    for (n = 0u; n < EG_NODE_COUNT; n++) {
        if (a->QueueHead[n] != a->QueueTail[n]) {
            UINT rs = a->Queue[n][a->QueueHead[n] % EG_QUEUE].RenderSeq;
            if (rs != 0u && (!havePending || (LONG)(rs - minPending) < 0)) {
                minPending = rs;
                havePending = TRUE;
            }
        }
    }
    target = havePending
        ? (minPending - 1u)
        : (UINT)InterlockedCompareExchange(&a->RenderSeqSubmitted, 0, 0);
    KeReleaseSpinLock(&a->QueueLock, irql);

    prev = (UINT)InterlockedCompareExchange(&a->RenderSeqCompleted, 0, 0);
    if (target != 0u && EgFenceIsNewer(target, prev)) {
        InterlockedExchange(&a->RenderSeqCompleted, (LONG)target);
        if (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0 &&
            InterlockedCompareExchange(&g_DfpInit, 0, 0) != 0) {
            KeSetEvent(&g_DfpWakeEvent, 0, FALSE);
        }
    }
}

/* 0x054E: Dynamic UMA shared GPU CommitLimit = 56% of actual physical RAM (64 MiB aligned). */
static SIZE_T EgComputeSharedGpuCommitLimit(VOID)
{
    static SIZE_T s_CachedLimit = 0;
    ULONGLONG totalBytes = 0ull, limitBytes;
    PPHYSICAL_MEMORY_RANGE ranges;
    ULONG i;

    if (s_CachedLimit != 0) {
        return s_CachedLimit;
    }
    ranges = MmGetPhysicalMemoryRanges();
    if (ranges != NULL) {
        for (i = 0u; ranges[i].BaseAddress.QuadPart != 0 || ranges[i].NumberOfBytes.QuadPart != 0; i++) {
            totalBytes += (ULONGLONG)ranges[i].NumberOfBytes.QuadPart;
        }
        ExFreePool(ranges);
    }
    limitBytes = ((totalBytes * 56ull) / 100ull) & ~((64ull * 1024ull * 1024ull) - 1ull);
    if (limitBytes < (ULONGLONG)EG_APERTURE_SIZE) {
        limitBytes = (ULONGLONG)EG_APERTURE_SIZE;
    }
    if (limitBytes > (16ull * 1024ull * 1024ull * 1024ull)) {
        limitBytes = 16ull * 1024ull * 1024ull * 1024ull;
    }
    s_CachedLimit = (SIZE_T)limitBytes;
    EgLog("qai: usableRam / CommitLimit MB",
          ((ULONG64)(totalBytes >> 20) << 32) | (ULONG)(limitBytes >> 20));
    return s_CachedLimit;
}

/* 0x054E: Identify critical system/compositor processes for OOM reserve headroom. */
static BOOLEAN EgAsciiEqI(const CHAR *a, const CHAR *b)
{
    if (a == NULL || b == NULL) {
        return FALSE;
    }
    while (*a != '\0' && *b != '\0') {
        CHAR ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') { ca = (CHAR)(ca + 32); }
        if (cb >= 'A' && cb <= 'Z') { cb = (CHAR)(cb + 32); }
        if (ca != cb) {
            return FALSE;
        }
    }
    return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

static BOOLEAN EgIsCriticalSystemProcess(VOID)
{
    const CHAR *name = (const CHAR *)PsGetProcessImageFileName(PsGetCurrentProcess());
    if (name == NULL) {
        return FALSE;
    }
    if (EgAsciiEqI(name, "dwm.exe") ||
        EgAsciiEqI(name, "csrss.exe") ||
        EgAsciiEqI(name, "winlogon.exe") ||
        EgAsciiEqI(name, "LogonUI.exe") ||
        EgAsciiEqI(name, "System")) {
        return TRUE;
    }
    return FALSE;
}

/* 0x054E: Persist PanelScaling (0=aspect, 1=stretch) to active service Parameters key. */
static WCHAR g_SvcRegPathBuf[256];

static VOID EgSaveSvcRegPath(PUNICODE_STRING registry)
{
    if (registry != NULL && registry->Buffer != NULL && registry->Length > 0) {
        SIZE_T nChars = registry->Length / sizeof(WCHAR);
        if (nChars >= 240u) {
            nChars = 240u;
        }
        RtlCopyMemory(g_SvcRegPathBuf, registry->Buffer, nChars * sizeof(WCHAR));
        g_SvcRegPathBuf[nChars] = L'\0';
    }
}

static VOID EgPersistPanelScaling(ULONG stretchFill)
{
    WCHAR pathBuf[280];
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG val = (stretchFill != 0u) ? 1u : 0u;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_SvcRegPathBuf[0] == L'\0') {
        return;
    }
    if (!NT_SUCCESS(RtlStringCchPrintfW(pathBuf, RTL_NUMBER_OF(pathBuf), L"%ws\\Parameters", g_SvcRegPathBuf))) {
        return;
    }
    RtlInitUnicodeString(&keyPath, pathBuf);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL)) && hKey != NULL) {
        RtlInitUnicodeString(&valName, L"PanelScaling");
        (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &val, sizeof(val));
        (VOID)ZwFlushKey(hKey);
        ZwClose(hKey);
    }
}

/* 0x0559: high-resolution short sleep for the flip/present wait loops.  The 6S Pro display path
 * (disp.c:8775) explicitly forbids KeDelayExecutionThread on the 120/144 Hz path: the desktop
 * timer resolution is 15.625 ms, so a 0.5-1 ms request can sleep almost two frames.  We use one
 * shared EX_TIMER (EX_TIMER_HIGH_RESOLUTION, NoWakeTolerance = 0) + a notification event; the
 * timer is shared, so callers are serialized with a mutex.  PASSIVE_LEVEL only. */
static volatile LONG g_HiWaitInit = 0;
static KMUTEX        g_HiWaitMutex;
static KEVENT        g_HiWaitEvent;
static PEX_TIMER     g_HiWaitTimer = NULL;

static VOID EgHiWaitTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    UNREFERENCED_PARAMETER(Context);
    KeSetEvent(&g_HiWaitEvent, IO_NO_INCREMENT, FALSE);
}

static VOID EgHiWaitInit(VOID)
{
    if (InterlockedCompareExchange(&g_HiWaitInit, 1, 0) == 0) {
        KeInitializeMutex(&g_HiWaitMutex, 0);
        KeInitializeEvent(&g_HiWaitEvent, NotificationEvent, FALSE);
        g_HiWaitTimer = ExAllocateTimer(EgHiWaitTimerCb, NULL, EX_TIMER_HIGH_RESOLUTION);
        if (g_HiWaitTimer == NULL) {
            InterlockedExchange(&g_HiWaitInit, 0);   /* retry on a later call */
        }
    }
}

static VOID EgHiWaitUs(ULONG us)
{
    LARGE_INTEGER due;
    EXT_SET_PARAMETERS tp;
    if (us == 0u) {
        us = 1u;
    }
    if (InterlockedCompareExchange(&g_HiWaitInit, 0, 0) == 0 && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        EgHiWaitInit();
    }
    if (g_HiWaitTimer == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        LARGE_INTEGER dl;
        dl.QuadPart = -(LONGLONG)us * 10LL;
        KeDelayExecutionThread(KernelMode, FALSE, &dl);
        return;
    }
    if (!NT_SUCCESS(KeWaitForSingleObject(&g_HiWaitMutex, Executive, KernelMode, FALSE, NULL))) {
        return;
    }
    ExInitializeSetTimerParameters(&tp);
    tp.NoWakeTolerance = 0;
    KeClearEvent(&g_HiWaitEvent);
    ExSetTimer(g_HiWaitTimer, -(LONGLONG)us * 10LL, 0, &tp);
    due.QuadPart = -((LONGLONG)us * 10LL + 20000LL);    /* + 2 ms safety net */
    (VOID)KeWaitForSingleObject(&g_HiWaitEvent, Executive, KernelMode, FALSE, &due);
    (VOID)ExCancelTimer(g_HiWaitTimer, NULL);
    KeReleaseMutex(&g_HiWaitMutex, FALSE);
}

/* 0x054E: Bounded PASSIVE_LEVEL waiter for RenderSeqCompleted (syncobj/scanout/present sync). */
static BOOLEAN EgWaitRenderSeq(EG_ADAPTER *ad, UINT targetSeq, ULONG timeoutMs)
{
    LARGE_INTEGER qf = { 0 };
    ULONG64 startQpc, deadlineQpc;

    if (ad == NULL || targetSeq == 0u) {
        return TRUE;
    }
    if (ad->Hw.Broken) {
        return FALSE;
    }
    if ((LONG)(targetSeq - (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0)) <= 0) {
        return TRUE;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || timeoutMs == 0u) {
        return FALSE;
    }
    startQpc = (ULONG64)KeQueryPerformanceCounter(&qf).QuadPart;
    deadlineQpc = startQpc + ((ULONG64)qf.QuadPart * (ULONG64)timeoutMs) / 1000ull;
    while (!ad->Hw.Broken) {
        UINT doneSeq = (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
        if ((LONG)(targetSeq - doneSeq) <= 0) {
            return TRUE;
        }
        if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart >= deadlineQpc) {
            return FALSE;
        }
        EgHiWaitUs(500u);                   /* 0x0559: 500 us high-res step, no 15.6 ms sleep */
    }
    return FALSE;
}

static VOID EgNotifyCompleted(EG_ADAPTER *a, UINT node, UINT fence)
{
    EG_NOTIFY_CTX nc;
    if (node >= EG_NODE_COUNT) {
        node = 0u;
    }
    RtlZeroMemory(&nc, sizeof(nc));
    nc.Adapter = a;
    nc.Data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    nc.Data.DmaCompleted.SubmissionFenceId = fence;
    nc.Data.DmaCompleted.NodeOrdinal = node;
    nc.Data.DmaCompleted.EngineOrdinal = 0;
    nc.IsCompleted = TRUE;
    EgSyncCtx(&nc);
}

// W2b3: the queue is dropped (and nothing in it reported) after a preemption or an engine
// reset: dxgkrnl resubmits or aborts those fences itself.  W2b2 bugchecked 0x119 2-3 min
// after boot (the test client's time) - most likely by reporting DMA_COMPLETED for fences
// already aborted by ResetEngine or covered by a DMA_PREEMPTED.
static ULONG EgDropQueueNode(EG_ADAPTER *a, UINT node, const CHAR *why, BOOLEAN log)
{
    KIRQL irql;
    ULONG n;
    LONG dwmMaxSeq = 0;                     /* 0x0558: dropped compositor submissions are retired */

    if (node >= EG_NODE_COUNT) {
        node = 0u;
    }
    KeAcquireSpinLock(&a->QueueLock, &irql);
    n = a->QueueTail[node] - a->QueueHead[node];
    while (a->QueueHead[node] != a->QueueTail[node]) {  // W3: free the dropped IB lists
        EG_SUBMIT *d = &a->Queue[node][a->QueueHead[node] % EG_QUEUE];
        if (d->IsCompositor && (LONG)((LONG)d->RenderSeq - dwmMaxSeq) > 0) {
            dwmMaxSeq = (LONG)d->RenderSeq;
        }
        if (d->Ibs != NULL) {
            ExFreePoolWithTag(d->Ibs, EG_TAG);
            d->Ibs = NULL;
        }
        a->QueueHead[node]++;
    }
    KeReleaseSpinLock(&a->QueueLock, irql);
    if (dwmMaxSeq != 0) {
        EgDwmNoteCompleted(dwmMaxSeq);
    }
    if (log) {
        EgLog(why, ((ULONG64)node << 32) | n);
    }
    return n;
}

static ULONG EgDropQueue(EG_ADAPTER *a, const CHAR *why, BOOLEAN log)
{
    ULONG total = 0u, node;
    for (node = 0u; node < EG_NODE_COUNT; node++) {
        total += EgDropQueueNode(a, node, why, FALSE);
    }
    if (log) {
        EgLog(why, total);
    }
    return total;
}

/* 0x0549 (G-C6/TDR): Worker-serialized real Adreno 650 hardware reset + SMMU/ring restore. */
static BOOLEAN EgPerformHwReset(EG_ADAPTER *a)
{
    EG_HW *hw = &a->Hw;
    ULONG newWptr = 0u, k;

    if (hw->Gpu == NULL || hw->Ring == NULL || hw->Scratch == NULL || !hw->Attached) {
        hw->Broken = TRUE;
        return FALSE;
    }
    if (!GpuCpHardReset(EgGmuLogShim, NULL, hw->Gpu, hw->Ring, hw->Scratch, &newWptr)) {
        hw->Broken = TRUE;
        return FALSE;
    }
    hw->Wptr = newWptr;
    hw->Broken = FALSE;
    hw->IrqArmed = FALSE;
    hw->LastRoot[1] = hw->LastRoot[2] = hw->LastRoot[3] = 0ull;
    hw->LastPagingGen = -1;
    hw->LastProcGen = -1;
    if (hw->SmmuSwitchOk) {
        hw->NextAsid = 16u;
        hw->ActiveSlot = EG_PT_SLOTS;
        hw->NextSlot = 0u;
        for (k = 0u; k < EG_PT_SLOTS; k++) {
            hw->PtSlots[k].PagingGen = -1;
            hw->PtSlots[k].ProcGen = -1;
            hw->PtSlots[k].Asid = 0u;
            hw->PtSlots[k].LastSeq = 0u;
        }
    }
    if (hw->Smmu != NULL) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBIALL), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0u);
        for (k = 0u; k < 1000u && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0u; k++) {
            KeStallExecutionProcessor(1);
        }
    }
    if (hw->Preempt.Initialized) {
        hw->Preempt.CurRing = 0u;
        hw->Preempt.Rings[0].Wptr = newWptr;
        if (hw->Preempt.HwActive) {
            (VOID)A650PreemptTryEnable(&hw->Preempt, hw->Gpu, hw->RootPa, EgLog);
            hw->Wptr = hw->Preempt.Rings[0].Wptr;
        }
    }
    InterlockedIncrement(&a->TdrRecovered);
    EgLog("tdr: GpuCpHardReset recovery succeeded, count", (ULONG)a->TdrRecovered);
    EgLogFlushNow();
    return TRUE;
}

// G3: every 10 s (checked after each batch, worker thread): the window's counter deltas and
// worker totals.  Units in the log: permille of the window / of GPU cycles, kHz, microseconds.
static ULONG64 EgPm(ULONG64 part, ULONG64 whole)
{
    return whole != 0 ? (part * 1000u) / whole : 0;
}

static VOID EgPerfWindow(EG_ADAPTER *a)
{
    EG_HW *hw = &a->Hw;
    ULONG64 now = KeQueryInterruptTime(), win, v[6], d[6], khz, qf;
    ULONG k;
    BOOLEAN back = FALSE;
    LONG subs, flips, vs;

    if (!hw->PerfOn || now - hw->PerfWinStart < EG_PERF_WINDOW) {
        return;
    }
    if ((READ_REGISTER_ULONG((volatile ULONG *)(hw->Gpucc + EG_GX_GDSCR)) & 0x80000000u) == 0) {
        return;                             // GX off: try after the next batch
    }
    win = now - hw->PerfWinStart;
    EgPerfRead(hw, v);
    for (k = 0; k < 6; k++) {
        if (v[k] < hw->PerfBase[k]) {
            back = TRUE;
        }
        d[k] = v[k] - hw->PerfBase[k];
    }
    subs = a->Submissions;
    flips = a->Flips;
    vs = a->Vsyncs;
    qf = hw->PerfQpcFreq != 0 ? hw->PerfQpcFreq : 1;
    if (back) {
        hw->PerfResets++;
        EgLog("perf: counter went backwards (gpu reset / collapse?), window dropped", hw->PerfResets);
    } else {
        khz = d[0] != 0 ? (d[1] * 19200u) / d[0] : 0;
        EgLog("perf: ---- window ms", win / 10000u);
        EgLog("perf: gpu clock khz (cycles / always-on)", khz);
        EgLog("perf: gpu cycles per ms of window (avg khz incl. clock-off time)", d[1] * 10000u / win);
        EgLog("perf: gpu busy permille of cycles (rbbm status masked)", EgPm(d[3], d[1]));
        EgLog("perf: cp busy permille of cycles", EgPm(d[2], d[1]));
        EgLog("perf: vbif (memory) busy permille of cycles", EgPm(d[4], d[1]));
        EgLog("perf: uche busy permille of cycles", EgPm(d[5], d[1]));
        EgLog("perf: always-on ticks permille of window (19.2 MHz check)", EgPm(d[0] * 25u / 48u, win));
        EgLog("perf: dxgkrnl in-flight permille of window (task manager basis)", EgPm(a->WinInflight, win));
        EgLog("perf: queue wait permille of window", EgPm(a->WinQueueWait, win));
        EgLog("perf: batches / with timer sleeps / not finished",
              ((ULONG64)hw->WinRuns << 40) | ((ULONG64)hw->WinSleepRuns << 20) | hw->WinFails);
        EgLog("perf: batch wall permille of window (EgHwRun)", EgPm(hw->WinRunQpc * 10000000u / qf, win));
        EgLog("perf: batch wall avg us", hw->WinRuns ? hw->WinRunQpc * 1000000u / qf / hw->WinRuns : 0);
        EgLog("perf: batch wall max us", hw->WinMaxRunQpc * 1000000u / qf);
        EgLog("perf: batch gpu busy avg us", (hw->WinRuns && khz) ? hw->WinBusyCyc * 1000u / khz / hw->WinRuns : 0);
        EgLog("perf: batch gpu busy max us", khz ? hw->WinMaxBusyCyc * 1000u / khz : 0);
        EgLog("perf: busy-cycle hist <100k / <250k / <500k",
              ((ULONG64)hw->WinHist[0] << 40) | ((ULONG64)hw->WinHist[1] << 20) | hw->WinHist[2]);
        EgLog("perf: busy-cycle hist <1M / <2M / >=2M",
              ((ULONG64)hw->WinHist[3] << 40) | ((ULONG64)hw->WinHist[4] << 20) | hw->WinHist[5]);
        EgLog("perf: submits / completed / preempts",
              ((ULONG64)(ULONG)(subs - a->WinSubmitBase) << 40) | ((ULONG64)a->WinCompleted << 20) | a->WinPreempts);
        EgLog("perf: dropped by preempt / flips / vsyncs",
              ((ULONG64)a->WinDropped << 40) | ((ULONG64)(ULONG)(flips - a->WinFlipBase) << 20) |
              (ULONG)(vs - a->WinVsyncBase));
        EgLog("perf: dflp ok / fail / eflp / mode",
              ((ULONG64)(ULONG)g_MdssDirectUserFlips << 40) |
              ((ULONG64)((ULONG)g_MdssDirectUserFails & 0xFFFFu) << 24) |
              ((ULONG64)((ULONG)g_EflpFlips & 0xFFFFu) << 8) |
              ((ULONG)g_MdssDirectLastErr & 0xFFu));
        EgLog("perf: wait_scan calls / alloc / waited / tmo",
              ((ULONG64)((ULONG)g_WaitScanCalls & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_WaitScanAllocs & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_WaitScanWaited & 0xFFFFu) << 16) |
              ((ULONG)g_WaitScanTimeouts & 0xFFFFu));
        /* 0x0558: new compositor sync counters (16-bit fields each).  dwm_wait calls/waited/tmo
         * are the DWM-handoff wait (EgWaitDwmComposeIdle); seq_delta is the accumulated positive
         * (g_DwmLastFlipSubmitSeq - baseline) advance observed when the wait succeeded. */
        EgLog("perf: dwm_wait calls / waited / tmo / seq_delta",
              ((ULONG64)((ULONG)g_DwmWaitCalls & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DwmWaitWaited & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DwmWaitTimeouts & 0xFFFFu) << 16) |
              ((ULONG)g_DwmWaitSeqDelta & 0xFFFFu));
        EgLog("perf: dwm seq submit / flip / render / done",
              ((ULONG64)((ULONG)g_DwmSubmitSeq & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DwmLastFlipSubmitSeq & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DwmLastRenderSeq & 0xFFFFu) << 16) |
              ((ULONG)g_DwmLastCompletedRenderSeq & 0xFFFFu));
        EgLog("perf: dwm mark / prod_wait / prod_tmo / ring0",
              ((ULONG64)((ULONG)g_DwmPresentMarks & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DwmProduceWaits & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DwmProduceTmos & 0xFFFFu) << 16) |
              ((ULONG)g_DwmLastRing0Fence & 0xFFFFu));
        EgLog("perf: edge trial DPC queued / delivered", ((ULONG64)(ULONG)g_DfpWakeQueued << 32) | (ULONG)g_DfpWakeDelivered);
        EgLog("perf: dfp mpo imm / def / async / sup",
              ((ULONG64)((ULONG)g_DfpMpoImmediate & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DfpMpoDeferred & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DfpAsyncFlips & 0xFFFFu) << 16) |
              ((ULONG)g_DfpAsyncSuperseded & 0xFFFFu));
        EgLog("perf: dfp tmo fence / latch / sup_cnt",
              ((ULONG64)((ULONG)g_DfpAsyncTimeouts & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DfpLatchTimeouts & 0xFFFFu) << 16) |
              ((ULONG)g_MdssDirectSupCount & 0xFFFFu));
        /* 0x0559: ring-safe diagnostics for the 0x0558 follow-up questions (cumulative). */
        EgLog("perf: proc compositor pid / create / destroy",
              ((ULONG64)(ULONG)g_CompositorPid << 32) |
              ((ULONG64)((ULONG)g_CreateProcCalls & 0xFFFFu) << 16) |
              ((ULONG)g_DestroyProcCalls & 0xFFFFu));
        EgLog("perf: proc table used / full",
              ((ULONG64)((ULONG)g_ProcTableUsed & 0xFFFFu) << 16) |
              ((ULONG)g_ProcTableFull & 0xFFFFu));
        EgLog("perf: dwm submits n0 / n1 / n2 / nondwm",
              ((ULONG64)((ULONG)g_DwmSubmitsNode[0] & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DwmSubmitsNode[1] & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DwmSubmitsNode[2] & 0xFFFFu) << 16) |
              ((ULONG)g_NonDwmGpuSubmits & 0xFFFFu));
        EgLog("perf: wait_scan caller dwm / nondwm",
              ((ULONG64)((ULONG)g_WaitScanCallerDwm & 0xFFFFu) << 16) |
              ((ULONG)g_WaitScanCallerNonDwm & 0xFFFFu));
        EgLog("perf: dfp imm fail fence / flip / vblank / job",
              ((ULONG64)((ULONG)g_DfpImmFail[0] & 0xFFFFu) << 48) |
              ((ULONG64)((ULONG)g_DfpImmFail[1] & 0xFFFFu) << 32) |
              ((ULONG64)((ULONG)g_DfpImmFail[2] & 0xFFFFu) << 16) |
              ((ULONG)g_DfpImmFail[3] & 0xFFFFu));
        EgLog("perf: dfp imm fail busy / imm ok",
              ((ULONG64)((ULONG)g_DfpImmFail[4] & 0xFFFFu) << 48) |
              ((ULONG)g_DfpMpoImmediate & 0xFFFFu));
        /* 0x055H: VBlank 160-line defer/bypass + Armed-while-Pending VSync promotions (cumulative). */
        EgLog("perf: 055h vb_def / vb_byp / arm_while_pend",
              ((ULONG64)((ULONG)g_DfpVblankDefers & 0xFFFFFu) << 40) |
              ((ULONG64)((ULONG)g_DfpVblankBypasses & 0xFFFFFu) << 20) |
              ((ULONG)g_VsyncArmedPromotedWhilePending & 0xFFFFFu));
        /* 0x055I: Causal barrier hits (Node 2 overtaking Node 0) / mark_ok / dwm_tmo (cumulative). */
        EgLog("perf: 055i causal_hits / mark_ok / dwm_tmo",
              ((ULONG64)((ULONG)g_CausalBarrierHits & 0xFFFFFu) << 40) |
              ((ULONG64)((ULONG)g_MarkRedirectOk & 0xFFFFFu) << 20) |
              ((ULONG)g_DwmWaitTimeouts & 0xFFFFFu));
        /* 0x055A: MARK_REDIRECTED handoff + 1.3 scanout/NC counters (cumulative). */
        EgLog("perf: mark_redirect calls / ok / skipped",
              ((ULONG64)((ULONG)g_MarkRedirectCalls & 0xFFFFFu) << 40) |
              ((ULONG64)((ULONG)g_MarkRedirectOk & 0xFFFFFu) << 20) |
              ((ULONG)g_MarkRedirectSkipped & 0xFFFFFu));
        EgLog("perf: scanout allocs / nc ptes",
              ((ULONG64)(ULONG)g_ScanoutAllocs << 32) | (ULONG)g_ScanoutNcPtes);
        EgLog("perf: smmu hw-switches / cpu-drains",
              ((ULONG64)hw->WinHwSwitches << 32) | hw->WinCpuDrains);
        EgLog("perf: smmu slot hits / misses",
              ((ULONG64)hw->WinSmmuHits << 32) | hw->WinSmmuMisses);
        EgLog("perf: hw irq has / armed / count",
              ((ULONG64)(hw->HasIrq ? 1u : 0u) << 48) |
              ((ULONG64)(hw->IrqArmed ? 1u : 0u) << 32) |
              (ULONG)hw->IrqCount);
        if (hw->Preempt.Initialized) {
            EgLog("perf: a650 preempt hw-switches / timeouts / max_us",
                  ((ULONG64)hw->Preempt.HwSwitches << 40) |
                  ((ULONG64)(hw->Preempt.SwitchTimeouts & 0xFFFFFu) << 20) |
                  (hw->Preempt.MaxSwitchUs & 0xFFFFFu));
        }
        if (g_Dpu6Mpo.Initialized) {
            EgLog("perf: dpu6 mpo single / multi / restores",
                  ((ULONG64)g_Dpu6Mpo.CommitsSingle << 40) |
                  ((ULONG64)(g_Dpu6Mpo.CommitsMulti & 0xFFFFFu) << 20) |
                  (g_Dpu6Mpo.Restores & 0xFFFFFu));
            EgLog("perf: dpu6 mpo yuv / scaled",
                  ((ULONG64)g_Dpu6Mpo.CommitsYuv << 32) | g_Dpu6Mpo.CommitsScaled);
            EgLog("perf: mpo ddi caps / chk_ok / pres / esc",
                  ((ULONG64)(ULONG)g_MpoCapsCalls << 48) |
                  ((ULONG64)((ULONG)g_MpoCheckOk & 0xFFFFu) << 32) |
                  ((ULONG64)((ULONG)g_MpoPresentCalls & 0xFFFFu) << 16) |
                  ((ULONG)g_MpoEscCalls & 0xFFFFu));
            EgLog("perf: mpo check calls", (ULONG64)(ULONG)g_MpoCheckCalls);
        }
        {
            ULONG dp = 0, df = 0, db = 0, di = 0, dsq = 0;
            ULONG pfs = 0, ptr = 0, psusp = 0, pfails = 0;
            GmuDcvsGetStats(&dp, &df, &db, &di, &dsq);
            GmuDcvsGetPowerStats(&pfs, &ptr, &psusp, &pfails);
            EgLog("perf: gmu dcvs perf / khz / boosts / idles",
                  ((ULONG64)(dp & 0xFu) << 60) |
                  ((ULONG64)(df & 0xFFFFFu) << 40) |
                  ((ULONG64)(db & 0xFFFFFu) << 20) |
                  (di & 0xFFFFFu));
            EgLog("perf: gmu pofx fstate / trans / susp / fails",
                  ((ULONG64)(pfs & 0xFu) << 60) |
                  ((ULONG64)(ptr & 0xFFFFFu) << 40) |
                  ((ULONG64)(psusp & 0xFu) << 20) |
                  (pfails & 0xFFFFFu));
        }
        if (!hw->SmmuSwitchOk) {
            EgLog("perf: smmu test slot0Pa", hw->TestSlot0Pa);
            EgLog("perf: smmu test ttbrNow", hw->TestTtbrNow);
            EgLog("perf: smmu test mark / fsr", ((ULONG64)hw->TestMark << 32) | hw->TestFsr);
            EgLog("perf: smmu test cp_hw_fault", hw->TestFault);
        }
    }
    RtlCopyMemory(hw->PerfBase, v, sizeof(v));
    hw->PerfWinStart = now;
    hw->WinRuns = hw->WinSleepRuns = hw->WinFails = 0;
    hw->WinHwSwitches = hw->WinCpuDrains = 0;
    hw->WinSmmuHits = hw->WinSmmuMisses = 0;
    hw->WinRunQpc = hw->WinMaxRunQpc = hw->WinBusyCyc = hw->WinMaxBusyCyc = 0;
    RtlZeroMemory(hw->WinHist, sizeof(hw->WinHist));
    a->WinInflight = a->WinQueueWait = 0;
    a->WinCompleted = a->WinPreempts = a->WinDropped = 0;
    a->WinSubmitBase = subs;
    a->WinFlipBase = flips;
    a->WinVsyncBase = vs;
}

static BOOLEAN EgHwSeqDone(ULONG curSeq, ULONG targetSeq)
{
    if ((curSeq & 0xFF000000u) != 0xE1000000u) {
        return FALSE;
    }
    return (LONG)((curSeq << 8) - (targetSeq << 8)) >= 0;
}

static int EgHwSubmitAsync(EG_HW *hw, const EG_SUBMIT *s, ULONG *seqOut, ULONG64 *qpcOut)
{
    ULONG i, seq, rptr, used, need;
    BOOLEAN ptSwitched = FALSE;
    ULONG64 qpc0;

    if (!hw->Attached || !hw->SelfTestOk || hw->Broken || !s->Virtual || !s->RootOk) {
        return FALSE;
    }
    if (s->Ibs == NULL &&
        (s->Size < 4 || (s->Size & 3u) != 0 || s->Size > 0x100000u ||
         s->Va < 0x40000000ull || s->Va + s->Size > 0x100000000ull)) {
        return FALSE;
    }
    if ((READ_REGISTER_ULONG((volatile ULONG *)(hw->Gpucc + EG_GX_GDSCR)) & 0x80000000u) == 0) {
        EgLog("hw run: gx is off", 0);
        hw->Broken = TRUE;
        return FALSE;
    }
    need = (s->Ibs != NULL ? s->IbCount * 4u : 4u) + 56u;
    rptr = EgHwReadRptr(hw);
    used = (hw->Wptr - rptr) & (EG_RING_DWORDS - 1u);
    if (used + need >= EG_RING_DWORDS) {
        /* 0x0546 (S1): Transient ring pressure -- caller drains 1 slot and retries (never drop!). */
        return -1;
    }
    if (!hw->PerfOn) {
        EgPerfStart(hw);
    }
    qpc0 = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    EgLoadPreBoost(hw, qpc0);
    seq = ((++hw->Seq) & 0x00FFFFFFu) | 0xE1000000u;
    {
        LONG pgen = hw->PagingGen;
        if (hw->LastRoot[1] != s->Root[1] || hw->LastRoot[2] != s->Root[2] ||
            hw->LastRoot[3] != s->Root[3] || hw->LastPagingGen != pgen ||
            hw->LastProcGen != s->ProcGen) {
            ptSwitched = TRUE;
            if (hw->SmmuSwitchOk) {
                ULONG curSeq = hw->Scratch[EG_MARK_INDEX];
                ULONG picked = EG_PT_SLOTS;
                BOOLEAN hit = FALSE;

                for (i = 0; i < EG_PT_SLOTS; i++) {
                    if (hw->PtSlots[i].PagingGen == pgen &&
                        hw->PtSlots[i].ProcGen == s->ProcGen &&
                        hw->PtSlots[i].Root[1] == s->Root[1] &&
                        hw->PtSlots[i].Root[2] == s->Root[2] &&
                        hw->PtSlots[i].Root[3] == s->Root[3] &&
                        hw->PtSlots[i].Asid != 0) {
                        picked = i;
                        hit = TRUE;
                        break;
                    }
                }
                if (hit) {
                    hw->WinSmmuHits++;
                } else {
                    hw->WinSmmuMisses++;
                    for (i = 0; i < EG_PT_SLOTS; i++) {
                        ULONG idx = (hw->NextSlot + i) % EG_PT_SLOTS;
                        if (idx == hw->ActiveSlot) {
                            continue;
                        }
                        if (hw->PtSlots[idx].LastSeq == 0 ||
                            EgHwSeqDone(curSeq, hw->PtSlots[idx].LastSeq)) {
                            picked = idx;
                            break;
                        }
                    }
                    if (picked >= EG_PT_SLOTS) {
                        /* 0x0546 (S1): All 32 PT slots busy in-flight -- retry after draining 1. */
                        hw->Seq--;
                        return -1;
                    }
                    hw->NextSlot = (picked + 1u) % EG_PT_SLOTS;
                    {
                        ULONG64 *l1 = hw->PtPoolVa + picked * 512u;
                        l1[0] = hw->Root[0];
                        l1[1] = s->Root[1];
                        l1[2] = s->Root[2];
                        l1[3] = s->Root[3];
                        KeMemoryBarrier();
                    }
                    /* 0x0547 (G-C2/G-C3): Check NextAsid overflow unconditionally (even when idle!)
                     * and invalidate evicted slot ASID via CB0 TLBIASID before reusing the slot. */
                    if (hw->NextAsid >= 65500u) {
                        ULONG k;
                        hw->NextAsid = 16u;
                        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBIALL), 0);
                        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0);
                        for (k = 0; k < 1000 && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0; k++) {
                            KeStallExecutionProcessor(1);
                        }
                        for (k = 0; k < EG_PT_SLOTS; k++) {
                            if (k != hw->ActiveSlot && k != picked) {
                                hw->PtSlots[k].PagingGen = -1;
                                hw->PtSlots[k].ProcGen = -1;
                                hw->PtSlots[k].Asid = 0;
                                hw->PtSlots[k].LastSeq = 0;
                            }
                        }
                    } else if (hw->PtSlots[picked].Asid != 0) {
                        ULONG k;
                        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + 0x610u),
                                             (ULONG)hw->PtSlots[picked].Asid);
                        WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0);
                        for (k = 0; k < 1000 && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0; k++) {
                            KeStallExecutionProcessor(1);
                        }
                    }
                    hw->PtSlots[picked].Root[0] = hw->Root[0];
                    hw->PtSlots[picked].Root[1] = s->Root[1];
                    hw->PtSlots[picked].Root[2] = s->Root[2];
                    hw->PtSlots[picked].Root[3] = s->Root[3];
                    hw->PtSlots[picked].PagingGen = pgen;
                    hw->PtSlots[picked].ProcGen = s->ProcGen;
                    hw->PtSlots[picked].Asid = hw->NextAsid++;
                }
                {
                    ULONG64 slotPa = hw->PtPoolPa + (ULONG64)picked * PAGE_SIZE;
                    USHORT asid = hw->PtSlots[picked].Asid;

                    /* 0x054B: Exact SM8250 A650 a6xx_set_pagetable() sequence -- drain GPU, switch SMMU TTBR0,
                     * then invalidate UCHE + CCU depth/color. (A740 CP_RESET_CONTEXT_STATE 0x0F sets A7xx
                     * BV_BR_CNT and hangs single-pipe A650 SQE; omitted here.) */
                    EgRingPut(hw, EgPkt7(0x26, 0));     // CP_WAIT_FOR_IDLE
                    EgRingPut(hw, EgPkt7(0x53, 4));     // CP_SMMU_TABLE_UPDATE (CB0)
                    EgRingPut(hw, (ULONG)(slotPa & 0xFFFFFFFFull));
                    EgRingPut(hw, (ULONG)(slotPa >> 32) | ((ULONG)asid << 16));
                    EgRingPut(hw, 0u);
                    EgRingPut(hw, 0u);
                    EgRingPut(hw, EgPkt7(0x46, 1));     // CP_EVENT_WRITE
                    EgRingPut(hw, 0x31u);               // CACHE_INVALIDATE (UCHE)
                    EgRingPut(hw, EgPkt7(0x46, 1));
                    EgRingPut(hw, 0x18u);               // PC_CCU_INVALIDATE_DEPTH
                    EgRingPut(hw, EgPkt7(0x46, 1));
                    EgRingPut(hw, 0x19u);               // PC_CCU_INVALIDATE_COLOR
                    EgRingPut(hw, EgPkt7(0x26, 0));     // CP_WAIT_FOR_IDLE
                    EgRingPut(hw, EgPkt7(0x13, 0));     // CP_WAIT_FOR_ME
                }
                hw->ActiveSlot = picked;
                hw->WinHwSwitches++;
                ptSwitched = FALSE;                     // caches already invalidated above
            } else {
                hw->Root[1] = s->Root[1];
                hw->Root[2] = s->Root[2];
                hw->Root[3] = s->Root[3];
                KeMemoryBarrier();
                WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBIALL), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(hw->Smmu + hw->CbBase + EG_CB_TLBSYNC), 0);
                for (i = 0; i < 1000 && (EgCbRead(hw, EG_CB_TLBSTATUS) & 1u) != 0; i++) {
                    KeStallExecutionProcessor(1);
                }
            }
            hw->LastRoot[1] = s->Root[1];
            hw->LastRoot[2] = s->Root[2];
            hw->LastRoot[3] = s->Root[3];
            hw->LastPagingGen = pgen;
            hw->LastProcGen = s->ProcGen;
        }
        if (hw->SmmuSwitchOk && hw->ActiveSlot < EG_PT_SLOTS) {
            hw->PtSlots[hw->ActiveSlot].LastSeq = seq;
        }
    }
    if (ptSwitched) {
        EgRingPut(hw, EgPkt7(0x46, 1));         // CP_EVENT_WRITE
        EgRingPut(hw, 0x31u);                   // CACHE_INVALIDATE (UCHE)
        EgRingPut(hw, EgPkt7(0x46, 1));
        EgRingPut(hw, 0x18u);                   // PC_CCU_INVALIDATE_DEPTH
        EgRingPut(hw, EgPkt7(0x46, 1));
        EgRingPut(hw, 0x19u);                   // PC_CCU_INVALIDATE_COLOR
    }
    if (s->Ibs != NULL) {
        ULONG k;
        for (k = 0; k < s->IbCount; k++) {
            ULONG64 va = s->Ibs[k].iova;
            ULONG dw = s->Ibs[k].dwords;
            if (dw == 0 || dw > 0x100000u || va < ELISH_GPU_VA_MIN ||
                va + (ULONG64)dw * 4u > ELISH_GPU_VA_MAX) {
                continue;
            }
            EgRingPut(hw, EgPkt7(0x3F, 3)); // CP_INDIRECT_BUFFER
            EgRingPut(hw, (ULONG)va);
            EgRingPut(hw, (ULONG)(va >> 32));
            EgRingPut(hw, dw);
        }
    } else {
        EgRingPut(hw, EgPkt7(0x3F, 3));     // CP_INDIRECT_BUFFER
        EgRingPut(hw, (ULONG)s->Va);
        EgRingPut(hw, (ULONG)(s->Va >> 32));
        EgRingPut(hw, s->Size / 4u);
    }
    // 0x053C: CACHE_FLUSH_TS already waits for pipeline completion and flushes caches
    // before writing seq (matches Adreno740-KMD hw.c and Linux a6xx_flush).
    EgRingPut(hw, EgPkt7(0x46, 4));
    EgRingPut(hw, hw->HasIrq ? (0x80000000u | 0x04u) : 0x04u); // 0x053A: CP_EVENT_WRITE_0_IRQ | CACHE_FLUSH_TS
    EgRingPut(hw, EG_MARK_VA);
    EgRingPut(hw, 0);
    EgRingPut(hw, seq);
    if (hw->Preempt.HwActive && hw->Preempt.CurRing < A650_NR_RINGS) {
        hw->Wptr = A650PreemptEmitYield(hw->Ring, hw->Wptr, A650_RING_WORDS);
    }
    if (!hw->WaitTried) {
        hw->WaitTried = TRUE;
        KeInitializeEvent(&hw->WaitEvent, SynchronizationEvent, FALSE);
        hw->WaitTimer = ExAllocateTimer(EgWaitTimerCallback, hw, EX_TIMER_HIGH_RESOLUTION);
        EgLog("hw wait: high resolution timer", (ULONG64)(ULONG_PTR)hw->WaitTimer);
    }
    if (hw->HasIrq && hw->Gpu != NULL) {
        if (!hw->IrqCtrlSent) {
            if (hw->IrqCtrlCb != NULL) {
                ExNotifyCallback(hw->IrqCtrlCb, (PVOID)(ULONG_PTR)1u, NULL);
            }
            EgGpuWrite(hw, EG_RBBM_INT_CLEAR_CMD, 0xFFFFFFFFu);
            hw->IrqCtrlSent = TRUE;
            EgLog("hw irq: armed CACHE_FLUSH_TS + FAULT_MASK", EG_RBBM_INT_ARM_MASK);
        }
        /* 0x0548/0x054C: dbygpu_irq.sys masks RBBM_INT_0_MASK=0 at ISR (one-shot),
         * so re-arm BIT(20) + RBBM/CP fault IRQs on every submit when HasIrq is active. */
        EgGpuWrite(hw, EG_RBBM_INT_0_MASK, EG_RBBM_INT_ARM_MASK);
        hw->IrqArmed = TRUE;
    }
    KeMemoryBarrier();
    EgGpuWrite(hw, EG_CP_RB_WPTR, hw->Wptr);
    if (hw->Preempt.HwActive && hw->Preempt.CurRing < A650_NR_RINGS) {
        hw->Preempt.Rings[hw->Preempt.CurRing].Wptr = hw->Wptr;
    }
    *seqOut = seq;
    *qpcOut = qpc0;
    return 1;
}

static ULONG EgDrainInflightEx(EG_ADAPTER *a, BOOLEAN waitAll, BOOLEAN discard, BOOLEAN waitOne)
{
    EG_HW *hw = &a->Hw;
    ULONG completed = 0;
    LARGE_INTEGER ms1;
    LARGE_INTEGER qf = { 0 };
    ULONG64 qStart = 0, qDeadline = 0;
    ULONG spin = 0;
    ULONG lastRptr = 0, lastIb1Rem = 0, extensions = 0;
    ULONG64 lastBusy = 0, lastIb1Base = 0;
    LONG startIrqCount = hw->IrqCount;
    BOOLEAN gicHealed = FALSE;

    ms1.QuadPart = -20000LL;
    if (waitAll && !discard && a->InflightHead != a->InflightTail) {
        qStart = (ULONG64)KeQueryPerformanceCounter(&qf).QuadPart;
        qDeadline = qStart + (ULONG64)(qf.QuadPart * 3LL) / 2ULL;
        if (hw->Gpu != NULL) {
            lastRptr = EgHwReadRptr(hw);
            lastIb1Base = ((ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_HI) << 32) |
                          (ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_LO);
            lastIb1Rem = EgGpuRead(hw, EG_CP_IB1_REM_SIZE);
            lastBusy = hw->PerfOn ? EgGpuRead64(hw, EG_PERF_RBBM0) : 0ull;
        }
    }

    while (a->InflightHead != a->InflightTail) {
        EG_INFLIGHT *e = &a->Inflight[a->InflightHead % EG_INFLIGHT_MAX];
        ULONG curSeq = hw->Scratch[EG_MARK_INDEX];
        BOOLEAN done = discard || EgHwSeqDone(curSeq, e->Seq);

        if (!done) {
            if (!waitAll) {
                break;
            }
            if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart > qDeadline) {
                /* 0x054E: Full 6S Pro A740HangcheckShouldExtend parity:
                 * Abort immediately on RBBM fault IRQ; otherwise grant up to 3 x 500 ms
                 * extensions if RPTR, IB1_BASE/REM, or active-shader RBBM0 busy moved. */
                ULONG rbbmInt0 = (hw->Gpu != NULL) ? EgGpuRead(hw, EG_RBBM_INT_0_STATUS) : 0u;
                ULONG rbbmSt   = (hw->Gpu != NULL) ? EgGpuRead(hw, EG_RBBM_STATUS) : 0u;
                ULONG curRptr  = (hw->Gpu != NULL) ? EgHwReadRptr(hw) : lastRptr;
                ULONG64 curIb1Base = (hw->Gpu != NULL)
                    ? (((ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_HI) << 32) | (ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_LO))
                    : lastIb1Base;
                ULONG curIb1Rem = (hw->Gpu != NULL) ? EgGpuRead(hw, EG_CP_IB1_REM_SIZE) : lastIb1Rem;
                ULONG64 curBusy = (hw->Gpu != NULL && hw->PerfOn) ? EgGpuRead64(hw, EG_PERF_RBBM0) : lastBusy;
                BOOLEAN faulted = ((rbbmInt0 & EG_RBBM_INT_FAULT_MASK) != 0u);
                BOOLEAN progressing = !faulted &&
                    (curRptr != lastRptr || curIb1Base != lastIb1Base || curIb1Rem != lastIb1Rem ||
                     ((rbbmSt & EG_RBBM_STATUS_SHADER_ACTIVE) != 0u && curBusy > lastBusy));
                if (extensions < 3u && progressing) {
                    lastRptr = curRptr;
                    lastIb1Base = curIb1Base;
                    lastIb1Rem = curIb1Rem;
                    lastBusy = curBusy;
                    extensions++;
                    qDeadline = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart + (ULONG64)(qf.QuadPart / 2LL);
                    EgLog("hw async: drain extended (gpu progressing), ext", extensions);
                    continue;
                }
                if (faulted) {
                    EgLog("hw async: fault irq aborted hangcheck extension, int0", rbbmInt0);
                }
                if (!faulted && !gicHealed && hw->HasIrq && g_GicdMmio != NULL &&
                    hw->IrqCount == startIrqCount && a->Dxgk.DxgkCbSynchronizeExecution != NULL) {
                    BOOLEAN syncRet = FALSE;
                    gicHealed = TRUE;
                    (VOID)a->Dxgk.DxgkCbSynchronizeExecution(
                        a->Dxgk.DeviceHandle, EgGicHealSyncCb, a, 0, &syncRet);
                    EgLog("hw async: GIC SPI 300 healed, count", (ULONG)g_GicGpuHealCount);
                    if (EgHwSeqDone(hw->Scratch[EG_MARK_INDEX], e->Seq)) {
                        continue;
                    }
                }
                EgLog("hw async: DRAIN TIMEOUT; seq", e->Seq);
                EgHwState(hw);
                hw->WinFails++;
                if (a->TdrRecovered < 3u) {
                    /* 0x054C: Match 6S Pro HwRecover - schedule worker-serialized GpuCpHardReset
                     * instead of permanently disabling hardware path on the first timeout. */
                    InterlockedExchange(&a->NeedHwReset, 1);
                    KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
                } else {
                    EgLog("hw async: max TDR recoveries reached, hardware path off", a->TdrRecovered);
                    hw->Broken = TRUE;
                }
                discard = TRUE;
                done = TRUE;
            } else {
                if (hw->WaitTimer != NULL) {
                    if (spin < 4) {
                        YieldProcessor();
                        hw->WaitSpins++;
                    } else if (spin < 8) {
                        KeStallExecutionProcessor(10);
                        hw->WaitSpins++;
                    } else {
                        EXT_SET_PARAMETERS tp;
                        LONGLONG due = (spin < 14) ? -500LL : ((spin < 20) ? -1500LL : -5000LL);
                        ExInitializeSetTimerParameters(&tp);
                        tp.NoWakeTolerance = 0;
                        KeClearEvent(&hw->WaitEvent);
                        ExSetTimer(hw->WaitTimer, due, 0, &tp);
                        (VOID)KeWaitForSingleObject(&hw->WaitEvent, Executive, KernelMode, FALSE, &ms1);
                        hw->WaitSleeps++;
                    }
                    spin++;
                } else {
                    KeStallExecutionProcessor(25);
                }
                continue;
            }
        }
        {
            ULONG64 qpc1 = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
            ULONG64 w = qpc1 >= e->QpcStart ? qpc1 - e->QpcStart : 0;
            ULONG64 t1 = KeQueryInterruptTime();
            ULONG64 from = e->SubmitTime > a->PerfLastDone ? e->SubmitTime : a->PerfLastDone;

            hw->WinRuns++;
            hw->WinRunQpc += w;
            if (w > hw->WinMaxRunQpc) {
                hw->WinMaxRunQpc = w;
            }
            EgLoadReport(hw, e->QpcStart, qpc1);
            if (e->Ibs != NULL) {
                ExFreePoolWithTag(e->Ibs, EG_TAG);
                e->Ibs = NULL;
            }
            if (!discard && e->Epoch == a->Epoch &&
                e->Node < EG_NODE_COUNT &&
                e->NodeEpoch == a->NodeEpoch[e->Node] &&
                (LONG)(e->Fence - (UINT)a->LastCompletedFence[e->Node]) > 0) {
                EgNotifyCompleted(a, e->Node, e->Fence);
                a->WinInflight += t1 > from ? t1 - from : 0;
                a->PerfLastDone = t1;
                a->WinCompleted++;
                completed++;
            }
            /* 0x0558: retire the compositor's OWN completion watermark as soon as this exact
             * DWM submission leaves the inflight ring (reported, discarded or epoch-dropped),
             * without waiting for older/later App RenderSeqs.  Only the integer is stored. */
            if (e->IsCompositor) {
                EgDwmNoteCompleted((LONG)e->RenderSeq);
            }
        }
        a->InflightHead++;
        EgAdvanceRenderSeqCompleted(a);
        spin = 0;
        if (waitOne && completed > 0u) {
            break;
        }
    }
    return completed;
}

static __forceinline ULONG EgDrainInflight(EG_ADAPTER *a, BOOLEAN waitAll, BOOLEAN discard)
{
    return EgDrainInflightEx(a, waitAll, discard, FALSE);
}

static BOOLEAN EgHasAnyQueuedWork(EG_ADAPTER *a)
{
    ULONG n;
    for (n = 0u; n < EG_NODE_COUNT; n++) {
        if (a->QueueHead[n] != a->QueueTail[n] ||
            a->PreemptHead[n] != a->PreemptTail[n] ||
            a->NodeEpoch[n] != a->NodeSeenEpoch[n]) {
            return TRUE;
        }
    }
    return (a->Epoch != a->SeenEpoch || InterlockedCompareExchange(&a->NeedHwReset, 0, 0) != 0);
}

static VOID EgCompleteOnce(EG_ADAPTER *a)
{
    BOOLEAN talk;
    ULONG idlePolls = 0;

    for (;;) {
        EG_SUBMIT s = { 0 };                // G3: zeroed (C4701 on s.Time)
        KIRQL irql;
        BOOLEAN have = FALSE, needSwitch, havePreempt = FALSE;
        LONG epoch = a->Epoch;
        UINT preempt = 0u, preemptNode = 0u, n;

        (VOID)EgDrainInflight(a, FALSE, FALSE);
        EgPerfWindow(a);

        if (epoch != a->SeenEpoch || InterlockedCompareExchange(&a->NeedHwReset, 0, 0) != 0) {
            BOOLEAN doHwReset = (InterlockedExchange(&a->NeedHwReset, 0) != 0);
            a->SeenEpoch = epoch;
            for (n = 0u; n < EG_NODE_COUNT; n++) {
                a->NodeSeenEpoch[n] = a->NodeEpoch[n];
            }
            (VOID)EgDrainInflight(a, TRUE, TRUE);
            (VOID)EgDropQueue(a, "adapter reset: queued submissions dropped", TRUE);
            if (doHwReset) {
                (VOID)EgPerformHwReset(a);
            }
            EgAdvanceRenderSeqCompleted(a);
            continue;
        }
        for (n = 0u; n < EG_NODE_COUNT; n++) {
            LONG ne = a->NodeEpoch[n];
            if (ne != a->NodeSeenEpoch[n]) {
                a->NodeSeenEpoch[n] = ne;
                (VOID)EgDrainInflight(a, TRUE, FALSE);
                (VOID)EgDropQueueNode(a, n, "engine reset: node queued submissions dropped", TRUE);
                EgAdvanceRenderSeqCompleted(a);
            }
        }

        KeAcquireSpinLock(&a->QueueLock, &irql);
        for (n = 0u; n < EG_NODE_COUNT; n++) {
            if (a->PreemptHead[n] != a->PreemptTail[n]) {
                preempt = a->PreemptFences[n][a->PreemptHead[n] % EG_PREEMPT_QUEUE];
                a->PreemptHead[n]++;
                preemptNode = n;
                havePreempt = TRUE;
                break;
            }
        }
        KeReleaseSpinLock(&a->QueueLock, irql);

        if (havePreempt) {
            // 0x0528/0x0549: Drain in-flight GPU batches at DMA-buffer boundary and answer
            // per-node preemption cleanly without dropping other WDDM nodes' queues.
            BOOLEAN plog = InterlockedIncrement(&a->PreemptLogs) <= 16;
            UINT lastDone;
            (VOID)EgDrainInflight(a, TRUE, FALSE);
            a->WinDropped += EgDropQueueNode(a, preemptNode, "preempt: node queued submissions dropped", plog);
            EgAdvanceRenderSeqCompleted(a);
            a->WinPreempts++;
            lastDone = (UINT)InterlockedCompareExchange(&a->LastCompletedFence[preemptNode], 0, 0);
            RtlZeroMemory(&a->Notify, sizeof(a->Notify));
            a->Notify.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
            a->Notify.DmaPreempted.PreemptionFenceId = (UINT)preempt;
            a->Notify.DmaPreempted.LastCompletedFenceId = lastDone;
            a->Notify.DmaPreempted.NodeOrdinal = preemptNode;
            a->Notify.DmaPreempted.EngineOrdinal = 0;
            EgSync(a);
            if (plog) {
                EgLog("preempt answered, node/fence", ((ULONG64)preemptNode << 32) | (ULONG)preempt);
                EgLog("  last completed", (ULONG)lastDone);
            }
            continue;
        }
        if ((a->InflightTail - a->InflightHead) >= EG_INFLIGHT_MAX) {
            /* 0x0546 (H8): Free 1 in-flight slot instead of draining all 16 batches empty. */
            (VOID)EgDrainInflightEx(a, TRUE, FALSE, TRUE);
            continue;
        }
        KeAcquireSpinLock(&a->QueueLock, &irql);
        /* 0x055E/0x055I (R4): 3-level priority picker with App->DWM causal barrier.
         * Strictly FIFO within each node so per-node SubmissionFenceId monotonicity holds:
         * - P0: Node 1 (Copy/Paging), burst up to 4 so VidMm never stalls;
         * - Causal Barrier: if Node 2 head is already handed to DWM (RenderSeq <= wm),
         *   dispatch Node 2 ahead of Node 0 so DWM never samples an unfinished App BO;
         * - P1: Node 0 (DWM 3D), burst up to 4 ahead of non-causal Node 2 pre-rendering;
         * - P2: Node 2 (App 3D Async). */
        {
            BOOLEAN node2HasCausalWork = FALSE;
            if (a->QueueHead[2] != a->QueueTail[2]) {
                LONG wm = InterlockedCompareExchange(&g_RedirectedProducerWatermark, 0, 0);
                if (wm != 0) {
                    UINT n2HeadSeq = a->Queue[2][a->QueueHead[2] % EG_QUEUE].RenderSeq;
                    if ((LONG)((UINT)wm - n2HeadSeq) >= 0) {
                        node2HasCausalWork = TRUE;
                    }
                }
            }
            if (a->QueueHead[1] != a->QueueTail[1] &&
                (a->PagingBurst < 4u ||
                 (a->QueueHead[0] == a->QueueTail[0] && a->QueueHead[2] == a->QueueTail[2]))) {
                s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];
                a->QueueHead[1]++;
                a->PagingBurst++;
                have = TRUE;
            } else if (node2HasCausalWork) {
                s = a->Queue[2][a->QueueHead[2] % EG_QUEUE];
                a->QueueHead[2]++;
                a->PagingBurst = 0u;
                a->DwmBurst = 0u;
                InterlockedIncrement(&g_CausalBarrierHits);
                have = TRUE;
            } else if (a->QueueHead[0] != a->QueueTail[0] &&
                       (a->DwmBurst < 4u || a->QueueHead[2] == a->QueueTail[2])) {
                s = a->Queue[0][a->QueueHead[0] % EG_QUEUE];
                a->QueueHead[0]++;
                a->PagingBurst = 0u;
                a->DwmBurst++;
                have = TRUE;
            } else if (a->QueueHead[2] != a->QueueTail[2]) {
                s = a->Queue[2][a->QueueHead[2] % EG_QUEUE];
                a->QueueHead[2]++;
                a->PagingBurst = 0u;
                a->DwmBurst = 0u;
                have = TRUE;
            } else if (a->QueueHead[1] != a->QueueTail[1]) {
                s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];
                a->QueueHead[1]++;
                a->DwmBurst = 0u;
                have = TRUE;
            }
        }
        KeReleaseSpinLock(&a->QueueLock, irql);
        if (!have) {
            if (a->InflightHead != a->InflightTail) {
                // 0x0538: Align with 6S Pro (Adreno740-KMD):
                // - When ACPI GIC_SPI 300 IRQ is present (HasIrq), block on WorkEvent with 5 ms
                //   safety fallback (zero polling; EgInterruptRoutine/EgDpcRoutine wakes in <5 us).
                // - Otherwise (ROOT\DBYGPU fallback), briefly catch fast UI batches (40 us stall)
                //   then use EX_TIMER_HIGH_RESOLUTION with NoWakeTolerance = 0 (50 -> 150 -> 500 us)
                //   so Windows never coalesces batch wakeups by multiple milliseconds.
                if (a->Hw.HasIrq && a->Hw.IrqCount > 0) {
                    /* 0x0546 (H9): Brief 25 us micro-spin catches sub-100 us UI batches before
                     * sleeping on the IRQ WorkEvent (mirrors 6S Pro adaptive spin). */
                    if (idlePolls == 0u) {
                        KeStallExecutionProcessor(25);
                        a->Hw.WaitSpins++;
                    } else {
                        LARGE_INTEGER irqTmo;
                        irqTmo.QuadPart = -50000LL; // 5 ms safety fallback
                        /* 0x0548/0x054C: Re-arm one-shot mask before sleeping if ISR disarmed it. */
                        if (!a->Hw.IrqArmed && a->Hw.Gpu != NULL) {
                            EgGpuWrite(&a->Hw, EG_RBBM_INT_0_MASK, EG_RBBM_INT_ARM_MASK);
                            a->Hw.IrqArmed = TRUE;
                            KeMemoryBarrier();
                        }
                        if (EgDrainInflight(a, FALSE, FALSE) > 0 && a->InflightHead == a->InflightTail) {
                            idlePolls = 0;
                            continue;
                        }
                        (VOID)KeWaitForSingleObject(&a->WorkEvent, Executive, KernelMode, FALSE, &irqTmo);
                        a->Hw.WaitSleeps++;
                    }
                } else if (idlePolls < 4u) {
                    KeStallExecutionProcessor(10);
                    a->Hw.WaitSpins++;
                } else if (a->Hw.WaitTimer != NULL) {
                    EXT_SET_PARAMETERS tp;
                    LARGE_INTEGER tmo;
                    PVOID objs[2] = { &a->WorkEvent, &a->Hw.WaitEvent };
                    LONGLONG due = (idlePolls < 8u) ? -2500LL : ((idlePolls < 12u) ? -5000LL : -10000LL);
                    tmo.QuadPart = -20000LL;
                    ExInitializeSetTimerParameters(&tp);
                    tp.NoWakeTolerance = 0;
                    KeClearEvent(&a->Hw.WaitEvent);
                    ExSetTimer(a->Hw.WaitTimer, due, 0, &tp);
                    (VOID)KeWaitForMultipleObjects(2u, objs, WaitAny, Executive, KernelMode, FALSE, &tmo, NULL);
                    a->Hw.WaitSleeps++;
                } else {
                    KeStallExecutionProcessor(25);
                }
                if (EgDrainInflight(a, FALSE, FALSE) > 0 || EgHasAnyQueuedWork(a)) {
                    idlePolls = 0;
                    continue;
                }
                idlePolls++;
                continue;
            }
            break;
        }
        idlePolls = 0;
        {
            ULONG64 t0 = KeQueryInterruptTime();
            a->WinQueueWait += t0 > s.Time ? t0 - s.Time : 0;
        }
        needSwitch = (a->InflightHead != a->InflightTail) &&
                     (a->Hw.LastRoot[1] != s.Root[1] || a->Hw.LastRoot[2] != s.Root[2] ||
                      a->Hw.LastRoot[3] != s.Root[3] || a->Hw.LastPagingGen != a->Hw.PagingGen ||
                      a->Hw.LastProcGen != s.ProcGen);
        if (needSwitch && (!a->Hw.SmmuSwitchOk || a->Hw.NextAsid >= 65500u)) {
            (VOID)EgDrainInflight(a, TRUE, FALSE);
            a->Hw.WinCpuDrains++;
            if (a->Hw.SmmuSwitchOk && a->Hw.NextAsid >= 65500u) {
                ULONG k;
                a->Hw.NextAsid = 16u;
                a->Hw.ActiveSlot = EG_PT_SLOTS;
                a->Hw.NextSlot = 0u;
                a->Hw.LastRoot[1] = a->Hw.LastRoot[2] = a->Hw.LastRoot[3] = 0;
                a->Hw.LastPagingGen = -1;
                a->Hw.LastProcGen = -1;
                for (k = 0; k < EG_PT_SLOTS; k++) {
                    a->Hw.PtSlots[k].PagingGen = -1;
                    a->Hw.PtSlots[k].ProcGen = -1;
                    a->Hw.PtSlots[k].Asid = 0;
                    a->Hw.PtSlots[k].LastSeq = 0;
                }
                WRITE_REGISTER_ULONG((volatile ULONG *)(a->Hw.Smmu + a->Hw.CbBase + EG_CB_TLBIALL), 0);
                WRITE_REGISTER_ULONG((volatile ULONG *)(a->Hw.Smmu + a->Hw.CbBase + EG_CB_TLBSYNC), 0);
                for (k = 0; k < 1000 && (EgCbRead(&a->Hw, EG_CB_TLBSTATUS) & 1u) != 0; k++) {
                    KeStallExecutionProcessor(1);
                }
            }
        }
        {
            ULONG seq = 0;
            ULONG64 qpc0 = 0;
            int submitRc;
            ULONG retry;
            LONG nodeEpoch = (s.Node < EG_NODE_COUNT) ? a->NodeEpoch[s.Node] : 0;
            if (a->Hw.Preempt.HwActive && s.RingId < A650_NR_RINGS && s.RingId != a->Hw.Preempt.CurRing) {
                ULONG64 curTtbr = (a->Hw.SmmuSwitchOk && a->Hw.ActiveSlot < EG_PT_SLOTS)
                    ? (a->Hw.PtPoolPa + (ULONG64)a->Hw.ActiveSlot * PAGE_SIZE)
                    : a->Hw.RootPa;
                if (A650PreemptSwitchRing(&a->Hw.Preempt, a->Hw.Gpu, s.RingId, curTtbr, EgLog)) {
                    a->Hw.Ring = a->Hw.Preempt.Rings[s.RingId].RingVa;
                    a->Hw.Wptr = a->Hw.Preempt.Rings[s.RingId].Wptr;
                }
            }
            /* 0x0546/0x0552: Ring-pressure vs stall distinction (6S Pro A740RingFull parity).
             * Retry transient ring-full / PT-slot pressure up to 2.0 s; only schedule a GPU
             * hard reset if RPTR, submitted Seq, and InflightHead all fail to advance. */
            submitRc = EgHwSubmitAsync(&a->Hw, &s, &seq, &qpc0);
            if (submitRc < 0 && a->Epoch == epoch && !a->Hw.Broken) {
                ULONG64 rwDeadline = KeQueryInterruptTime() + 20000000ULL; /* 2.0 s */
                ULONG rwSeq = a->Hw.Seq;
                ULONG rwRptr = EgGpuRead(&a->Hw, EG_CP_RB_RPTR);
                ULONG rwHead = a->InflightHead;
                for (retry = 0u; submitRc < 0 && retry < 64u && a->Epoch == epoch && !a->Hw.Broken; retry++) {
                    (VOID)EgDrainInflightEx(a, TRUE, FALSE, TRUE);
                    submitRc = EgHwSubmitAsync(&a->Hw, &s, &seq, &qpc0);
                    if (submitRc >= 0) {
                        break;
                    }
                    if (KeQueryInterruptTime() >= rwDeadline) {
                        ULONG curRptr = EgGpuRead(&a->Hw, EG_CP_RB_RPTR);
                        if (a->Hw.Seq == rwSeq && curRptr == rwRptr && a->InflightHead == rwHead) {
                            EgLog("async submit: ring STALLED (rptr/seq unchanged), scheduling reset", curRptr);
                            InterlockedExchange(&a->NeedHwReset, 1);
                        } else {
                            EgLog("async submit: ring TIMEOUT under pressure (still advancing)", curRptr);
                        }
                        break;
                    }
                }
            }
            if (submitRc > 0) {
                EG_INFLIGHT *slot = &a->Inflight[a->InflightTail % EG_INFLIGHT_MAX];
                slot->Seq = seq;
                slot->Fence = s.Fence;
                slot->Node = (s.Node < EG_NODE_COUNT) ? s.Node : 0u;
                slot->RenderSeq = s.RenderSeq;
                slot->Epoch = epoch;
                slot->NodeEpoch = nodeEpoch;
                slot->SubmitTime = s.Time;
                slot->QpcStart = qpc0;
                slot->Ibs = s.Ibs;
                slot->IsCompositor = s.IsCompositor;   /* 0x0558: integer flag only, no pointer */
                a->InflightTail++;
                talk = InterlockedIncrement(&a->Completions) <= 16;
                if (talk) {
                    EgLog("async submit: queued on GPU, node/fence", ((ULONG64)slot->Node << 32) | s.Fence);
                    EgLogFlushNow();
                }
                continue;
            }
        }
        // Fallback (non-GPU / paging / broken): drain in-flight first to keep fence order.
        if (s.Virtual) {
            (VOID)EgDrainInflight(a, TRUE, FALSE);
        }
        if (s.Ibs != NULL) {
            ExFreePoolWithTag(s.Ibs, EG_TAG);
            s.Ibs = NULL;
        }
        /* 0x0558: this submission left the queue through the software fallback (or was dropped
         * by an epoch change / duplicate fence); it will never run on the GPU, so retire the
         * compositor watermark for it here. */
        if (s.IsCompositor && !s.Virtual && a->InflightHead != a->InflightTail) {
            /* Keep the DWM watermark ordered: retire older in-flight GPU work before letting a
             * software-only DWM submission push the watermark ahead of it. */
            (VOID)EgDrainInflight(a, TRUE, FALSE);
        }
        if (s.IsCompositor) {
            EgDwmNoteCompleted((LONG)s.RenderSeq);
        }
        talk = InterlockedIncrement(&a->Completions) <= 16;
        if (a->Epoch != epoch || (s.Node < EG_NODE_COUNT && a->NodeEpoch[s.Node] != a->NodeSeenEpoch[s.Node])) {
            EgAdvanceRenderSeqCompleted(a);
            continue;
        }
        if (s.Node >= EG_NODE_COUNT) {
            s.Node = 0u;
        }
        if ((LONG)(s.Fence - (UINT)a->LastCompletedFence[s.Node]) <= 0) {
            EgAdvanceRenderSeqCompleted(a);
            continue;
        }
        if (talk) {
            EgLog("complete: software only, node/fence", ((ULONG64)s.Node << 32) | s.Fence);
        }
        EgNotifyCompleted(a, s.Node, s.Fence);
        EgAdvanceRenderSeqCompleted(a);
        a->WinCompleted++;
        if (talk) {
            EgLogFlushNow();
        }
    }
    // Queue overflow (never seen): report the newest submitted fence per node.
    {
        UINT n;
        for (n = 0u; n < EG_NODE_COUNT; n++) {
            if (a->Overflow[n] != 0 && a->QueueHead[n] == a->QueueTail[n] &&
                a->InflightHead == a->InflightTail &&
                (LONG)((UINT)a->LastSubmittedFence[n] - (UINT)a->LastCompletedFence[n]) > 0) {
                InterlockedExchange(&a->Overflow[n], 0);
                EgLog("complete: after queue overflow, node/fence",
                      ((ULONG64)n << 32) | (ULONG)a->LastSubmittedFence[n]);
                EgNotifyCompleted(a, n, (UINT)a->LastSubmittedFence[n]);
                EgAdvanceRenderSeqCompleted(a);
            }
        }
    }
}
static VOID EgWorker(PVOID context)
{
    EG_ADAPTER *a = (EG_ADAPTER *)context;
    LARGE_INTEGER wait;

    wait.QuadPart = -1000000LL;             // 100 ms: also catches a missed wake-up
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    EgLog("worker running", 1);
    // W1e bluescreen: this loop never ended, so after dxgkrnl's Stop/Remove/Unload the thread
    // ran on in the unloaded image.  W1f: it leaves when StopDevice sets WorkerStop.
    while (a->WorkerStop == 0) {
        KeWaitForSingleObject(&a->WorkEvent, Executive, KernelMode, FALSE, &wait);
        if (a->Started && a->WorkerStop == 0) {
            EgCompleteOnce(a);
            if (!a->Hw.Done) {              // W2a: once a second until the PEP's GPU is found
                ULONG64 now = KeQueryInterruptTime();
                if (now - a->Hw.LastPoll >= 10000000ull) {
                    a->Hw.LastPoll = now;
                    EgHwPoll(a);
                }
            }
        }
    }
    EgLog("worker exit", 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID EgStopWorker(EG_ADAPTER *a)
{
    a->Started = FALSE;
    InterlockedExchange(&a->WorkerStop, 1);
    KeSetEvent(&a->WorkEvent, 0, FALSE);
    if (a->WorkerThread != NULL) {
        KeWaitForSingleObject(a->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(a->WorkerThread);
        a->WorkerThread = NULL;
        EgLog("worker joined", 1);
    }
    if (a->Hw.WaitTimer != NULL) {          // G2: nothing waits on it once the worker is gone
        ExDeleteTimer(a->Hw.WaitTimer, TRUE, TRUE, NULL);
        a->Hw.WaitTimer = NULL;
    }
    if (a->Hw.PtPoolVa != NULL) {
        MmFreeContiguousMemory(a->Hw.PtPoolVa);
        a->Hw.PtPoolVa = NULL;
        a->Hw.SmmuSwitchOk = FALSE;
    }
    a->Hw.WaitTried = FALSE;
}

static VOID EgQueueSubmit(EG_ADAPTER *a, const EG_SUBMIT *s)
{
    LONG n = InterlockedIncrement(&a->Submissions);
    UINT node = (s->Node < EG_NODE_COUNT) ? s->Node : 0u;
    KIRQL irql;

    KeAcquireSpinLock(&a->QueueLock, &irql);
    if (a->QueueTail[node] - a->QueueHead[node] < EG_QUEUE) {
        EG_SUBMIT *dst = &a->Queue[node][a->QueueTail[node] % EG_QUEUE];
        EG_PROCESS *owner = s->OwnerProc;   /* 0x0558: synchronous use only, never retained */
        BOOLEAN ownerIsDwm = (owner != NULL && owner->IsCompositor) ? TRUE : FALSE;
        UINT rs;
        *dst = *s;
        dst->Node = node;
        dst->Time = KeQueryInterruptTime();
        dst->RenderSeq = (UINT)InterlockedIncrement(&a->RenderSeqSubmitted);
        rs = dst->RenderSeq;
        dst->IsCompositor = ownerIsDwm;
        dst->OwnerProc = NULL;              /* 0x0558: the queued copy must NOT hold the EG_PROCESS* */
        a->QueueTail[node]++;
        /* 0x0558: publish the submitting process's own RenderSeq (1.1) and, for DWM's real GPU
         * submissions (IbCount > 0), the compositor submit state (1.2 mark A).  Interlocked
         * writes to globals only; no nested lock, the queue entry is already complete. */
        /* 0x0559: only a submission that actually carries GPU work (IbCount > 0) may advance the
         * per-process fence snapshot.  A pure-fence / empty submission must not raise DirectFence
         * above the last real GPU batch (that could let a direct flip latch too early). */
        if (owner != NULL && s->IbCount > 0u) {
            InterlockedExchange(&owner->LastSubmittedRenderSeq, (LONG)rs);
        }
        if (s->IbCount > 0u) {
            if (ownerIsDwm) {
                LONG ns;
                InterlockedIncrement(&g_DwmSubmitsNode[node]);
                InterlockedExchange(&g_DwmLastRenderSeq, (LONG)rs);
                ns = InterlockedIncrement(&g_DwmSubmitSeq);
                if (ns == 0) {
                    (VOID)InterlockedIncrement(&g_DwmSubmitSeq);    /* never publish sequence 0 */
                }
                InterlockedExchange64(&g_DwmLastSubmitQpc, KeQueryPerformanceCounter(NULL).QuadPart);
                InterlockedExchange(&g_DwmLastRing0Fence, (LONG)rs); /* RenderSeq surrogate for ring0 fence */
            } else {
                InterlockedIncrement(&g_NonDwmGpuSubmits);
            }
        }
    } else {
        InterlockedExchange(&a->Overflow[node], 1);
        if (s->Ibs != NULL) {               // W3: not queued, so not run: free it here
            ExFreePoolWithTag(s->Ibs, EG_TAG);
        }
    }
    KeReleaseSpinLock(&a->QueueLock, irql);
    InterlockedExchange(&a->LastSubmittedFence[node], (LONG)s->Fence);
    if (n <= 32 || (n & 0xFF) == 0) {
        EgLog("submit, node/fence", ((ULONG64)node << 32) | s->Fence);
        EgLog("  submit va", s->Va);
        EgLog("  submit bytes", s->Size);
    }
    if (s->IbCount > 0) {
        GmuDcvsNotifySubmit();
    }
    KeSetEvent(&a->WorkEvent, 0, FALSE);
}

// ---- PTE format: ARM LPAE, as the PEP's gpu_smmu.c (AP[1] for the render pipeline) -----
#define EG_PTE_TABLE        0x3ull
#define EG_PTE_PAGE         0x3ull
#define EG_PTE_ATTR_LLC     (1ull << 2)         // MAIR0[1] = 0xF4 (INC_OWBRWA / IOMMU_LLC)
#define EG_PTE_AP_UNPRIV    (1ull << 6)
#define EG_PTE_AP_RO        (1ull << 7)
#define EG_PTE_SH_OS        (2ull << 8)         // Outer Shareable (Linux io-pgtable-arm IOMMU_LLC)
#define EG_PTE_AF           (1ull << 10)
#define EG_PTE_NG           (1ull << 11)        // 0x0547 (G-C1): Non-Global for per-ASID user TLB!
#define EG_PTE_XN           (1ull << 54)

// W2b: where a DXGK_PTE points, as a CPU physical address the SMMU can output.  Segment 0 is
// system memory; the aperture segment's offsets go through the map kept from
// MAP_APERTURE_SEGMENT.  The header leaves the unit of PageAddress unclear ("high 52 bits"),
// so both readings are accepted: RAM here starts at 0x80000000, so a byte address is at
// least that, a frame number far below; an aperture offset in bytes is page aligned and, past
// the first 32 pages, larger than any page index.  Bank 1 outputs 32-bit addresses.
static BOOLEAN EgPtePhysical(const DXGK_PTE *p, ULONG64 *pa)
{
    ULONG64 v = p->PageAddress;

    if (p->Segment == 0) {
        *pa = (v >= 0x80000000ull) ? (v & ~0xFFFull) : (v << PAGE_SHIFT);
    } else {
        ULONG64 page = ((v & 0xFFFull) == 0 && v >= EG_APERTURE_PAGES) ? (v >> PAGE_SHIFT) : v;
        if (p->Segment != EG_APERTURE_ID || g_Aperture == NULL || page >= EG_APERTURE_PAGES ||
            g_Aperture[page] == 0) {
            return FALSE;
        }
        *pa = (ULONG64)g_Aperture[page] << PAGE_SHIFT;
    }
    return *pa != 0 && *pa < 0x1000000000ull;      // 36 bits: bank 1 after EgHwAttach
}

static ULONG64 EgEncodePte(EG_ADAPTER *a, const DXGK_PTE *p, UINT level, BOOLEAN forceNc)
{
    ULONG64 pa;

    if (InterlockedIncrement(&a->PteLogged) <= 24) {
        EgLog("pte flags", p->Flags);
        EgLog("  pte address", p->PageAddress);
        EgLog("  pte level", level);
    }
    if (!p->Valid) {
        return 0;
    }
    if (!EgPtePhysical(p, &pa)) {
        if (InterlockedIncrement(&a->PteErrors) <= 16) {
            EgLog("pte NOT RESOLVED, flags", p->Flags);
            EgLog("  pte address", p->PageAddress);
        }
        return 0;
    }
    if (level != 0) {                       // level 0 = leaf
        return pa | EG_PTE_TABLE;
    }
    /* 0x054A: Separate MAIR0[0]=0x44 (NC) for uncached Segment 0 pages from MAIR0[1]=0xF4 (IOMMU_LLC). */
    {
        /* 0x055A (1.3): scanout allocations force NC (MAIR0[0]=0x44) to match DPU6 CB7's NC read. */
        ULONG64 attr = (forceNc || (p->Segment == 0u && !p->CacheCoherent)) ? 0ull : EG_PTE_ATTR_LLC;
        return pa | EG_PTE_PAGE | attr | EG_PTE_SH_OS | EG_PTE_AF | EG_PTE_NG | EG_PTE_AP_UNPRIV |
               (p->ReadOnly ? EG_PTE_AP_RO : 0) | (p->NoExecute ? EG_PTE_XN : 0);
    }
}

// ---- D1b: display (2026-11-20) ---------------------------------------------------------
// With the registry value Services\elishrgpu\Parameters\DisplayEnable = 1 the adapter reports
// one VidPN source and one target (the tablet panel, 1600x2560 portrait, 60 Hz) and shows the
// primary surface by COPYING it with the CPU into the boot framebuffer the firmware left
// scanning out (PA 0x9C000000, stride 6400, 32 bpp; DPU VIG0+VIG1).  No MDSS/DPU register is
// touched (D1a: reading CTL/INTF bugchecked 0x124).  VSync is a 60 Hz software tick.  Without
// the value (default) nothing here runs: 0 sources, render only, exactly as build 0x0300.
// The BasicDisplay adapter on GPU0 must be disabled for Windows to use this one (install job);
// the revert job clears DisplayEnable and re-enables GPU0.
// (g_DisplayEnable is defined above EgHwMapFb.)

// K1: Parameters\RefreshHz (REG_DWORD 60 or 120); anything else = 120 (the panel's real rate).
static ULONG EgReadRefreshHz(PUNICODE_STRING registry)
{
    WCHAR buf[300];
    UNICODE_STRING path;
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG value = 0;
    NTSTATUS st;

    if (registry == NULL || registry->Buffer == NULL ||
        registry->Length + 32u * sizeof(WCHAR) > sizeof(buf)) {
        return 120u;
    }
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    RtlCopyUnicodeString(&path, registry);
    if (!NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\Parameters")) ||
        path.Length + sizeof(WCHAR) > path.MaximumLength) {
        return 120u;
    }
    buf[path.Length / sizeof(WCHAR)] = L'\0';
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"RefreshHz";
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    st = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, buf, q, NULL, NULL);
    EgLog("disp: registry RefreshHz status", (ULONG)st);
    if (!NT_SUCCESS(st) || (value != 60u && value != 120u)) {
        value = 120u;
    }
    EgLog("disp: refresh Hz", value);
    return value;
}

static ULONG EgReadDisplayEnable(PUNICODE_STRING registry)
{
    WCHAR buf[300];
    UNICODE_STRING path;
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG value = 0;
    NTSTATUS st;

    if (registry == NULL || registry->Buffer == NULL ||
        registry->Length + 32u * sizeof(WCHAR) > sizeof(buf)) {
        return 0;
    }
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    RtlCopyUnicodeString(&path, registry);
    if (!NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\Parameters")) ||
        path.Length + sizeof(WCHAR) > path.MaximumLength) {
        return 0;
    }
    buf[path.Length / sizeof(WCHAR)] = L'\0';
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"DisplayEnable";
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    st = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, buf, q, NULL, NULL);
    EgLog("disp: registry DisplayEnable status", (ULONG)st);
    EgLog("disp: registry DisplayEnable value", NT_SUCCESS(st) ? value : 0);
    return NT_SUCCESS(st) ? value : 0;
}

static ULONG EgReadLogEnable(PUNICODE_STRING registry)
{
    WCHAR buf[300];
    UNICODE_STRING path;
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG value = 0;
    NTSTATUS st;

    if (registry == NULL || registry->Buffer == NULL ||
        registry->Length + 32u * sizeof(WCHAR) > sizeof(buf)) {
        return 0;
    }
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    RtlCopyUnicodeString(&path, registry);
    if (!NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\Parameters")) ||
        path.Length + sizeof(WCHAR) > path.MaximumLength) {
        return 0;
    }
    buf[path.Length / sizeof(WCHAR)] = L'\0';
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"LogEnable";
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    st = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, buf, q, NULL, NULL);
    return (NT_SUCCESS(st) && value != 0) ? 1u : 0u;
}

static ULONG EgReadParamDword(PUNICODE_STRING registry, const WCHAR *paramName, ULONG defaultVal)
{
    WCHAR buf[300];
    UNICODE_STRING path;
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG value = defaultVal;
    NTSTATUS st;

    if (registry == NULL || registry->Buffer == NULL || paramName == NULL ||
        registry->Length + 32u * sizeof(WCHAR) > sizeof(buf)) {
        return defaultVal;
    }
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    RtlCopyUnicodeString(&path, registry);
    if (!NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\Parameters")) ||
        path.Length + sizeof(WCHAR) > path.MaximumLength) {
        return defaultVal;
    }
    buf[path.Length / sizeof(WCHAR)] = L'\0';
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)paramName;
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    st = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, buf, q, NULL, NULL);
    return NT_SUCCESS(st) ? value : defaultVal;
}

static ULONG EgReadHwPreemptEnable(PUNICODE_STRING registry)
{
    return (EgReadParamDword(registry, L"HwPreemptEnable", 0u) != 0u) ? 1u : 0u;
}

// Software vsync: own notify buffer (the worker's Notify is for DMA completions); dxgkrnl
// serialises the routines, the display thread is the only writer of VsyncNotify.
static BOOLEAN EgSyncVsync(PVOID context)
{
    EG_ADAPTER *a = (EG_ADAPTER *)context;

    a->Dxgk.DxgkCbNotifyInterrupt(a->Dxgk.DeviceHandle, &a->VsyncNotify);
    a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    return TRUE;
}

static VOID EgLatchMpoPresentIds(EG_ADAPTER *a)
{
    ULONG k;
    for (k = 0; k < DPU6_MPO_MAX_PLANES; k++) {
        LONG64 pend = InterlockedCompareExchange64(&a->MpoPendingPresentIds[k], 0, 0);
        InterlockedExchange64(&a->MpoLatchedPresentIds[k], pend);
    }
}

static LONGLONG EgVsyncLatchedAddress(EG_ADAPTER *a)
{
    LONGLONG latched;
    BOOLEAN isPending;
    BOOLEAN hadArmed = FALSE;

    if (InterlockedCompareExchange(&a->PowerSuspended, 0, 0) != 0) {
        EgLatchMpoPresentIds(a);
        return a->PrimaryAddress;
    }
    if (InterlockedCompareExchange(&g_MdssDirectMode, 0, 0) == 0) {
        if (!EgFlipPending()) {
            EgLatchMpoPresentIds(a);
        }
        return a->PrimaryAddress;
    }

    isPending = (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0) ? TRUE : FALSE;

    /* 0x055H (Defense 2): ALWAYS evaluate already-armed hardware flip BEFORE checking
     * software-queued g_MdssDirectPending (6S Pro disp_flip_sync.h A740_SCAN_SLOT parity). */
    if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
        LONG aseq = InterlockedCompareExchange(&g_MdssDirectArmSeq, 0, 0);
        ULONG armMask = (ULONG)InterlockedCompareExchange(&g_MdssDirectArmedFlushMask, 0, 0);
        ULONG armFrame = (ULONG)InterlockedCompareExchange(&g_MdssDirectArmedFrame, 0, 0);
        hadArmed = TRUE;
        if (EgDpuIsFlipLatched(armMask, armFrame)) {
            if (aseq == 0 || InterlockedCompareExchange(&g_MdssDirectArmSeq, 0, aseq) == aseq) {
                LONG armedDwm = InterlockedCompareExchange(&g_MdssDirectArmedDwm, 0, 0);
                LONG armedDwmSeq = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
                UINT armedDwmRen = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
                g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
                EgPromoteArmedPresentIds(a);
                InterlockedExchange(&g_MdssDirectArmed, 0);
                InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
                EgMdssDirectClearSuperseded();
                if (isPending) {
                    InterlockedIncrement(&g_VsyncArmedPromotedWhilePending);
                }
                if (armedDwm != 0) {
                    EgDwmNotifyCompositorFlip(armedDwmSeq, armedDwmRen);
                }
                if (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) != 0) {
                    if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
                        KeSetEvent(&g_DfpWakeEvent, 0, FALSE);
                    } else if (KeInsertQueueDpc(&g_DfpWakeDpc, NULL, NULL)) {
                        InterlockedIncrement(&g_DfpWakeQueued);
                    }
                }
            }
        } else {
            if (InterlockedIncrement(&g_MdssDirectArmHoldTicks) > 16) {
                if (aseq == 0 || InterlockedCompareExchange(&g_MdssDirectArmSeq, 0, aseq) == aseq) {
                    InterlockedExchange(&g_MdssDirectArmed, 0);
                    InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
                    EgMdssDirectClearSuperseded();
                }
            }
        }
    } else {
        InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
    }

    if (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0) {
        if (InterlockedIncrement(&g_MdssDirectPendHoldTicks) > 24) {
            KIRQL dfpIrql;
            BOOLEAN dfpLocked = EgDfpLockSafe(&dfpIrql);
            EgDfpSeqBegin();
            (VOID)EgDfpNextJobId();
            InterlockedExchange(&g_DfpHasJob, 0);
            g_MdssDirectQueuedSlot = -1;
            InterlockedExchange(&g_MdssDirectPending, 0);
            EgDfpSeqEnd();
            EgDfpUnlockSafe(dfpLocked, dfpIrql);
            InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
        }
        return g_MdssDirectLatchedAddr;
    }
    InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);

    if (hadArmed) {
        return g_MdssDirectLatchedAddr;
    }
    latched = g_MdssDirectLatchedAddr;
    if (latched == 0) {
        if (!EgFlipPending()) {
            EgLatchMpoPresentIds(a);
        }
        return a->PrimaryAddress;
    }
    if (latched != a->PrimaryAddress) {
        if (InterlockedIncrement(&g_MdssDirectArmHoldTicks) > 16) {
            if (!EgFlipPending()) {
                g_MdssDirectLatchedAddr = a->PrimaryAddress;
                EgLatchMpoPresentIds(a);
                InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
                return a->PrimaryAddress;
            }
            InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
        }
    } else {
        if (!EgFlipPending()) {
            EgLatchMpoPresentIds(a);
        }
        InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
    }
    return latched;
}

static VOID EgVsync(EG_ADAPTER *a, LONGLONG address)
{
    BOOLEAN ret = FALSE;
    NTSTATUS st;

    RtlZeroMemory(&a->VsyncNotify, sizeof(a->VsyncNotify));
    if (InterlockedCompareExchange(&a->VsyncMpoMode, 0, 0) != 0 ||
        InterlockedCompareExchange(&a->MpoActive, 0, 0) != 0) {
        ULONG cnt = a->MpoPlaneCount;
        ULONG k;
        if (cnt == 0u || cnt > DPU6_MPO_MAX_PLANES) {
            cnt = 1u;
        }
        for (k = 0; k < cnt; k++) {
            a->VsyncMpoInfo[k].LayerIndex = a->MpoLayerIndices[k];
            a->VsyncMpoInfo[k].PresentId = (ULONGLONG)InterlockedCompareExchange64(&a->MpoLatchedPresentIds[k], 0, 0);
            a->VsyncMpoInfo[k].Flags.Value = 0u;
        }
        a->VsyncNotify.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = 0;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1u;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = cnt;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = a->VsyncMpoInfo;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency = 19200000ULL;
        a->VsyncNotify.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    } else {
        a->VsyncNotify.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        a->VsyncNotify.CrtcVsync.VidPnTargetId = 0;
        a->VsyncNotify.CrtcVsync.PhysicalAddress.QuadPart = address;
    }
    st = a->Dxgk.DxgkCbSynchronizeExecution(a->Dxgk.DeviceHandle, EgSyncVsync, a, 0, &ret);
    if (!NT_SUCCESS(st)) {
        KIRQL irql;
        KeAcquireSpinLock(&g_SyncFallbackLock, &irql);
        (VOID)EgSyncVsync(a);
        KeReleaseSpinLock(&g_SyncFallbackLock, irql);
    }
    if (InterlockedIncrement(&a->Vsyncs) <= 4) {
        EgLog("disp: vsync notified, sync status", (ULONG)st);
    }
}

static VOID EgVsyncDp(EG_ADAPTER *a, LONGLONG address)
{
    BOOLEAN ret = FALSE;
    NTSTATUS st;

    RtlZeroMemory(&a->VsyncNotify, sizeof(a->VsyncNotify));
    a->VsyncNotify.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    a->VsyncNotify.CrtcVsync.VidPnTargetId = 1;
    a->VsyncNotify.CrtcVsync.PhysicalAddress.QuadPart = address;
    st = a->Dxgk.DxgkCbSynchronizeExecution(a->Dxgk.DeviceHandle, EgSyncVsync, a, 0, &ret);
    if (!NT_SUCCESS(st)) {
        KIRQL irql;
        KeAcquireSpinLock(&g_SyncFallbackLock, &irql);
        (VOID)EgSyncVsync(a);
        KeReleaseSpinLock(&g_SyncFallbackLock, irql);
    }
    InterlockedIncrement(&a->DpVsyncs);
}

// Read the primary snapshot consistently (seqlock).
static BOOLEAN EgPrimarySnapshot(EG_ADAPTER *a, UINT *seg, LONGLONG *addr, ULONG *pitch,
                                 ULONG *width, ULONG *height, ULONG64 *size, LONG *seq)
{
    ULONG tries;

    for (tries = 0; tries < 64; tries++) {
        LONG s1 = a->PrimarySeq;
        KeMemoryBarrier();
        if ((s1 & 1) == 0) {
            *seg = a->PrimarySegment;
            *addr = a->PrimaryAddress;
            *pitch = a->PrimaryPitch;
            *width = a->PrimaryWidth;
            *height = a->PrimaryHeight;
            *size = a->PrimarySize;
            KeMemoryBarrier();
            if (a->PrimarySeq == s1) {
                *seq = s1;
                return TRUE;
            }
        }
        YieldProcessor();
    }
    return FALSE;
}

// R1 (2026-12-06, landscape): the panel is native portrait (EG_FB_W x EG_FB_H) and the DPU cannot
// rotate by 90 degrees, so a rotated VidPN path is rotated by the CPU on its way into the framebuffer.
// Values are the path's D3DKMDT_VPPR_* (clockwise, like DISPLAYCONFIG_ROTATION); 90 / 270 have a
// landscape desktop (EG_FB_H x EG_FB_W).
static __forceinline ULONG EgRot(const EG_ADAPTER *a)
{
    LONG r = a->DispRotation;
    return (r == D3DKMDT_VPPR_ROTATE90 || r == D3DKMDT_VPPR_ROTATE180 || r == D3DKMDT_VPPR_ROTATE270)
               ? (ULONG)r : (ULONG)D3DKMDT_VPPR_IDENTITY;
}

static __forceinline BOOLEAN EgRotSwaps(ULONG r)
{
    return r == D3DKMDT_VPPR_ROTATE90 || r == D3DKMDT_VPPR_ROTATE270;
}

// Rotation to apply to a frame of `width` pixels: a portrait-wide frame while a 90 / 270 path is
// committed is already in panel orientation (pre-rotated by DWM, or a frame from before the switch).
static __forceinline ULONG EgRotFor(const EG_ADAPTER *a, ULONG width)
{
    ULONG r = EgRot(a);
    return (EgRotSwaps(r) && width == EG_FB_W) ? (ULONG)D3DKMDT_VPPR_IDENTITY : r;
}

/* 0x0552: Pixel mapper shared by L1-tiled rotation and non-native viewport scaling
 * (6S Pro a740_rot_map_pixel parity: RGBA R/B swap + RGB256x3x16 Gamma LUT). */
static __forceinline ULONG EgMapPixel(ULONG px, BOOLEAN rgba, BOOLEAN lutActive)
{
    if (rgba) {
        if (!lutActive) {
            return (px & 0xFF00FF00u) | ((px & 0x00FF0000u) >> 16) | ((px & 0x000000FFu) << 16);
        }
        return (px & 0xFF000000u) |
               ((ULONG)g_LutR[px & 0xFFu] << 16) |
               ((ULONG)g_LutG[(px >> 8) & 0xFFu] << 8) |
               (ULONG)g_LutB[(px >> 16) & 0xFFu];
    }
    if (!lutActive) {
        return px;
    }
    return (px & 0xFF000000u) |
           ((ULONG)g_LutR[(px >> 16) & 0xFFu] << 16) |
           ((ULONG)g_LutG[(px >> 8) & 0xFFu] << 8) |
           (ULONG)g_LutB[px & 0xFFu];
}

// 0x0552: Cache-blocked 16x16 tiled rotator (6S Pro disp_rotate.h parity).
// Writes sequential 64-byte cacheline-aligned bursts to WC framebuffer and supports
// both RGBA R/B swap and active RGB256x3x16 GammaRamp LUT without extra heap locks.
static VOID EgRotCopy(EG_ADAPTER *a, ULONG rot, const UCHAR *s0, SIZE_T pitch,
                      ULONG dx, ULONG dy, ULONG w, ULONG h, BOOLEAN rgba)
{
    const ULONG ws = EgRotSwaps(rot) ? EG_FB_H : EG_FB_W;
    const ULONG hs = EgRotSwaps(rot) ? EG_FB_W : EG_FB_H;
    const BOOLEAN lutActive = (InterlockedCompareExchange(&g_LutActive, 0, 0) != 0);
    const BOOLEAN needXform = (rgba || lutActive);
    ULONG dx0, dy0, dw, dh, ty, tx;

    if (a->Fb == NULL || dx >= ws || dy >= hs || w == 0 || h == 0) {
        return;
    }
    if (w > ws - dx) {
        w = ws - dx;
    }
    if (h > hs - dy) {
        h = hs - dy;
    }
    switch (rot) {
    case D3DKMDT_VPPR_ROTATE90:  dx0 = hs - dy - h; dy0 = dx;          dw = h; dh = w; break;
    case D3DKMDT_VPPR_ROTATE180: dx0 = ws - dx - w; dy0 = hs - dy - h; dw = w; dh = h; break;
    case D3DKMDT_VPPR_ROTATE270: dx0 = dy;          dy0 = ws - dx - w; dw = h; dh = w; break;
    default:                     dx0 = dx;          dy0 = dy;          dw = w; dh = h; break;
    }
    if (rot == D3DKMDT_VPPR_IDENTITY) {
        ULONG py, px;
        for (py = 0u; py < dh && a->SystemDisplay == 0; py++) {
            ULONG *d = (ULONG *)((PUCHAR)a->Fb + (SIZE_T)(dy0 + py) * EG_FB_PITCH) + dx0;
            const ULONG *s = (const ULONG *)(s0 + (SIZE_T)py * pitch);
            if (!needXform) {
                RtlCopyMemory(d, s, (SIZE_T)dw * 4u);
            } else {
                for (px = 0u; px < dw; px++) {
                    d[px] = EgMapPixel(s[px], rgba, lutActive);
                }
            }
        }
        return;
    }
    for (ty = 0u; ty < dh && a->SystemDisplay == 0; ty += 16u) {
        ULONG th = (dh - ty < 16u) ? (dh - ty) : 16u;
        for (tx = 0u; tx < dw; tx += 16u) {
            ULONG tw = (dw - tx < 16u) ? (dw - tx) : 16u;
            ULONG tile[16][16];
            ULONG r, c;
            for (c = 0u; c < tw; c++) {
                ULONG ox = tx + c;
                for (r = 0u; r < th; r++) {
                    ULONG oy = ty + r;
                    ULONG sx, sy, px;
                    if (rot == D3DKMDT_VPPR_ROTATE90) {
                        sx = oy;
                        sy = (h - 1u) - ox;
                    } else if (rot == D3DKMDT_VPPR_ROTATE270) {
                        sx = (w - 1u) - oy;
                        sy = ox;
                    } else {
                        sx = (w - 1u) - ox;
                        sy = (h - 1u) - oy;
                    }
                    px = *(const ULONG UNALIGNED *)(s0 + (SIZE_T)sy * pitch + (SIZE_T)sx * 4u);
                    tile[r][c] = needXform ? EgMapPixel(px, rgba, lutActive) : px;
                }
            }
            for (r = 0u; r < th; r++) {
                ULONG *d = (ULONG *)((PUCHAR)a->Fb + (SIZE_T)(dy0 + ty + r) * EG_FB_PITCH) + (dx0 + tx);
                RtlCopyMemory(d, tile[r], (SIZE_T)tw * 4u);
            }
        }
    }
}

// D1b-3a: copy a rectangle of a 32 bpp surface that lives in the aperture segment (offset
// `addr`, row pitch `pitch`, `size` bytes, 0 = unknown) into the framebuffer at (dx, dy).
// Only the pages of the rows touched are mapped (write-combined, from the aperture map kept by
// MAP_APERTURE_SEGMENT).  PASSIVE..DISPATCH.
static BOOLEAN EgApertureToFb(EG_ADAPTER *a, LONGLONG addr, ULONG pitch, ULONG64 size,
                              ULONG sx, ULONG sy, ULONG dx, ULONG dy, ULONG w, ULONG h, BOOLEAN cached)
{
    ULONG64 start, end;
    ULONG first, last, pages, i, rowBytes;
    PMDL mdl;
    PPFN_NUMBER pfn;
    PUCHAR va;

    if (a->Fb == NULL || g_Aperture == NULL || addr < 0 || (addr & (PAGE_SIZE - 1)) != 0 || w == 0 || h == 0) {
        return FALSE;
    }
    const ULONG rot = EgRot(a);             // R1: desktop coordinates are rotated
    const ULONG ws = EgRotSwaps(rot) ? EG_FB_H : EG_FB_W;
    const ULONG hs = EgRotSwaps(rot) ? EG_FB_W : EG_FB_H;

    if (pitch == 0) {
        pitch = EG_FB_PITCH;
    }
    if (dx >= ws || dy >= hs) {
        return FALSE;
    }
    if (w > ws - dx) {
        w = ws - dx;
    }
    if (h > hs - dy) {
        h = hs - dy;
    }
    rowBytes = w * 4u;
    if ((ULONG64)sx * 4u + rowBytes > pitch) {
        return FALSE;
    }
    start = (ULONG64)sy * pitch + (ULONG64)sx * 4u;
    end = (ULONG64)(sy + h - 1) * pitch + (ULONG64)sx * 4u + rowBytes;
    if (size != 0 && end > size) {
        return FALSE;
    }
    first = (ULONG)(((ULONG64)addr + start) >> PAGE_SHIFT);
    last = (ULONG)(((ULONG64)addr + end - 1) >> PAGE_SHIFT);
    pages = last - first + 1;
    if ((ULONG64)last >= EG_APERTURE_PAGES) {
        return FALSE;
    }
    mdl = IoAllocateMdl((PVOID)(ULONG_PTR)0x10000000ull, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        return FALSE;
    }
    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) {
        ULONG f = g_Aperture[first + i];
        if (f == 0) {
            IoFreeMdl(mdl);
            if (InterlockedIncrement(&a->CopyFails) <= 8) {
                EgLog("disp: copy skipped, page not mapped", first + i);
            }
            return FALSE;
        }
        pfn[i] = f;
    }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    // D1b-5c: GDI surfaces are Cached allocations - map them the same way (no mismatched alias)
    va = (PUCHAR)MmMapLockedPagesSpecifyCache(mdl, KernelMode, cached ? MmCached : MmWriteCombined, NULL, FALSE,
                                              NormalPagePriority | MdlMappingNoExecute);
    if (va == NULL) {
        mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
        IoFreeMdl(mdl);
        return FALSE;
    }
    // va maps page `first`; the source byte at aperture offset X is va[X - first * PAGE_SIZE].
    {
        ULONG64 base = (ULONG64)addr + start - ((ULONG64)first << PAGE_SHIFT);
        if (rot != D3DKMDT_VPPR_IDENTITY) {
            EgRotCopy(a, rot, va + base, pitch, dx, dy, w, h, FALSE);
        } else {
            DbyBltRectCopy(
                (PUCHAR)a->Fb + (SIZE_T)dy * EG_FB_PITCH + (SIZE_T)dx * 4u,
                EG_FB_PITCH,
                va + base,
                pitch,
                w,
                h,
                FALSE,
                FALSE,
                &a->SystemDisplay);
        }
    }
    MmUnmapLockedPages(va, mdl);
    // The pages were never probed/locked by us (dxgkrnl owns them): drop the flag we set so
    // IoFreeMdl does not see a locked MDL.
    mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
    IoFreeMdl(mdl);
    return TRUE;
}

// Copy the current primary (aperture segment allocation) into the framebuffer.  The pages
// come from the aperture map kept by MAP_APERTURE_SEGMENT; they are mapped write-combined
// like dxgkrnl's own CPU mappings of these (non-Cached) allocations.
// 0x054D: Aspect-preserving / stretch / centered viewport helper (ported from 6S Pro disp_rotate.h).
typedef struct _EG_VIEWPORT {
    ULONG X, Y, W, H;
} EG_VIEWPORT;

static EG_VIEWPORT EgComputeViewport(ULONG sw, ULONG sh, ULONG pw, ULONG ph, LONG scaling)
{
    EG_VIEWPORT v;
    v.X = 0u; v.Y = 0u; v.W = pw; v.H = ph;
    if (sw == 0u || sh == 0u || pw == 0u || ph == 0u) {
        v.W = 0u; v.H = 0u;
        return v;
    }
    if (scaling == (LONG)D3DKMDT_VPPS_STRETCHED) {
        return v;
    }
    if (scaling == (LONG)D3DKMDT_VPPS_CENTERED && sw <= pw && sh <= ph) {
        v.W = sw;
        v.H = sh;
        v.X = ((pw - v.W) / 2u) & ~1u;
        v.Y = ((ph - v.H) / 2u) & ~1u;
        return v;
    }
    {
        ULONG64 w = (ULONG64)sw * (ULONG64)ph;
        ULONG64 h = (ULONG64)sh * (ULONG64)pw;
        if (w > h) {
            ULONG64 fit = ((h + (ULONG64)sw) / (ULONG64)sw) & ~1ULL;
            if (fit < (ULONG64)ph) {
                v.H = (fit != 0ULL) ? (ULONG)fit : ((ph >= 2u) ? 2u : 1u);
            }
        } else if (h > w) {
            ULONG64 fit = ((w + (ULONG64)sh) / (ULONG64)sh) & ~1ULL;
            if (fit < (ULONG64)pw) {
                v.W = (fit != 0ULL) ? (ULONG)fit : ((pw >= 2u) ? 2u : 1u);
            }
        }
    }
    v.X = ((pw - v.W) / 2u) & ~1u;
    v.Y = ((ph - v.H) / 2u) & ~1u;
    return v;
}

static BOOLEAN EgIsDfpsFreezeActive(VOID)
{
    if (InterlockedCompareExchange(&g_DfpsFreeze, 0, 0) == 0) {
        return FALSE;
    }
    if (KeQueryPerformanceCounter(NULL).QuadPart >= InterlockedCompareExchange64(&g_DfpsFreezeUntilQpc, 0, 0)) {
        InterlockedExchange(&g_DfpsFreeze, 0);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN EgSampleIsAllBlack(const UCHAR *va, ULONG pitch, ULONG width, ULONG rows)
{
    ULONG r, c;
    if (va == NULL || width < 4u || rows < 4u) {
        return FALSE;
    }
    for (r = 1u; r <= 4u; r++) {
        ULONG y = (rows * r) / 5u;
        const ULONG *rowPtr = (const ULONG *)(va + (SIZE_T)y * pitch);
        for (c = 1u; c <= 4u; c++) {
            ULONG x = (width * c) / 5u;
            if ((rowPtr[x] & 0x00FFFFFFu) != 0u) {
                return FALSE;
            }
        }
    }
    return TRUE;
}

static BOOLEAN EgDisplayCopy(EG_ADAPTER *a, LONG *seqOut)
{
    UINT seg;
    LONGLONG addr;
    ULONG pitch, width, height, rows, rowBytes, pages, first, i;
    ULONG64 size, need;
    LONG seq;
    PMDL mdl;
    PPFN_NUMBER pfn;
    PUCHAR va;

    if (a->Fb == NULL || a->Visible == 0 || a->SystemDisplay != 0 ||
        !EgPrimarySnapshot(a, &seg, &addr, &pitch, &width, &height, &size, &seq)) {
        return FALSE;
    }
    *seqOut = seq;
    // D1b-4a: an elishumd primary - the frame already came through the escape; its own pages are
    // empty and must never overwrite the framebuffer.
    if (a->PrimaryNoCopy) {
        return TRUE;
    }
    // 0x0555: Never let legacy EgDisplayCopy overwrite hardware-managed multi-plane MPO3 or
    // active/pending zero-copy DirectFlip scanout!
    if (g_Dpu6Mpo.MultiPlaneEngaged ||
        InterlockedCompareExchange(&g_MdssDirectMode, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0) {
        return TRUE;
    }
    if (seg != EG_APERTURE_ID || addr < 0 || (addr & (PAGE_SIZE - 1)) != 0 || g_Aperture == NULL) {
        if (InterlockedIncrement(&a->CopyFails) <= 8) {
            EgLog("disp: copy skipped, primary segment", seg);
            EgLog("disp:   primary address", (ULONG64)addr);
        }
        return FALSE;
    }
    if (pitch == 0) {
        pitch = EG_FB_PITCH;
    }
    const ULONG rot = EgRotFor(a, width);   // R1
    const ULONG ws = EgRotSwaps(rot) ? EG_FB_H : EG_FB_W;
    const ULONG hs = EgRotSwaps(rot) ? EG_FB_W : EG_FB_H;
    rowBytes = (width != 0 && width < ws) ? width * 4u : ws * 4u;
    if (rowBytes > pitch) {
        rowBytes = pitch & ~3u;
    }
    rows = (height != 0 && height < hs) ? height : hs;
    need = (ULONG64)pitch * (rows - 1) + rowBytes;
    if (size != 0 && need > size) {
        rows = (ULONG)(size / pitch);
        if (rows == 0) {
            return FALSE;
        }
        need = (ULONG64)pitch * (rows - 1) + rowBytes;
    }
    first = (ULONG)(addr >> PAGE_SHIFT);
    pages = (ULONG)((need + PAGE_SIZE - 1) >> PAGE_SHIFT);
    if ((ULONG64)first + pages > EG_APERTURE_PAGES) {
        return FALSE;
    }
    // Stage 3B: zero-copy direct MDP scanout via apps_smmu Stage-1 when unrotated full-screen
    if (!EgIsDfpsFreezeActive() &&
        InterlockedCompareExchange(&a->DpCloneMode, 0, 0) == 0 &&
        InterlockedCompareExchange(&a->PrimarySwapRb, 0, 0) == 0 &&
        InterlockedCompareExchange(&g_LutActive, 0, 0) == 0 &&
        g_MdssSmmuStage1 != 0 && rot == D3DKMDT_VPPR_IDENTITY &&
        pitch == EG_FB_PITCH && rows == EG_FB_H && rowBytes == EG_FB_PITCH &&
        EgMdssDirectScanout(first, pages)) {
        return TRUE;
    }
    mdl = IoAllocateMdl((PVOID)(ULONG_PTR)0x10000000ull, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        return FALSE;
    }
    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) {
        ULONG f = g_Aperture[first + i];
        if (f == 0) {
            IoFreeMdl(mdl);
            if (InterlockedIncrement(&a->CopyFails) <= 8) {
                EgLog("disp: copy skipped, primary page not mapped", first + i);
            }
            return FALSE;
        }
        pfn[i] = f;
    }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    va = (PUCHAR)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmWriteCombined, NULL, FALSE,
                                              NormalPagePriority | MdlMappingNoExecute);
    if (va == NULL) {
        mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
        IoFreeMdl(mdl);
        return FALSE;
    }
    if (EgIsDfpsFreezeActive()) {
        if (EgSampleIsAllBlack(va, pitch, rowBytes / 4u, rows)) {
            InterlockedIncrement(&g_DfpsBlackHeld);
            MmUnmapLockedPages(va, mdl);
            mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
            IoFreeMdl(mdl);
            return TRUE;
        }
        InterlockedExchange(&g_DfpsFreeze, 0);
        EgLog("disp: dfps freeze released, black frames held", (ULONG)g_DfpsBlackHeld);
    }
    EgFbFront0();                           // D1b-6b
    {
        BOOLEAN swapRb = (InterlockedCompareExchange(&a->PrimarySwapRb, 0, 0) != 0);
        BOOLEAN lutActive = (InterlockedCompareExchange(&g_LutActive, 0, 0) != 0);
        if (rot != D3DKMDT_VPPR_IDENTITY) {
            EgRotCopy(a, rot, va, pitch, 0, 0, rowBytes / 4u, rows, swapRb);
        } else if (width != 0u && height != 0u && (width != EG_FB_W || height != EG_FB_H)) {
            /* 0x054D/0x0552: Non-native resolution software scaling/centering fallback onto 1600x2560 panel
             * with RGBA swap + GammaRamp LUT (letterbox/pillarbox bars bypass LUT and stay pure black). */
            ULONG srcW = rowBytes / 4u;
            ULONG srcH = rows;
            EG_VIEWPORT vp = EgComputeViewport(srcW, srcH, EG_FB_W, EG_FB_H,
                                               InterlockedCompareExchange(&g_ActiveScaling, 0, 0));
            ULONG dy, dx;
            for (dy = 0u; dy < EG_FB_H && a->SystemDisplay == 0; dy++) {
                ULONG *dstRow = (ULONG *)((PUCHAR)a->Fb + (SIZE_T)dy * EG_FB_PITCH);
                if (dy < vp.Y || dy >= vp.Y + vp.H || vp.W == 0u || vp.H == 0u) {
                    RtlZeroMemory(dstRow, EG_FB_PITCH);
                } else {
                    ULONG sy = (ULONG)(((ULONG64)(dy - vp.Y) * (ULONG64)srcH) / (ULONG64)vp.H);
                    const ULONG *srcRow = (const ULONG *)(va + (SIZE_T)sy * pitch);
                    if (vp.X > 0u) {
                        RtlZeroMemory(dstRow, (SIZE_T)vp.X * 4u);
                    }
                    if (vp.W == srcW && !swapRb && !lutActive) {
                        RtlCopyMemory(dstRow + vp.X, srcRow, (SIZE_T)vp.W * 4u);
                    } else {
                        for (dx = 0u; dx < vp.W; dx++) {
                            ULONG sx = (ULONG)(((ULONG64)dx * (ULONG64)srcW) / (ULONG64)vp.W);
                            dstRow[vp.X + dx] = EgMapPixel(srcRow[sx], swapRb, lutActive);
                        }
                    }
                    if (vp.X + vp.W < EG_FB_W) {
                        RtlZeroMemory(dstRow + vp.X + vp.W, (SIZE_T)(EG_FB_W - (vp.X + vp.W)) * 4u);
                    }
                }
            }
        } else if (lutActive) {
            /* 0x0550/0x0551: Apply RGB256x3x16 GammaRamp LUT (with optional RGBA R/B swap). */
            EgCopyWithGammaLut(a->Fb, EG_FB_PITCH, va, pitch, rowBytes / 4u, rows, swapRb, &a->SystemDisplay);
        } else {
            /* 0x054E/0x0551: 4-thread parallel ARM64 NEON 64-byte burst copy (with optional RGBA swap). */
            DbyBltRectCopy(
                (PUCHAR)a->Fb,
                EG_FB_PITCH,
                va,
                pitch,
                rowBytes / 4u,
                rows,
                swapRb,
                FALSE,
                &a->SystemDisplay);
        }
        /* 0x0551: Dual-display Clone Mode (Source 0 -> Target 0 + Target 1 USB-C DP) */
        if (g_DpEnable != 0u && a->DpCommitted != 0 &&
            InterlockedCompareExchange(&a->DpCloneMode, 0, 0) != 0 && DbyDpIsStreamActive()) {
            DbyDpPresentCpuScaled(va, pitch, rowBytes / 4u, rows, swapRb);
        }
    }
    MmUnmapLockedPages(va, mdl);
    // The pages were never probed/locked by us (dxgkrnl owns them): drop the flag we set so
    // IoFreeMdl does not see a locked MDL.
    mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
    IoFreeMdl(mdl);
    if (InterlockedIncrement(&a->Copies) <= 4) {
        EgLog("disp: primary copied, aperture offset", (ULONG64)addr);
        EgLog("disp:   pitch", pitch);
        EgLog("disp:   rows", rows);
    }
    return TRUE;
}

// K1: wakes the display thread at the next software vsync (DISPATCH_LEVEL).
_Function_class_(EXT_CALLBACK)
static VOID EgDisplayTimerCallback(PEX_TIMER timer, PVOID context)
{
    UNREFERENCED_PARAMETER(timer);
    KeSetEvent(&((EG_ADAPTER *)context)->DisplayWake, 0, FALSE);
}

// Copies the primary after every flip (and every 0.5 s, for CPU writes into the primary) and
// raises VSync phase-locked to MDSS INTF_1 hardware VBlank (auto-detecting the real panel
// refresh rate, e.g. 60 Hz or 120 Hz, and falling back to software timer only if INTF_1 stalls).
static VOID EgDisplayThread(PVOID context)
{
    EG_ADAPTER *a = (EG_ADAPTER *)context;
    LARGE_INTEGER qpcFreq, qpcStart;
    ULONG64 lastCopy = 0, nextVsync = 0, lastLog = 0, lastVsyncTime = 0, prevFrameStart = 0;
    const ULONG64 nomFrame = 10000000ull / EG_FB_HZ;   // 100 ns units
    ULONG64 hwFrame = 0;                               // auto-measured from real INTF_1 edges
    BOOLEAN hwLocked, haveLastFrame = FALSE, wasSuspended = FALSE;
    ULONG lastVsyncFrame = 0, prevCalFrame = 0;
    ULONG hwLocks = 0, hwFallbacks = 0;

    qpcStart = KeQueryPerformanceCounter(&qpcFreq);
    if (qpcFreq.QuadPart <= 0) {
        qpcFreq.QuadPart = 19200000LL;
    }
    EgLog("disp: thread start", 1);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    a->DisplayTimer = ExAllocateTimer(EgDisplayTimerCallback, a, EX_TIMER_HIGH_RESOLUTION);
    hwLocked = EgIntf1Init();
    if (hwLocked && g_Intf1Vtotal >= 4000u) {
        hwFrame = 166667ull;                           // 60 Hz initial seed when VFP is long
    } else {
        hwFrame = nomFrame;
    }
    EgLog("disp: vsync Hz / high resolution timer", ((ULONG64)EG_FB_HZ << 32) | (a->DisplayTimer != NULL));
    EgLog("disp: hw vsync intf1 ready / vtotal", ((ULONG64)hwLocked << 32) | g_Intf1Vtotal);
    EgLogFlushNow();
    while (a->DisplayStop == 0) {
        LARGE_INTEGER wait;
        ULONG64 now;
        LONG seq = a->PrimarySeq;
        BOOLEAN suspended = (InterlockedCompareExchange(&a->PowerSuspended, 0, 0) != 0);

        if (a->DisplayTimer != NULL) {
            LONGLONG due;
            if (suspended) {
                // 0x053F: Avoid 100 us busy-spin and INTF_1 MMIO reads during D3 / S0ix.
                due = (a->VsyncOn != 0) ? (LONGLONG)hwFrame : 500000LL;
            } else if (hwLocked && a->SystemDisplay == 0) {
                ULONG curF, curLn, remLines;
                ULONG64 rem100ns;
                EgIntf1ReadPos(&curF, &curLn);
                if (haveLastFrame && curF != lastVsyncFrame) {
                    // Hardware VBlank edge already crossed (e.g. after a long copy): wake quickly
                    due = 1000;
                } else {
                    remLines = (curLn < g_Intf1Vtotal) ? (g_Intf1Vtotal - curLn) : 1u;
                    rem100ns = (hwFrame * (ULONG64)remLines) / (ULONG64)g_Intf1Vtotal;
                    // +100 us margin so timer wakes cleanly right after FRAME_COUNT increments
                    due = (LONGLONG)(rem100ns + 1000ull);
                }
                if (due < 1000) {
                    due = 1000;
                } else if (due > (LONGLONG)(hwFrame + 20000ull)) {
                    due = (LONGLONG)(hwFrame + 20000ull);
                }
            } else {
                ULONG64 t0 = EgQpcTo100ns(
                    (ULONG64)(KeQueryPerformanceCounter(NULL).QuadPart - qpcStart.QuadPart),
                    (ULONG64)qpcFreq.QuadPart);
                due = (nextVsync > t0) ? (LONGLONG)(nextVsync - t0) : 1000;
                if (due < 1000) {
                    due = 1000;                            // >= 0.1 ms
                }
            }
            {
                EXT_SET_PARAMETERS dtp;
                ExInitializeSetTimerParameters(&dtp);
                dtp.NoWakeTolerance = 0;
                ExSetTimer(a->DisplayTimer, -due, 0, &dtp);
            }
            wait.QuadPart = -(LONGLONG)(suspended ? 1000000LL : (LONGLONG)(hwFrame * 2u));
        } else {
            wait.QuadPart = -(LONGLONG)(nomFrame / 4u);    // old ~2-4 ms ticks
        }
        KeWaitForSingleObject(&a->DisplayWake, Executive, KernelMode, FALSE, &wait);
        if (a->DisplayStop != 0) {
            break;
        }
        now = EgQpcTo100ns(
            (ULONG64)(KeQueryPerformanceCounter(NULL).QuadPart - qpcStart.QuadPart),
            (ULONG64)qpcFreq.QuadPart);
        suspended = (InterlockedCompareExchange(&a->PowerSuspended, 0, 0) != 0);
        if (suspended) {
            wasSuspended = TRUE;
            /* 0x0547 (D-H7): Pause software VSync ticks during D3 sleep to allow S0ix. */
            if (now >= nextVsync) {
                nextVsync = now + hwFrame * 4u;
            }
            continue;
        }
        if (wasSuspended) {
            wasSuspended = FALSE;
            haveLastFrame = FALSE;
            prevFrameStart = 0;
            lastVsyncTime = now;
            nextVsync = now + hwFrame;
            lastCopy = 0;
        }
        if (seq != InterlockedCompareExchange(&a->CopiedSeq, 0, 0) || now - lastCopy >= 5000000ull) {
            LONG copied = seq;
            lastCopy = now;
            /* 0x0547 (D-M6): Only advance CopiedSeq when EgDisplayCopy actually succeeded. */
            if (EgDisplayCopy(a, &copied)) {
                InterlockedExchange(&a->CopiedSeq, copied);
            }
        }
        if (hwLocked && a->SystemDisplay == 0) {
            ULONG curF, curLn;
            EgIntf1ReadPos(&curF, &curLn);
            if (!haveLastFrame || curF != lastVsyncFrame) {
                if (curLn < g_Intf1Vtotal) {
                    ULONG64 frameStart = now - (hwFrame * (ULONG64)curLn) / (ULONG64)g_Intf1Vtotal;
                    if (haveLastFrame && curF == prevCalFrame + 1u &&
                        prevFrameStart != 0 && frameStart > prevFrameStart) {
                        ULONG64 meas = frameStart - prevFrameStart;
                        // Accept any realistic panel frame period (50 Hz..144 Hz: 6.9 ms..20 ms)
                        if (meas >= 69000ull && meas <= 200000ull) {
                            hwFrame = (hwFrame * 3ull + meas) / 4ull;
                        }
                    }
                    prevFrameStart = frameStart;
                }
                prevCalFrame = curF;
                lastVsyncFrame = curF;
                haveLastFrame = TRUE;
                lastVsyncTime = now;
                nextVsync = now + hwFrame;
                hwLocks++;
                if (a->VsyncOn != 0 && a->Committed != 0 && a->SystemDisplay == 0) {
                    EgVsync(a, EgVsyncLatchedAddress(a));
                }
            } else if (now >= lastVsyncTime + hwFrame + (hwFrame / 2ull)) {
                // Safety fallback if INTF_1 counter pauses (e.g., screen off / blanked)
                lastVsyncTime = now;
                nextVsync = now + hwFrame;
                hwFallbacks++;
                if (a->VsyncOn != 0 && a->Committed != 0 && a->SystemDisplay == 0) {
                    EgVsync(a, EgVsyncLatchedAddress(a));
                }
            }
        } else if (now >= nextVsync) {
            nextVsync = (now - nextVsync > nomFrame * 4u) ? now + nomFrame : nextVsync + nomFrame;
            if (a->VsyncOn != 0 && a->Committed != 0 && a->SystemDisplay == 0) {
                EgVsync(a, EgVsyncLatchedAddress(a));
            }
        }
        /* 0x054F/0x0551: Independent Source 1 / Target 1 (USB-C DP) frame copy (Extended) & VSync delivery */
        if (g_DpEnable != 0u && a->DpCommitted != 0 && a->SystemDisplay == 0) {
            if (InterlockedCompareExchange(&a->DpCloneMode, 0, 0) == 0) {
                LONG dpSeq = a->DpPrimarySeq;
                if (dpSeq != InterlockedCompareExchange(&a->DpCopiedSeq, 0, 0)) {
                    LONG dpCopied = dpSeq;
                    if (EgDpDisplayCopy(a, &dpCopied)) {
                        InterlockedExchange(&a->DpCopiedSeq, dpCopied);
                    }
                }
            }
            if (a->DpVsyncOn != 0) {
                static ULONG64 s_LastDpVsync = 0;
                DBY_DP_TIMING dpt;
                ULONG64 dpPeriod;
                DbyDpGetPreferredMode(&dpt);
                dpPeriod = (dpt.RefreshHz >= 24u && dpt.RefreshHz <= 144u)
                    ? (10000000ull / (ULONG64)dpt.RefreshHz) : 166667ull;
                if (s_LastDpVsync == 0 || now >= s_LastDpVsync + dpPeriod) {
                    s_LastDpVsync = now;
                    EgVsyncDp(a, a->DpPrimaryAddress);
                }
            }
        }
        if (now - lastLog >= 100000000ull) {           // every 10 s
            lastLog = now;
            EgLog("disp: copies", (ULONG)a->Copies);
            EgLog("disp:   copy fails", (ULONG)a->CopyFails);
            EgLog("disp:   vsyncs", (ULONG)a->Vsyncs);
            EgLog("disp:   hwvsync locks / period100ns", ((ULONG64)hwLocks << 32) | (ULONG)hwFrame);
            if (hwFallbacks != 0) {
                EgLog("disp:   hwvsync fallbacks", hwFallbacks);
            }
            EgLog("disp:   flips (primary seq / 2)", (ULONG)a->PrimarySeq / 2u);
            EgLog("disp:   flips (calls) / umd primary shown", ((ULONG64)(ULONG)a->Flips << 32) | (ULONG)a->PrimaryNoCopy);
        }
    }
    if (a->DisplayTimer != NULL) {
        ExDeleteTimer(a->DisplayTimer, TRUE, TRUE, NULL);
        a->DisplayTimer = NULL;
    }
    EgLog("disp: thread exit", 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS EgApplyGammaRamp(EG_ADAPTER *a, const D3DKMDT_GAMMA_RAMP *ramp, BOOLEAN kick)
{
    BOOLEAN prevActive = (InterlockedCompareExchange(&g_LutActive, 0, 0) != 0);
    BOOLEAN active = FALSE;
    if (ramp == NULL || ramp->Type == D3DDDI_GAMMARAMP_DEFAULT ||
        ramp->Type == D3DDDI_GAMMARAMP_UNINITIALIZED) {
        InterlockedExchange(&g_LutActive, 0);
    } else if (ramp->Type == D3DDDI_GAMMARAMP_RGB256x3x16) {
        const D3DDDI_GAMMA_RAMP_RGB256x3x16 *tbl = ramp->Data.pRgb256x3x16;
        ULONG i;
        BOOLEAN isIdentity = TRUE;
        if (tbl == NULL || ramp->DataSize < sizeof(*tbl)) {
            return STATUS_INVALID_PARAMETER;
        }
        for (i = 0; i < 256u; i++) {
            ULONG r8 = (ULONG)(tbl->Red[i] >> 8);
            ULONG g8 = (ULONG)(tbl->Green[i] >> 8);
            ULONG b8 = (ULONG)(tbl->Blue[i] >> 8);
            g_LutR[i] = r8 << 16;
            g_LutG[i] = g8 << 8;
            g_LutB[i] = b8;
            if (r8 != i || g8 != i || b8 != i) {
                isIdentity = FALSE;
            }
        }
        active = !isIdentity;
        KeMemoryBarrier();
        InterlockedExchange(&g_LutActive, active ? 1 : 0);
    } else {
        return STATUS_NOT_SUPPORTED;
    }
    if (active != prevActive || active) {
        EgLog("disp: GammaRamp active / r255", ((ULONG64)(active ? 1u : 0u) << 32) | (active ? (g_LutR[255] >> 16) : 255u));
        if (kick && a != NULL && a->Display && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
            InterlockedExchange(&a->CopiedSeq, a->PrimarySeq - 1);
            KeSetEvent(&a->DisplayWake, 0, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static VOID EgCopyWithGammaLut(volatile UCHAR *dstFb, ULONG dstPitch,
                               const UCHAR *src, ULONG srcPitch,
                               ULONG widthPx, ULONG rows, BOOLEAN swapRb, volatile LONG *abortFlag)
{
    ULONG y, x;
    for (y = 0; y < rows; y++) {
        const ULONG *s = (const ULONG *)(src + (SIZE_T)y * srcPitch);
        ULONG *d = (ULONG *)((PUCHAR)dstFb + (SIZE_T)y * dstPitch);
        if (abortFlag != NULL && *abortFlag != 0) {
            break;
        }
        if (swapRb) {
            for (x = 0; x < widthPx; x++) {
                ULONG px = s[x];
                d[x] = (px & 0xFF000000u) |
                       g_LutR[px & 0xFFu] |
                       g_LutG[(px >> 8) & 0xFFu] |
                       g_LutB[(px >> 16) & 0xFFu];
            }
        } else {
            for (x = 0; x < widthPx; x++) {
                ULONG px = s[x];
                d[x] = (px & 0xFF000000u) |
                       g_LutR[(px >> 16) & 0xFFu] |
                       g_LutG[(px >> 8) & 0xFFu] |
                       g_LutB[px & 0xFFu];
            }
        }
    }
}

static BOOLEAN EgDpDisplayCopy(EG_ADAPTER *a, LONG *outSeq)
{
    UINT seg = 0;
    LONGLONG addr = 0;
    ULONG pitch = 0, width = 0, height = 0;
    ULONG64 size = 0;
    LONG seq = 0;
    ULONG firstPage, pages, i;
    PMDL mdl;
    PPFN_NUMBER pfns;
    const UCHAR *va;

    if (a == NULL || !DbyDpIsStreamActive()) {
        return FALSE;
    }
    for (i = 0; i < 64u; i++) {
        LONG s1 = a->DpPrimarySeq;
        KeMemoryBarrier();
        if ((s1 & 1) == 0) {
            seg = a->DpPrimarySegment;
            addr = a->DpPrimaryAddress;
            pitch = a->DpPrimaryPitch;
            width = a->DpPrimaryWidth;
            height = a->DpPrimaryHeight;
            size = a->DpPrimarySize;
            KeMemoryBarrier();
            if (a->DpPrimarySeq == s1) {
                seq = s1;
                break;
            }
        }
        YieldProcessor();
    }
    if (seg != EG_APERTURE_ID || pitch == 0u || width == 0u || height == 0u || size == 0u) {
        return FALSE;
    }
    firstPage = (ULONG)((ULONG64)addr >> PAGE_SHIFT);
    pages = (ULONG)((size + PAGE_SIZE - 1u) >> PAGE_SHIFT);
    if (pages == 0u || firstPage + pages > (EG_APERTURE_SIZE >> PAGE_SHIFT)) {
        return FALSE;
    }
    mdl = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        return FALSE;
    }
    pfns = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) {
        PFN_NUMBER pfn = g_Aperture[firstPage + i];
        if (pfn == 0) {
            IoFreeMdl(mdl);
            return FALSE;
        }
        pfns[i] = pfn;
    }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    va = (const UCHAR *)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                     NormalPagePriority | MdlMappingNoExecute);
    if (va != NULL) {
        DbyDpPresentCpu(va, pitch, width, height);
        MmUnmapLockedPages((PVOID)va, mdl);
    }
    mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
    IoFreeMdl(mdl);
    if (outSeq != NULL) {
        *outSeq = seq;
    }
    return (va != NULL);
}

static VOID EgDisplayStart(EG_ADAPTER *a)
{
    PHYSICAL_ADDRESS pa;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;

    a->Display = FALSE;
    if (g_DisplayEnable != 1) {
        return;
    }
    /* 0x0550: Formally acquire UEFI/Windows POST display ownership (6S Pro disp.c parity). */
    if (a->Dxgk.DxgkCbAcquirePostDisplayOwnership != NULL) {
        DXGK_DISPLAY_INFORMATION postInfo;
        NTSTATUS pst;
        RtlZeroMemory(&postInfo, sizeof(postInfo));
        pst = a->Dxgk.DxgkCbAcquirePostDisplayOwnership(a->Dxgk.DeviceHandle, &postInfo);
        EgLog("disp: AcquirePostDisplayOwnership status / pa",
              ((ULONG64)(ULONG)pst << 32) | (ULONG)postInfo.PhysicAddress.LowPart);
    }
    if (a->Fb == NULL) {
        pa.QuadPart = (LONGLONG)EG_FB_PA;
        a->Fb = (volatile UCHAR *)MmMapIoSpaceEx(pa, EG_FB_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    }
    EgLog("disp: framebuffer mapped", (ULONG_PTR)a->Fb);
    if (a->Fb == NULL) {
        return;                             // stay render only
    }
    KeInitializeEvent(&a->DisplayWake, SynchronizationEvent, FALSE);
    a->Visible = 1;
    a->DisplayStop = 0;
    if (a->DisplayThread == NULL) {
        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                            EgDisplayThread, a))) {
            ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode,
                                      &a->DisplayThread, NULL);
            ZwClose(h);
        }
    }
    EgDirectFlipStart();
    a->Display = TRUE;
}

static VOID EgDisplayStop(EG_ADAPTER *a)
{
    EgDirectFlipStop();
    InterlockedExchange(&a->DisplayStop, 1);
    if (a->DisplayThread != NULL) {
        KeSetEvent(&a->DisplayWake, 0, FALSE);
        KeWaitForSingleObject(a->DisplayThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(a->DisplayThread);
        a->DisplayThread = NULL;
        EgLog("disp: thread joined", 1);
    }
}

static VOID EgFillSignalHz(D3DKMDT_VIDEO_SIGNAL_INFO *s, ULONG hz)
{
    s->VideoStandard = D3DKMDT_VSS_OTHER;
    s->TotalSize.cx = EG_FB_W;
    s->TotalSize.cy = EG_FB_H;
    s->ActiveSize = s->TotalSize;
    s->VSyncFreq.Numerator = hz;
    s->VSyncFreq.Denominator = 1;
    s->HSyncFreq.Numerator = hz * EG_FB_H;
    s->HSyncFreq.Denominator = 1;
    s->PixelRate = (SIZE_T)EG_FB_W * EG_FB_H * hz;
    s->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static VOID EgFillSignal(D3DKMDT_VIDEO_SIGNAL_INFO *s)
{
    EgFillSignalHz(s, EG_FB_HZ);
}

static VOID EgFillDpSignal(D3DKMDT_VIDEO_SIGNAL_INFO *s, ULONG w, ULONG h, ULONG hz, ULONG pclkKhz)
{
    s->VideoStandard = D3DKMDT_VSS_OTHER;
    s->TotalSize.cx = w;
    s->TotalSize.cy = h;
    s->ActiveSize = s->TotalSize;
    s->VSyncFreq.Numerator = hz;
    s->VSyncFreq.Denominator = 1;
    s->HSyncFreq.Numerator = hz * h;
    s->HSyncFreq.Denominator = 1;
    s->PixelRate = (pclkKhz > 0u) ? ((SIZE_T)pclkKhz * 1000u) : ((SIZE_T)w * h * hz);
    s->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

// R1: *landscape (optional) = the pinned source mode is wider than tall.
static BOOLEAN EgSourcePinnedEx(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN vidpn,
                                D3DDDI_VIDEO_PRESENT_SOURCE_ID src, BOOLEAN *landscape)
{
    D3DKMDT_HVIDPNSOURCEMODESET hs;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    const D3DKMDT_VIDPN_SOURCE_MODE *pin = NULL;

    if (landscape != NULL) {
        *landscape = FALSE;
    }
    if (!NT_SUCCESS(vi->pfnAcquireSourceModeSet(vidpn, src, &hs, &si))) {
        return FALSE;
    }
    (VOID)si->pfnAcquirePinnedModeInfo(hs, &pin);
    if (pin != NULL) {
        if (landscape != NULL && pin->Type == D3DKMDT_RMT_GRAPHICS) {
            *landscape = pin->Format.Graphics.PrimSurfSize.cx > pin->Format.Graphics.PrimSurfSize.cy;
        }
        si->pfnReleaseModeInfo(hs, pin);
    }
    vi->pfnReleaseSourceModeSet(vidpn, hs);
    return pin != NULL;
}

static BOOLEAN EgSourcePinned(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN vidpn,
                              D3DDDI_VIDEO_PRESENT_SOURCE_ID src)
{
    return EgSourcePinnedEx(vi, vidpn, src, NULL);
}

static BOOLEAN EgTargetPinned(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN vidpn,
                              D3DDDI_VIDEO_PRESENT_TARGET_ID tgt)
{
    D3DKMDT_HVIDPNTARGETMODESET ht;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *ti;
    const D3DKMDT_VIDPN_TARGET_MODE *pin = NULL;

    if (!NT_SUCCESS(vi->pfnAcquireTargetModeSet(vidpn, tgt, &ht, &ti))) {
        return FALSE;
    }
    (VOID)ti->pfnAcquirePinnedModeInfo(ht, &pin);
    if (pin != NULL) {
        ti->pfnReleaseModeInfo(ht, pin);
    }
    vi->pfnReleaseTargetModeSet(vidpn, ht);
    return pin != NULL;
}

// R1: landscape = the desktop of a 90 / 270 degree path (EG_FB_H x EG_FB_W, rotated by EgRotCopy).
// R4: `modes` bit 0 = portrait, bit 1 = landscape (R3 offered only one, and Settings failed with
// "cannot save" choosing landscape: the 2560x1600 source mode was never in a set it could pick from).
static NTSTATUS EgAssignSourceMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN vidpn,
                                   D3DDDI_VIDEO_PRESENT_SOURCE_ID src, ULONG modes)
{
    D3DKMDT_HVIDPNSOURCEMODESET hs;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    D3DKMDT_VIDPN_SOURCE_MODE *m;
    NTSTATUS st;
    ULONG k;

    st = vi->pfnCreateNewSourceModeSet(vidpn, src, &hs, &si);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    if (src == 1u) {
        /* 0x054F/0x0551: Source 1 (USB-C DP external display) multi-mode EDID enumeration */
        DBY_DP_TIMING dpModes[DBY_DP_MAX_MODES];
        ULONG dpCount = DbyDpGetSupportedModes(dpModes, DBY_DP_MAX_MODES);
        ULONG di;
        for (di = 0; di < dpCount; di++) {
            ULONG dj;
            BOOLEAN dup = FALSE;
            for (dj = 0; dj < di; dj++) {
                if (dpModes[dj].Width == dpModes[di].Width && dpModes[dj].Height == dpModes[di].Height) {
                    dup = TRUE;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            if (NT_SUCCESS(si->pfnCreateNewModeInfo(hs, &m))) {
                m->Type = D3DKMDT_RMT_GRAPHICS;
                m->Format.Graphics.PrimSurfSize.cx = dpModes[di].Width;
                m->Format.Graphics.PrimSurfSize.cy = dpModes[di].Height;
                m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
                m->Format.Graphics.Stride = dpModes[di].Width * 4u;
                m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
                m->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
                m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
                if (!NT_SUCCESS(si->pfnAddMode(hs, m))) {
                    si->pfnReleaseModeInfo(hs, m);
                }
            }
        }
        st = vi->pfnAssignSourceModeSet(vidpn, src, hs);
        if (!NT_SUCCESS(st)) {
            vi->pfnReleaseSourceModeSet(vidpn, hs);
        }
        return st;
    }
    for (k = 0; k < 2; k++) {
        static const ULONG kScaledW[3] = { 1200u, 900u, 800u };
        static const ULONG kScaledH[3] = { 1920u, 1440u, 1280u };
        BOOLEAN landscape = (k == 1);
        ULONG sIdx;
        if ((modes & (1u << k)) == 0) {
            continue;
        }
        st = si->pfnCreateNewModeInfo(hs, &m);
        if (!NT_SUCCESS(st)) {
            vi->pfnReleaseSourceModeSet(vidpn, hs);
            return st;
        }
        m->Type = D3DKMDT_RMT_GRAPHICS;
        m->Format.Graphics.PrimSurfSize.cx = landscape ? EG_FB_H : EG_FB_W;
        m->Format.Graphics.PrimSurfSize.cy = landscape ? EG_FB_W : EG_FB_H;
        m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
        m->Format.Graphics.Stride = landscape ? EG_FB_H * 4u : EG_FB_PITCH;
        m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        m->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
        m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        st = si->pfnAddMode(hs, m);
        if (!NT_SUCCESS(st)) {
            si->pfnReleaseModeInfo(hs, m);
            vi->pfnReleaseSourceModeSet(vidpn, hs);
            return st;
        }
        /* 0x054D: Add 5:8 non-native scaled source modes (1200x1920, 900x1440, 800x1280)
         * backed by DPU6 VIG0+VIG1 QSEED3L hardware scaling + SW viewport fallback. */
        if (!landscape) {
            for (sIdx = 0u; sIdx < 3u; sIdx++) {
                D3DKMDT_VIDPN_SOURCE_MODE *sm2 = NULL;
                if (NT_SUCCESS(si->pfnCreateNewModeInfo(hs, &sm2))) {
                    sm2->Type = D3DKMDT_RMT_GRAPHICS;
                    sm2->Format.Graphics.PrimSurfSize.cx = kScaledW[sIdx];
                    sm2->Format.Graphics.PrimSurfSize.cy = kScaledH[sIdx];
                    sm2->Format.Graphics.VisibleRegionSize = sm2->Format.Graphics.PrimSurfSize;
                    sm2->Format.Graphics.Stride = kScaledW[sIdx] * 4u;
                    sm2->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
                    sm2->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
                    sm2->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
                    if (!NT_SUCCESS(si->pfnAddMode(hs, sm2))) {
                        si->pfnReleaseModeInfo(hs, sm2);
                    }
                }
            }
        }
    }
    st = vi->pfnAssignSourceModeSet(vidpn, src, hs);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseSourceModeSet(vidpn, hs);
    }
    return st;
}

static NTSTATUS EgAssignTargetMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN vidpn,
                                   D3DDDI_VIDEO_PRESENT_TARGET_ID tgt)
{
    D3DKMDT_HVIDPNTARGETMODESET ht;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *ti;
    D3DKMDT_VIDPN_TARGET_MODE *m;
    NTSTATUS st;

    st = vi->pfnCreateNewTargetModeSet(vidpn, tgt, &ht, &ti);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    if (tgt == 1u) {
        /* 0x054F/0x0551: Target 1 (USB-C DP external display) multi-mode EDID target modes */
        DBY_DP_TIMING dpModes[DBY_DP_MAX_MODES];
        ULONG dpCount = DbyDpGetSupportedModes(dpModes, DBY_DP_MAX_MODES);
        ULONG di;
        for (di = 0; di < dpCount; di++) {
            if (NT_SUCCESS(ti->pfnCreateNewModeInfo(ht, &m))) {
                EgFillDpSignal(&m->VideoSignalInfo, dpModes[di].Width, dpModes[di].Height,
                               dpModes[di].RefreshHz, dpModes[di].PixelClkKhz);
                m->Preference = (di == 0u) ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
                if (!NT_SUCCESS(ti->pfnAddMode(ht, m))) {
                    ti->pfnReleaseModeInfo(ht, m);
                }
            }
        }
        st = vi->pfnAssignTargetModeSet(vidpn, tgt, ht);
        if (!NT_SUCCESS(st)) {
            vi->pfnReleaseTargetModeSet(vidpn, ht);
        }
        return st;
    }
    st = ti->pfnCreateNewModeInfo(ht, &m);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseTargetModeSet(vidpn, ht);
        return st;
    }
    EgFillSignalHz(&m->VideoSignalInfo, EG_FB_HZ);
    m->Preference = D3DKMDT_MP_PREFERRED;
    st = ti->pfnAddMode(ht, m);
    if (!NT_SUCCESS(st)) {
        ti->pfnReleaseModeInfo(ht, m);
        vi->pfnReleaseTargetModeSet(vidpn, ht);
        return st;
    }
    if (g_DfpsEnable != 0u) {
        ULONG altHz = (EG_FB_HZ == 120u) ? 60u : 120u;
        D3DKMDT_VIDPN_TARGET_MODE *m2 = NULL;
        if (NT_SUCCESS(ti->pfnCreateNewModeInfo(ht, &m2))) {
            EgFillSignalHz(&m2->VideoSignalInfo, altHz);
            m2->Preference = D3DKMDT_MP_NOTPREFERRED;
            if (!NT_SUCCESS(ti->pfnAddMode(ht, m2))) {
                ti->pfnReleaseModeInfo(ht, m2);
            }
        }
    }
    st = vi->pfnAssignTargetModeSet(vidpn, tgt, ht);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseTargetModeSet(vidpn, ht);
    }
    return st;
}

static NTSTATUS APIENTRY EgIsSupportedVidPn(HANDLE hAdapter, DXGKARG_ISSUPPORTEDVIDPN *p)
{
    EG_TRACE("ddi IsSupportedVidPn");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    const DXGK_VIDPN_INTERFACE *vi;
    D3DKMDT_HVIDPNTOPOLOGY ht;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
    NTSTATUS st;

    p->IsVidPnSupported = TRUE;
    if (p->hDesiredVidPn == 0) {
        return STATUS_SUCCESS;
    }
    st = a->Dxgk.DxgkCbQueryVidPnInterface(p->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st) || !NT_SUCCESS(vi->pfnGetTopology(p->hDesiredVidPn, &ht, &ti))) {
        EgLog("disp: is supported vidpn: no topology", (ULONG)st);
        return st;
    }
    st = ti->pfnAcquireFirstPathInfo(ht, &path);
    while (st == STATUS_SUCCESS && path != NULL) {
        if (g_DpEnable != 0u && path->VidPnTargetId == 1u &&
            (path->VidPnSourceId == 1u || path->VidPnSourceId == 0u)) {
            /* 0x054F: External USB-C DP target (Extended 1->1 or Clone 0->1) */
        } else if (path->VidPnSourceId != 0 || path->VidPnTargetId != 0) {
            p->IsVidPnSupported = FALSE;
        } else {
            // R1: a pinned source mode must fit a pinned rotation (landscape <=> 90 / 270)
            D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = path->ContentTransformation.Rotation;
            BOOLEAN land = FALSE;
            if ((rot == D3DKMDT_VPPR_IDENTITY || rot == D3DKMDT_VPPR_ROTATE90 ||
                 rot == D3DKMDT_VPPR_ROTATE180 || rot == D3DKMDT_VPPR_ROTATE270) &&
                EgSourcePinnedEx(vi, p->hDesiredVidPn, 0, &land) && land) {
                // R8: the source mode keeps the panel shape (1600x2560) whatever the rotation - Windows
                // asked for 270 with a portrait source (R7 log: verdict 0 there = "cannot save"), and the
                // saved R5 config was Rotation 4 + PrimSurfSize 1600x2560.  Only a landscape source is wrong.
                p->IsVidPnSupported = FALSE;
            }
            // R7: rotations allowed again (R6 rejected them); dwm pre-rotates (elishumd refuses NONPREROTATED)

            {
                static volatile LONG rlogged;   // R4: every rotation decision (the 8-line log below runs out at boot)
                if (rot != D3DKMDT_VPPR_IDENTITY && InterlockedIncrement(&rlogged) <= 400) {
                    EgLog("disp: is supported: rotation / landscape source / verdict",
                          ((ULONG64)rot << 32) | ((ULONG64)land << 16) | p->IsVidPnSupported);
                }
            }
        }
        st = ti->pfnAcquireNextPathInfo(ht, path, &next);
        ti->pfnReleasePathInfo(ht, path);
        path = (st == STATUS_SUCCESS) ? next : NULL;
    }
    {
        static volatile LONG logged;
        if (InterlockedIncrement(&logged) <= 8) {
            EgLog("disp: is supported vidpn", p->IsVidPnSupported);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgRecommendFunctionalVidPn(HANDLE hAdapter, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *p)
{
    EG_TRACE("ddi RecommendFunctionalVidPn");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    const DXGK_VIDPN_INTERFACE *vi = NULL;
    D3DKMDT_HVIDPNTOPOLOGY ht = 0;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti = NULL;
    D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    D3DKMDT_HVIDPNSOURCEMODESET hs = 0;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *si = NULL;
    D3DKMDT_VIDPN_SOURCE_MODE *sm = NULL;
    D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID sid;
    D3DKMDT_HVIDPNTARGETMODESET htm = 0;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *tmi = NULL;
    D3DKMDT_VIDPN_TARGET_MODE *tm = NULL;
    D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID tid;
    NTSTATUS st;

    if (a == NULL || !a->Display || p == NULL || p->hRecommendedFunctionalVidPn == 0) {
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = a->Dxgk.DxgkCbQueryVidPnInterface(p->hRecommendedFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = vi->pfnGetTopology(p->hRecommendedFunctionalVidPn, &ht, &ti);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = ti->pfnCreateNewPathInfo(ht, &path);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    path->VidPnSourceId = 0;
    path->VidPnTargetId = 0;
    path->ImportanceOrdinal = D3DKMDT_VPPI_PRIMARY;
    path->ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    RtlZeroMemory(&path->ContentTransformation.ScalingSupport,
                  sizeof(path->ContentTransformation.ScalingSupport));
    path->ContentTransformation.ScalingSupport.Identity = 1;
    path->ContentTransformation.ScalingSupport.Centered = 1;
    path->ContentTransformation.ScalingSupport.Stretched = 1;
    path->ContentTransformation.ScalingSupport.AspectRatioCenteredMax = 1;
    // Default landscape (MatePad 11 normal horizontal orientation = ROTATE270 with Offset0=1 so touch stays aligned)
    path->ContentTransformation.Rotation = D3DKMDT_VPPR_ROTATE270;
    RtlZeroMemory(&path->ContentTransformation.RotationSupport,
                  sizeof(path->ContentTransformation.RotationSupport));
    path->ContentTransformation.RotationSupport.Identity = 1;
    path->ContentTransformation.RotationSupport.Rotate90 = 1;
    path->ContentTransformation.RotationSupport.Rotate180 = 1;
    path->ContentTransformation.RotationSupport.Rotate270 = 1;
    path->ContentTransformation.RotationSupport.Offset0 = 1;
    path->VisibleFromActiveTLOffset.cx = 0;
    path->VisibleFromActiveTLOffset.cy = 0;
    path->VisibleFromActiveBROffset.cx = 0;
    path->VisibleFromActiveBROffset.cy = 0;
    path->VidPnTargetColorBasis = D3DKMDT_CB_SRGB;
    path->VidPnTargetColorCoeffDynamicRanges.FirstChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.SecondChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.ThirdChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.FourthChannel = 8;
    path->Content = D3DKMDT_VPPC_GRAPHICS;
    path->CopyProtection.CopyProtectionType = D3DKMDT_VPPMT_NOPROTECTION;
    path->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    st = ti->pfnAddPath(ht, path);
    if (!NT_SUCCESS(st)) {
        ti->pfnReleasePathInfo(ht, path);
        EgLog("disp: recommend vidpn: AddPath failed", (ULONG)st);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }

    // Source mode: panel shape 1600x2560 (R8: DWM pre-rotates for ROTATE270)
    st = vi->pfnCreateNewSourceModeSet(p->hRecommendedFunctionalVidPn, 0, &hs, &si);
    if (!NT_SUCCESS(st)) {
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = si->pfnCreateNewModeInfo(hs, &sm);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseSourceModeSet(p->hRecommendedFunctionalVidPn, hs);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    sm->Type = D3DKMDT_RMT_GRAPHICS;
    sm->Format.Graphics.PrimSurfSize.cx = EG_FB_W;
    sm->Format.Graphics.PrimSurfSize.cy = EG_FB_H;
    sm->Format.Graphics.VisibleRegionSize = sm->Format.Graphics.PrimSurfSize;
    sm->Format.Graphics.Stride = EG_FB_PITCH;
    sm->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    sm->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
    sm->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
    sid = sm->Id;
    st = si->pfnAddMode(hs, sm);
    if (!NT_SUCCESS(st)) {
        si->pfnReleaseModeInfo(hs, sm);
        vi->pfnReleaseSourceModeSet(p->hRecommendedFunctionalVidPn, hs);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = si->pfnPinMode(hs, sid);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseSourceModeSet(p->hRecommendedFunctionalVidPn, hs);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = vi->pfnAssignSourceModeSet(p->hRecommendedFunctionalVidPn, 0, hs);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseSourceModeSet(p->hRecommendedFunctionalVidPn, hs);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }

    // Target mode: 1600x2560 @ 120 Hz
    st = vi->pfnCreateNewTargetModeSet(p->hRecommendedFunctionalVidPn, 0, &htm, &tmi);
    if (!NT_SUCCESS(st)) {
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = tmi->pfnCreateNewModeInfo(htm, &tm);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseTargetModeSet(p->hRecommendedFunctionalVidPn, htm);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    EgFillSignal(&tm->VideoSignalInfo);
    tm->Preference = D3DKMDT_MP_PREFERRED;
    tid = tm->Id;
    st = tmi->pfnAddMode(htm, tm);
    if (!NT_SUCCESS(st)) {
        tmi->pfnReleaseModeInfo(htm, tm);
        vi->pfnReleaseTargetModeSet(p->hRecommendedFunctionalVidPn, htm);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = tmi->pfnPinMode(htm, tid);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseTargetModeSet(p->hRecommendedFunctionalVidPn, htm);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    st = vi->pfnAssignTargetModeSet(p->hRecommendedFunctionalVidPn, 0, htm);
    if (!NT_SUCCESS(st)) {
        vi->pfnReleaseTargetModeSet(p->hRecommendedFunctionalVidPn, htm);
        return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
    }
    EgLog("disp: recommend functional vidpn -> landscape ROTATE270", 4);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgEnumVidPnCofuncModality(HANDLE hAdapter, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *p)
{
    EG_TRACE("ddi EnumVidPnCofuncModality");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    const DXGK_VIDPN_INTERFACE *vi;
    D3DKMDT_HVIDPNTOPOLOGY ht;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next = NULL;
    D3DKMDT_HVIDPN vidpn = p->hConstrainingVidPn;
    NTSTATUS st;

    st = a->Dxgk.DxgkCbQueryVidPnInterface(vidpn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st)) {
        EgLog("disp: cofunc: no vidpn interface", (ULONG)st);
        return st;
    }
    st = vi->pfnGetTopology(vidpn, &ht, &ti);
    if (!NT_SUCCESS(st)) {
        EgLog("disp: cofunc: no topology", (ULONG)st);
        return st;
    }
    st = ti->pfnAcquireFirstPathInfo(ht, &path);
    while (st == STATUS_SUCCESS && path != NULL) {
        D3DDDI_VIDEO_PRESENT_SOURCE_ID src = path->VidPnSourceId;
        D3DDDI_VIDEO_PRESENT_TARGET_ID tgt = path->VidPnTargetId;
        BOOLEAN srcPivot = p->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && p->EnumPivot.VidPnSourceId == src;
        BOOLEAN tgtPivot = p->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && p->EnumPivot.VidPnTargetId == tgt;
        BOOLEAN pathPivot = (p->EnumPivotType == D3DKMDT_EPT_SCALING ||
                             p->EnumPivotType == D3DKMDT_EPT_ROTATION) &&
                            p->EnumPivot.VidPnSourceId == src && p->EnumPivot.VidPnTargetId == tgt;
        NTSTATUS s2;
        // R1: a 90 / 270 path has a landscape source, identity / 180 a portrait one
        D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = path->ContentTransformation.Rotation;
        BOOLEAN rotPinned = rot == D3DKMDT_VPPR_IDENTITY || rot == D3DKMDT_VPPR_ROTATE90 ||
                            rot == D3DKMDT_VPPR_ROTATE180 || rot == D3DKMDT_VPPR_ROTATE270;
        BOOLEAN srcLandscape = FALSE;
        BOOLEAN srcPinned = EgSourcePinnedEx(vi, vidpn, src, &srcLandscape);
        {
            static volatile LONG rlogged;       // R4
            if ((rot != D3DKMDT_VPPR_IDENTITY || p->EnumPivotType == D3DKMDT_EPT_ROTATION) &&
                InterlockedIncrement(&rlogged) <= 400) {
                EgLog("disp: cofunc: pivot / rotation / source pinned / landscape",
                      ((ULONG64)p->EnumPivotType << 48) | ((ULONG64)(rot & 0xFFFF) << 32) |
                      ((ULONG64)srcPinned << 16) | srcLandscape);
            }
        }

        if (!srcPivot && !srcPinned) {
            // R4: both sizes whatever the rotation (IsSupportedVidPn rejects a mismatched pinned pair).
            UNREFERENCED_PARAMETER(rotPinned);
            s2 = EgAssignSourceMode(vi, vidpn, src, 1u);   // R8: portrait only (panel shape)
            if (!NT_SUCCESS(s2)) {
                EgLog("disp: cofunc: source mode set failed", (ULONG)s2);
            }
        }
        if (!tgtPivot && !EgTargetPinned(vi, vidpn, tgt)) {
            s2 = EgAssignTargetMode(vi, vidpn, tgt);
            if (!NT_SUCCESS(s2)) {
                EgLog("disp: cofunc: target mode set failed", (ULONG)s2);
            }
        }
        if (!pathPivot) {
            D3DKMDT_VIDPN_PRESENT_PATH upd = *path;
            BOOLEAN change = FALSE;
            if (path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
                RtlZeroMemory(&upd.ContentTransformation.ScalingSupport,
                              sizeof(upd.ContentTransformation.ScalingSupport));
                upd.ContentTransformation.ScalingSupport.Identity = 1;
                upd.ContentTransformation.ScalingSupport.Centered = 1;
                upd.ContentTransformation.ScalingSupport.Stretched = 1;
                upd.ContentTransformation.ScalingSupport.AspectRatioCenteredMax = 1;
                change = TRUE;
            }
            if (path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
                RtlZeroMemory(&upd.ContentTransformation.RotationSupport,
                              sizeof(upd.ContentTransformation.RotationSupport));
                // R3: always all four.  R1/R2 offered only 0/180 with the portrait source pinned, and
                // Settings derives its orientation list from exactly that (user saw only "portrait
                // flipped").  Windows swaps the source mode itself for 90/270; IsSupportedVidPn still
                // rejects a pinned portrait source with a pinned 90/270 rotation.
                UNREFERENCED_PARAMETER(srcLandscape);
                upd.ContentTransformation.RotationSupport.Identity = 1;
                // R7: all four again; frames arrive pre-rotated by dwm, DispRotation stays identity
                upd.ContentTransformation.RotationSupport.Rotate180 = 1;
                upd.ContentTransformation.RotationSupport.Rotate90 = 1;
                upd.ContentTransformation.RotationSupport.Rotate270 = 1;
                upd.ContentTransformation.RotationSupport.Offset0 = 1;
                change = TRUE;
            }
            if (change) {
                s2 = ti->pfnUpdatePathSupportInfo(ht, &upd);
                if (!NT_SUCCESS(s2)) {
                    EgLog("disp: cofunc: path support update failed", (ULONG)s2);
                }
            }
        }
        st = ti->pfnAcquireNextPathInfo(ht, path, &next);
        ti->pfnReleasePathInfo(ht, path);
        path = (st == STATUS_SUCCESS) ? next : NULL;
    }
    {
        static volatile LONG logged;
        if (InterlockedIncrement(&logged) <= 8) {
            EgLog("disp: cofunc done, pivot type", p->EnumPivotType);
            EgLog("disp:   last path status", (ULONG)st);
        }
    }
    if (st == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET || st == STATUS_GRAPHICS_DATASET_IS_EMPTY) {
        st = STATUS_SUCCESS;
    }
    return st;
}

static NTSTATUS APIENTRY EgSetVidPnSourceAddress(HANDLE hAdapter, const DXGKARG_SETVIDPNSOURCEADDRESS *p)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    const EG_ALLOCATION *al = (p != NULL) ? EgAsAlloc(p->hAllocation) : NULL;
    LONG n;

    if (a == NULL || p == NULL || (p->VidPnSourceId != 0u && (g_DpEnable == 0u || p->VidPnSourceId != 1u))) {
        return STATUS_INVALID_PARAMETER;
    }
    if (p->VidPnSourceId == 1u) {
        /* 0x054F: External USB-C DP Source 1 flip */
        InterlockedIncrement(&a->DpPrimarySeq);
        a->DpPrimarySegment = p->PrimarySegment;
        a->DpPrimaryAddress = p->PrimaryAddress.QuadPart;
        a->DpPrimaryPitch = (al != NULL) ? al->Pitch : 0u;
        a->DpPrimaryWidth = (al != NULL) ? al->Width : 0u;
        a->DpPrimaryHeight = (al != NULL) ? al->Height : 0u;
        a->DpPrimarySize = (al != NULL) ? al->Size : 0u;
        InterlockedIncrement(&a->DpPrimarySeq);
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL && a->Display) {
            KeSetEvent(&a->DisplayWake, 0, FALSE);
        }
        return STATUS_SUCCESS;
    }
    // 0x0545/0x0547 (C11/W-C1/D-H8): Legacy single-plane flip clears FULL MPO + DirectFlip state.
    {
        ULONG k;
        InterlockedExchange(&a->MpoActive, 0);
        a->MpoPlaneCount = 1u;
        for (k = 0; k < DPU6_MPO_MAX_PLANES; k++) {
            a->MpoLayerIndices[k] = k;
            InterlockedExchange64(&a->MpoPendingPresentIds[k], 0);
            InterlockedExchange64(&a->MpoLatchedPresentIds[k], 0);
        }
    }
    {
        KIRQL dfpIrql;
        BOOLEAN dfpLocked = EgDfpLockSafe(&dfpIrql);
        RtlZeroMemory(g_MpoLayers, sizeof(g_MpoLayers));
        if (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) != 0) {
            EgDfpSeqBegin();
            (VOID)EgDfpNextJobId();
            InterlockedExchange(&g_DfpHasJob, 0);
            InterlockedExchange(&g_DfpIsMpoMulti, 0);
            g_DfpMpoCount = 0u;
            g_MdssDirectQueuedSlot = -1;
            InterlockedExchange(&g_MdssDirectPending, 0);
            EgDfpSeqEnd();
        }
        EgDfpUnlockSafe(dfpLocked, dfpIrql);
    }
    InterlockedExchange(&g_MdssDirectMode, 0);
    InterlockedExchange(&g_MdssDirectArmed, 0);
    InterlockedExchange(&g_MdssDirectArmSeq, 0);
    InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
    InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
    InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
    g_MdssDirectArmedAddr = 0;
    g_MdssDirectLatchedAddr = 0;
    g_MdssDirectActiveSlot = -1;
    EgMdssDirectClearSuperseded();
    if (g_Dpu6Mpo.MultiPlaneEngaged && InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
        Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, (ULONG)EG_FB_PA);
        InterlockedExchange(&g_DfpBusy, 0);
    }
    // Any IRQL: no locks, no waits.  Seqlock write (odd while writing).
    InterlockedIncrement(&a->PrimarySeq);
    a->PrimarySegment = p->PrimarySegment;
    a->PrimaryAddress = p->PrimaryAddress.QuadPart;
    a->PrimaryPitch = (al != NULL) ? al->Pitch : 0;
    a->PrimaryWidth = (al != NULL) ? al->Width : 0;
    a->PrimaryHeight = (al != NULL) ? al->Height : 0;
    a->PrimarySize = (al != NULL) ? al->Size : 0;
    a->PrimaryNoCopy = (al != NULL && al->NoCopy) ? 1 : 0;   // D1b-4a
    a->PrimarySwapRb = (al != NULL &&
        (al->Format == (ULONG)D3DDDIFMT_A8B8G8R8 || al->Format == (ULONG)D3DDDIFMT_X8B8G8R8)) ? 1 : 0;
    InterlockedIncrement(&a->PrimarySeq);
    InterlockedIncrement(&a->Flips);
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL && a->Display) {
        KeSetEvent(&a->DisplayWake, 0, FALSE);
    }
    n = a->PrimarySeq / 2;
    if (n <= 12) {
        EgLog("disp: set source address, segment", p->PrimarySegment);
        EgLog("disp:   address", (ULONG64)p->PrimaryAddress.QuadPart);
        EgLog("disp:   allocation std type", (al != NULL) ? al->StdType : 0xFFFFFFFFu);
        EgLog("disp:   flags", p->Flags.Value);
        // D1b-2a: which allocation (size/pitch) is shown while segment/address are 0
        EgLog("disp:   allocation", (ULONG_PTR)al);
        EgLog("disp:   allocation size", (al != NULL) ? al->Size : 0);
        EgLog("disp:   allocation pitch", (al != NULL) ? al->Pitch : 0);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetVidPnSourceVisibility(HANDLE hAdapter, const DXGKARG_SETVIDPNSOURCEVISIBILITY *p)
{
    EG_TRACE("ddi SetVidPnSourceVisibility");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;

    if (p->VidPnSourceId == 1u && g_DpEnable != 0u) {
        InterlockedExchange(&a->DpVisible, p->Visible ? 1 : 0);
        EgLog("disp: dp source 1 visible", p->Visible);
        if (!p->Visible && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            DbyDpClearStaging();
        } else if (p->Visible && KeGetCurrentIrql() <= DISPATCH_LEVEL && a->Display) {
            InterlockedExchange(&a->DpCopiedSeq, a->DpPrimarySeq - 1);
            KeSetEvent(&a->DisplayWake, 0, FALSE);
        }
        return STATUS_SUCCESS;
    }
    if (p->VidPnSourceId == 0) {
        LONG prev = InterlockedExchange(&a->Visible, p->Visible ? 1 : 0);
        EgLog("disp: source visible", p->Visible);
        if (p->Visible) {
            InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
            InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
            if (InterlockedExchange(&g_DisplayBlank, 0) != 0 &&
                InterlockedCompareExchange(&a->Tgt0Detached, 0, 0) == 0) {
                EgBlSetPower(1u);
            }
            if (prev == 0) {
                if (InterlockedCompareExchange(&a->PowerSuspended, 0, 0) != 0) {
                    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                        EgMdssSmmuEnsureActive();
                    }
                    InterlockedExchange(&a->PowerSuspended, 0);
                    GmuDcvsSetSuspended(FALSE);
                }
                InterlockedExchange(&a->CopiedSeq, a->PrimarySeq - 1);
                if (KeGetCurrentIrql() <= DISPATCH_LEVEL && a->Display) {
                    KeSetEvent(&a->DisplayWake, 0, FALSE);
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCommitVidPn(HANDLE hAdapter, const DXGKARG_COMMITVIDPN *p)
{
    EG_TRACE("ddi CommitVidPn");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    const DXGK_VIDPN_INTERFACE *vi = NULL;
    D3DKMDT_HVIDPNTOPOLOGY ht = 0;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti = NULL;
    SIZE_T paths = 0;
    NTSTATUS st;

    st = a->Dxgk.DxgkCbQueryVidPnInterface(p->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (NT_SUCCESS(st)) {
        st = vi->pfnGetTopology(p->hFunctionalVidPn, &ht, &ti);
    }
    if (NT_SUCCESS(st)) {
        st = ti->pfnGetNumPathsFromSource(ht, 0, &paths);
        if (!NT_SUCCESS(st)) {
            paths = 0;                      // no path from source 0: display off
            st = STATUS_SUCCESS;
        }
    }
    if (paths != 0) {
        // R1: the committed rotation (CPU rotation into the framebuffer)
        const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
        if (NT_SUCCESS(ti->pfnAcquireFirstPathInfo(ht, &path)) && path != NULL) {
            D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = path->ContentTransformation.Rotation;
            D3DKMDT_VIDPN_PRESENT_PATH_SCALING scl = path->ContentTransformation.Scaling;
            InterlockedExchange(&a->DispRotation, (LONG)D3DKMDT_VPPR_IDENTITY);   // R6
            if (scl == D3DKMDT_VPPS_IDENTITY || scl == D3DKMDT_VPPS_CENTERED ||
                scl == D3DKMDT_VPPS_STRETCHED || scl == D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX) {
                InterlockedExchange(&g_ActiveScaling, (LONG)scl);
            }
            if (path->GammaRamp.Type != D3DDDI_GAMMARAMP_UNINITIALIZED) {
                (VOID)EgApplyGammaRamp(a, &path->GammaRamp, FALSE);
            }
            EgLog("disp:   committed rotation / scaling", ((ULONG64)(ULONG)rot << 32) | (ULONG)scl);
            ti->pfnReleasePathInfo(ht, path);
        }
        if (g_DfpsEnable != 0u) {
            D3DKMDT_HVIDPNTARGETMODESET htm = 0;
            const DXGK_VIDPNTARGETMODESET_INTERFACE *tmi = NULL;
            const D3DKMDT_VIDPN_TARGET_MODE *tpin = NULL;
            if (NT_SUCCESS(vi->pfnAcquireTargetModeSet(p->hFunctionalVidPn, 0, &htm, &tmi))) {
                if (NT_SUCCESS(tmi->pfnAcquirePinnedModeInfo(htm, &tpin)) && tpin != NULL) {
                    ULONG den = tpin->VideoSignalInfo.VSyncFreq.Denominator;
                    ULONG reqHz = (den != 0u) ? (tpin->VideoSignalInfo.VSyncFreq.Numerator / den) : 0u;
                    if ((reqHz == 60u || reqHz == 120u) && reqHz != g_ActiveHz) {
                        LARGE_INTEGER qf = { 0 };
                        LARGE_INTEGER nowQ = KeQueryPerformanceCounter(&qf);
                        if (qf.QuadPart <= 0) qf.QuadPart = 19200000LL;
                        /* 0x054D: Arm 500 ms anti-black-flash guard (6S Pro hold-black-flip parity). */
                        InterlockedExchange(&g_DfpsBlackHeld, 0);
                        InterlockedExchange64(&g_DfpsFreezeUntilQpc, nowQ.QuadPart + (qf.QuadPart / 2LL));
                        InterlockedExchange(&g_DfpsFreeze, 1);
                        if (EgIntfSwitchPanelHz(reqHz)) {
                            g_FbHz = reqHz;
                            EgLog("disp: dfps freeze armed for Hz", reqHz);
                        } else {
                            InterlockedExchange(&g_DfpsFreeze, 0);
                        }
                    }
                    tmi->pfnReleaseModeInfo(htm, tpin);
                }
                vi->pfnReleaseTargetModeSet(p->hFunctionalVidPn, htm);
            }
        }
    }
    InterlockedExchange(&a->Committed, paths != 0 ? 1 : 0);
    InterlockedExchange(&a->Tgt0Detached, paths != 0 ? 0 : 1);
    if (g_DpEnable != 0u && vi != NULL && ti != NULL && ht != 0) {
        const D3DKMDT_VIDPN_PRESENT_PATH *dpPath = NULL, *dpNext = NULL;
        BOOLEAN dpActive = FALSE;
        BOOLEAN dpClone = FALSE;
        NTSTATUS dst = ti->pfnAcquireFirstPathInfo(ht, &dpPath);
        while (dst == STATUS_SUCCESS && dpPath != NULL) {
            if (dpPath->VidPnTargetId == 1u) {
                dpActive = TRUE;
                dpClone = (dpPath->VidPnSourceId == 0u);
            }
            dst = ti->pfnAcquireNextPathInfo(ht, dpPath, &dpNext);
            ti->pfnReleasePathInfo(ht, dpPath);
            dpPath = (dst == STATUS_SUCCESS) ? dpNext : NULL;
        }
        if (dpActive) {
            DBY_DP_TIMING dpt;
            ULONG reqW, reqH, reqHz;
            D3DKMDT_HVIDPNTARGETMODESET htm1 = 0;
            const DXGK_VIDPNTARGETMODESET_INTERFACE *tmi1 = NULL;
            const D3DKMDT_VIDPN_TARGET_MODE *tpin1 = NULL;
            DbyDpGetPreferredMode(&dpt);
            reqW = dpt.Width;
            reqH = dpt.Height;
            reqHz = dpt.RefreshHz;
            if (NT_SUCCESS(vi->pfnAcquireTargetModeSet(p->hFunctionalVidPn, 1u, &htm1, &tmi1))) {
                if (NT_SUCCESS(tmi1->pfnAcquirePinnedModeInfo(htm1, &tpin1)) && tpin1 != NULL) {
                    ULONG den1 = tpin1->VideoSignalInfo.VSyncFreq.Denominator;
                    if (tpin1->VideoSignalInfo.ActiveSize.cx >= 640u && tpin1->VideoSignalInfo.ActiveSize.cy >= 480u) {
                        reqW = tpin1->VideoSignalInfo.ActiveSize.cx;
                        reqH = tpin1->VideoSignalInfo.ActiveSize.cy;
                    }
                    if (den1 != 0u) {
                        reqHz = tpin1->VideoSignalInfo.VSyncFreq.Numerator / den1;
                    }
                    tmi1->pfnReleaseModeInfo(htm1, tpin1);
                }
                vi->pfnReleaseTargetModeSet(p->hFunctionalVidPn, htm1);
            }
            InterlockedExchange(&a->DpCloneMode, dpClone ? 1 : 0);
            (VOID)DbyDpEnableStream(reqW, reqH, reqHz);
            InterlockedExchange(&a->DpCommitted, 1);
            EgLog(dpClone ? "disp: commit vidpn: external DP target 1 CLONE"
                          : "disp: commit vidpn: external DP target 1 EXTENDED",
                  ((ULONG64)reqW << 32) | reqH);
        } else if (InterlockedExchange(&a->DpCommitted, 0) != 0) {
            InterlockedExchange(&a->DpCloneMode, 0);
            DbyDpDisableStream();
            EgLog("disp: commit vidpn: external DP target 1 disabled", 0);
        }
    }
    EgLog("disp: commit vidpn, paths from source 0", paths);
    EgLog("disp:   affected source", p->AffectedVidPnSourceId);
    EgLog("disp:   primary allocation", (ULONG_PTR)p->hPrimaryAllocation);
    EgLog("disp:   status", (ULONG)st);
    EgLogFlushNow();
    return st;
}

static NTSTATUS APIENTRY EgUpdateActiveVidPnPresentPath(HANDLE hAdapter,
                                                        const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *p)
{
    EG_TRACE("ddi UpdateActiveVidPnPresentPath");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = p->VidPnPresentPathInfo.ContentTransformation.Rotation;
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING scl = p->VidPnPresentPathInfo.ContentTransformation.Scaling;

    // R1: a rotation or scaling change without a new commit
    if (p->VidPnPresentPathInfo.VidPnSourceId == 0) {
        BOOLEAN wake = FALSE;
        if (rot == D3DKMDT_VPPR_IDENTITY || rot == D3DKMDT_VPPR_ROTATE90 ||
            rot == D3DKMDT_VPPR_ROTATE180 || rot == D3DKMDT_VPPR_ROTATE270) {
            InterlockedExchange(&a->DispRotation, (LONG)D3DKMDT_VPPR_IDENTITY);   // R6
            wake = TRUE;
        }
        if (scl == D3DKMDT_VPPS_IDENTITY || scl == D3DKMDT_VPPS_CENTERED ||
            scl == D3DKMDT_VPPS_STRETCHED || scl == D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX) {
            InterlockedExchange(&g_ActiveScaling, (LONG)scl);
            g_DbyMsmState.stretch_fill = (scl == D3DKMDT_VPPS_STRETCHED) ? 1u : 0u;
            wake = TRUE;
        }
        if (p->VidPnPresentPathInfo.GammaRamp.Type != D3DDDI_GAMMARAMP_UNINITIALIZED) {
            (VOID)EgApplyGammaRamp(a, &p->VidPnPresentPathInfo.GammaRamp, !wake);
            wake = TRUE;
        }
        if (wake && a->Display) {
            KeSetEvent(&a->DisplayWake, 0, FALSE);
        }
    }
    EgLog("disp: update active path, rot/scl", ((ULONG64)(ULONG)rot << 32) | (ULONG)scl);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgRecommendMonitorModes(HANDLE hAdapter, const DXGKARG_RECOMMENDMONITORMODES *p)
{
    EG_TRACE("ddi RecommendMonitorModes");
    D3DKMDT_MONITOR_SOURCE_MODE *m;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(hAdapter);
    if (p->VideoPresentTargetId == 1u && g_DpEnable != 0u) {
        DBY_DP_TIMING dpModes[DBY_DP_MAX_MODES];
        ULONG dpCount = DbyDpGetSupportedModes(dpModes, DBY_DP_MAX_MODES);
        ULONG di;
        for (di = 0; di < dpCount; di++) {
            st = p->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(p->hMonitorSourceModeSet, &m);
            if (!NT_SUCCESS(st)) {
                break;
            }
            EgFillDpSignal(&m->VideoSignalInfo, dpModes[di].Width, dpModes[di].Height,
                           dpModes[di].RefreshHz, dpModes[di].PixelClkKhz);
            m->ColorBasis = D3DKMDT_CB_SRGB;
            m->ColorCoeffDynamicRanges.FirstChannel = 8;
            m->ColorCoeffDynamicRanges.SecondChannel = 8;
            m->ColorCoeffDynamicRanges.ThirdChannel = 8;
            m->ColorCoeffDynamicRanges.FourthChannel = 8;
            m->Origin = D3DKMDT_MCO_DRIVER;
            m->Preference = (di == 0u) ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
            st = p->pMonitorSourceModeSetInterface->pfnAddMode(p->hMonitorSourceModeSet, m);
            if (!NT_SUCCESS(st)) {
                p->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(p->hMonitorSourceModeSet, m);
            }
        }
        return STATUS_SUCCESS;
    }
    st = p->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(p->hMonitorSourceModeSet, &m);
    if (!NT_SUCCESS(st)) {
        EgLog("disp: monitor mode info failed", (ULONG)st);
        return st;
    }
    EgFillSignal(&m->VideoSignalInfo);
    m->ColorBasis = D3DKMDT_CB_SRGB;
    m->ColorCoeffDynamicRanges.FirstChannel = 8;
    m->ColorCoeffDynamicRanges.SecondChannel = 8;
    m->ColorCoeffDynamicRanges.ThirdChannel = 8;
    m->ColorCoeffDynamicRanges.FourthChannel = 8;
    m->Origin = D3DKMDT_MCO_DRIVER;
    m->Preference = D3DKMDT_MP_PREFERRED;
    st = p->pMonitorSourceModeSetInterface->pfnAddMode(p->hMonitorSourceModeSet, m);
    if (!NT_SUCCESS(st)) {
        p->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(p->hMonitorSourceModeSet, m);
        if (st == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
            st = STATUS_SUCCESS;
        }
    }
    EgLog("disp: monitor mode 1600x2560 added (Hz in high word)", ((ULONG64)EG_FB_HZ << 32) | (ULONG)st);
    if (NT_SUCCESS(st) && g_DfpsEnable != 0u) {
        ULONG altHz = (EG_FB_HZ == 120u) ? 60u : 120u;
        D3DKMDT_MONITOR_SOURCE_MODE *m2 = NULL;
        if (NT_SUCCESS(p->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(p->hMonitorSourceModeSet, &m2))) {
            EgFillSignalHz(&m2->VideoSignalInfo, altHz);
            m2->ColorBasis = D3DKMDT_CB_SRGB;
            m2->ColorCoeffDynamicRanges.FirstChannel = 8;
            m2->ColorCoeffDynamicRanges.SecondChannel = 8;
            m2->ColorCoeffDynamicRanges.ThirdChannel = 8;
            m2->ColorCoeffDynamicRanges.FourthChannel = 8;
            m2->Origin = D3DKMDT_MCO_DRIVER;
            m2->Preference = D3DKMDT_MP_NOTPREFERRED;
            if (!NT_SUCCESS(p->pMonitorSourceModeSetInterface->pfnAddMode(p->hMonitorSourceModeSet, m2))) {
                p->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(p->hMonitorSourceModeSet, m2);
            }
        }
    }
    return st;
}

static NTSTATUS APIENTRY EgRecommendVidPnTopology(HANDLE hAdapter, const DXGKARG_RECOMMENDVIDPNTOPOLOGY *p)
{
    EG_TRACE("ddi RecommendVidPnTopology");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY;
}

static NTSTATUS APIENTRY EgGetScanLine(HANDLE hAdapter, DXGKARG_GETSCANLINE *p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (p->VidPnTargetId == 1u && g_DpEnable != 0u) {
        ULONG line = 0u;
        BOOLEAN inVb = FALSE;
        if (DbyDpGetScanLine(&line, &inVb)) {
            p->ScanLine = line;
            p->InVerticalBlank = inVb;
            return STATUS_SUCCESS;
        }
    }
    if (InterlockedCompareExchange(&g_Intf1State, 0, 0) == 1 && g_Intf1 != NULL &&
        g_Intf1Vtotal >= 1000u) {
        ULONG ln = READ_REGISTER_ULONG((volatile ULONG *)(g_Intf1 + EG_INTF_LINE_COUNT));
        p->InVerticalBlank = (ln >= EG_FB_H) ? TRUE : FALSE;
        p->ScanLine = (ln < EG_FB_H) ? ln : (EG_FB_H - 1u);
        return STATUS_SUCCESS;
    }
    {
        const ULONG64 frame = 10000000ull / EG_FB_HZ;
        ULONG64 t = KeQueryInterruptTime() % frame;
        p->InVerticalBlank = FALSE;
        p->ScanLine = (UINT)(t * EG_FB_H / frame);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryVidPnHWCapability(HANDLE hAdapter, DXGKARG_QUERYVIDPNHWCAPABILITY *p)
{
    EG_TRACE("ddi QueryVidPnHWCapability");
    UNREFERENCED_PARAMETER(hAdapter);
    RtlZeroMemory(&p->VidPnHWCaps, sizeof(p->VidPnHWCaps));
    p->VidPnHWCaps.DriverRotation = 1;
    p->VidPnHWCaps.DriverScaling  = 1;
    p->VidPnHWCaps.DriverCloning  = 1;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgStopDeviceAndReleasePostDisplayOwnership(PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt,
                                                                    PDXGK_DISPLAY_INFORMATION info)
{
    EG_TRACE("ddi StopDeviceAndReleasePostDisplayOwnership");
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;

    UNREFERENCED_PARAMETER(tgt);
    /* 0x0547 (D-C3): Stop display & DirectFlip threads BEFORE releasing CB7/FB0. */
    a->Started = FALSE;
    EgDirectFlipStop();
    EgDisplayStop(a);
    EgHwUnmapFb(&a->Hw);                    // D1b-5: the next owner gets the framebuffer alone
    EgMdssDirectReleaseProcess(NULL, 0);    // 0x0518: unpin CB7 direct scanout before restoring FB0
    EgFbFront0();                           // D1b-6b: ... and buffer 0 on screen
    EgStopWorker(a);
    RtlZeroMemory(info, sizeof(*info));
    info->Width = EG_FB_W;
    info->Height = EG_FB_H;
    info->Pitch = EG_FB_PITCH;
    info->ColorFormat = D3DDDIFMT_A8R8G8B8;
    info->PhysicAddress.QuadPart = (LONGLONG)EG_FB_PA;
    info->TargetId = 0;
    EgLog("disp: released post display ownership", 1);
    EgLogFlushNow();
    return STATUS_SUCCESS;
}

// Bugcheck screen: dxgkrnl draws into the framebuffer through these (any IRQL, no locks).
static NTSTATUS APIENTRY EgSystemDisplayEnable(PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt,
                                               PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags,
                                               UINT *width, UINT *height, D3DDDIFORMAT *format)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;

    UNREFERENCED_PARAMETER(tgt);
    UNREFERENCED_PARAMETER(flags);
    if (a == NULL || a->Fb == NULL) {
        return STATUS_UNSUCCESSFUL;
    }
    a->SystemDisplay = 1;
    EgHwUnmapFb(&a->Hw);                    // D1b-5: no GPU blit over the bugcheck screen
    if (g_FlipState == 1 && g_FbFront != 0) {
        EgFlipWrite(0);                     // D1b-6b: the bugcheck screen is drawn into buffer 0
    }
    *width = EG_FB_W;
    *height = EG_FB_H;
    *format = D3DDDIFMT_A8R8G8B8;
    return STATUS_SUCCESS;
}

static VOID APIENTRY EgSystemDisplayWrite(PVOID ctx, PVOID src, UINT srcWidth, UINT srcHeight,
                                          UINT srcStride, UINT x, UINT y)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    UINT row, w, h;

    if (a == NULL || a->Fb == NULL || src == NULL || x >= EG_FB_W || y >= EG_FB_H) {
        return;
    }
    w = (srcWidth > EG_FB_W - x) ? EG_FB_W - x : srcWidth;
    h = (srcHeight > EG_FB_H - y) ? EG_FB_H - y : srcHeight;
    for (row = 0; row < h; row++) {
        RtlCopyMemory((PUCHAR)a->Fb + (SIZE_T)(y + row) * EG_FB_PITCH + (SIZE_T)x * 4u,
                      (PUCHAR)src + (SIZE_T)row * srcStride, (SIZE_T)w * 4u);
    }
}

static NTSTATUS APIENTRY EgSetPointerPosition(HANDLE hAdapter, const DXGKARG_SETPOINTERPOSITION *p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetPointerShape(HANDLE hAdapter, const DXGKARG_SETPOINTERSHAPE *p)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;            // no hardware cursor: software cursor
}

/* 0x054E: Self-heal legacy UMD registry entries in AddDevice (ported from 6S Pro).
 * ONLY touches registry if UserModeDriverName is missing or contains legacy elishumd/d3d10umd. */
static BOOLEAN EgWideContainsAsciiI(const WCHAR *hay, ULONG hayLen, const CHAR *needle)
{
    ULONG nLen = 0u, i, j;
    if (hay == NULL || needle == NULL) {
        return FALSE;
    }
    while (needle[nLen] != '\0') {
        nLen++;
    }
    if (nLen == 0u || hayLen < nLen) {
        return FALSE;
    }
    for (i = 0u; i + nLen <= hayLen; i++) {
        BOOLEAN match = TRUE;
        for (j = 0u; j < nLen; j++) {
            WCHAR wc = hay[i + j];
            CHAR nc = needle[j];
            if (wc >= L'A' && wc <= L'Z') { wc = (WCHAR)(wc + 32); }
            if (nc >= 'A' && nc <= 'Z') { nc = (CHAR)(nc + 32); }
            if (wc != (WCHAR)(UCHAR)nc) {
                match = FALSE;
                break;
            }
        }
        if (match) {
            return TRUE;
        }
    }
    return FALSE;
}

static VOID EgMigrateLegacyUmdRegistry(PDEVICE_OBJECT pdo)
{
    HANDLE hKey = NULL;
    ULONG qBuf[128];
    ULONG retLen = 0u;
    UNICODE_STRING valName;
    BOOLEAN needMigrate = FALSE;

    if (pdo == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(pdo, PLUGPLAY_REGKEY_DRIVER, KEY_READ | KEY_WRITE, &hKey)) ||
        hKey == NULL) {
        return;
    }
    RtlInitUnicodeString(&valName, L"UserModeDriverName");
    RtlZeroMemory(qBuf, sizeof(qBuf));
    if (NT_SUCCESS(ZwQueryValueKey(hKey, &valName, KeyValuePartialInformation, qBuf, sizeof(qBuf), &retLen))) {
        const KEY_VALUE_PARTIAL_INFORMATION *kv = (const KEY_VALUE_PARTIAL_INFORMATION *)qBuf;
        const WCHAR *wdata = (const WCHAR *)kv->Data;
        ULONG wchars = kv->DataLength / sizeof(WCHAR);
        if (EgWideContainsAsciiI(wdata, wchars, "elishumd") ||
            EgWideContainsAsciiI(wdata, wchars, "d3d10umd")) {
            needMigrate = TRUE;
        }
    } else {
        needMigrate = TRUE;
    }
    if (needMigrate) {
        static const WCHAR kUmdArm64[] = L"dby_d3d11umd.dll\0dby_d3d11umd.dll\0dby_d3d11umd.dll\0dby_d3d11umd.dll\0";
        static const WCHAR kUmdX64[]   = L"dby_d3d11umd_x64.dll\0dby_d3d11umd_x64.dll\0dby_d3d11umd_x64.dll\0dby_d3d11umd_x64.dll\0";
        static const WCHAR kUmdWow[]   = L"dby_d3d11umd_x86.dll\0dby_d3d11umd_x86.dll\0dby_d3d11umd_x86.dll\0dby_d3d11umd_x86.dll\0";
        UNICODE_STRING vn;
        RtlInitUnicodeString(&vn, L"UserModeDriverName");
        (VOID)ZwSetValueKey(hKey, &vn, 0, REG_MULTI_SZ, (PVOID)kUmdArm64, sizeof(kUmdArm64));
        RtlInitUnicodeString(&vn, L"UserModeDriverNameX64");
        (VOID)ZwSetValueKey(hKey, &vn, 0, REG_MULTI_SZ, (PVOID)kUmdX64, sizeof(kUmdX64));
        RtlInitUnicodeString(&vn, L"UserModeDriverNameWow");
        (VOID)ZwSetValueKey(hKey, &vn, 0, REG_MULTI_SZ, (PVOID)kUmdWow, sizeof(kUmdWow));
        (VOID)ZwFlushKey(hKey);
        EgLog("add device: self-healed legacy UMD registry -> dby_d3d11umd.dll", 1);
    }
    ZwClose(hKey);
}

// ---- DDIs: device lifetime -------------------------------------------------------------
static NTSTATUS APIENTRY EgAddDevice(PDEVICE_OBJECT pdo, PVOID *ctx)
{
    EG_TRACE("ddi AddDevice");
    EG_ADAPTER *a = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_ADAPTER), EG_TAG);

    EgLog("add device", (ULONG_PTR)pdo);
    if (a == NULL) {
        return STATUS_NO_MEMORY;
    }
    g_AnyAdapter = a;
    a->Pdo = pdo;
    KeInitializeSpinLock(&a->QueueLock);
    if (g_Aperture == NULL) {               // W2b: 512 KB, zeroed, kept for the driver's life
        g_Aperture = ExAllocatePool2(POOL_FLAG_NON_PAGED, EG_APERTURE_PAGES * sizeof(ULONG), EG_TAG);
        EgLog("aperture map allocated", g_Aperture != NULL);
    }
    KeInitializeEvent(&a->WorkEvent, SynchronizationEvent, FALSE);
    EgMigrateLegacyUmdRegistry(pdo);
    DbyBltPoolInit();
    *ctx = a;
    return STATUS_SUCCESS;
}

static VOID EgExtIrqNotifyCallback(PVOID Context, PVOID Arg1, PVOID Arg2)
{
    EG_ADAPTER *a = (EG_ADAPTER *)Context;
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (a != NULL && a->Started) {
        a->Hw.HasIrq = TRUE;
        a->Hw.IrqArmed = FALSE;             // 0x0548 (S-C4): ISR masked 0x0038=0 (one-shot)
        InterlockedIncrement(&a->Hw.IrqCount);
        KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID EgExtIrqCtrlCallback(PVOID Context, PVOID Arg1, PVOID Arg2)
{
    EG_ADAPTER *a = (EG_ADAPTER *)Context;
    ULONG_PTR cmd = (ULONG_PTR)Arg1;
    UNREFERENCED_PARAMETER(Arg2);
    if (a != NULL && cmd == 2u) {
        a->Hw.HasIrq = TRUE;
        EgLog("start: external GSIV 332 irq bridge online", 1);
    }
}

static VOID EgIrqBridgeDisarm(EG_ADAPTER *a)
{
    if (a == NULL) {
        return;
    }
    if (a->Hw.IrqArmed && a->Hw.Gpu != NULL) {
        EgGpuWrite(&a->Hw, EG_RBBM_INT_0_MASK, 0u);
        a->Hw.IrqArmed = FALSE;
    }
    if (a->Hw.IrqCtrlCb != NULL) {
        ExNotifyCallback(a->Hw.IrqCtrlCb, (PVOID)(ULONG_PTR)0u, NULL);
    }
}

static VOID EgDpHpdCallback(PVOID ctx, BOOLEAN connected)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    DXGK_CHILD_STATUS cs;
    if (a == NULL || !a->Started || a->Dxgk.DxgkCbIndicateChildStatus == NULL) {
        return;
    }
    RtlZeroMemory(&cs, sizeof(cs));
    cs.Type = StatusConnection;
    cs.ChildUid = 1u;
    cs.HotPlug.Connected = connected;
    (VOID)a->Dxgk.DxgkCbIndicateChildStatus(a->Dxgk.DeviceHandle, &cs);
    EgLog("dp: HPD indicated to dxgkrnl", connected ? 1u : 0u);
}

static const GUID EG_GUID_CONSOLE_DISPLAY_STATE = {
    0x6FE69556u, 0x704Au, 0x47A0u, { 0x8Fu, 0x24u, 0xC2u, 0x8Du, 0x93u, 0x6Fu, 0xDAu, 0x47u }
};
static NTSTATUS EgConsoleDisplayCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context);

static NTSTATUS APIENTRY EgStartDevice(PVOID ctx, PDXGK_START_INFO start, PDXGKRNL_INTERFACE dxgk,
                                       PULONG sources, PULONG children)
{
    EG_TRACE("ddi StartDevice");
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    DXGK_DEVICE_INFO info;

    NTSTATUS st;

    a->StartInfo = *start;
    a->Dxgk = *dxgk;
    *sources = 0;                           // render only: no display
    *children = 0;
    // W1f: what dxgkrnl handed us (it stopped the adapter in the same tick in W1b and W1e,
    // without one QueryAdapterInfo call).
    EgLog("start: dxgkrnl interface size", dxgk->Size);
    EgLog("start: dxgkrnl interface version", dxgk->Version);
    EgLog("start: required dma queue entry", start->RequiredDmaQueueEntry);
    EgLog("start: adapter luid low", start->AdapterLuid.LowPart);
    st = a->Dxgk.DxgkCbGetDeviceInformation(a->Dxgk.DeviceHandle, &info);
    EgLog("start: get device information status", (ULONG)st);
    if (NT_SUCCESS(st)) {
        ULONG resCount = info.TranslatedResourceList != NULL ?
            info.TranslatedResourceList->List[0].PartialResourceList.Count : 0u;
        EgLog("start: translated resources", resCount);
        a->Hw.HasIrq = FALSE;
        a->Hw.IrqArmed = FALSE;
        if (info.TranslatedResourceList != NULL) {
            PCM_PARTIAL_RESOURCE_LIST prl = &info.TranslatedResourceList->List[0].PartialResourceList;
            ULONG ri;
            for (ri = 0; ri < prl->Count; ri++) {
                if (prl->PartialDescriptors[ri].Type == CmResourceTypeInterrupt) {
                    a->Hw.HasIrq = TRUE;
                    EgLog("start: hw gpu irq vector", prl->PartialDescriptors[ri].u.Interrupt.Vector);
                    break;
                }
            }
        }
    }
    {
        UNICODE_STRING uNotify, uCtrl;
        OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&uNotify, L"\\Callback\\DbyGpuIrqNotify");
        InitializeObjectAttributes(&oa, &uNotify, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&a->Hw.IrqNotifyCb, &oa, TRUE, TRUE)) && a->Hw.IrqNotifyCb != NULL) {
            a->Hw.IrqNotifyReg = ExRegisterCallback(a->Hw.IrqNotifyCb, EgExtIrqNotifyCallback, a);
        }
        RtlInitUnicodeString(&uCtrl, L"\\Callback\\DbyGpuIrqCtrl");
        InitializeObjectAttributes(&oa, &uCtrl, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&a->Hw.IrqCtrlCb, &oa, TRUE, TRUE)) && a->Hw.IrqCtrlCb != NULL) {
            a->Hw.IrqCtrlReg = ExRegisterCallback(a->Hw.IrqCtrlCb, EgExtIrqCtrlCallback, a);
            /* Probe if dbygpu_irq.sys is already started */
            ExNotifyCallback(a->Hw.IrqCtrlCb, (PVOID)(ULONG_PTR)3u, NULL);
        }
    }
    if (a->WorkerThread == NULL) {
        OBJECT_ATTRIBUTES oa;
        HANDLE h;
        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        a->WorkerStop = 0;
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                            EgWorker, a))) {
            ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode,
                                      &a->WorkerThread, NULL);
            ZwClose(h);
        }
    }
    {
        // W2b6: dxgkrnl's SoftGPU flag (FDO extension +0xA84, from "SoftGPUAdapter"); 1 means
        // DxgkCbSynchronizeExecution will run our routine (see EgSync).
        // G1: the FDO extension (+0xA84) is no longer read (22621 layout only).
        EgLog("start: G1 build (no dxgkrnl private reads)", 1);
    }
    a->Started = TRUE;
    EgGicInit();
    // D1b: display only when DisplayEnable = 1 and the framebuffer mapped.
    EgDisplayStart(a);
    if (a->Display) {
        if (g_DpEnable != 0u) {
            (VOID)DbyDpStart(a, EgDpHpdCallback);
            *sources = 2;
            *children = 2;
            EgLog("START DEVICE OK (render + display: 2 sources, 2 targets [DSI + USB-C DP])", 2);
        } else {
            *sources = 1;
            *children = 1;
            EgLog("START DEVICE OK (render + display: 1 source, 1 target)", 1);
        }
    } else {
        EgLog("START DEVICE OK (render only)", 1);
    }
    a->ConsolePowerCbReg = NULL;
    {
        NTSTATUS cbSt = PoRegisterPowerSettingCallback(
            NULL, &EG_GUID_CONSOLE_DISPLAY_STATE, EgConsoleDisplayCb, a, &a->ConsolePowerCbReg);
        EgLog("start: console display power cb", (ULONG)cbSt);
    }
    EgLogFlushNow();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgStopDevice(PVOID ctx)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    EG_TRACE("ddi StopDevice");
    EgLog("stop device", 0);
    EgLogFlushNow();
    EgIrqBridgeDisarm(a);
    if (a != NULL) {
        if (a->ConsolePowerCbReg != NULL) {
            PoUnregisterPowerSettingCallback(a->ConsolePowerCbReg);
            a->ConsolePowerCbReg = NULL;
        }
        if (a->Hw.IrqNotifyReg != NULL) { ExUnregisterCallback(a->Hw.IrqNotifyReg); a->Hw.IrqNotifyReg = NULL; }
        if (a->Hw.IrqCtrlReg != NULL)   { ExUnregisterCallback(a->Hw.IrqCtrlReg);   a->Hw.IrqCtrlReg = NULL; }
        if (a->Hw.IrqNotifyCb != NULL)  { ObDereferenceObject(a->Hw.IrqNotifyCb);   a->Hw.IrqNotifyCb = NULL; }
        if (a->Hw.IrqCtrlCb != NULL)    { ObDereferenceObject(a->Hw.IrqCtrlCb);     a->Hw.IrqCtrlCb = NULL; }
    }
    /* 0x0547 (D-C3/W-M9): Correct teardown order: mark stopped -> stop flip/display threads ->
     * unpin CB7 & revert to FB0 -> Dpu6MpoCleanup -> stop worker. */
    if (a != NULL) {
        a->Started = FALSE;
    }
    EgDirectFlipStop();
    EgGicCleanup();
    DbyDpStop();                            // 0x054F: stop USB-C DP poll thread & unmap DP MMIO
    EgDisplayStop((EG_ADAPTER *)ctx);       // D1b
    EgHwUnmapFb(&((EG_ADAPTER *)ctx)->Hw);  // D1b-5
    EgMdssDirectReleaseProcess(NULL, 0);    // 0x0518: unpin CB7 direct scanout before restoring FB0
    EgFbFront0();                           // D1b-6b
    /* 0x054A (D-C3): Restore ABL's original APPS SMMU S2CR, free MDSS L1/L2/L3/MPO3 tables, and delete g_FlipTimer. */
    if (g_AppsSmmu != NULL && g_MdssSmmuStage1 != 0) {
        ULONG n, sl, bk, l2i;
        InterlockedExchange(&g_MdssSmmuStage1, 0);
        g_MdssMpoL3Ready = FALSE;
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0C00u + 4u * g_MdssSmmuSlot), g_MdssSmmuOrigS2cr);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x007Cu), 0); // TLBIALLNSNH
        WRITE_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0070u), 0); // TLBGSYNC
        for (n = 0; n < 100000u; n++) {
            if ((READ_REGISTER_ULONG((volatile ULONG *)(g_AppsSmmu + 0x0074u)) & 1u) == 0) {
                break;
            }
        }
        for (sl = 0; sl < DPU6_MPO_MAX_PLANES; sl++) {
            for (bk = 0; bk < 2u; bk++) {
                for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                    if (g_MdssMpoL3Va[sl][bk][l2i] != NULL) {
                        MmFreeContiguousMemory(g_MdssMpoL3Va[sl][bk][l2i]);
                        g_MdssMpoL3Va[sl][bk][l2i] = NULL;
                    }
                }
            }
        }
        for (sl = 0; sl < EG_MDSS_DIRECT_SLOTS; sl++) {
            for (l2i = 0; l2i < EG_MDSS_DIRECT_L2_COUNT; l2i++) {
                if (g_MdssL3Va[sl][l2i] != NULL) {
                    MmFreeContiguousMemory(g_MdssL3Va[sl][l2i]);
                    g_MdssL3Va[sl][l2i] = NULL;
                }
            }
        }
        if (g_MdssL2Va != NULL) { MmFreeContiguousMemory(g_MdssL2Va); g_MdssL2Va = NULL; }
        if (g_MdssL1Va != NULL) { MmFreeContiguousMemory(g_MdssL1Va); g_MdssL1Va = NULL; }
        MmUnmapIoSpace((PVOID)g_AppsSmmu, EG_APPS_SMMU_SZ);
        g_AppsSmmu = NULL;
    }
    if (g_FlipTimer != NULL) {
        ExDeleteTimer(g_FlipTimer, TRUE, FALSE, NULL);
        g_FlipTimer = NULL;
    }
    A650PreemptCleanup(&((EG_ADAPTER *)ctx)->Hw.Preempt);
    Dpu6MpoCleanup(&g_Dpu6Mpo);
    EgStopWorker((EG_ADAPTER *)ctx);
    EgLogFlushNow();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgRemoveDevice(PVOID ctx)
{
    EG_TRACE("ddi RemoveDevice");
    // W1d: the adapter block is kept (leaked) - rules out a late dxgkrnl callback touching
    // freed memory, a candidate for the boot-time bluescreen of W1c's first boot.
    EgDisplayStop((EG_ADAPTER *)ctx);       // D1b
    EgStopWorker((EG_ADAPTER *)ctx);        // in case Remove comes without Stop
    EgLog("remove device", 0);
    EgLogFlushNow();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDispatchIoRequest(PVOID ctx, ULONG vidPnSourceId, PVIDEO_REQUEST_PACKET vrp)
{
    EG_TRACE("ddi DispatchIoRequest");
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(vidPnSourceId);
    UNREFERENCED_PARAMETER(vrp);
    return STATUS_NOT_SUPPORTED;
}

// GPU0 _CRS interrupts, in order: GSIV 115 (MDSS), 332 (GPU), 206, 207 (video).  W1 enables
// none of them; this only counts, so a storm left armed by firmware shows in the log.
static volatile LONG g_IsrCount[8];

static BOOLEAN APIENTRY EgInterruptRoutine(PVOID ctx, ULONG messageNumber)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    LONG n;

    if (a != NULL && a->Hw.HasIrq && a->Hw.Gpu != NULL && a->Started) {
        ULONG status = EgGpuRead(&a->Hw, EG_RBBM_INT_0_STATUS);
        ULONG handled = status & (EG_RBBM_INT_CP_CACHE_FLUSH_TS | EG_RBBM_INT_CP_SW | EG_RBBM_INT_FAULT_MASK);
        if (handled != 0u) {
            EgGpuWrite(&a->Hw, EG_RBBM_INT_CLEAR_CMD, handled);
            if ((handled & EG_RBBM_INT_FAULT_MASK) != 0u) {
                static volatile LONG s_FaultIrqLog = 0;
                if (InterlockedIncrement(&s_FaultIrqLog) <= 16) {
                    EgLog("isr: RBBM/CP FAULT status", handled);
                }
                if ((handled & (EG_RBBM_INT_CP_HW_ERROR | EG_RBBM_INT_CP_PROTECTED_ERR | EG_RBBM_INT_CP_AHB_ERROR)) != 0u &&
                    a->TdrRecovered < 3u) {
                    InterlockedExchange(&a->NeedHwReset, 1);
                }
            }
            if ((handled & EG_RBBM_INT_CP_CACHE_FLUSH_TS) != 0u) {
                InterlockedIncrement(&a->Hw.IrqCount);
            }
            if (a->Dxgk.DxgkCbQueueDpc != NULL) {
                a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
            }
            return TRUE;
        }
    }

    n = InterlockedIncrement(&g_IsrCount[messageNumber & 7u]);
    if (n <= 4 || n == 1000 || n == 100000) {
        EgLog("isr message", messageNumber);
        EgLog("  count", (ULONG)n);
    }
    return FALSE;
}

static VOID APIENTRY EgDpcRoutine(PVOID ctx)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    static volatile LONG calls;
    LONG n;

    if (a != NULL && a->Hw.HasIrq) {
        KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    }
    n = InterlockedIncrement(&calls);
    if (n <= 12) {
        EgLog("dpc routine called, n", (ULONG)n);
    }
    a->Dxgk.DxgkCbNotifyDpc(a->Dxgk.DeviceHandle);
    if (n <= 12) {
        EgLog("dpc routine: notify dpc returned, n", (ULONG)n);
    }
}

static NTSTATUS APIENTRY EgQueryChildRelations(PVOID ctx, PDXGK_CHILD_DESCRIPTOR rel, ULONG size)
{
    EG_TRACE("ddi QueryChildRelations");
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    ULONG childCount;
    ULONG needSize;

    // D1b/0x054F: Child 0 = internal DSI panel, Child 1 = external USB-C DP (when DpEnable=1).
    if (a == NULL || !a->Display) {
        return STATUS_SUCCESS;
    }
    childCount = (g_DpEnable != 0u) ? 2u : 1u;
    needSize = (childCount + 1u) * (ULONG)sizeof(DXGK_CHILD_DESCRIPTOR);
    if (rel == NULL || size < childCount * (ULONG)sizeof(DXGK_CHILD_DESCRIPTOR)) {
        EgLog("disp: child relations buffer too small", size);
        return STATUS_BUFFER_TOO_SMALL;
    }
    RtlZeroMemory(rel, (size >= needSize) ? needSize : size);
    rel[0].ChildDeviceType = TypeVideoOutput;
    rel[0].ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
    rel[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
    rel[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    rel[0].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
    rel[0].AcpiUid = 0;
    rel[0].ChildUid = 0;
    if (childCount >= 2u) {
        rel[1].ChildDeviceType = TypeVideoOutput;
        rel[1].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
        rel[1].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
        rel[1].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        rel[1].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        rel[1].AcpiUid = 1;
        rel[1].ChildUid = 1;
    }
    EgLog("disp: child relations reported", childCount);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryChildStatus(PVOID ctx, PDXGK_CHILD_STATUS status, BOOLEAN nonDestructive)
{
    EG_TRACE("ddi QueryChildStatus");
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;

    UNREFERENCED_PARAMETER(nonDestructive);
    if (a == NULL || !a->Display || status == NULL) {
        return STATUS_NOT_SUPPORTED;
    }
    if (status->ChildUid == 1u && g_DpEnable != 0u) {
        if (status->Type == StatusConnection) {
            status->HotPlug.Connected = DbyDpIsConnected();
            return STATUS_SUCCESS;
        }
        return STATUS_NOT_SUPPORTED;
    }
    if (status->ChildUid != 0) {
        return STATUS_NOT_SUPPORTED;
    }
    switch (status->Type) {
    case StatusConnection:
        status->HotPlug.Connected = TRUE;
        return STATUS_SUCCESS;
    case StatusRotation:
        status->Rotation.Angle = 0;
        return STATUS_SUCCESS;
    default:
        EgLog("disp: child status type not handled", status->Type);
        return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS APIENTRY EgQueryDeviceDescriptor(PVOID ctx, ULONG childUid, PDXGK_DEVICE_DESCRIPTOR d)
{
    EG_TRACE("ddi QueryDeviceDescriptor");
    UNREFERENCED_PARAMETER(ctx);
    if (childUid == 1u && g_DpEnable != 0u && d != NULL && d->DescriptorBuffer != NULL &&
        d->DescriptorLength >= 128u && DbyDpIsConnected()) {
        UCHAR edid[256];
        ULONG edidLen = 0;
        if (DbyDpGetEdid(edid, sizeof(edid), &edidLen) && d->DescriptorOffset < edidLen) {
            ULONG avail = edidLen - d->DescriptorOffset;
            ULONG copyLen = (d->DescriptorLength < avail) ? d->DescriptorLength : avail;
            RtlCopyMemory(d->DescriptorBuffer, edid + d->DescriptorOffset, copyLen);
            return STATUS_SUCCESS;
        }
    }
    return STATUS_MONITOR_NO_DESCRIPTOR;
}

static NTSTATUS APIENTRY EgSetPowerState(PVOID ctx, ULONG uid, DEVICE_POWER_STATE dstate, POWER_ACTION action)
{
    EG_ADAPTER *a = (EG_ADAPTER *)ctx;
    EG_TRACE("ddi SetPowerState");
    UNREFERENCED_PARAMETER(action);
    EgLog("set power state uid", uid);
    EgLog("set power state D", dstate);
    if (uid == 0u || uid == DISPLAY_ADAPTER_HW_ID) {
        if (dstate >= PowerDeviceD3) {
            if (a != NULL) {
                InterlockedExchange(&a->PowerSuspended, 1);
                if (uid == DISPLAY_ADAPTER_HW_ID) {
                    EgIrqBridgeDisarm(a);
                }
            }
            if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                // 0x053F/0x0547 (D-M3): Guard D3 restore with g_DfpBusy and clear full MPO/Direct state.
                EgMdssDirectReleaseProcess(NULL, 0);
                if (g_Dpu6Mpo.Initialized && g_Dpu6Mpo.MultiPlaneEngaged &&
                    InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
                    Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, (ULONG)EG_FB_PA);
                    InterlockedExchange(&g_DfpBusy, 0);
                }
                {
                    KIRQL dfpIrql;
                    EgDfpEnsureWriteLock();
                    KeAcquireSpinLock(&g_DfpWriteLock, &dfpIrql);
                    RtlZeroMemory(g_MpoLayers, sizeof(g_MpoLayers));
                    InterlockedExchange(&g_DfpIsMpoMulti, 0);
                    g_DfpMpoCount = 0u;
                    KeReleaseSpinLock(&g_DfpWriteLock, dfpIrql);
                }
                EgFbFront0();
                InterlockedExchange(&g_MdssDirectMode, 0);
                InterlockedExchange(&g_MdssDirectArmed, 0);
                InterlockedExchange(&g_MdssDirectArmSeq, 0);
                InterlockedExchange(&g_MdssDirectArmedPidValid, 0);
                InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
                InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
                g_MdssDirectArmedAddr = 0;
                g_MdssDirectLatchedAddr = 0;
                if (a != NULL) {
                    ULONG k;
                    InterlockedExchange(&a->MpoActive, 0);
                    for (k = 0; k < DPU6_MPO_MAX_PLANES; k++) {
                        InterlockedExchange64(&a->MpoPendingPresentIds[k], 0);
                        InterlockedExchange64(&a->MpoLatchedPresentIds[k], 0);
                    }
                }
                if (a != NULL && a->Fb != NULL && a->SystemDisplay == 0) {
                    RtlZeroMemory((PVOID)a->Fb, EG_FB_SIZE);
                    KeMemoryBarrier();
                }
            }
            InterlockedExchange(&g_DisplayBlank, 1);
            EgBlSetPower(0u);
            if (uid == DISPLAY_ADAPTER_HW_ID) {
                if (g_DpEnable != 0u && KeGetCurrentIrql() == PASSIVE_LEVEL && DbyDpIsStreamActive()) {
                    DbyDpDisableStream();
                }
                GmuDcvsSetSuspended(TRUE);
            } else if (!DbyDpIsStreamActive()) {
                /* 0x0552: Only suspend GMU DCVS when Target 1 (USB-C DP) is NOT active
                 * ("Second screen only" puts Target 0 into D3 while Target 1 needs live GPU). */
                GmuDcvsSetSuspended(TRUE);
            }
        } else if (dstate == PowerDeviceD0) {
            if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                EgMdssSmmuEnsureActive();
            }
            InterlockedExchange(&g_MdssDirectArmed, 0);
            InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
            InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
            if (a != NULL) {
                InterlockedExchange(&a->PowerSuspended, 0);
                InterlockedExchange(&a->CopiedSeq, a->PrimarySeq - 1);
                /* 0x0549 (G-C6): On D3->D0 wake, verify CP SQE survived GX collapse; if reset,
                 * trigger worker-serialized GpuCpHardReset before resuming GPU execution. */
                if (a->Hw.Attached && a->Hw.Gpu != NULL && !a->Hw.Broken &&
                    EgGpuRead(&a->Hw, 0x0808u) == 0u) {
                    EgLog("power D0: CP_SQE_CNTL=0 after wake, scheduling GpuCpHardReset", 1);
                    InterlockedExchange(&a->NeedHwReset, 1);
                }
            }
            GmuDcvsSetSuspended(FALSE);
            /* 0x0552: Match 6S Pro S0ix anti-flash: keep panel blank until Target 0 is attached & visible. */
            if (a == NULL ||
                (InterlockedCompareExchange(&a->Tgt0Detached, 0, 0) == 0 &&
                 InterlockedCompareExchange(&a->Visible, 0, 0) != 0)) {
                InterlockedExchange(&g_DisplayBlank, 0);
                EgBlSetPower(1u);
            }
            if (a != NULL && a->Display && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
                KeSetEvent(&a->DisplayWake, 0, FALSE);
                KeSetEvent(&a->WorkEvent, 0, FALSE);
            }
        }
    } else if (uid == 1u && g_DpEnable != 0u) {
        /* 0x0552: Independent Target 1 (USB-C DP) D3/D0 power management (6S Pro parity). */
        if (dstate >= PowerDeviceD3) {
            if (KeGetCurrentIrql() == PASSIVE_LEVEL && DbyDpIsStreamActive()) {
                DbyDpDisableStream();
            }
            if (InterlockedCompareExchange(&g_DisplayBlank, 0, 0) != 0) {
                GmuDcvsSetSuspended(TRUE);
            }
        } else if (dstate == PowerDeviceD0) {
            GmuDcvsSetSuspended(FALSE);
            if (KeGetCurrentIrql() == PASSIVE_LEVEL && DbyDpIsConnected() && !DbyDpIsStreamActive()) {
                DBY_DP_TIMING dpt;
                DbyDpGetActiveTiming(&dpt);
                if (dpt.Width >= 640u && dpt.Height >= 480u) {
                    (VOID)DbyDpEnableStream(dpt.Width, dpt.Height, dpt.RefreshHz);
                }
            }
            if (a != NULL && a->Display && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
                InterlockedExchange(&a->DpCopiedSeq, a->DpPrimarySeq - 1);
                KeSetEvent(&a->DisplayWake, 0, FALSE);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgNotifyAcpiEvent(PVOID ctx, DXGK_EVENT_TYPE type, ULONG ev, PVOID arg, PULONG req)
{
    EG_TRACE("ddi NotifyAcpiEvent");
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(type);
    UNREFERENCED_PARAMETER(ev);
    UNREFERENCED_PARAMETER(arg);
    *req = 0;
    return STATUS_SUCCESS;
}

static VOID APIENTRY EgResetDevice(PVOID ctx)
{
    EG_TRACE("ddi ResetDevice");
    UNREFERENCED_PARAMETER(ctx);
}

static VOID EgStopLogThread(VOID)
{
    // W1f: the log thread must be gone before the image is unmapped (W1e bluescreen).
    InterlockedExchange(&g_LogStop, 1);
    KeSetEvent(&g_LogWake, 0, FALSE);
    if (g_LogThreadObj != NULL) {
        KeWaitForSingleObject(g_LogThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_LogThreadObj);
        g_LogThreadObj = NULL;
    }
}

static VOID APIENTRY EgUnload(VOID)
{
    EG_TRACE("ddi Unload");
    EgLog("ddi unload", 1);
    EgStopLogThread();
}

static PDRIVER_UNLOAD g_DxgkDriverUnload;  // G4a: dxgkrnl's routine, called from ours

static VOID EgDriverUnload(PDRIVER_OBJECT driver)
{
    EgLog("driver unload", 1);
    EgLogFlushNow();
    if (g_DxgkDriverUnload != NULL) {
        g_DxgkDriverUnload(driver);         // calls DxgkDdiUnload when an adapter existed
    }
    if (g_AnyAdapter != NULL) {             // G4b: threads/timer of an adapter never stopped/removed
        EgDisplayStop((EG_ADAPTER *)g_AnyAdapter);
        EgStopWorker((EG_ADAPTER *)g_AnyAdapter);
        EgLog("driver unload: adapter threads stopped", 1);
    }
    EgBootStop();                           // B1: bring-up / DDR threads (they log through EgLog)
    DbyDpStop();                            // 0x054F: stop USB-C DP poll thread
    DbyBltPoolStop();                       // 0x054E: stop 4-thread parallel NEON Blt workers
    EgLog("driver unload done", 1);
    EgStopLogThread();                     // no-op if EgUnload already did it (then the file lacks the last lines)
}

// G4b: count elishrgpu loads in this boot in a volatile subkey of the service key.
static VOID EgCountLoad(PUNICODE_STRING registry)
{
    WCHAR buf[300];
    UNICODE_STRING path, name = RTL_CONSTANT_STRING(L"Loads");
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG disp, n = 0, got;
    UCHAR info[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    NTSTATUS st;

    g_LoadNo = 1;
    if (registry == NULL || registry->Buffer == NULL || registry->Length + 32u * sizeof(WCHAR) > sizeof(buf)) {
        return;
    }
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    RtlCopyUnicodeString(&path, registry);
    if (!NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\BootVolatile"))) {
        return;
    }
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateKey(&key, KEY_QUERY_VALUE | KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp);
    if (!NT_SUCCESS(st)) {
        EgLog("load count: key status", (ULONG)st);
        return;
    }
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(info), &got)) &&
        ((PKEY_VALUE_PARTIAL_INFORMATION)info)->Type == REG_DWORD) {
        n = *(ULONG *)((PKEY_VALUE_PARTIAL_INFORMATION)info)->Data;
    }
    n++;
    ZwSetValueKey(key, &name, 0, REG_DWORD, &n, sizeof(n));
    ZwClose(key);
    g_LoadNo = n;
}

// 0x054C: Native Windows Brightness DDI backed by \DosDevices\DbyBacklight IOCTLs
// (matching 6S Pro disp.c DXGK_BRIGHTNESS_INTERFACE_2 + DXGK_BRIGHTNESS_INTERFACE parity).
#define EG_IOCTL_DBYBL_GET_INFO     0x00222000u
#define EG_IOCTL_DBYBL_SET_PERCENT  0x00222004u
#define EG_IOCTL_DBYBL_SET_POWER    0x00222008u

typedef struct _EG_DBYBL_INFO {
    ULONG ChipAddr;
    ULONG ChipType;
    ULONG MaxLevel;
    ULONG MinLevel;
    ULONG CurLevel;
    ULONG Percent;
    ULONG BlOff;
    ULONG RawCtrl;
} EG_DBYBL_INFO;

static const GUID EG_GUID_BRIGHTNESS_1 = {
    0xF5019D6Au, 0xA8E4u, 0x4412u, { 0xB1u, 0x02u, 0x40u, 0xD4u, 0x84u, 0x8Au, 0x2Du, 0x4Fu }
};
static const GUID EG_GUID_BRIGHTNESS_2 = {
    0x148A3C98u, 0x0ECDu, 0x465Au, { 0xB6u, 0x34u, 0xB0u, 0x5Fu, 0x19u, 0x5Fu, 0x77u, 0x39u }
};

static BOOLEAN EgBlSendIoctl(ULONG ioctl, PVOID inBuf, ULONG inLen, PVOID outBuf, ULONG outLen)
{
    UNICODE_STRING devName = RTL_CONSTANT_STRING(L"\\DosDevices\\DbyBacklight");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    InitializeObjectAttributes(&oa, &devName, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&hFile, GENERIC_READ | GENERIC_WRITE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st) || hFile == NULL) {
        return FALSE;
    }
    st = ZwDeviceIoControlFile(hFile, NULL, NULL, NULL, &iosb, ioctl, inBuf, inLen, outBuf, outLen);
    ZwClose(hFile);
    return NT_SUCCESS(st);
}

static VOID EgBlSetPower(ULONG on)
{
    if (g_NativeBrightness == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    (VOID)EgBlSendIoctl(EG_IOCTL_DBYBL_SET_POWER, &on, sizeof(on), NULL, 0);
    if (on != 0u) {
        ULONG pct = (ULONG)InterlockedCompareExchange(&g_BrightnessPct, 0, 0);
        if (pct <= 100u) {
            (VOID)EgBlSendIoctl(EG_IOCTL_DBYBL_SET_PERCENT, &pct, sizeof(pct), NULL, 0);
        }
    }
}

/* 0x0553: Console display power state callback (GUID_CONSOLE_DISPLAY_STATE). */
static NTSTATUS EgConsoleDisplayCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
{
    EG_ADAPTER *a = (EG_ADAPTER *)Context;
    ULONG st;

    UNREFERENCED_PARAMETER(SettingGuid);
    if (a == NULL || Value == NULL || ValueLength < sizeof(ULONG) || !a->Started) {
        return STATUS_SUCCESS;
    }
    st = *(const ULONG *)Value;
    EgLog("power: console display state", st);
    if (st == 0u) {
        InterlockedExchange(&g_DisplayBlank, 1);
        EgBlSetPower(0u);
        if (!DbyDpIsStreamActive()) {
            GmuDcvsSetSuspended(TRUE);
        }
    } else {
        GmuDcvsSetSuspended(FALSE);
        if (InterlockedCompareExchange(&a->Tgt0Detached, 0, 0) == 0 &&
            InterlockedCompareExchange(&a->Visible, 0, 0) != 0) {
            InterlockedExchange(&g_DisplayBlank, 0);
            EgBlSetPower(1u);
            if (a->Display && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
                KeSetEvent(&a->DisplayWake, 0, FALSE);
            }
        }
    }
    return STATUS_SUCCESS;
}

static VOID EgBlSyncInitialPct(VOID)
{
    EG_DBYBL_INFO info;
    if (InterlockedCompareExchange(&g_BrightnessSynced, 1, 0) != 0) {
        return;
    }
    RtlZeroMemory(&info, sizeof(info));
    if (EgBlSendIoctl(EG_IOCTL_DBYBL_GET_INFO, NULL, 0, &info, sizeof(info)) && info.Percent <= 100u) {
        InterlockedExchange(&g_BrightnessPct, (LONG)info.Percent);
        EgLog("disp: DbyBacklight initial pct", info.Percent);
    }
}

static VOID APIENTRY EgBrightnessRef(PVOID Context)   { UNREFERENCED_PARAMETER(Context); }
static VOID APIENTRY EgBrightnessDeref(PVOID Context) { UNREFERENCED_PARAMETER(Context); }

static NTSTATUS APIENTRY EgGetPossibleBrightness(PVOID Context, ULONG BufferSize, PUCHAR LevelCount, PUCHAR BrightnessLevels)
{
    ULONG i;
    UNREFERENCED_PARAMETER(Context);
    if (LevelCount == NULL || BrightnessLevels == NULL || BufferSize < 101u) {
        return STATUS_INVALID_PARAMETER;
    }
    for (i = 0u; i <= 100u; i++) {
        BrightnessLevels[i] = (UCHAR)i;
    }
    *LevelCount = 101u;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetBrightness(PVOID Context, UCHAR Brightness)
{
    static volatile LONG s_LogCnt = 0;
    ULONG pct = (Brightness > 100u) ? 100u : (ULONG)Brightness;
    UNREFERENCED_PARAMETER(Context);
    InterlockedExchange(&g_BrightnessPct, (LONG)pct);
    if (InterlockedIncrement(&s_LogCnt) <= 32) {
        EgLog("disp: SetBrightness pct", pct);
    }
    if (InterlockedCompareExchange(&g_DisplayBlank, 0, 0) != 0) {
        return STATUS_SUCCESS;
    }
    (VOID)EgBlSendIoctl(EG_IOCTL_DBYBL_SET_PERCENT, &pct, sizeof(pct), NULL, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetBrightness(PVOID Context, PUCHAR Brightness)
{
    UNREFERENCED_PARAMETER(Context);
    if (Brightness == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    EgBlSyncInitialPct();
    *Brightness = (UCHAR)InterlockedCompareExchange(&g_BrightnessPct, 0, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetBrightnessCaps(PVOID Context, DXGK_BRIGHTNESS_CAPS *BrightnessCaps)
{
    UNREFERENCED_PARAMETER(Context);
    if (BrightnessCaps == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    BrightnessCaps->Value = 0u;
    BrightnessCaps->SmoothBrightness = 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetBrightnessState(PVOID Context, DXGK_BRIGHTNESS_STATE *BrightnessState)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BrightnessState);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetBacklightOptimization(PVOID Context, DXGK_BACKLIGHT_OPTIMIZATION_LEVEL OptimizationLevel)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(OptimizationLevel);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetBacklightReduction(PVOID Context, DXGK_BACKLIGHT_INFO *BacklightInfo)
{
    LONG pct;
    ULONG i;
    UNREFERENCED_PARAMETER(Context);
    if (BacklightInfo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    pct = InterlockedCompareExchange(&g_BrightnessPct, 0, 0);
    BacklightInfo->BacklightUsersetting = (USHORT)pct;
    BacklightInfo->BacklightEffective = (USHORT)pct;
    for (i = 0u; i < 256u; i++) {
        USHORT v = (USHORT)((i * 65535u) / 255u);
        BacklightInfo->GammaRamp.Red[i] = v;
        BacklightInfo->GammaRamp.Green[i] = v;
        BacklightInfo->GammaRamp.Blue[i] = v;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryInterface(PVOID ctx, PQUERY_INTERFACE qi)
{
    EG_TRACE("ddi QueryInterface");
    if (g_NativeBrightness == 0u || qi == NULL || qi->InterfaceType == NULL || qi->Interface == NULL) {
        return STATUS_NOT_SUPPORTED;
    }
    if (RtlCompareMemory(qi->InterfaceType, &EG_GUID_BRIGHTNESS_2, sizeof(GUID)) == sizeof(GUID)) {
        DXGK_BRIGHTNESS_INTERFACE_2 *b2 = (DXGK_BRIGHTNESS_INTERFACE_2 *)qi->Interface;
        if (qi->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_2 || qi->Size < sizeof(*b2)) {
            return STATUS_NOT_SUPPORTED;
        }
        b2->Size = sizeof(*b2);
        b2->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        b2->Context = ctx;
        b2->InterfaceReference = EgBrightnessRef;
        b2->InterfaceDereference = EgBrightnessDeref;
        b2->GetPossibleBrightness = EgGetPossibleBrightness;
        b2->SetBrightness = EgSetBrightness;
        b2->GetBrightness = EgGetBrightness;
        b2->GetBrightnessCaps = EgGetBrightnessCaps;
        b2->SetBrightnessState = EgSetBrightnessState;
        b2->SetBacklightOptimization = EgSetBacklightOptimization;
        b2->GetBacklightReduction = EgGetBacklightReduction;
        EgBlSyncInitialPct();
        EgLog("disp: QueryInterface BRIGHTNESS_2 -> OK", 1);
        return STATUS_SUCCESS;
    }
    if (RtlCompareMemory(qi->InterfaceType, &EG_GUID_BRIGHTNESS_1, sizeof(GUID)) == sizeof(GUID)) {
        DXGK_BRIGHTNESS_INTERFACE *b1 = (DXGK_BRIGHTNESS_INTERFACE *)qi->Interface;
        if (qi->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1 || qi->Size < sizeof(*b1)) {
            return STATUS_NOT_SUPPORTED;
        }
        b1->Size = sizeof(*b1);
        b1->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
        b1->Context = ctx;
        b1->InterfaceReference = EgBrightnessRef;
        b1->InterfaceDereference = EgBrightnessDeref;
        b1->GetPossibleBrightness = EgGetPossibleBrightness;
        b1->SetBrightness = EgSetBrightness;
        b1->GetBrightness = EgGetBrightness;
        EgBlSyncInitialPct();
        EgLog("disp: QueryInterface BRIGHTNESS_1 -> OK", 1);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}

static VOID APIENTRY EgControlEtwLogging(BOOLEAN enable, ULONG flags, UCHAR level)
{
    EG_TRACE("ddi ControlEtwLogging");
    UNREFERENCED_PARAMETER(enable);
    UNREFERENCED_PARAMETER(flags);
    UNREFERENCED_PARAMETER(level);
}

// ---- QueryAdapterInfo ------------------------------------------------------------------
// dxgkrnl's buffer may be smaller (no tail padding, older layout) or larger than our struct:
// zero it and copy what fits.
static VOID EgCopyOut(const DXGKARG_QUERYADAPTERINFO *q, const VOID *src, SIZE_T size)
{
    if (q->OutputDataSize != size) {
        EgLog("qai out size differs, ours", (ULONG)size);
    }
    RtlZeroMemory(q->pOutputData, q->OutputDataSize);
    RtlCopyMemory(q->pOutputData, src, min((SIZE_T)q->OutputDataSize, size));
}

#define EG_IS_PERF_QAI(t)   ((ULONG)(t) >= 24u && (ULONG)(t) <= 26u)

static NTSTATUS EgQueryAdapterInfoInner(HANDLE hAdapter, const DXGKARG_QUERYADAPTERINFO *q)
{

    switch (q->Type) {
    case DXGKQAITYPE_UMDRIVERPRIVATE: {
        // W3: turnip asks for struct elish_adapter_info; eltest still asks for 12 bytes.
        if (q->OutputDataSize >= sizeof(struct elish_adapter_info)) {
            struct elish_adapter_info *o = (struct elish_adapter_info *)q->pOutputData;
            RtlZeroMemory(o, sizeof(*o));
            o->magic = 'ELGP';
            o->version = ELISH_ABI_VERSION;
            o->chip_id = 0x06050002u;       // A650: gpu id 650, as turnip's device table
            o->gmem_size = 0x100000u;       // 1 MB
            o->va_min = ELISH_GPU_VA_MIN;
            o->va_max = ELISH_GPU_VA_MAX;
            return STATUS_SUCCESS;
        }
        {
            EG_ADAPTERINFO *o = (EG_ADAPTERINFO *)q->pOutputData;
            if (q->OutputDataSize < sizeof(*o)) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            o->Magic = 'ELGP';
            o->Version = 1;
            o->ChipId = 0x06050002u;
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_DRIVERCAPS: {
        // Filled locally, then as much as dxgkrnl's buffer holds (its size may differ from
        // our compile-time struct; W1b's start was dropped right after StartDevice).
        DXGK_DRIVERCAPS caps, *c = &caps;
        if (q->OutputDataSize < FIELD_OFFSET(DXGK_DRIVERCAPS, WDDMVersion) + sizeof(c->WDDMVersion)) {
            EgLog("qai drivercaps buffer too small", q->OutputDataSize);
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (q->OutputDataSize != sizeof(DXGK_DRIVERCAPS)) {
            EgLog("qai drivercaps size differs, ours", sizeof(DXGK_DRIVERCAPS));
        }
        RtlZeroMemory(c, sizeof(*c));
        // W2b run 1: 0xFFFFFFFF here (bank 1's 32-bit output as the PEP programs it) made
        // dxgkrnl stop the adapter right after GetNodeMetadata (Code 43).  Back to 36 bits,
        // the SMMU's output size (IDR2 OAS); EgHwAttach widens bank 1 to match.
        c->HighestAcceptableAddress.QuadPart = 0xFFFFFFFFFull;
        c->MaxAllocationListSlotId = 16;
        c->ApertureSegmentCommitLimit = EG_APERTURE_SIZE;
        c->PresentationCaps.SupportSoftwareDeviceBitmaps = 1;
        c->PresentationCaps.NoScreenToScreenBlt = 1;
        c->PresentationCaps.NoOverlapScreenBlt = 1;
        c->PresentationCaps.AlignmentShift = 2;
        c->PresentationCaps.MaxTextureWidthShift = 2;
        c->PresentationCaps.MaxTextureHeightShift = 2;
        // W1j: CreateRenderCore rejects a WDDM 2.0+ driver without FlipOnVSyncMmIo.
        // 0x0532: Align with Adreno740-KMD: FlipImmediateMmIo = 1 satisfies dxgkrnl MPO3
        // admission while SupportMultiPlaneOverlayImmediateFlip = FALSE keeps DSI Video-Mode
        // CTL_FLUSH strictly VBlank-latched (no early front-buffer release / no flicker).
        c->FlipCaps.FlipOnVSyncMmIo = 1;
        c->FlipCaps.FlipImmediateMmIo = 1;
        c->FlipCaps.FlipIndependent = 1;
        c->MaxQueuedFlipOnVSync = 1;
        c->MaxQueuedMultiPlaneOverlayFlipVSync = 1;
        c->SchedulingCaps.MultiEngineAware = 1;
        c->SchedulingCaps.PreemptionAware = 1;
        c->SchedulingCaps.NoDmaPatching = 1;
        c->SchedulingCaps.CancelCommandAware = 1;
        c->MemoryManagementCaps.SectionBackedPrimary = 1;
        c->MemoryManagementCaps.VirtualAddressingSupported = 1;
        c->MemoryManagementCaps.GpuMmuSupported = 1;
        c->MemoryManagementCaps.PagingNode = 1;
        c->MemoryManagementCaps.ParavirtualizationSupported = 1;
        c->GammaRampCaps.Gamma_Rgb256x3x16 = 1;
        c->GpuEngineTopology.NbAsymetricProcessingNodes = EG_NODE_COUNT;
        c->WDDMVersion = DXGKDDI_WDDMv2_7;
        c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_PRIMITIVE_BOUNDARY;
        c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DISPATCH_BOUNDARY;
        c->SupportNonVGA = TRUE;
        c->SupportSmoothRotation = TRUE;
        c->SupportDirectFlip = TRUE;
        c->SupportMultiPlaneOverlay = TRUE;
        c->SupportMultiPlaneOverlayImmediateFlip = FALSE;
        c->MaxOverlayPlanes = DPU6_MPO_MAX_PLANES;
        c->SupportPerEngineTDR = TRUE;
        c->SupportRuntimePowerManagement = (g_PofxEnable != 0u) ? TRUE : FALSE;
        if ((SIZE_T)q->OutputDataSize >= FIELD_OFFSET(DXGK_DRIVERCAPS, MiscCaps) + sizeof(c->MiscCaps)) {
            c->MiscCaps.IndependentVidPnVSyncControl = 1u;
        }
        RtlZeroMemory(q->pOutputData, q->OutputDataSize);
        RtlCopyMemory(q->pOutputData, c, min(q->OutputDataSize, (UINT)sizeof(*c)));
        EgLog("qai drivercaps", c->MemoryManagementCaps.Value);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_DEVICE_TYPE_CAPS: {
        DXGK_DEVICE_TYPE_CAPS *dt = (DXGK_DEVICE_TYPE_CAPS *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*dt)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(dt, q->OutputDataSize);
        dt->Discrete = 0u;
        dt->Detachable = 0u;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_WDDMDEVICECAPS: {
        DXGK_WDDMDEVICECAPS *wdc = (DXGK_WDDMDEVICECAPS *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*wdc)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(wdc, q->OutputDataSize);
        wdc->WDDMVersion = DXGKDDI_WDDMv2_7;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUPCAPS: {
        DXGK_GPUPCAPS *gp = (DXGK_GPUPCAPS *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*gp)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(gp, q->OutputDataSize);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_SCANOUT_CAPS: {
        DXGK_QUERY_SCANOUT_CAPS_OUT *sc = (DXGK_QUERY_SCANOUT_CAPS_OUT *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*sc)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(sc, q->OutputDataSize);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES: {
        if (q->OutputDataSize < sizeof(DXGK_COLORIMETRY)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(q->pOutputData, q->OutputDataSize);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION: {
        if (q->OutputDataSize < sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(q->pOutputData, q->OutputDataSize);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT3: {
        /* 0x054E: Dynamic 56% physical RAM CommitLimit (Size stays EG_APERTURE_SIZE for g_Aperture safety). */
        DXGK_QUERYSEGMENTOUT3 *o = (DXGK_QUERYSEGMENTOUT3 *)q->pOutputData;
        DXGK_SEGMENTDESCRIPTOR3 *d;
        if (q->OutputDataSize < sizeof(*o)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (o->pSegmentDescriptor == NULL) {
            o->NbSegment = 1;
            return STATUS_SUCCESS;
        }
        d = (DXGK_SEGMENTDESCRIPTOR3 *)o->pSegmentDescriptor;
        RtlZeroMemory(d, sizeof(*d));
        d->Flags.Aperture = 1;
        d->Flags.DirectFlip = 1;
        d->BaseAddress.QuadPart = 0;
        d->Size = EG_APERTURE_SIZE;
        d->CommitLimit = EgComputeSharedGpuCommitLimit();
        o->NbSegment = 1;
        o->PagingBufferSegmentId = 0; /* 0x055F: match 6S Pro ddi.c (system memory, CacheCoherent stays 0) */
        o->PagingBufferSize = EG_PAGING_BUF_SIZE;
        o->PagingBufferPrivateDataSize = 0;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_QUERYSEGMENT4: {
        DXGK_QUERYSEGMENTOUT4 *o = (DXGK_QUERYSEGMENTOUT4 *)q->pOutputData;
        DXGK_SEGMENTDESCRIPTOR4 *d;
        if (q->OutputDataSize < sizeof(*o)) {
            EgLog("qai segment4 too small", q->OutputDataSize);
            return STATUS_BUFFER_TOO_SMALL;
        }
        // Two calls: first the count, then the descriptors.  dxgmms2 22621 passes its own
        // stride (0x68; ours is 0x60 at 0x5023) and buffer in the second call: keep it.
        if (o->pSegmentDescriptor == NULL) {
            o->NbSegment = 1;
            if (o->SegmentDescriptorStride == 0) {
                o->SegmentDescriptorStride = sizeof(DXGK_SEGMENTDESCRIPTOR4);
            }
            EgLog("qai segment4 count", 1);
            return STATUS_SUCCESS;
        }
        EgLog("qai segment4 stride in", (ULONG)o->SegmentDescriptorStride);
        if (o->SegmentDescriptorStride < sizeof(DXGK_SEGMENTDESCRIPTOR4)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        d = (DXGK_SEGMENTDESCRIPTOR4 *)o->pSegmentDescriptor;
        RtlZeroMemory(d, o->SegmentDescriptorStride);
        // W1k: no CpuVisible.  W1j (Aperture|CpuVisible, CpuTranslatedAddress 0) bugchecked in
        // VidMm right after this query; aperture pages are system memory reached through MDLs.
        d->Flags.Aperture = 1;
        d->Flags.DirectFlip = 1; // 0x0533: required by dxgkrnl/dxgmms2 to enable DirectFlip & MPO3 (matches Adreno740-KMD)
        // (D1b-5c set Flags.CacheCoherent here: dxgkrnl then never committed a VidPn nor created an
        //  allocation - desktop fell back to the CPU.  Removed in D1b-6a.)
        d->BaseAddress.QuadPart = 0;
        d->Size = EG_APERTURE_SIZE;
        d->CommitLimit = EgComputeSharedGpuCommitLimit();
        o->NbSegment = 1;
        o->PagingBufferSegmentId = 0; /* 0x055F: match 6S Pro ddi.c (system memory, CacheCoherent stays 0) */
        o->PagingBufferSize = EG_PAGING_BUF_SIZE;
        o->PagingBufferPrivateDataSize = 0;
        EgLog("qai segment4 described", d->Flags.Value);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUMMUCAPS: {
        DXGK_GPUMMUCAPS caps, *c = &caps;
        if (q->OutputDataSize < FIELD_OFFSET(DXGK_GPUMMUCAPS, PageTableLevelCount) + sizeof(UINT)) {
            EgLog("qai gpummucaps too small", q->OutputDataSize);
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(c, sizeof(*c));
        c->ReadOnlyMemorySupported = 1;
        c->NoExecuteMemorySupported = 1;
        c->ExplicitPageTableInvalidation = 1;
        c->InvalidTlbEntriesNotCached = 1;
        c->ZeroInPteSupported = 1; /* 0x055F: match 6S Pro ddi.c (EgEncodePte returns 0 for !Valid) */
        c->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
        c->VirtualAddressBitCount = EG_VA_BITS;
        c->LeafPageTableSizeFor64KPagesInBytes = 256;   // 2 MB / 64 KB * 8
        c->PageTableLevelCount = EG_LEVELS;
        EgCopyOut(q, c, sizeof(*c));
        EgLog("qai gpummucaps levels", EG_LEVELS);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_PAGETABLELEVELDESC: {
        const DXGK_QUERYPAGETABLELEVELDESCIN *in = (const DXGK_QUERYPAGETABLELEVELDESCIN *)q->pInputData;
        DXGK_PAGE_TABLE_LEVEL_DESC *d = (DXGK_PAGE_TABLE_LEVEL_DESC *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*d) || in == NULL ||
            q->InputDataSize < sizeof(*in) || in->LevelIndex >= EG_LEVELS) {
            return STATUS_INVALID_PARAMETER;
        }
        RtlZeroMemory(d, sizeof(*d));
        d->PageTableIndexBitCount = 9;                  // 512 entries at every level
        d->PageTableSegmentId = 0; /* 0x055F: match 6S Pro ddi.c */
        d->PagingProcessPageTableSegmentId = 0; /* 0x055F: match 6S Pro ddi.c */
        d->PageTableSizeInBytes = 4096;
        d->PageTableAlignmentInBytes = 4096;
        EgLog("qai level desc", in->LevelIndex);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_PHYSICALADAPTERCAPS: {
        // W1h: dxgkrnl 22621 passes 0x14 bytes (the struct without its 8-byte tail padding,
        // sizeof is 0x18 here), and W1g's "< sizeof" check returned BUFFER_TOO_SMALL: Code 43.
        DXGK_PHYSICALADAPTERCAPS caps, *c = &caps;
        if (q->OutputDataSize < FIELD_OFFSET(DXGK_PHYSICALADAPTERCAPS, Flags) + sizeof(c->Flags)) {
            EgLog("qai physical caps too small", q->OutputDataSize);
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(c, sizeof(*c));
        c->NumExecutionNodes = EG_NODE_COUNT;
        c->PagingNodeIndex = 1;
        // W1l: a DXGK-side handle, not ours.  dxgmms2 VIDMM_GLOBAL::ReadPhysicalAdapterConfiguration
        // passes it to dxgkrnl DpiGetPnpRegistryKeyName, which reads [handle+0x40] as a
        // DEVICE_OBJECT's DeviceExtension (as DpGetDeviceInformation does with DXGKRNL_INTERFACE.
        // DeviceHandle; dxgkrnl's own default is its FDO).  W1h-W1k put our EG_ADAPTER here: the
        // bugcheck right after QUERYSEGMENT4.
        c->DxgkPhysicalAdapterHandle = ((EG_ADAPTER *)hAdapter)->Dxgk.DeviceHandle;
        c->Flags.GpuMmuSupported = 1;
        EgCopyOut(q, c, sizeof(*c));
        EgLog("qai physical adapter caps", 1);
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
        if (q->OutputDataSize < sizeof(UINT)) {
            return STATUS_INVALID_PARAMETER;
        }
        *(UINT *)q->pOutputData = 2u; /* 0x054C: Component 0 = ADRENO650_3D_IFPC, Component 1 = GPU_TSENS */
        return STATUS_SUCCESS;
    case DXGKQAITYPE_POWERCOMPONENTINFO: {
        UINT compIdx = 0u;
        DXGK_POWER_RUNTIME_COMPONENT *pc = (DXGK_POWER_RUNTIME_COMPONENT *)q->pOutputData;
        if (q->OutputDataSize < sizeof(DXGK_POWER_RUNTIME_COMPONENT)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (q->pInputData != NULL && q->InputDataSize >= sizeof(UINT)) {
            compIdx = *(const UINT *)q->pInputData;
        }
        if (compIdx >= 2u) {
            return STATUS_INVALID_PARAMETER;
        }
        RtlZeroMemory(pc, sizeof(*pc));
        if (compIdx == 0u) {
            pc->StateCount = 3u;
            pc->States[0].TransitionLatency = 0ULL;
            pc->States[0].ResidencyRequirement = 0ULL;
            pc->States[0].NominalPower = 3500000u;      // F0: 587 MHz active
            pc->States[1].TransitionLatency = 1000ULL;     // 100 us
            pc->States[1].ResidencyRequirement = 5000000ULL; // 500 ms light idle
            pc->States[1].NominalPower = 800000u;          // F1: 490 MHz
            pc->States[2].TransitionLatency = 10000ULL;    // 1 ms
            pc->States[2].ResidencyRequirement = 30000000ULL; // 3 s deep idle
            pc->States[2].NominalPower = 150000u;          // F2: 305 MHz idle
            pc->ComponentMapping.ComponentType = DXGK_POWER_COMPONENT_ENGINE;
            pc->ComponentMapping.EngineDesc.NodeIndex = 0u;
            pc->Flags.Value = 0u;
            RtlCopyMemory(pc->ComponentName, "ADRENO650_3D_IFPC", 18);
        } else {
            pc->StateCount = 1u;
            pc->States[0].TransitionLatency = 0ULL;
            pc->States[0].ResidencyRequirement = 0ULL;
            pc->States[0].NominalPower = 50000u;
            pc->ComponentMapping.ComponentType = DXGK_POWER_COMPONENT_OTHER;
            pc->Flags.Value = 0u;
            pc->Flags.ActiveInD3 = 1u;
            RtlCopyMemory(pc->ComponentName, "GPU_TSENS", 10);
        }
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_NODEPERFDATA: {
        DXGK_NODE_PERFDATA *np = (DXGK_NODE_PERFDATA *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*np)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(np, q->OutputDataSize);
        np->Frequency = (ULONGLONG)GmuHfiGetCurrentFreqKhz() * 1000ULL;
        np->MaxFrequency = 587000000ULL;
        np->MaxFrequencyOC = 587000000ULL;
        np->Voltage = (np->Frequency >= 500000000ULL) ? 800u : 650u;
        np->VoltageMax = 850u;
        np->VoltageMaxOC = 850u;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_ADAPTERPERFDATA: {
        DXGK_ADAPTER_PERFDATA *ap = (DXGK_ADAPTER_PERFDATA *)q->pOutputData;
        LONG tMc;
        if (q->OutputDataSize < sizeof(*ap)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(ap, q->OutputDataSize);
        ap->MemoryFrequency = 2750000000ULL;
        ap->MaxMemoryFrequency = 2750000000ULL;
        ap->MaxMemoryFrequencyOC = 2750000000ULL;
        tMc = GmuDcvsGetTempMc();
        if (tMc > 0) {
            ap->Temperature = (ULONG)(tMc / 100); /* 0.1 C deci-Celsius (6S Pro ddi.c parity) */
        }
        ap->Power = (GmuHfiGetCurrentFreqKhz() >= 500000u) ? 2500u : 300u;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_ADAPTERPERFDATA_CAPS: {
        DXGK_ADAPTER_PERFDATACAPS *pc = (DXGK_ADAPTER_PERFDATACAPS *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*pc)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(pc, q->OutputDataSize);
        pc->MaxMemoryBandwidth = 44000000000ULL; /* SM8250 LPDDR5-5500 44.0 GB/s */
        pc->TemperatureMax = 1150u;
        pc->TemperatureWarning = 950u;
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_GPUVERSION: {
        DXGK_GPUVERSION *gv = (DXGK_GPUVERSION *)q->pOutputData;
        if (q->OutputDataSize < sizeof(*gv)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(gv, q->OutputDataSize);
        RtlStringCbCopyW(gv->BiosVersion, sizeof(gv->BiosVersion), L"A650.DBY.2026");
        RtlStringCbCopyW(gv->GpuArchitecture, sizeof(gv->GpuArchitecture), L"Adreno 650");
        return STATUS_SUCCESS;
    }
    case DXGKQAITYPE_HISTORYBUFFERPRECISION: {
        DXGKARG_HISTORYBUFFERPRECISION *p = (DXGKARG_HISTORYBUFFERPRECISION *)q->pOutputData;
        UINT i;
        for (i = 0; i < q->OutputDataSize / sizeof(*p); i++) {
            p[i].PrecisionBits = 64;
        }
        return STATUS_SUCCESS;
    }
    default:
        // W2a: NODEPERFDATA (24), ADAPTERPERFDATA (25), ADAPTERPERFDATA_CAPS (26) - not in the
        // 0x5023 headers.  Task Manager asks once a second.  Nothing to report yet: all zero.
        if (EG_IS_PERF_QAI(q->Type)) {
            if (q->pOutputData != NULL) {
                RtlZeroMemory(q->pOutputData, q->OutputDataSize);
                if ((ULONG)q->Type == 24u && q->OutputDataSize >= 24u) {
                    ULONGLONG *np = (ULONGLONG *)q->pOutputData;
                    np[0] = (ULONGLONG)GmuHfiGetCurrentFreqKhz() * 1000ULL;
                    np[1] = 587000000ULL;
                    np[2] = 587000000ULL;
                }
            }
            return STATUS_SUCCESS;
        }
        EgLog("qai unsupported type", (ULONG)q->Type);
        return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS APIENTRY EgQueryAdapterInfo(HANDLE hAdapter, const DXGKARG_QUERYADAPTERINFO *q)
{
    NTSTATUS status;

    if (EG_IS_PERF_QAI(q->Type)) {
        static volatile LONG perfCalls;     // polled every second: log the first few only
        if (InterlockedIncrement(&perfCalls) > 4) {
            return EgQueryAdapterInfoInner(hAdapter, q);
        }
    }
    EgLog("qai type", (ULONG)q->Type);
    EgLog("  in size", q->InputDataSize);
    EgLog("  out size", q->OutputDataSize);
    status = EgQueryAdapterInfoInner(hAdapter, q);
    EgLog("  status", (ULONG)status);
    EgLogFlushNow();
    return status;
}

// ---- GpuMmu DDIs -----------------------------------------------------------------------
static SIZE_T APIENTRY EgGetRootPageTableSize(HANDLE hAdapter, DXGKARG_GETROOTPAGETABLESIZE *a)
{
    EG_TRACE("ddi GetRootPageTableSize");
    UNREFERENCED_PARAMETER(hAdapter);
    if (a->NumberOfPte == 0 || a->NumberOfPte > 512) {
        a->NumberOfPte = 512;
    }
    return (SIZE_T)a->NumberOfPte * 8u;
}

static VOID APIENTRY EgSetRootPageTable(HANDLE hAdapter, const DXGKARG_SETROOTPAGETABLE *a)
{
    EG_TRACE("ddi SetRootPageTable");
    UNREFERENCED_PARAMETER(hAdapter);
    EgLog("set root page table, segment", a->Address.SegmentId);
    EgLog("set root page table, offset", a->Address.SegmentOffset);
}

static NTSTATUS APIENTRY EgCreateProcess(PVOID ctx, DXGKARG_CREATEPROCESS *a)
{
    EG_TRACE("ddi CreateProcess");
    InterlockedIncrement(&g_CreateProcCalls);
    EG_PROCESS *p = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_PROCESS), EG_TAG);

    UNREFERENCED_PARAMETER(ctx);
    if (p == NULL) {
        return STATUS_NO_MEMORY;
    }
    p->hDxgkProcess = a->hDxgkProcess;
    p->PagingGen = 1;
    p->OwnerEProc = (KeGetCurrentIrql() == PASSIVE_LEVEL) ? PsGetCurrentProcess() : NULL;
    /* 0x0558: per-process RenderSeq + exact compositor identification (dwm.exe only). */
    p->ProcessId = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    p->IsCompositor = EgIsDwmImage(p->OwnerEProc);
    p->LastSubmittedRenderSeq = 0;
    EgProcTableAdd(p);
    a->hKmdProcess = p;
    EgLog("create process, flags", a->Flags.Value);
    if (p->IsCompositor) {
        InterlockedExchange(&g_CompositorPid, (LONG)p->ProcessId);
        EgLog("0x0558: compositor process registered (dwm), pid", p->ProcessId);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDestroyProcess(PVOID ctx, HANDLE hKmdProcess)
{
    EG_TRACE("ddi DestroyProcess");
    InterlockedIncrement(&g_DestroyProcCalls);
    UNREFERENCED_PARAMETER(ctx);
    if (hKmdProcess != NULL) {
        EG_PROCESS *p = (EG_PROCESS *)hKmdProcess;
        /* 0x0558: drop the registry entry under its spinlock BEFORE the pool is freed, so a
         * concurrent current-process lookup can never dereference a freed EG_PROCESS. */
        EgProcTableRemove(p);
        /* 0x0545 (C9): Release any CB7 pinned slots/MDLs owned by an exiting user process. */
        if (p->OwnerEProc != NULL && p->OwnerEProc != PsInitialSystemProcess &&
            KeGetCurrentIrql() == PASSIVE_LEVEL) {
            EgMdssDirectReleaseProcess(p->OwnerEProc, 0);
        }
        ExFreePoolWithTag(hKmdProcess, EG_TAG);
    }
    return STATUS_SUCCESS;
}

// W1j: ADAPTER_RENDER::CreateRenderCore (dxgkrnl 22621) treats the adapter as render capable
// only if StopCapture and CreateOverlay are present too ("Not all the render relevant DDIs are
// NULL" otherwise), and overlays are all-or-none.  No overlay planes are reported (MaxOverlays 0),
// so these are never used.
static NTSTATUS APIENTRY EgStopCapture(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_STOPCAPTURE p)
{
    EG_TRACE("ddi StopCapture");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCreateOverlay(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_CREATEOVERLAY p)
{
    EG_TRACE("ddi CreateOverlay");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY EgUpdateOverlay(IN_CONST_HANDLE hOverlay, IN_CONST_PDXGKARG_UPDATEOVERLAY p)
{
    EG_TRACE("ddi UpdateOverlay");
    UNREFERENCED_PARAMETER(hOverlay);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY EgFlipOverlay(IN_CONST_HANDLE hOverlay, IN_CONST_PDXGKARG_FLIPOVERLAY p)
{
    EG_TRACE("ddi FlipOverlay");
    UNREFERENCED_PARAMETER(hOverlay);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY EgDestroyOverlay(IN_CONST_HANDLE hOverlay)
{
    EG_TRACE("ddi DestroyOverlay");
    UNREFERENCED_PARAMETER(hOverlay);
    return STATUS_SUCCESS;
}

// W1i: dxgkrnl 22621 fails adapter init for DDI version >= WDDM2_0_M2_2_1 without
// pfnCalibrateGpuClock and pfnSetStablePowerState (triage text in DXGADAPTER::Initialize).
static VOID APIENTRY EgSetStablePowerState(IN_CONST_HANDLE hAdapter,
                                           IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE p)
{
    static volatile LONG s_LogCnt = 0;

    EG_TRACE("ddi SetStablePowerState");
    UNREFERENCED_PARAMETER(hAdapter);
    if (p != NULL) {
        if (InterlockedIncrement(&s_LogCnt) <= 16) {
            EgLog("power: SetStablePowerState", p->Enabled ? 1u : 0u);
        }
        if (p->Enabled) {
            /* 0x0553: Pin GMU DCVS to F0 (max performance) when stable power state is requested. */
            GmuDcvsNotifyFState(0u);
        }
    }
}

static NTSTATUS APIENTRY EgCalibrateGpuClock(HANDLE hAdapter, UINT32 node, UINT32 engine,
                                             DXGKARG_CALIBRATEGPUCLOCK *c)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    LARGE_INTEGER freq, now;

    EG_TRACE("ddi CalibrateGpuClock");
    UNREFERENCED_PARAMETER(node);
    UNREFERENCED_PARAMETER(engine);
    if (c == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    now = KeQueryPerformanceCounter(&freq);
    c->CpuClockCounter = (UINT64)now.QuadPart;
    if (a != NULL && a->Hw.Attached && !a->Hw.Broken && a->Hw.Gpu != NULL && a->Hw.Gpucc != NULL &&
        (READ_REGISTER_ULONG((volatile ULONG *)(a->Hw.Gpucc + EG_GX_GDSCR)) & 0x80000000u) != 0u) {
        /* 0x0553: Report real 19.2 MHz Adreno always-on counter when GX is powered on. */
        c->GpuFrequency = 19200000ULL;
        c->GpuClockCounter = EgGpuRead64(&a->Hw, EG_CP_ALWAYS_ON);
    } else {
        c->GpuFrequency = (UINT64)freq.QuadPart;
        c->GpuClockCounter = (UINT64)now.QuadPart;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetNodeMetadata(HANDLE hAdapter, UINT node, DXGKARG_GETNODEMETADATA *m)
{
    EG_TRACE("ddi GetNodeMetadata");
    UNREFERENCED_PARAMETER(hAdapter);
    if (m == NULL || node >= EG_NODE_COUNT) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(m, sizeof(*m));
    if (node == 0u) {
        m->EngineType = DXGK_ENGINE_TYPE_3D;
        RtlStringCbCopyW(m->FriendlyName, sizeof(m->FriendlyName), L"Adreno 650 3D");
    } else if (node == 1u) {
        m->EngineType = DXGK_ENGINE_TYPE_COPY;
        RtlStringCbCopyW(m->FriendlyName, sizeof(m->FriendlyName), L"Adreno 650 Copy");
    } else {
        m->EngineType = DXGK_ENGINE_TYPE_3D;
        RtlStringCbCopyW(m->FriendlyName, sizeof(m->FriendlyName), L"Adreno 650 3D Async");
    }
    m->GpuMmuSupported = TRUE;
    EgLog("node metadata", node);
    return STATUS_SUCCESS;
}

// ---- devices, allocations, contexts ----------------------------------------------------
static NTSTATUS APIENTRY EgCreateDevice(HANDLE hAdapter, DXGKARG_CREATEDEVICE *a)
{
    EG_TRACE("ddi CreateDevice");
    EG_DEVICE *d = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_DEVICE), EG_TAG);

    if (d == NULL) {
        return STATUS_NO_MEMORY;
    }
    d->Adapter = (EG_ADAPTER *)hAdapter;
    d->hRtDevice = a->hDevice;
    d->Process = (EG_PROCESS *)a->hKmdProcess;
    EgLog("create device, process", (ULONG_PTR)a->hKmdProcess);
    a->hDevice = d;
    EgLog("create device, flags", a->Flags.Value);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDestroyDevice(HANDLE hDevice)
{
    EG_TRACE("ddi DestroyDevice");
    if (hDevice != NULL) {
        KLOCK_QUEUE_HANDLE lh;
        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        DbyMsmReleaseOwner(&g_DbyMsmState, (ULONG64)(ULONG_PTR)hDevice);
        KeReleaseInStackQueuedSpinLock(&lh);
        ExFreePoolWithTag(hDevice, EG_TAG);
    }
    return STATUS_SUCCESS;
}

static VOID EgReleaseAllocation(EG_ALLOCATION *al)
{
    if (al != NULL && InterlockedDecrement(&al->Refs) == 0) {
        /* 0x0545/0x0548 (C8/D-H2/W-H1): Invalidate Magic and release CB7 slot only on last ref. */
        LONG dSl = InterlockedExchange(&al->DirectSlot, -1);
        LONG dGen;
        InterlockedExchange(&al->DirectIova, 0);
        dGen = InterlockedExchange(&al->DirectGen, 0);
        al->Magic = 0u;
        if (dSl >= 0 && dSl < (LONG)EG_MDSS_DIRECT_SLOTS && dGen != 0 &&
            KeGetCurrentIrql() == PASSIVE_LEVEL) {
            EgMdssDirectReleaseSlot(dSl, dGen);
        }
        ExFreePoolWithTag(al, EG_TAG);
    }
}

static NTSTATUS APIENTRY EgCreateAllocation(HANDLE hAdapter, DXGKARG_CREATEALLOCATION *a)
{
    EG_TRACE("ddi CreateAllocation");
    UINT i, j;
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(hAdapter);
    for (i = 0; i < a->NumAllocations; i++) {
        DXGK_ALLOCATIONINFO *info = &a->pAllocationInfo[i];
        EG_ALLOCATION *al;
        DBY_TOPAZ_ALLOC_PARSED tp;
        int tp_rc;
        SIZE_T size = 0;

        /* Phase 4: Sharky/Pure-DXVK TOPAZGPU_ALLOC_MAGIC ('TPGA') shared surface protocol */
        tp_rc = DbyParseTopazAlloc(info->pPrivateDriverData, info->PrivateDriverDataSize,
                                   EG_APERTURE_SIZE, &tp);
        if (tp_rc == 0) {
            tp_rc = DbyParseTopazAlloc(a->pPrivateDriverData, a->PrivateDriverDataSize,
                                       EG_APERTURE_SIZE, &tp);
        }
        if (tp_rc < 0) {
            EgLog("create allocation rejected (topaz invalid)", info->PrivateDriverDataSize);
            status = STATUS_INVALID_PARAMETER;
            goto fail;
        }
        if (tp_rc > 0) {
            const struct topazgpu_alloc *raw_tp =
                (info->pPrivateDriverData != NULL &&
                 info->PrivateDriverDataSize >= sizeof(struct topazgpu_alloc) &&
                 ((const struct topazgpu_alloc *)info->pPrivateDriverData)->magic == TOPAZGPU_ALLOC_MAGIC)
                ? (const struct topazgpu_alloc *)info->pPrivateDriverData
                : (const struct topazgpu_alloc *)a->pPrivateDriverData;

            al = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_ALLOCATION), EG_TAG);
            if (al == NULL) {
                status = STATUS_NO_MEMORY;
                goto fail;
            }
            al->Size     = (SIZE_T)tp.size_aligned;
            al->Refs     = 1;
            al->Magic    = EG_ALLOC_MAGIC;
            al->StdType  = tp.std_type;
            al->Width    = tp.width;
            al->Height   = tp.height;
            al->Pitch    = tp.pitch;
            al->Format   = tp.format;
            al->NoCopy   = tp.no_copy ? TRUE : FALSE;
            al->Rotation = tp.rotation;
            al->IsTopaz  = TRUE;
            al->IsVidMmBo = tp.is_vidmm_bo ? TRUE : FALSE;
            /* 0x0558: remember allocations created by the compositor (MPO layer DWM tagging). */
            al->IsDwmOwned = EgProcCurrentIsCompositor();
            /* 0x055A (1.3): primary / present / displayable linear allocations are scanout: their
             * leaf PTEs must be NC so GPU writes bypass the LLC the DPU6 CB7 read does not see. */
            al->IsScanout = (((tp.flags & (TOPAZGPU_ALLOC_F_PRIMARY | TOPAZGPU_ALLOC_F_PRESENT)) != 0u) ||
                             tp.kind == TOPAZGPU_ALLOC_SHAREDPRIMARY || tp.kind == TOPAZGPU_ALLOC_GDI ||
                             EgScanoutHintActive()) ? TRUE : FALSE;
            if (al->IsScanout) { InterlockedIncrement(&g_ScanoutAllocs); }
            al->Resident = 1;
            if (raw_tp != NULL) {
                al->Topaz = *raw_tp;
            }

            info->hAllocation = al;
            info->Alignment = 0;
            info->EvictionSegmentSet = 0;
            info->PreferredSegment.Value = 0;
            info->Flags.Value = 0;
            info->Flags.CpuVisible = 1;
            info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
            if (tp.is_sysmem) {
                info->Size = al->Size;
                info->SupportedReadSegmentSet = 0;
                info->SupportedWriteSegmentSet = 0;
                info->Flags.ExistingSysMem = 1;
                info->Flags.Cached = 1;
            } else if (tp.is_vidmm_bo) {
                /* 0x054E: TOPAZGPU_ALLOC_VIDMM_BO - full VidMm-managed aperture BO */
                info->Size = al->Size;
                info->SupportedReadSegmentSet = 1u << (EG_APERTURE_ID - 1);
                info->SupportedWriteSegmentSet = 1u << (EG_APERTURE_ID - 1);
            } else {
                info->Size = tp.compact_vidmm ? PAGE_SIZE : al->Size;
                info->SupportedReadSegmentSet = 1u << (EG_APERTURE_ID - 1);
                info->SupportedWriteSegmentSet = 1u << (EG_APERTURE_ID - 1);
            }
            {
                static volatile LONG tlogged;
                if (InterlockedIncrement(&tlogged) <= 16) {
                    EgLog("dbygpu: topaz alloc kind/flags", ((ULONG64)tp.kind << 32) | tp.flags);
                    EgLog("dbygpu:   width x height", ((ULONG64)tp.width << 32) | tp.height);
                    EgLog("dbygpu:   bo / bytes", ((ULONG64)tp.bo << 32) | (ULONG)al->Size);
                }
            }
            continue;
        }

        if (info->pPrivateDriverData != NULL && info->PrivateDriverDataSize >= sizeof(ULONG64)) {
            size = (SIZE_T)*(const ULONG64 *)info->pPrivateDriverData;
        }
        if (size == 0 || size > EG_APERTURE_SIZE) {
            EgLog("create allocation rejected, size", size);
            status = STATUS_INVALID_PARAMETER;
            goto fail;
        }
        al = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_ALLOCATION), EG_TAG);
        if (al == NULL) {
            status = STATUS_NO_MEMORY;
            goto fail;
        }
        al->Size = (size + PAGE_SIZE - 1) & ~((SIZE_T)PAGE_SIZE - 1);
        al->Refs = 1;
        al->Magic = EG_ALLOC_MAGIC;
        al->IsDwmOwned = EgProcCurrentIsCompositor();   /* 0x0558: compositor-created allocation */
        al->IsScanout = EgScanoutHintActive();          /* 0x055A (1.3): UMD SCANOUT_HINT window */
        if (al->IsScanout) { InterlockedIncrement(&g_ScanoutAllocs); }
        // D1b: standard allocations carry their geometry (EG_STDALLOC).
        if (info->PrivateDriverDataSize >= sizeof(EG_STDALLOC) &&
            ((const EG_STDALLOC *)info->pPrivateDriverData)->Magic == EG_STDALLOC_MAGIC) {
            const EG_STDALLOC *sd = (const EG_STDALLOC *)info->pPrivateDriverData;
            al->StdType = sd->StdType;
            al->Width = sd->Width;
            al->Height = sd->Height;
            al->Pitch = sd->Pitch;
            al->Format = sd->Format;
            {
                static volatile LONG logged;
                if (InterlockedIncrement(&logged) <= 16) {
                    EgLog("disp: std allocation type", sd->StdType);
                    EgLog("disp:   width x height", ((ULONG64)sd->Width << 32) | sd->Height);
                    EgLog("disp:   pitch", sd->Pitch);
                    EgLog("disp:   bytes", al->Size);
                }
            }
        }
        al->NoCopy = FALSE;
        // D1b-4a: elishumd's runtime primaries (DWM flip chain), see elish_abi.h.
        if (info->PrivateDriverDataSize >= (UINT)FIELD_OFFSET(struct elish_primary_info, rotation) &&
            ((const struct elish_primary_info *)info->pPrivateDriverData)->magic == ELISH_PRIMARY_MAGIC) {
            const struct elish_primary_info *pi = (const struct elish_primary_info *)info->pPrivateDriverData;
            al->StdType = 0;
            al->Width = pi->width;
            al->Height = pi->height;
            al->Pitch = pi->pitch;
            al->Format = pi->format;
            al->NoCopy = (pi->flags & 1u) ? TRUE : FALSE;
            al->Rotation = (info->PrivateDriverDataSize >= sizeof(struct elish_primary_info) && pi->version >= 2 &&
                            pi->rotation >= 1 && pi->rotation <= 4) ? pi->rotation : (ULONG)D3DDDI_ROTATION_IDENTITY;
            al->IsScanout = TRUE;                       /* 0x055A (1.3): UMD runtime primary */
            InterlockedIncrement(&g_ScanoutAllocs);
            {
                static volatile LONG plogged;
                if (InterlockedIncrement(&plogged) <= 8) {
                    EgLog("disp: umd primary, width x height", ((ULONG64)pi->width << 32) | pi->height);
                    EgLog("disp:   pitch / format", ((ULONG64)pi->pitch << 32) | pi->format);
                    EgLog("disp:   bytes / flags", ((ULONG64)al->Size << 8) | (pi->flags & 0xFFu));
                }
            }
        }
        info->hAllocation = al;
        info->Size = al->Size;
        info->Alignment = 0;
        info->SupportedReadSegmentSet = 1u << (EG_APERTURE_ID - 1);
        info->SupportedWriteSegmentSet = 1u << (EG_APERTURE_ID - 1);
        info->EvictionSegmentSet = 0;
        info->PreferredSegment.Value = 0;
        info->Flags.Value = 0;
        info->Flags.CpuVisible = 1;
        // (D1b-5c made GDI surfaces Cached; needs a CacheCoherent segment, removed in D1b-6a.  Since
        //  D1b-6 the GPU samples GDI surfaces in place anyway.)
        // (D1b-4a: there is no "primary" allocation flag for the KMD - the UMD marks a primary in
        //  D3DDDI_ALLOCATIONINFO.Flags.Primary and dxgkrnl describes it through
        //  DxgkDdiDescribeAllocation, implemented below.)
        info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    }
    return STATUS_SUCCESS;

fail:
    for (j = 0; j < i; j++) {
        EG_ALLOCATION *prev = EgAsAlloc(a->pAllocationInfo[j].hAllocation);
        if (prev != NULL) {
            EgReleaseAllocation(prev);
        }
        a->pAllocationInfo[j].hAllocation = NULL;
    }
    return status;
}

static NTSTATUS APIENTRY EgDestroyAllocation(HANDLE hAdapter, const DXGKARG_DESTROYALLOCATION *a)
{
    EG_TRACE("ddi DestroyAllocation");
    UINT i;

    UNREFERENCED_PARAMETER(hAdapter);
    for (i = 0; i < a->NumAllocations; i++) {
        if (a->pAllocationList[i] != NULL) {
            EG_ALLOCATION *al = EgAsAlloc(a->pAllocationList[i]);
            if (al != NULL) {
                EgReleaseAllocation(al);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDescribeAllocation(HANDLE hAdapter, DXGKARG_DESCRIBEALLOCATION *a)
{
    EG_TRACE("ddi DescribeAllocation");
    UNREFERENCED_PARAMETER(hAdapter);
    // D1b-4a: dxgkrnl asks for the geometry of primaries (elishumd's flip chain, the shared
    // primary surface) before it flips to them.
    {
        const EG_ALLOCATION *al = EgAsAlloc(a->hAllocation);
        static volatile LONG dlogged;
        // elishumd's primaries and Phase 4 TOPAZGPU_ALLOC_F_PRIMARY allocations
        if (al == NULL ||
            (!al->NoCopy && !(al->IsTopaz && (al->Topaz.flags & TOPAZGPU_ALLOC_F_PRIMARY) != 0u)) ||
            al->Width == 0 || al->Height == 0) {
            if (InterlockedIncrement(&dlogged) <= 8) {
                EgLog("disp: describe allocation, no geometry", (ULONG_PTR)a->hAllocation);
            }
            return STATUS_NOT_SUPPORTED;
        }
        a->Width = al->Width;
        a->Height = al->Height;
        a->Format = (al->Format != 0) ? (D3DDDIFORMAT)al->Format : D3DDDIFMT_A8R8G8B8;
        a->MultisampleMethod.NumSamples = 0;
        a->MultisampleMethod.NumQualityLevels = 0;
        a->RefreshRate.Numerator = EG_FB_HZ;
        a->RefreshRate.Denominator = 1;
        a->PrivateDriverFormatAttribute = 0;
        a->Flags.Value = 0;
        // R9: the rotation of the mode the primary was made for (R5: IDENTITY for a rotated mode's primary
        // made dwm recreate it every ~80 ms; R8: refusing NONPREROTATED made Windows revert the mode)
        a->Rotation = (D3DDDI_ROTATION)((al->Rotation >= 1 && al->Rotation <= 4) ? al->Rotation : D3DDDI_ROTATION_IDENTITY);
        if (al->Rotation > 1 || InterlockedIncrement(&dlogged) <= 8) {
            static volatile LONG rl;
            if (al->Rotation > 1 && InterlockedIncrement(&rl) <= 40) {
                EgLog("disp: describe allocation, rotation", al->Rotation);
            }
        }
        if (InterlockedIncrement(&dlogged) <= 8) {
            EgLog("disp: describe allocation, width x height", ((ULONG64)al->Width << 32) | al->Height);
            EgLog("disp:   format / nocopy", ((ULONG64)a->Format << 32) | al->NoCopy);
        }
        return STATUS_SUCCESS;
    }
}

static NTSTATUS APIENTRY EgGetStandardAllocationDriverData(HANDLE hAdapter,
                                                           DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *a)
{
    EG_TRACE("ddi GetStandardAllocationDriverData");
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    EG_STDALLOC sd;
    UINT w = 0, h = 0, pitch = 0, fmt = D3DDDIFMT_A8R8G8B8;

    // D1b: only a display adapter has standard allocations (render only: unchanged).
    if (ad == NULL || !ad->Display) {
        return STATUS_NOT_SUPPORTED;
    }
    switch (a->StandardAllocationType) {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
        w = a->pCreateSharedPrimarySurfaceData->Width;
        h = a->pCreateSharedPrimarySurfaceData->Height;
        fmt = a->pCreateSharedPrimarySurfaceData->Format;
        pitch = w * 4u;
        break;
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
        w = a->pCreateShadowSurfaceData->Width;
        h = a->pCreateShadowSurfaceData->Height;
        fmt = a->pCreateShadowSurfaceData->Format;
        pitch = w * 4u;
        a->pCreateShadowSurfaceData->Pitch = pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
        w = a->pCreateStagingSurfaceData->Width;
        h = a->pCreateStagingSurfaceData->Height;
        pitch = w * 4u;
        a->pCreateStagingSurfaceData->Pitch = pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
        w = a->pCreateGdiSurfaceData->Width;
        h = a->pCreateGdiSurfaceData->Height;
        fmt = a->pCreateGdiSurfaceData->Format;
        pitch = (w * 4u + 255u) & ~255u;
        // D1b-6f: cross-adapter GDI surfaces (apps refused by the UMD gate render on another
        // adapter - WARP - and share their window content with dwm through these) are written by
        // that adapter with D3DKMT_CROSS_ADAPTER_RESOURCE_PITCH_ALIGNMENT (128 B) and 4-row height
        // alignment.  Our 256 B pitch made every row of e.g. 849 / 973 / 1502 / 1626 wide windows
        // 128 B (32 px) off: the diagonally sheared Settings window of D1b-6c..6e.
        if (a->pCreateGdiSurfaceData->Type == D3DKMDT_GDISURFACE_TEXTURE_CROSSADAPTER ||
            a->pCreateGdiSurfaceData->Type == D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER) {
            pitch = (w * 4u + 127u) & ~127u;
            h = (h + 3u) & ~3u;
        }
        a->pCreateGdiSurfaceData->Pitch = pitch;
        {
            static volatile LONG gdiLogged;
            if (InterlockedIncrement(&gdiLogged) <= 40) {
                EgLog("disp: gdi surface type", a->pCreateGdiSurfaceData->Type);
                EgLog("disp:   width / pitch", ((ULONG64)w << 32) | pitch);
            }
        }
        break;
    default:
        EgLog("disp: std allocation type not supported", a->StandardAllocationType);
        return STATUS_NOT_SUPPORTED;
    }
    if (w == 0 || h == 0) {
        w = (w == 0) ? 1u : w;
        h = (h == 0) ? 1u : h;
        pitch = (pitch == 0) ? w * 4u : pitch;
    }
    /* 0x0548 (W-M6): Guard against integer overflow / oversized dimensions. */
    if (w > 16384u || h > 16384u) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(&sd, sizeof(sd));
    if (a->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_GDISURFACE) {
        // Pad GDI surface backing size to 16-row alignment + 1 guard page so Turnip's
        // VK_IMAGE_TILING_LINEAR memory requirement always fits for zero-copy ESTD-ZC.
        ULONG h_pad = (h + 15u) & ~15u;
        sd.Size = (((ULONG64)pitch * h_pad + PAGE_SIZE - 1u) & ~((ULONG64)PAGE_SIZE - 1u)) + PAGE_SIZE;
    } else {
        sd.Size = (ULONG64)pitch * h;
    }
    if (sd.Size == 0 || sd.Size > 0x20000000ull) {
        return STATUS_INVALID_PARAMETER;
    }
    sd.Magic = EG_STDALLOC_MAGIC;
    sd.StdType = a->StandardAllocationType;
    sd.Width = w;
    sd.Height = h;
    sd.Pitch = pitch;
    sd.Format = fmt;
    if (a->pAllocationPrivateDriverData != NULL) {
        RtlCopyMemory(a->pAllocationPrivateDriverData, &sd, sizeof(sd));
    }
    a->AllocationPrivateDriverDataSize = sizeof(sd);
    a->ResourcePrivateDriverDataSize = 0;
    {
        static volatile LONG logged;
        if (InterlockedIncrement(&logged) <= 16) {
            EgLog("disp: std allocation data, type", a->StandardAllocationType);
            EgLog("disp:   bytes", sd.Size);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgOpenAllocation(HANDLE hDevice, const DXGKARG_OPENALLOCATION *a)
{
    EG_TRACE("ddi OpenAllocation");
    UINT i, j;

    EG_DEVICE *dev = (EG_DEVICE *)hDevice;
    for (i = 0; i < a->NumAllocations; i++) {
        // D1b-3a: the device-specific handle is our EG_ALLOCATION (DxgkDdiPresent's allocation
        // list hands it back for the blt source / destination).  Before: any non-NULL value.
        PVOID al = NULL;
        EG_ALLOCATION *ea = NULL;
        if (dev != NULL && dev->Adapter != NULL) {
            DXGKARGCB_GETHANDLEDATA gh;
            RtlZeroMemory(&gh, sizeof(gh));
            gh.hObject = a->pOpenAllocation[i].hAllocation;
            gh.Type = DXGK_HANDLE_ALLOCATION;
            if (dev->Adapter->Dxgk.DxgkCbAcquireHandleData != NULL &&
                dev->Adapter->Dxgk.DxgkCbReleaseHandleData != NULL) {
                DXGKARG_RELEASE_HANDLE relHandle = NULL;
                al = dev->Adapter->Dxgk.DxgkCbAcquireHandleData(&gh, &relHandle);
                if (relHandle != NULL) {
                    DXGKARGCB_RELEASEHANDLEDATA rel;
                    rel.ReleaseHandle = relHandle;
                    rel.Type = DXGK_HANDLE_ALLOCATION;
                    dev->Adapter->Dxgk.DxgkCbReleaseHandleData(rel);
                }
            } else if (dev->Adapter->Dxgk.DxgkCbGetHandleData != NULL) {
                al = dev->Adapter->Dxgk.DxgkCbGetHandleData(&gh);
            }
        }
        ea = EgAsAlloc(al);
        if (ea == NULL) {
            for (j = 0; j < i; j++) {
                EG_ALLOCATION *prev = EgAsAlloc(a->pOpenAllocation[j].hDeviceSpecificAllocation);
                if (prev != NULL) {
                    EgReleaseAllocation(prev);
                }
                a->pOpenAllocation[j].hDeviceSpecificAllocation = NULL;
            }
            a->pOpenAllocation[i].hDeviceSpecificAllocation = NULL;
            return STATUS_INVALID_HANDLE;
        }
        InterlockedIncrement(&ea->Refs);
        a->pOpenAllocation[i].hDeviceSpecificAllocation = (HANDLE)ea;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCloseAllocation(HANDLE hDevice, const DXGKARG_CLOSEALLOCATION *a)
{
    EG_TRACE("ddi CloseAllocation");
    UINT i;
    UNREFERENCED_PARAMETER(hDevice);
    if (a != NULL && a->pOpenHandleList != NULL) {
        for (i = 0; i < a->NumAllocations; i++) {
            EG_ALLOCATION *al = EgAsAlloc(a->pOpenHandleList[i]);
            if (al != NULL) {
                EgReleaseAllocation(al);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCreateContext(HANDLE hDevice, DXGKARG_CREATECONTEXT *a)
{
    EG_TRACE("ddi CreateContext");
    EG_CONTEXT *c;

    if (a == NULL || a->NodeOrdinal >= EG_NODE_COUNT) {
        return STATUS_INVALID_PARAMETER;
    }
    c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EG_CONTEXT), EG_TAG);

    if (c == NULL) {
        return STATUS_NO_MEMORY;
    }
    c->Device = (EG_DEVICE *)hDevice;
    c->Node = a->NodeOrdinal;
    c->Flags = a->Flags;
    RtlZeroMemory(&a->ContextInfo, sizeof(a->ContextInfo));
    a->ContextInfo.DmaBufferSize = EG_DMA_BUF_SIZE;
    a->ContextInfo.DmaBufferSegmentSet = 1u << (EG_APERTURE_ID - 1);
    a->ContextInfo.DmaBufferPrivateDataSize = sizeof(struct elish_submit);   // W3: IB list
    if (a->Flags.SystemContext || a->Flags.VirtualAddressing) {
        a->ContextInfo.AllocationListSize = 0;
        a->ContextInfo.PatchLocationListSize = 0;
    } else {
        a->ContextInfo.AllocationListSize = 64;
        a->ContextInfo.PatchLocationListSize = 256;
    }
    a->ContextInfo.Caps.NoPatchingRequired = 1;
    a->hContext = c;
    EgLog("create context, flags", a->Flags.Value);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDestroyContext(HANDLE hContext)
{
    EG_TRACE("ddi DestroyContext");
    ExFreePoolWithTag(hContext, EG_TAG);
    return STATUS_SUCCESS;
}

// ---- scheduling ------------------------------------------------------------------------
static NTSTATUS APIENTRY EgPatch(HANDLE hAdapter, const DXGKARG_PATCH *a)
{
    EG_TRACE("ddi Patch");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSubmitCommand(HANDLE hAdapter, const DXGKARG_SUBMITCOMMAND *a)
{
    /* 0x0558: MultiEngineAware = 1 (EgQueryAdapterInfoInner), so the union member is hContext:
     * a->hContext is the EG_CONTEXT* returned by EgCreateContext, exactly as in the Virtual DDI.
     * The owning EG_PROCESS is used synchronously by EgQueueSubmit only. */
    EG_CONTEXT *c = (EG_CONTEXT *)a->hContext;
    EG_PROCESS *p = (c != NULL && c->Device != NULL) ? c->Device->Process : NULL;
    EG_SUBMIT s;

    RtlZeroMemory(&s, sizeof(s));
    s.Fence = a->SubmissionFenceId;
    s.Node = (a->NodeOrdinal < EG_NODE_COUNT) ? a->NodeOrdinal : 0u;
    s.RingId = (s.Node == 1u) ? 0u : ((s.Node == 2u) ? 3u : 2u);
    s.OwnerProc = p;                        /* 0x0558: synchronous only, cleared in the queue copy */
    EgQueueSubmit((EG_ADAPTER *)hAdapter, &s);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSubmitCommandVirtual(HANDLE hAdapter, const DXGKARG_SUBMITCOMMANDVIRTUAL *a)
{
    EG_CONTEXT *c = (EG_CONTEXT *)a->hContext;
    EG_PROCESS *p = (c != NULL && c->Device != NULL) ? c->Device->Process : NULL;
    EG_SUBMIT s;

    RtlZeroMemory(&s, sizeof(s));
    s.Fence = a->SubmissionFenceId;
    s.Node = (c != NULL && c->Node < EG_NODE_COUNT) ? c->Node : 0u;
    s.Virtual = TRUE;
    s.OwnerProc = p;                        /* 0x0558: p = c->Device->Process (synchronous only) */
    s.Va = a->DmaBufferVirtualAddress;
    s.Size = a->DmaBufferSize;
    if ((c != NULL && c->Flags.SystemContext) || s.Node == 1u) {
        s.RingId = 0u;
    } else if (c != NULL && c->Flags.GdiContext) {
        s.RingId = 1u;
    } else if (s.Node == 2u) {
        s.RingId = 3u;
    } else {
        s.RingId = 2u;
    }
    // W3: an IB list from turnip (elish_abi.h).  Copied: dxgkrnl's private data buffer is
    // not ours after this call returns.
    if (a->pDmaBufferPrivateData != NULL &&
        (SIZE_T)a->DmaBufferPrivateDataSize >= FIELD_OFFSET(struct elish_submit, ibs)) {
        const struct elish_submit *in = (const struct elish_submit *)a->pDmaBufferPrivateData;
        if (in->magic == ELISH_SUBMIT_MAGIC && in->count > 0 && in->count <= ELISH_SUBMIT_MAX_IBS &&
            (SIZE_T)a->DmaBufferPrivateDataSize >= FIELD_OFFSET(struct elish_submit, ibs) +
                                                   in->count * sizeof(struct elish_ib)) {
            s.Ibs = ExAllocatePool2(POOL_FLAG_NON_PAGED, in->count * sizeof(struct elish_ib), EG_TAG);
            if (s.Ibs != NULL) {
                RtlCopyMemory(s.Ibs, in->ibs, in->count * sizeof(struct elish_ib));
                s.IbCount = in->count;
            }
        }
    }
    if (p != NULL && p->RootBad == 0 && (p->Root[1] | p->Root[2] | p->Root[3]) != 0) {
        s.Root[1] = p->Root[1];
        s.Root[2] = p->Root[2];
        s.Root[3] = p->Root[3];
        s.ProcGen = p->PagingGen;
        s.RootOk = TRUE;
    }
    EgQueueSubmit((EG_ADAPTER *)hAdapter, &s);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgPreemptCommand(HANDLE hAdapter, const DXGKARG_PREEMPTCOMMAND *a)
{
    EG_TRACE("ddi PreemptCommand");
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    UINT node = (a->NodeOrdinal < EG_NODE_COUNT) ? a->NodeOrdinal : 0u;
    KIRQL irql;

    KeAcquireSpinLock(&ad->QueueLock, &irql);
    if ((ad->PreemptTail[node] - ad->PreemptHead[node]) < EG_PREEMPT_QUEUE) {
        ad->PreemptFences[node][ad->PreemptTail[node] % EG_PREEMPT_QUEUE] = a->PreemptionFenceId;
        ad->PreemptTail[node]++;
    } else {
        /* Keep newest fence if burst exceeds FIFO depth (higher fence supersedes older in WDDM). */
        ad->PreemptFences[node][(ad->PreemptTail[node] - 1u) % EG_PREEMPT_QUEUE] = a->PreemptionFenceId;
    }
    KeReleaseSpinLock(&ad->QueueLock, irql);
    KeSetEvent(&ad->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCancelCommand(HANDLE hAdapter, const DXGKARG_CANCELCOMMAND *a)
{
    EG_TRACE("ddi CancelCommand");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgBuildPagingBuffer(HANDLE hAdapter, DXGKARG_BUILDPAGINGBUFFER *a)
{
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    LONG n = InterlockedIncrement(&ad->PagingOps);

    if (n <= 64) {
        EgLog("paging op", a->Operation);
        EgLogFlushNow();
    }
    switch (a->Operation) {
    case DXGK_OPERATION_UPDATE_PAGE_TABLE: {
        const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u = &a->UpdatePageTable;
        ULONG64 *table = (ULONG64 *)u->PageTableAddress.CpuVirtual;
        UINT i;

        if (u->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL || table == NULL ||
            u->pPageTableEntries == NULL) {
            EgLog("update page table: unexpected mode", u->UpdateMode);
            return STATUS_SUCCESS;
        }
        BOOLEAN needInv = FALSE;
        /* 0x055A (1.3): leaf PTEs of a scanout allocation -> NC (was LLC). */
        EG_ALLOCATION *scanAl = (u->hAllocation != NULL) ? EgAsAlloc(u->hAllocation) : NULL;
        BOOLEAN forceNc = (scanAl != NULL && scanAl->IsScanout != FALSE && u->PageTableLevel == 0u) ? TRUE : FALSE;
        {
            static volatile LONG ncLog;
            if (forceNc && InterlockedIncrement(&ncLog) <= 8) {
                EgLog("0x055A: scanout leaf PTE forced NC, hAllocation", (ULONG_PTR)u->hAllocation);
                EgLog("  entries", u->NumPageTableEntries);
            }
        }
        for (i = 0; i < u->NumPageTableEntries && u->StartIndex + i < 512u; i++) {
            const DXGK_PTE *p = &u->pPageTableEntries[u->Flags.Repeat ? 0 : i];
            ULONG64 e = EgEncodePte(ad, p, u->PageTableLevel, forceNc);
            if (forceNc && p->Valid) {
                InterlockedIncrement(&g_ScanoutNcPtes);
            }
            UINT index = u->StartIndex + i;
            ULONG64 old = table[index];

            table[index] = e;
            if ((old & 1ull) != 0ull && old != e) {
                needInv = TRUE;
            }
            // W2b: the root level is also kept per process, for the hardware's level 1 table.
            if (u->PageTableLevel == EG_LEVELS - 1u && u->hProcess != NULL) {
                EG_PROCESS *proc = (EG_PROCESS *)u->hProcess;
                if (index >= 1 && index <= 3) {
                    proc->Root[index] = e;
                    if (e == 0 && p->Valid) {
                        InterlockedExchange(&proc->RootBad, 1);
                    }
                } else if (p->Valid) {
                    EgLog("root entry outside 1-4 GB, index", index);
                }
            }
        }
        // W2b7: clean the written entries to DRAM for the SMMU's table walk.
        if (i > 0) {
            KeMemoryBarrier();
            KeInvalidateRangeAllCaches(&table[u->StartIndex], i * (ULONG)sizeof(ULONG64));
            // 0x053C: Only bump per-process (or global if no process) TLB generation when
            // replacing/clearing a previously valid PTE (new 0->valid mappings are not cached
            // under InvalidTlbEntriesNotCached=1, matching Adreno740-KMD).
            if (needInv) {
                if (u->hProcess != NULL) {
                    InterlockedIncrement(&((EG_PROCESS *)u->hProcess)->PagingGen);
                } else if (u->FirstPteVirtualAddress >= ELISH_GPU_VA_MIN) {
                    InterlockedIncrement(&ad->Hw.PagingGen);
                }
            }
        }
        if (u->PageTableLevel == 0) {
            g_LeafVaBase = u->FirstPteVirtualAddress - (ULONG64)u->StartIndex * PAGE_SIZE;
            g_LeafCpu = table;
        }
        if (n <= 64) {
            EgLog("  level", u->PageTableLevel);
            EgLog("  start index", u->StartIndex);
            EgLog("  entries", u->NumPageTableEntries);
            EgLog("  process", (ULONG_PTR)u->hProcess);
            EgLog("  first pte va", u->FirstPteVirtualAddress);
            EgLog("  first entry written", i > 0 ? table[u->StartIndex] : 0);
            EgLog("  table cpu va", (ULONG_PTR)table);
        }
        return STATUS_SUCCESS;
    }
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT: {
        PPFN_NUMBER pfn;
        SIZE_T i;

        if (InterlockedIncrement(&ad->MapLogged) <= 24) {
            EgLog("map aperture, offset pages", a->MapApertureSegment.OffsetInPages);
            EgLog("  pages", a->MapApertureSegment.NumberOfPages);
            EgLog("  mdl offset", a->MapApertureSegment.MdlOffset);
            EgLog("  mdl", (ULONG_PTR)a->MapApertureSegment.pMdl);
        }
        if (g_Aperture == NULL || a->MapApertureSegment.pMdl == NULL ||
            a->MapApertureSegment.OffsetInPages + a->MapApertureSegment.NumberOfPages > EG_APERTURE_PAGES) {
            return STATUS_SUCCESS;
        }
        pfn = MmGetMdlPfnArray(a->MapApertureSegment.pMdl);
        for (i = 0; i < a->MapApertureSegment.NumberOfPages; i++) {
            g_Aperture[a->MapApertureSegment.OffsetInPages + i] =
                (ULONG)pfn[a->MapApertureSegment.MdlOffset + i];
        }
        // D1b-3a: remember where this allocation lives (for DxgkDdiPresent blts)
        {
            EG_ALLOCATION *mal = EgAsAlloc(a->MapApertureSegment.hAllocation);
            if (mal != NULL && a->MapApertureSegment.OffsetInPages >= a->MapApertureSegment.MdlOffset) {
                mal->ApBase = (ULONG)(a->MapApertureSegment.OffsetInPages - a->MapApertureSegment.MdlOffset);
                InterlockedExchange(&mal->ApMapped, 1);
            }
        }
        if (ad->MapLogged <= 24) {
            EgLog("  first frame", pfn[a->MapApertureSegment.MdlOffset]);
        }
        return STATUS_SUCCESS;
    }
    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT: {
        SIZE_T i;

        if (g_Aperture != NULL &&
            a->UnmapApertureSegment.OffsetInPages + a->UnmapApertureSegment.NumberOfPages <= EG_APERTURE_PAGES) {
            for (i = 0; i < a->UnmapApertureSegment.NumberOfPages; i++) {
                g_Aperture[a->UnmapApertureSegment.OffsetInPages + i] = 0;
            }
        }
        {
            EG_ALLOCATION *ual = EgAsAlloc(a->UnmapApertureSegment.hAllocation);
            if (ual != NULL) {
                InterlockedExchange(&ual->ApMapped, 0);
            }
        }
        return STATUS_SUCCESS;
    }
    case DXGK_OPERATION_FLUSH_TLB:
        if (a->FlushTlb.hProcess != NULL) {
            InterlockedIncrement(&((EG_PROCESS *)a->FlushTlb.hProcess)->PagingGen);
        } else {
            InterlockedIncrement(&ad->Hw.PagingGen);
        }
        return STATUS_SUCCESS;
    case DXGK_OPERATION_NOTIFY_RESIDENCY: {
        EG_ALLOCATION *ral = EgAsAlloc(a->NotifyResidency.hAllocation);
        if (ral != NULL) {
            InterlockedExchange(&ral->Resident, a->NotifyResidency.Resident ? 1 : 0);
        }
        return STATUS_SUCCESS;
    }
    case DXGK_OPERATION_DISCARD_CONTENT:
    case DXGK_OPERATION_INIT_CONTEXT_RESOURCE:
    case DXGK_OPERATION_UPDATE_CONTEXT_ALLOCATION:
        return STATUS_SUCCESS;
    default:
        // TRANSFER/FILL/VIRTUAL_*/COPY_PAGE_TABLE_ENTRIES: W1 has no real memory traffic yet.
        EgLog("paging op not executed", a->Operation);
        return STATUS_SUCCESS;
    }
}

static NTSTATUS APIENTRY EgRender(HANDLE hContext, DXGKARG_RENDER *a)
{
    EG_TRACE("ddi Render");
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(a);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY EgPresent(HANDLE hContext, DXGKARG_PRESENT *a)
{
    EG_TRACE("ddi Present");
    UNREFERENCED_PARAMETER(hContext);
    // D1b: not implemented yet (blts go through flips/CPU copies); log what dxgkrnl asks for.
    {
        static volatile LONG logged;
        if (InterlockedIncrement(&logged) <= 16) {
            EgLog("disp: present (not supported), flags", a->Flags.Value);
            EgLog("disp:   src rect right/bottom", ((ULONG64)a->SrcRect.right << 32) | (ULONG)a->SrcRect.bottom);
            EgLog("disp:   sub rects", a->SubRectCnt);
            // D1b-2a: where the blt source / destination live (GpuMmu: pAllocationInfo).
            EgLog("disp:   dma size", a->DmaSize);
            EgLog("disp:   src / dst allocations", ((ULONG64)a->NumSrcAllocations << 32) | a->NumDstAllocations);
            if (a->pAllocationInfo != NULL) {
                UINT k;
                // never past NumSrc + NumDst entries (an overread here would bugcheck)
                for (k = 0; k < 3 && k < a->NumSrcAllocations + a->NumDstAllocations; k++) {
                    const DXGK_PRESENTALLOCATIONINFO *pi = &a->pAllocationInfo[k];
                    EgLog("disp:   alloc info index", k);
                    EgLog("disp:     device allocation", (ULONG_PTR)pi->hDeviceSpecificAllocation);
                    EgLog("disp:     gpu va", pi->AllocationVirtualAddress);
                    EgLog("disp:     segment", pi->SegmentId);
                    EgLog("disp:     physical", (ULONG64)pi->PhysicalAddress.QuadPart);
                }
            }
        }
    }

    // D1b-3a: a Blt whose destination is the shared primary = CPU copy of the source's aperture
    // pages into the framebuffer (the D1b-2g run: 8 full-screen blts while DWM was down, all
    // refused -> black screen).  No GPU commands: the DMA buffer stays empty and the submission
    // only signals its fence (EgSubmitCommand).  Anything else is still NOT_SUPPORTED.
    {
        EG_CONTEXT *ctx = (EG_CONTEXT *)hContext;
        EG_ADAPTER *ad = (ctx != NULL && ctx->Device != NULL) ? ctx->Device->Adapter : NULL;
        EG_ALLOCATION *src = NULL, *dst = NULL;
        UINT srcSeg = 0;
        LONGLONG srcPhys = 0, addr = -1;
        ULONG pitch, n, k, done = 0;
        static volatile LONG blogged;
        BOOLEAN talk;

        // D1b-4a: a flip handed to DdiPresent (FlipOnVSyncMmIo drivers normally only see
        // SetVidPnSourceAddress): nothing to put in the DMA buffer, dxgkrnl programs the flip.
        // D1b-6m: an app's flip-model present redirected to DWM (apps may now run on the Adreno):
        // DWM composes the buffer itself, nothing for us to copy or flip.
        if (a->Flags.RedirectedFlip) {
            static volatile LONG rlogged;
            if (ad != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL &&
                a->pAllocationInfo != NULL && a->NumSrcAllocations > 0) {
                EG_ALLOCATION *rsrc = EgAsAlloc(a->pAllocationInfo[0].hDeviceSpecificAllocation);
                if (rsrc != NULL) {
                    /* 0x0558 (1.1): App -> DWM outbound fence.  The old MSM BO-table lookup
                     * (DbyMsmBoReadPresentFence(rsrc->Topaz.bo)) never matched a WDDM KMT handle
                     * and always returned 0.  Wait instead for the presenting process's OWN
                     * LastSubmittedRenderSeq (recorded by EgQueueSubmit), bounded to 100 ms at
                     * PASSIVE_LEVEL.  A timeout is not fatal: DWM still composes, and the
                     * WAIT_SCANOUT_IDLE return path below still protects buffer reuse. */
                    EG_PROCESS *proc = (ctx != NULL && ctx->Device != NULL) ? ctx->Device->Process : NULL;
                    LONG prodSeq = 0;
                    BOOLEAN procIsDwm = (proc != NULL && proc->IsCompositor) ? TRUE : FALSE;
                    if (proc != NULL) {
                        prodSeq = InterlockedCompareExchange(&proc->LastSubmittedRenderSeq, 0, 0);
                    } else {
                        BOOLEAN curDwm = FALSE;
                        (VOID)EgProcCurrentSnapshot(&curDwm, &prodSeq);
                    }
                    if (prodSeq != 0) {
                        UINT doneSeq = (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
                        if ((LONG)((UINT)prodSeq - doneSeq) > 0) {
                            BOOLEAN ok;
                            static volatile LONG pwaitlog;
                            InterlockedIncrement(&g_DwmProduceWaits);
                            /* DWM's own producer fence waits on its own watermark (never on App packets). */
                            ok = procIsDwm
                                ? EgWaitDwmRenderSeq((UINT)prodSeq, 100u)
                                : EgWaitRenderSeq(ad, (UINT)prodSeq, 100u);
                            if (!ok) {
                                InterlockedIncrement(&g_DwmProduceTmos);
                            }
                            if (InterlockedIncrement(&pwaitlog) <= 8) {
                                EgLog("0x0558: redirected flip waited producer RenderSeq (ok)",
                                      ((ULONG64)(UINT)prodSeq << 32) | (ULONG)ok);
                                EgLogFlushNow();
                            }
                        }
                    }
                    /* 0x0558 (1.2 mark B): handoff marker.  Publish the baseline BEFORE the
                     * active flag (full barriers) so a non-DWM WAIT_SCANOUT_IDLE never sees
                     * active=1 with a stale baseline. */
                    {
                        LONG subSeq = InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0);
                        if (!procIsDwm && prodSeq != 0) {
                            EgAdvanceRedirectedWatermark(prodSeq);
                        }
                        InterlockedExchange(&rsrc->ConsumerRenderSeq, 0);
                        InterlockedExchange(&rsrc->PresentedDwmSubmitSeq, subSeq);
                        KeMemoryBarrier();
                        InterlockedExchange(&rsrc->RedirectedActive, 1);
                        InterlockedIncrement(&g_DwmPresentMarks);
                    }
                }
            }
            g_DbyMsmState.present_serial++;
            if (InterlockedIncrement(&rlogged) <= 8) {
                EgLog("disp: present redirected flip accepted (empty dma), flags", a->Flags.Value);
            }
            return STATUS_SUCCESS;
        }
        if (a->Flags.Flip && ad != NULL && ad->Display) {
            static volatile LONG flogged;
            g_DbyMsmState.present_serial++;
            if (InterlockedIncrement(&flogged) <= 8) {
                EgLog("disp: present flip accepted (empty dma), flags", a->Flags.Value);
            }
            return STATUS_SUCCESS;
        }
        if (DbyPresentShouldAccept(0, 0, a->Flags.Blt ? 1u : 0u, a->NumSrcAllocations, a->NumDstAllocations, (ad != NULL && ad->Display) ? 1u : 0u)) {
            static volatile LONG dclogged;
            g_DbyMsmState.present_serial++;
            if (InterlockedIncrement(&dclogged) <= 8) {
                EgLog("dbygpu: present dcomp zero-copy blt accepted, flags", a->Flags.Value);
            }
            return STATUS_SUCCESS;
        }
        if (!a->Flags.Blt || ad == NULL || !ad->Display || ad->Fb == NULL) {
            return STATUS_NOT_SUPPORTED;
        }
        if (a->NumSrcAllocations + a->NumDstAllocations > 0) {
            if (a->pAllocationInfo == NULL || a->NumSrcAllocations == 0 || a->NumDstAllocations == 0) {
                return STATUS_NOT_SUPPORTED;
            }
            src = EgAsAlloc(a->pAllocationInfo[0].hDeviceSpecificAllocation);
            dst = EgAsAlloc(a->pAllocationInfo[a->NumSrcAllocations].hDeviceSpecificAllocation);
            srcSeg = a->pAllocationInfo[0].SegmentId;
            srcPhys = a->pAllocationInfo[0].PhysicalAddress.QuadPart;
        } else {
            if (a->pAllocationList == NULL) {
                return STATUS_NOT_SUPPORTED;
            }
            src = EgAsAlloc(a->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation);
            dst = EgAsAlloc(a->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation);
            srcSeg = a->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].SegmentId;
            srcPhys = a->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].PhysicalAddress.QuadPart;
        }
        talk = InterlockedIncrement(&blogged) <= 8;
        if (talk) {
            EgLog("disp: blt src allocation", (ULONG_PTR)src);
            EgLog("disp:   src std type / mapped", src != NULL ? ((ULONG64)src->StdType << 32) | (ULONG)src->ApMapped : 0xFFFFFFFFull);
            EgLog("disp:   src list segment / physical", ((ULONG64)srcSeg << 48) | (ULONG64)srcPhys);
            EgLog("disp:   dst allocation", (ULONG_PTR)dst);
            EgLog("disp:   dst std type", dst != NULL ? dst->StdType : 0xFFFFFFFFu);
        }
        if (src == NULL || dst == NULL ||
            dst->StdType != D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE ||
            (dst->IsTopaz && (dst->Topaz.flags & TOPAZGPU_ALLOC_F_PRIMARY) == 0u)) {
            return STATUS_NOT_SUPPORTED;
        }
        if (src->ApMapped) {
            addr = (LONGLONG)src->ApBase << PAGE_SHIFT;
        } else if (srcSeg == EG_APERTURE_ID && srcPhys > 0) {
            addr = srcPhys;
        }
        if (addr < 0) {
            if (talk) {
                EgLog("disp:   blt source not in the aperture", srcSeg);
            }
            return STATUS_NOT_SUPPORTED;
        }
        pitch = src->Pitch ? src->Pitch : (src->Width ? src->Width * 4u : EG_FB_PITCH);
        EgFbFront0();                       // D1b-6b: the blt writes buffer 0
        n = (a->pDstSubRects != NULL) ? a->SubRectCnt : 0u;
        for (k = 0; k < (n ? n : 1); k++) {
            RECT r = n ? a->pDstSubRects[k] : a->DstRect;
            LONG sx = r.left + (a->SrcRect.left - a->DstRect.left);
            LONG sy = r.top + (a->SrcRect.top - a->DstRect.top);
            if (r.left < 0 || r.top < 0 || sx < 0 || sy < 0 || r.right <= r.left || r.bottom <= r.top) {
                continue;
            }
            if (EgApertureToFb(ad, addr, pitch, src->Size, (ULONG)sx, (ULONG)sy, (ULONG)r.left, (ULONG)r.top,
                               (ULONG)(r.right - r.left), (ULONG)(r.bottom - r.top),
                               FALSE /* D1b-6a: no Cached allocations any more */)) {
                done++;
            }
        }
        if (talk) {
            EgLog("disp:   blt aperture offset", (ULONG64)addr);
            EgLog("disp:   blt pitch", pitch);
            EgLog("disp:   blt rects copied", ((ULONG64)done << 32) | (n ? n : 1));
        }
        /* 0x0554: Mirror GDI/fallback primary Blts to Target 1 (USB-C DP) when active in
         * Second-screen-only, Clone, or explicit Target 1 primary presentation. */
        if (done > 0u && g_DpEnable != 0u && DbyDpIsStreamActive() &&
            (InterlockedCompareExchange(&ad->Tgt0Detached, 0, 0) != 0 ||
             InterlockedCompareExchange(&ad->DpCloneMode, 0, 0) != 0 ||
             (dst->IsTopaz && dst->Topaz.vidpn == 1u))) {
            DbyDpPresentCpuScaled((const UCHAR *)ad->Fb, EG_FB_PITCH, EG_FB_W, EG_FB_H, FALSE);
        }
        InterlockedIncrement(&ad->Copies);
        return STATUS_SUCCESS;
    }
}

static NTSTATUS APIENTRY EgResetFromTimeout(HANDLE hAdapter)
{
    EG_TRACE("ddi ResetFromTimeout");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    LONG tdr = InterlockedIncrement(&a->TdrCount);
    UINT n;

    EgLog("reset from timeout (n0)", a->LastSubmittedFence[0]);
    EgLog("  last completed (n0)", a->LastCompletedFence[0]);
    EgLog("  tdr count", (ULONG)tdr);
    /* 0x0547/0x0549: Advance all nodes' LastCompletedFence strictly under DIRQL sync! */
    for (n = 0u; n < EG_NODE_COUNT; n++) {
        EgAdvanceAbortedFenceSync(a, n, (UINT)InterlockedCompareExchange(&a->LastSubmittedFence[n], 0, 0));
        InterlockedIncrement(&a->NodeEpoch[n]);
    }
    InterlockedIncrement(&a->Epoch);        // W2b3: the worker drops its queues
    {
        KLOCK_QUEUE_HANDLE lh;
        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        DbyMsmResetFences(&g_DbyMsmState);
        KeReleaseInStackQueuedSpinLock(&lh);
    }
    if (tdr <= 3 && a->Hw.Gpu != NULL) {
        /* 0x0549 (G-C6/TDR): Schedule real GBIF-halt + RBBM_SW_RESET + SQE/ME_INIT reinit in worker. */
        InterlockedExchange(&a->NeedHwReset, 1);
    } else {
        a->Hw.Broken = TRUE;                // repeated hangs: fail-safe off
    }
    KeSetEvent(&a->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgRestartFromTimeout(HANDLE hAdapter)
{
    EG_TRACE("ddi RestartFromTimeout");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    if (a != NULL && !a->Hw.Broken) {
        GmuDcvsNotifySubmit();
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EgScanPos(EG_ADAPTER *ad, struct elish_escape_scanpos *q)
{
    static volatile LONG logged;
    LARGE_INTEGER f, now;
    ULONG line, frame;
    BOOLEAN talk;

    if (ad == NULL || !ad->Display || ad->SystemDisplay != 0 || !g_DisplayEnable ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || !EgIntf1Init()) {
        return STATUS_NOT_SUPPORTED;
    }
    talk = InterlockedIncrement(&logged) <= 4;
    EgIntf1ReadPos(&frame, &line);
    now = KeQueryPerformanceCounter(&f);
    q->version = 1;
    q->line = line;
    q->frame = frame;
    q->vtotal = g_Intf1Vtotal;
    q->htotal = g_Intf1Htotal;
    q->v_active_start = g_Intf1Vstart;
    q->v_active_end = g_Intf1Vend;
    q->qpc = (unsigned long long)now.QuadPart;
    q->qpc_freq = (unsigned long long)f.QuadPart;
    if (talk) {
        EgLog("scan: line / frame", ((ULONG64)line << 32) | frame);
        EgLogFlushNow();
    }
    return STATUS_SUCCESS;
}

/* 0x0554: Check whether an IOVA is currently locked by DPU6 direct scanout or armed flip. */
static BOOLEAN EgIsScanoutAddrBusy(ULONGLONG iova)
{
    if (iova == 0ull || InterlockedCompareExchange(&g_MdssDirectMode, 0, 0) == 0) {
        return FALSE;
    }
    if ((ULONGLONG)g_MdssDirectLatchedAddr == iova) {
        return TRUE;
    }
    if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0 &&
        (ULONGLONG)g_MdssDirectArmedAddr == iova) {
        return TRUE;
    }
    return FALSE;
}

/* 0x0557: Resolve a WAIT_SCANOUT_IDLE handle as a WDDM allocation (the UMD now sends
 * res->base.hKMAllocation, the same namespace as DPIN's km_alloc).  DxgkCbAcquireHandleData
 * requires IRQL <= APC_LEVEL, so callers must be at PASSIVE_LEVEL and must NOT hold
 * g_DbyMsmLock / g_MdssDirectLock.  On success the caller releases *pRel with
 * EgWaitScanReleaseAlloc() (every path, including early returns).  Returns NULL when the
 * handle is not one of our allocations; the caller then keeps the legacy MSM-table path. */
static EG_ALLOCATION *EgWaitScanAcquireAlloc(EG_ADAPTER *ad, ULONG hAlloc,
                                             DXGKARG_RELEASE_HANDLE *pRel)
{
    DXGKARGCB_GETHANDLEDATA gh;
    PVOID rawAl = NULL;

    *pRel = NULL;
    if (ad == NULL || hAlloc == 0u) {
        return NULL;
    }
    RtlZeroMemory(&gh, sizeof(gh));
    gh.hObject = (D3DKMT_HANDLE)hAlloc;
    gh.Type = DXGK_HANDLE_ALLOCATION;
    if (ad->Dxgk.DxgkCbAcquireHandleData != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
        rawAl = ad->Dxgk.DxgkCbAcquireHandleData(&gh, pRel);
        if (EgAsAlloc(rawAl) == NULL && *pRel != NULL) {
            DXGKARGCB_RELEASEHANDLEDATA rel;
            rel.ReleaseHandle = *pRel;
            rel.Type = DXGK_HANDLE_ALLOCATION;
            ad->Dxgk.DxgkCbReleaseHandleData(rel);
            *pRel = NULL;
        }
    } else if (ad->Dxgk.DxgkCbGetHandleData != NULL) {
        rawAl = ad->Dxgk.DxgkCbGetHandleData(&gh);
    }
    return EgAsAlloc(rawAl);
}

static VOID EgWaitScanReleaseAlloc(EG_ADAPTER *ad, DXGKARG_RELEASE_HANDLE relHandle)
{
    if (ad != NULL && relHandle != NULL && ad->Dxgk.DxgkCbReleaseHandleData != NULL) {
        DXGKARGCB_RELEASEHANDLEDATA rel;
        rel.ReleaseHandle = relHandle;
        rel.Type = DXGK_HANDLE_ALLOCATION;
        ad->Dxgk.DxgkCbReleaseHandleData(rel);
    }
}

/* 0x0557: Is a resolved WDDM allocation still in use by direct scanout / an unconfirmed flip?
 * Mirrors 6S Pro DispWaitBoNotScanning, but ONLY on per-allocation evidence:
 *   1. the allocation's own RenderSeq fence (DirectFence) is not yet completed;
 *   2. it is bound to a CB7 slot (DirectIova != 0) whose slot is still active / prev / queued /
 *      superseded-protected;
 *   3. its DirectIova equals the live DPU VIG0/VIG1 SRC0_ADDR (being scanned right now).
 * Deliberately NO global EgFlipPending() / g_DfpHasJob / g_MdssDirectPending here: those
 * describe the latest flip submitted by ANYONE (DWM flips every frame, so they are almost
 * always set) and may belong to a different BO.  This BO's own pending flip and "latch not
 * yet confirmed" are already covered by its own slot protection plus the live SRC0 address;
 * a global flag must not stall an already-idle back buffer for up to 25 ms per frame.
 * Lock-free: reads the same atomics the flip path publishes; no g_MdssDirectLock is held. */
static BOOLEAN EgAllocScanoutBusy(EG_ADAPTER *ad, EG_ALLOCATION *al)
{
    LONG sl, iova;
    UINT doneSeq, fence;

    if (ad == NULL || al == NULL || ad->Hw.Broken) {
        return FALSE;
    }
    /* 1) Per-allocation RenderSeq fence: not yet covered by the matching completion watermark.
     * 0x0558: a fence snapshotted from DWM's own per-process RenderSeq (DirectDwm) is checked
     * against g_DwmLastCompletedRenderSeq, not the global contiguous RenderSeqCompleted. */
    doneSeq = (InterlockedCompareExchange(&al->DirectDwm, 0, 0) != 0)
        ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
        : (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
    fence = (UINT)InterlockedCompareExchange(&al->DirectFence, 0, 0);
    if ((LONG)(fence - doneSeq) > 0) {
        return TRUE;
    }
    /* 2) Only an allocation actually bound by DPIN can be protected by a CB7 slot.
     * Zero-init DirectSlot (0) is NOT a slot binding, hence the DirectIova != 0 guard. */
    sl = InterlockedCompareExchange(&al->DirectSlot, 0, 0);
    iova = InterlockedCompareExchange(&al->DirectIova, 0, 0);
    if (iova != 0) {
        if (sl >= 0 && (sl == g_MdssDirectActiveSlot || sl == g_MdssDirectPrevActiveSlot ||
                        sl == g_MdssDirectQueuedSlot || EgMdssDirectIsSlotProtected(sl))) {
            return TRUE;
        }
        /* 3) The DPU is scanning this allocation's IOVA right now. */
        if (g_DpuVig0 != NULL && DPU_RD(g_DpuVig0, EG_SSPP_SRC0_ADDR) == (ULONG)iova) {
            return TRUE;
        }
        if (g_DpuVig1 != NULL && DPU_RD(g_DpuVig1, EG_SSPP_SRC0_ADDR) == (ULONG)iova) {
            return TRUE;
        }
    }
    /* 4) 0x0558: handed to DWM by RedirectedFlip but the compositor has not finished sampling
     * it yet (6S Pro MsmConsumerBusyLocked / MsmWaitDwmComposeIdle parity).  Only non-critical
     * callers reach the wait; DWM/csrss/winlogon are never held back.  Note this check must
     * run even when DirectIova == 0: App swap-chain buffers are DWM-composited, not DPIN'd. */
    if (EgDwmComposePending(al)) {
        return TRUE;
    }
    return FALSE;
}

/* 0x0558: bounded PASSIVE_LEVEL wait for the compositor's OWN completion watermark.  Mirrors
 * EgWaitRenderSeq() but polls g_DwmLastCompletedRenderSeq, so DWM's fence never waits for
 * unrelated App RenderSeqs (the global contiguous watermark would include them). */
static BOOLEAN EgWaitDwmRenderSeq(UINT targetSeq, ULONG timeoutMs)
{
    LARGE_INTEGER qf = { 0 };
    ULONG64 startQpc, deadlineQpc;

    if (targetSeq == 0u) {
        return TRUE;
    }
    if ((LONG)(targetSeq - (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)) <= 0) {
        return TRUE;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || timeoutMs == 0u) {
        return FALSE;
    }
    startQpc = (ULONG64)KeQueryPerformanceCounter(&qf).QuadPart;
    if (qf.QuadPart <= 0) {
        qf.QuadPart = 19200000LL;
    }
    deadlineQpc = startQpc + ((ULONG64)qf.QuadPart * (ULONG64)timeoutMs) / 1000ull;
    while ((LONG)(targetSeq - (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)) > 0) {
        if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart >= deadlineQpc) {
            return FALSE;
        }
        EgHiWaitUs(500u);                   /* 0x0559: 500 us high-res step */
    }
    return TRUE;
}

/* 0x0558: port of 6S Pro MsmWaitDwmComposeIdle() (msm.c:194-272) for ONE allocation's
 * RedirectedFlip baseline.  PASSIVE_LEVEL only; every path is bounded by timeoutMs.
 *  1. wait until DWM completed at least one NEW submit + hardware-latched flip strictly after
 *     the baseline AND no newer DWM submit is still mid-flight (6S Pro msm.c:225 condition),
 *     sleeping on g_DwmComposeEvent with the remaining budget;
 *  2. CAS-clear the baseline and clear RedirectedActive (a newer handoff restarts the check);
 *  3. if DWM's last GPU submit RenderSeq is not yet retired in g_DwmLastCompletedRenderSeq,
 *     wait for that OWN watermark with the remaining budget.
 * DWM inactive for > 150 ms (screen off / suspended) => stop waiting and clear the marker.
 * Returns TRUE when the handoff is idle (or DWM inactive), FALSE on timeout / device lost. */
static BOOLEAN EgWaitDwmComposeIdle(EG_ADAPTER *ad, EG_ALLOCATION *al, ULONG timeoutMs)
{
    LARGE_INTEGER freq = { 0 };
    LONG64 t0, deadline;
    LONG baseline;
    BOOLEAN waited = FALSE;

    if (ad == NULL || al == NULL || timeoutMs == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    if (InterlockedCompareExchange(&al->RedirectedActive, 0, 0) == 0 &&
        InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, 0) == 0) {
        return TRUE;
    }
    if (EgIsCriticalSystemProcess()) {
        return TRUE;                        /* DWM / critical processes never wait on DWM */
    }
    InterlockedIncrement(&g_DwmWaitCalls);
    t0 = KeQueryPerformanceCounter(&freq).QuadPart;
    if (freq.QuadPart <= 0) {
        freq.QuadPart = 19200000LL;
    }
    deadline = t0 + (freq.QuadPart * (LONG64)timeoutMs) / 1000LL;

    if (InterlockedCompareExchange(&al->RedirectedActive, 0, 0) != 0) {
        baseline = InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, 0);
        if (baseline == 0) {
            InterlockedExchange(&al->RedirectedActive, 0);
        } else {
            for (;;) {
                LONG64 snap;
                BOOLEAN needWait;
                KIRQL irql;
                LONG64 now, remTicks, rem100ns;
                LARGE_INTEGER due;

                if (ad->Hw.Broken) {
                    return FALSE;
                }
                if (!EgDwmIsActive(&freq, &now)) {
                    /* DWM went idle (screen off / suspended): stop waiting, clear the stale marker. */
                    if (InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, baseline) == baseline) {
                        InterlockedExchange(&al->ConsumerRenderSeq, 0);
                        KeMemoryBarrier();
                        InterlockedExchange(&al->RedirectedActive, 0);
                    }
                    return TRUE;
                }
                /* 0x055I (R1): 6S Pro V2 snapshot check under g_DwmComposeLock (no curSubSeq-curFlipSeq!). */
                KeAcquireSpinLock(&g_DwmComposeLock, &irql);
                snap = InterlockedCompareExchange64(&g_DwmFlipSnapshot, 0, 0);
                needWait = !EgConsumerReleased(baseline, snap);
                if (needWait) {
                    KeClearEvent(&g_DwmComposeEvent);
                }
                KeReleaseSpinLock(&g_DwmComposeLock, irql);
                if (!needWait) {
                    UINT fSeq = (UINT)((ULONGLONG)snap >> 32);
                    UINT fRen = (UINT)((ULONGLONG)snap & 0xFFFFFFFFull);
                    LONG delta = (LONG)(fSeq - (UINT)baseline);
                    if (delta > 0) {
                        InterlockedExchangeAdd(&g_DwmWaitSeqDelta, delta);
                    }
                    if (InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, baseline) == baseline) {
                        InterlockedExchange(&al->ConsumerRenderSeq, (LONG)fRen);
                        KeMemoryBarrier();
                        InterlockedExchange(&al->RedirectedActive, 0);
                        break;
                    }
                    /* A newer RedirectedFlip replaced the baseline while we were waiting. */
                    baseline = InterlockedCompareExchange(&al->PresentedDwmSubmitSeq, 0, 0);
                    if (baseline == 0) {
                        InterlockedExchange(&al->RedirectedActive, 0);
                        break;
                    }
                    if (KeQueryPerformanceCounter(NULL).QuadPart >= deadline) {
                        InterlockedIncrement(&g_DwmWaitTimeouts);
                        return FALSE;
                    }
                    continue;
                }
                now = KeQueryPerformanceCounter(NULL).QuadPart;
                if (now >= deadline) {
                    InterlockedIncrement(&g_DwmWaitTimeouts);
                    return FALSE;
                }
                remTicks = deadline - now;
                rem100ns = (remTicks * 10000000LL) / freq.QuadPart;
                if (rem100ns <= 0) {
                    InterlockedIncrement(&g_DwmWaitTimeouts);
                    return FALSE;
                }
                if (!waited) {
                    waited = TRUE;
                    InterlockedIncrement(&g_DwmWaitWaited);
                }
                due.QuadPart = -rem100ns;
                (VOID)KeWaitForSingleObject(&g_DwmComposeEvent, Executive, KernelMode, FALSE, &due);
            }
        }
    }

    /* Phase 2 (0x055I R1): wait ONLY on this buffer's latched fixed ConsumerRenderSeq,
     * never chasing the advancing global g_DwmLastRenderSeq. */
    {
        UINT cSeq = (UINT)InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, 0);
        if (cSeq != 0u &&
            (LONG)(cSeq - (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)) > 0) {
            LONG64 now = KeQueryPerformanceCounter(NULL).QuadPart;
            ULONG remainMs;
            if (now >= deadline) {
                InterlockedIncrement(&g_DwmWaitTimeouts);
                return FALSE;
            }
            remainMs = (ULONG)(((deadline - now) * 1000LL) / freq.QuadPart);
            if (remainMs == 0u) {
                remainMs = 1u;
            }
            if (!EgWaitDwmRenderSeq(cSeq, remainMs)) {
                InterlockedIncrement(&g_DwmWaitTimeouts);
                return FALSE;
            }
        }
        if (cSeq != 0u) {
            (VOID)InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, (LONG)cSeq);
        }
    }
    return TRUE;
}

/* 0x0557/0x0558: PASSIVE_LEVEL wait until EgAllocScanoutBusy() clears.
 *  - direct-scan fence part: EgWaitDwmRenderSeq() for a DWM-owned DirectFence (DirectDwm), else
 *    EgWaitRenderSeq() for App fences, both with the remaining budget;
 *  - 0x0558 DWM handoff part: EgWaitDwmComposeIdle() (event wait) with the remaining budget;
 *  - everything else polls at 1 ms granularity.
 * Total budget = min(timeoutMs, 100 ms) (0x0558 hard cap; UMD passes 25 ms).
 * Returns TRUE when idle or the device is lost (caller checks ad->Hw.Broken), FALSE on timeout. */
static BOOLEAN EgWaitScanoutAllocIdle(EG_ADAPTER *ad, EG_ALLOCATION *al, ULONG timeoutMs)
{
    LARGE_INTEGER qf = { 0 };
    ULONG64 startQpc, deadlineQpc;
    UINT fence;
    BOOLEAN fenceDwm;

    if (ad == NULL || al == NULL) {
        return TRUE;
    }
    if (!EgAllocScanoutBusy(ad, al)) {
        return TRUE;
    }
    if (timeoutMs == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    /* 0x055H (Defense 3): Mirror Xiaomi Pad 6S Pro non-DWM scanout wait floor.
     * Under DWM run_ahead=1, apps must not overwrite a redirected front buffer
     * that is still armed/pending/active on display within 25 ms. */
    if ((InterlockedCompareExchange(&al->RedirectedActive, 0, 0) != 0 ||
         InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, 0) != 0) &&
        !EgIsCriticalSystemProcess() && timeoutMs < 80u) {
        timeoutMs = 80u;
    }
    if (timeoutMs > 100u) {
        timeoutMs = 100u;                   /* 0x0558: never wait longer than 100 ms */
    }
    InterlockedIncrement(&g_WaitScanWaited);
    startQpc = (ULONG64)KeQueryPerformanceCounter(&qf).QuadPart;
    if (qf.QuadPart <= 0) {
        qf.QuadPart = 19200000LL;
    }
    deadlineQpc = startQpc + ((ULONG64)qf.QuadPart * (ULONG64)timeoutMs) / 1000ull;
    for (;;) {
        ULONG64 nowQpc;
        if (ad->Hw.Broken) {
            return TRUE;
        }
        fenceDwm = (InterlockedCompareExchange(&al->DirectDwm, 0, 0) != 0);
        fence = (UINT)InterlockedCompareExchange(&al->DirectFence, 0, 0);
        if (fence != 0u &&
            (LONG)(fence - (fenceDwm
                ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
                : (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0))) > 0) {
            ULONG remainMs;
            nowQpc = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
            if (nowQpc >= deadlineQpc) {
                break;
            }
            remainMs = (ULONG)(((deadlineQpc - nowQpc) * 1000ull) / (ULONG64)qf.QuadPart);
            if (remainMs == 0u) {
                remainMs = 1u;
            }
            if (fenceDwm) {
                (VOID)EgWaitDwmRenderSeq(fence, remainMs);
            } else {
                (VOID)EgWaitRenderSeq(ad, fence, remainMs);
            }
        }
        if (ad->Hw.Broken) {
            return TRUE;
        }
        /* 0x0558/0x055I: DWM handoff wait for non-critical callers (PASSIVE, remaining budget). */
        if ((InterlockedCompareExchange(&al->RedirectedActive, 0, 0) != 0 ||
             InterlockedCompareExchange(&al->ConsumerRenderSeq, 0, 0) != 0) &&
            !EgIsCriticalSystemProcess()) {
            ULONG remainMs;
            nowQpc = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
            if (nowQpc >= deadlineQpc) {
                break;
            }
            remainMs = (ULONG)(((deadlineQpc - nowQpc) * 1000ull) / (ULONG64)qf.QuadPart);
            if (remainMs == 0u) {
                remainMs = 1u;
            }
            (VOID)EgWaitDwmComposeIdle(ad, al, remainMs);
        }
        if (!EgAllocScanoutBusy(ad, al)) {
            return TRUE;
        }
        if ((ULONG64)KeQueryPerformanceCounter(NULL).QuadPart >= deadlineQpc) {
            break;
        }
        EgHiWaitUs(500u);                   /* 0x0559: 500 us high-res step (was 1 ms coarse) */
    }
    InterlockedIncrement(&g_WaitScanTimeouts);
    return FALSE;
}

/* 0x0554: Safe PASSIVE_LEVEL handler for TOPAZGPU_NR_SYNCOBJ_* user-pointer array escapes. */
static BOOLEAN EgHandleSyncobjArrayEscape(struct topazgpu_escape *esc)
{
    __u32 handles[64];
    __u64 points[64];
    KLOCK_QUEUE_HANDLE lh;

    if (esc == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return FALSE;
    }
    switch (esc->nr) {
    case TOPAZGPU_NR_SYNCOBJ_RESET:
    case TOPAZGPU_NR_SYNCOBJ_SIGNAL: {
        const struct drm_syncobj_array *arr = (const struct drm_syncobj_array *)esc->data;
        if (esc->size < sizeof(*arr) || arr->count_handles == 0u || arr->count_handles > 64u ||
            arr->handles == 0ull) {
            esc->ret = -22;
            return TRUE;
        }
        __try {
            ProbeForRead((PVOID)(ULONG_PTR)arr->handles,
                         (SIZE_T)arr->count_handles * sizeof(__u32), sizeof(__u32));
            RtlCopyMemory(handles, (const VOID *)(ULONG_PTR)arr->handles,
                          (SIZE_T)arr->count_handles * sizeof(__u32));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            esc->ret = -14; /* -EFAULT */
            return TRUE;
        }
        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        esc->ret = (esc->nr == TOPAZGPU_NR_SYNCOBJ_RESET)
            ? DbyMsmSyncobjResetArray(&g_DbyMsmState, handles, arr->count_handles)
            : DbyMsmSyncobjSignalArray(&g_DbyMsmState, handles, arr->count_handles);
        KeReleaseInStackQueuedSpinLock(&lh);
        return TRUE;
    }
    case TOPAZGPU_NR_SYNCOBJ_TIMELINE_SIGNAL: {
        const struct drm_syncobj_timeline_array *ta = (const struct drm_syncobj_timeline_array *)esc->data;
        if (esc->size < sizeof(*ta) || ta->count_handles == 0u || ta->count_handles > 64u ||
            ta->handles == 0ull || ta->points == 0ull) {
            esc->ret = -22;
            return TRUE;
        }
        __try {
            ProbeForRead((PVOID)(ULONG_PTR)ta->handles,
                         (SIZE_T)ta->count_handles * sizeof(__u32), sizeof(__u32));
            ProbeForRead((PVOID)(ULONG_PTR)ta->points,
                         (SIZE_T)ta->count_handles * sizeof(__u64), sizeof(__u32));
            RtlCopyMemory(handles, (const VOID *)(ULONG_PTR)ta->handles,
                          (SIZE_T)ta->count_handles * sizeof(__u32));
            RtlCopyMemory(points, (const VOID *)(ULONG_PTR)ta->points,
                          (SIZE_T)ta->count_handles * sizeof(__u64));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            esc->ret = -14;
            return TRUE;
        }
        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        esc->ret = DbyMsmSyncobjTimelineSignalArray(&g_DbyMsmState, handles, points, ta->count_handles);
        KeReleaseInStackQueuedSpinLock(&lh);
        return TRUE;
    }
    case TOPAZGPU_NR_SYNCOBJ_QUERY: {
        const struct drm_syncobj_timeline_array *ta = (const struct drm_syncobj_timeline_array *)esc->data;
        if (esc->size < sizeof(*ta) || ta->count_handles == 0u || ta->count_handles > 64u ||
            ta->handles == 0ull || ta->points == 0ull) {
            esc->ret = -22;
            return TRUE;
        }
        __try {
            ProbeForRead((PVOID)(ULONG_PTR)ta->handles,
                         (SIZE_T)ta->count_handles * sizeof(__u32), sizeof(__u32));
            RtlCopyMemory(handles, (const VOID *)(ULONG_PTR)ta->handles,
                          (SIZE_T)ta->count_handles * sizeof(__u32));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            esc->ret = -14;
            return TRUE;
        }
        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        esc->ret = DbyMsmSyncobjTimelineQueryArray(&g_DbyMsmState, handles, points,
                                                   ta->count_handles, ta->flags);
        KeReleaseInStackQueuedSpinLock(&lh);
        if (esc->ret == 0) {
            __try {
                ProbeForWrite((PVOID)(ULONG_PTR)ta->points,
                              (SIZE_T)ta->count_handles * sizeof(__u64), sizeof(__u32));
                RtlCopyMemory((PVOID)(ULONG_PTR)ta->points, points,
                              (SIZE_T)ta->count_handles * sizeof(__u64));
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                esc->ret = -14;
            }
        }
        return TRUE;
    }
    case TOPAZGPU_NR_SYNCOBJ_WAIT: {
        struct drm_syncobj_wait *w = (struct drm_syncobj_wait *)esc->data;
        __u32 first = 0u;
        ULONG maxIter, iter;
        int ready = 0;
        if (esc->size < 32u || w->count_handles == 0u || w->count_handles > 64u || w->handles == 0ull) {
            esc->ret = -22;
            return TRUE;
        }
        __try {
            ProbeForRead((PVOID)(ULONG_PTR)w->handles,
                         (SIZE_T)w->count_handles * sizeof(__u32), sizeof(__u32));
            RtlCopyMemory(handles, (const VOID *)(ULONG_PTR)w->handles,
                          (SIZE_T)w->count_handles * sizeof(__u32));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            esc->ret = -14;
            return TRUE;
        }
        maxIter = (w->timeout_nsec <= 0) ? 0u : 500u;
        for (iter = 0u; ; iter++) {
            KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
            ready = DbyMsmSyncobjCheckReady(&g_DbyMsmState, handles, w->count_handles, w->flags, &first);
            KeReleaseInStackQueuedSpinLock(&lh);
            if (ready) {
                w->first_signaled = first;
                esc->ret = 0;
                return TRUE;
            }
            if (iter >= maxIter) {
                esc->ret = -62; /* -ETIME */
                return TRUE;
            }
            {
                LARGE_INTEGER sl;
                sl.QuadPart = -10000LL; /* 1 ms */
                KeDelayExecutionThread(KernelMode, FALSE, &sl);
            }
        }
    }
    case TOPAZGPU_NR_SYNCOBJ_TIMELINE_WAIT: {
        struct drm_syncobj_timeline_wait *w = (struct drm_syncobj_timeline_wait *)esc->data;
        __u32 first = 0u;
        ULONG maxIter, iter;
        int ready = 0;
        if (esc->size < 40u || w->count_handles == 0u || w->count_handles > 64u ||
            w->handles == 0ull || w->points == 0ull) {
            esc->ret = -22;
            return TRUE;
        }
        __try {
            ProbeForRead((PVOID)(ULONG_PTR)w->handles,
                         (SIZE_T)w->count_handles * sizeof(__u32), sizeof(__u32));
            ProbeForRead((PVOID)(ULONG_PTR)w->points,
                         (SIZE_T)w->count_handles * sizeof(__u64), sizeof(__u32));
            RtlCopyMemory(handles, (const VOID *)(ULONG_PTR)w->handles,
                          (SIZE_T)w->count_handles * sizeof(__u32));
            RtlCopyMemory(points, (const VOID *)(ULONG_PTR)w->points,
                          (SIZE_T)w->count_handles * sizeof(__u64));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            esc->ret = -14;
            return TRUE;
        }
        maxIter = (w->timeout_nsec <= 0) ? 0u : 500u;
        for (iter = 0u; ; iter++) {
            KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
            ready = DbyMsmSyncobjTimelineCheckReady(&g_DbyMsmState, handles, points,
                                                    w->count_handles, w->flags, &first);
            KeReleaseInStackQueuedSpinLock(&lh);
            if (ready) {
                w->first_signaled = first;
                esc->ret = 0;
                return TRUE;
            }
            if (iter >= maxIter) {
                esc->ret = -62; /* -ETIME */
                return TRUE;
            }
            {
                LARGE_INTEGER sl;
                sl.QuadPart = -10000LL; /* 1 ms */
                KeDelayExecutionThread(KernelMode, FALSE, &sl);
            }
        }
    }
    default:
        return FALSE;
    }
}

static NTSTATUS APIENTRY EgEscape(HANDLE hAdapter, const DXGKARG_ESCAPE *a)
{
    if (a != NULL && a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= 24u && ((const ULONG *)a->pPrivateDriverData)[0] == 0x44435653u) {
        ULONG *out = (ULONG *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        GmuDcvsGetStats(&out[1], &out[2], &out[3], &out[4], &out[5]);
        if (a->PrivateDriverDataSize >= 40u) {
            GmuDcvsGetPowerStats(&out[6], &out[7], &out[8], &out[9]);
        }
        if (a->PrivateDriverDataSize >= 48u && ad != NULL) {
            out[10] = (ULONG)ad->TdrCount;
            out[11] = (ULONG)ad->TdrRecovered;
        }
        return STATUS_SUCCESS;
    }
    if (a != NULL && a->pPrivateDriverData != NULL &&
        a->PrivateDriverDataSize >= sizeof(struct topazgpu_escape) &&
        ((const struct topazgpu_escape *)a->pPrivateDriverData)->magic == TOPAZGPU_ESC_MAGIC) {
        struct topazgpu_escape *esc = (struct topazgpu_escape *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        KLOCK_QUEUE_HANDLE lh;
        LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
        int isCrit = EgIsCriticalSystemProcess() ? 1 : 0;
        __u32 waitFence = 0u;
        ULONGLONG waitScanIova = 0ull;
        ULONG waitTimeoutMs = 0u;
        BOOLEAN doWaitScanout = FALSE;
        BOOLEAN doWaitScanoutV2 = FALSE;
        BOOLEAN doWaitFence = FALSE;
        BOOLEAN doPanelScaleSync = FALSE;
        ULONG panelStretch = 0u;
        BOOLEAN panelPersist = FALSE;
        struct topazgpu_wait_scanout_idle *waitScanW = NULL;
        struct topazgpu_wait_scanout_idle_v2 *waitScanV2W = NULL;
        struct topazgpu_mark_redirected *markW = NULL;   /* 0x055A: MARK_REDIRECTED */

        if (EgHandleSyncobjArrayEscape(esc)) {
            return STATUS_SUCCESS;
        }

        KeAcquireInStackQueuedSpinLock(&g_DbyMsmLock, &lh);
        DbyMsmHandleEscapeEx2(&g_DbyMsmState, esc,
                              (ULONG64)now.QuadPart, (ULONG64)(ULONG_PTR)a->hDevice, isCrit);
        if (esc->nr == TOPAZGPU_NR_PANEL_SCALING &&
            esc->size >= sizeof(struct topazgpu_panel_scaling) && esc->ret == 0) {
            const struct topazgpu_panel_scaling *ps = (const struct topazgpu_panel_scaling *)esc->data;
            if (ps->op == TOPAZGPU_PANEL_SCALING_SET) {
                doPanelScaleSync = TRUE;
                panelStretch = (ps->stretch_fill != 0u) ? 1u : 0u;
                panelPersist = ((ps->flags & TOPAZGPU_PANEL_SCALING_F_PERSIST) != 0u) ? TRUE : FALSE;
            }
        } else if (esc->nr == TOPAZGPU_NR_SCANOUT_HINT &&
                   esc->size >= sizeof(unsigned int) && esc->ret == 0) {
            /* 0x055A (1.3): thread-scoped hint sent by the UMD around creating primary / presentable
             * linear images; the next EgCreateAllocation on this thread is marked IsScanout. */
            const unsigned int hintOn = *(const unsigned int *)esc->data;
            LONG tid = (LONG)(ULONG_PTR)PsGetCurrentThreadId();
            if (hintOn != 0u) {
                InterlockedExchange(&g_ScanoutHintTid, tid);
                InterlockedExchange(&g_ScanoutHintOn, 1);
            } else if (InterlockedCompareExchange(&g_ScanoutHintTid, 0, 0) == tid) {
                InterlockedExchange(&g_ScanoutHintOn, 0);
            }
        } else if (ad != NULL && esc->nr == TOPAZGPU_NR_MARK_REDIRECTED &&
                   esc->size >= sizeof(struct topazgpu_mark_redirected) && esc->ret == 0) {
            markW = (struct topazgpu_mark_redirected *)esc->data;
        } else if (ad != NULL && esc->nr == TOPAZGPU_NR_WAIT_SCANOUT_IDLE &&
                   esc->size >= sizeof(struct topazgpu_wait_scanout_idle) && esc->ret == 0) {
            const struct topazgpu_wait_scanout_idle *w = (const struct topazgpu_wait_scanout_idle *)esc->data;
            __u32 pinned = 0u, untracked = 0u;
            waitScanW = (struct topazgpu_wait_scanout_idle *)w;
            waitFence = DbyMsmBoReadPresentFence(&g_DbyMsmState, w->handle, &pinned, &untracked);
            waitScanIova = DbyMsmBoGetIova(&g_DbyMsmState, w->handle);
            waitTimeoutMs = (w->timeout_ms > 500u) ? 500u : w->timeout_ms;
            if ((waitFence != 0u || EgIsScanoutAddrBusy(waitScanIova)) && waitTimeoutMs > 0u) {
                doWaitScanout = TRUE;
            }
        } else if (ad != NULL && esc->nr == TOPAZGPU_NR_WAIT_SCANOUT_IDLE_V2 &&
                   esc->size >= sizeof(struct topazgpu_wait_scanout_idle_v2) && esc->ret == 0) {
            struct topazgpu_wait_scanout_idle_v2 *w = (struct topazgpu_wait_scanout_idle_v2 *)esc->data;
            __u32 pinned = 0u, untracked = 0u;
            UINT doneSeq = (UINT)InterlockedCompareExchange(&ad->RenderSeqCompleted, 0, 0);
            BOOLEAN fenceBusy, scanBusy;
            waitScanV2W = w;
            waitFence = DbyMsmBoReadPresentFence(&g_DbyMsmState, w->handle, &pinned, &untracked);
            waitScanIova = DbyMsmBoGetIova(&g_DbyMsmState, w->handle);
            fenceBusy = (waitFence != 0u && (LONG)(waitFence - doneSeq) > 0);
            scanBusy = EgIsScanoutAddrBusy(waitScanIova);
            if (ad->Hw.Broken) {
                w->result = TOPAZGPU_SCANOUT_DEVICE_LOST;
            } else if (fenceBusy || scanBusy) {
                if ((w->flags & TOPAZGPU_SCANOUT_F_POLL_ONLY) != 0u || w->timeout_ms == 0u) {
                    w->result = TOPAZGPU_SCANOUT_BUSY;
                } else {
                    waitTimeoutMs = (w->timeout_ms > 500u) ? 500u : w->timeout_ms;
                    doWaitScanoutV2 = TRUE;
                }
            }
        } else if (ad != NULL && esc->nr == (DRM_COMMAND_BASE + DRM_MSM_WAIT_FENCE) &&
                   esc->size >= sizeof(struct drm_msm_wait_fence) && esc->ret == 0) {
            const struct drm_msm_wait_fence *wf = (const struct drm_msm_wait_fence *)esc->data;
            if (wf->fence != 0u) {
                waitFence = wf->fence;
                waitTimeoutMs = 250u;
                doWaitFence = TRUE;
            }
        }
        KeReleaseInStackQueuedSpinLock(&lh);

        if (doPanelScaleSync) {
            LONG newScl = panelStretch ? (LONG)D3DKMDT_VPPS_STRETCHED : (LONG)D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
            InterlockedExchange(&g_ActiveScaling, newScl);
            if (panelPersist && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                EgPersistPanelScaling(panelStretch);
            }
            if (ad != NULL && ad->Display) {
                KeSetEvent(&ad->DisplayWake, 0, FALSE);
            }
            EgLog("disp: panel scaling escape set, stretch", panelStretch);
        }

        /* 0x0557: WAIT_SCANOUT_IDLE / V2.  The UMD now passes the WDDM allocation handle
         * (res->base.hKMAllocation), not an MSM BO handle, so resolve it at PASSIVE_LEVEL
         * (DxgkCbAcquireHandleData needs <= APC_LEVEL; never under g_DbyMsmLock).  If it is not
         * one of our allocations, keep the legacy MSM-table flags computed above (mixed-version
         * compatibility).  Waiting happens here without g_MdssDirectLock. */
        if (waitScanW != NULL || waitScanV2W != NULL) {
            struct topazgpu_wait_scanout_idle *w =
                (waitScanW != NULL) ? waitScanW : (struct topazgpu_wait_scanout_idle *)waitScanV2W;
            BOOLEAN isV2 = (waitScanV2W != NULL) ? TRUE : FALSE;
            ULONG timeoutMs = (w->timeout_ms > 500u) ? 500u : w->timeout_ms;
            DXGKARG_RELEASE_HANDLE relHandle = NULL;
            EG_ALLOCATION *al = NULL;

            InterlockedIncrement(&g_WaitScanCalls);
            if (EgProcCurrentIsCompositor()) {
                InterlockedIncrement(&g_WaitScanCallerDwm);
            } else {
                InterlockedIncrement(&g_WaitScanCallerNonDwm);
            }
            if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                al = EgWaitScanAcquireAlloc(ad, w->handle, &relHandle);
            }
            if (al != NULL) {
                InterlockedIncrement(&g_WaitScanAllocs);
                doWaitScanout = FALSE;
                doWaitScanoutV2 = FALSE;
                if (ad->Hw.Broken) {
                    if (isV2) {
                        waitScanV2W->result = TOPAZGPU_SCANOUT_DEVICE_LOST;
                    }
                } else if (EgAllocScanoutBusy(ad, al)) {
                    if (isV2 && (((waitScanV2W->flags & TOPAZGPU_SCANOUT_F_POLL_ONLY) != 0u) || timeoutMs == 0u)) {
                        waitScanV2W->result = TOPAZGPU_SCANOUT_BUSY;
                    } else if (timeoutMs > 0u) {
                        BOOLEAN idle = EgWaitScanoutAllocIdle(ad, al, timeoutMs);
                        if (isV2) {
                            if (ad->Hw.Broken) {
                                waitScanV2W->result = TOPAZGPU_SCANOUT_DEVICE_LOST;
                            } else {
                                waitScanV2W->result = idle ? TOPAZGPU_SCANOUT_RETIRED : TOPAZGPU_SCANOUT_TIMEOUT;
                            }
                        }
                    }
                } else if (isV2) {
                    waitScanV2W->result = TOPAZGPU_SCANOUT_RETIRED;
                }
                EgWaitScanReleaseAlloc(ad, relHandle);
            }
        }

        /* 0x055A: MARK_REDIRECTED - an app handed its presentable allocation to DWM.  Stamp the
         * baseline (g_DwmSubmitSeq at handoff) and arm the 1.2 compose wait; DWM's own presents
         * are skipped.  PASSIVE only (DxgkCbAcquireHandleData). */
        if (markW != NULL) {
            InterlockedIncrement(&g_MarkRedirectCalls);
            if (ad != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL && !EgProcCurrentIsCompositor()) {
                DXGKARG_RELEASE_HANDLE relHandle2 = NULL;
                EG_ALLOCATION *mal = EgWaitScanAcquireAlloc(ad, markW->handle, &relHandle2);
                if (mal != NULL) {
                    BOOLEAN curDwm = FALSE;
                    LONG curLastSeq = 0;
                    if (EgProcCurrentSnapshot(&curDwm, &curLastSeq) && !curDwm && curLastSeq != 0) {
                        EgAdvanceRedirectedWatermark(curLastSeq);
                    }
                    InterlockedExchange(&mal->ConsumerRenderSeq, 0);
                    InterlockedExchange(&mal->PresentedDwmSubmitSeq,
                                        InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0));
                    KeMemoryBarrier();
                    InterlockedExchange(&mal->RedirectedActive, 1);
                    InterlockedIncrement(&g_MarkRedirectOk);
                    EgWaitScanReleaseAlloc(ad, relHandle2);
                } else {
                    InterlockedIncrement(&g_MarkRedirectSkipped);
                }
            } else {
                InterlockedIncrement(&g_MarkRedirectSkipped);
            }
        }

        if ((doWaitScanout || doWaitScanoutV2 || doWaitFence) &&
            ad != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            BOOLEAN ok = (waitFence != 0u) ? EgWaitRenderSeq(ad, waitFence, waitTimeoutMs) : TRUE;
            if (ok && (doWaitScanout || doWaitScanoutV2) && EgIsScanoutAddrBusy(waitScanIova)) {
                ULONG waited = 0u;
                while (waited < waitTimeoutMs && !ad->Hw.Broken && EgIsScanoutAddrBusy(waitScanIova)) {
                    LARGE_INTEGER sl;
                    sl.QuadPart = -10000LL; /* 1 ms */
                    KeDelayExecutionThread(KernelMode, FALSE, &sl);
                    waited++;
                }
                if (EgIsScanoutAddrBusy(waitScanIova)) {
                    ok = FALSE;
                }
            }
            if (doWaitScanoutV2) {
                struct topazgpu_wait_scanout_idle_v2 *w = (struct topazgpu_wait_scanout_idle_v2 *)esc->data;
                if (ad->Hw.Broken) {
                    w->result = TOPAZGPU_SCANOUT_DEVICE_LOST;
                } else {
                    w->result = ok ? TOPAZGPU_SCANOUT_RETIRED : TOPAZGPU_SCANOUT_TIMEOUT;
                }
            } else if (doWaitFence && !ok) {
                esc->ret = -110; /* -ETIMEDOUT */
            }
        }
        return STATUS_SUCCESS;
    }

    EG_TRACE("ddi Escape");
    // D1b: user-mode log lines (struct elish_escape_log).  Each message gets its own slot (the
    // log keeps the tag pointer); after 96 messages the rest are dropped.
    static CHAR msgs[96][128];
    static volatile LONG next;
    const struct elish_escape_log *m = (const struct elish_escape_log *)a->pPrivateDriverData;
    LONG n;
    ULONG i;

    // D1b-3e: a frame from the calling process (elishumd's Present of DWM's window-less swap chain)
    if (a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= sizeof(struct elish_escape_present) &&
        ((const struct elish_escape_present *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_PRESENT_MAGIC) {
        const struct elish_escape_present *p = (const struct elish_escape_present *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        static volatile LONG plogged;
        const ULONG rot = (ad != NULL) ? EgRotFor(ad, p->width) : (ULONG)D3DKMDT_VPPR_IDENTITY;   // R1
        const ULONG ws = EgRotSwaps(rot) ? EG_FB_H : EG_FB_W;
        const ULONG hs = EgRotSwaps(rot) ? EG_FB_W : EG_FB_H;
        ULONG w = p->width < ws ? p->width : ws;
        ULONG h = p->height < hs ? p->height : hs;
        ULONG y, x;
        NTSTATUS st = STATUS_SUCCESS;
        static volatile LONG lastRot = D3DKMDT_VPPR_IDENTITY;
        BOOLEAN talk = InterlockedIncrement(&plogged) <= 6;
        if (InterlockedExchange(&lastRot, (LONG)rot) != (LONG)rot) {
            talk = TRUE;                    // R1: log the first frame after every rotation change
        }

        if (ad == NULL || !ad->Display || ad->Fb == NULL || ad->SystemDisplay != 0 || w == 0 || h == 0 ||
            p->pitch < w * 4u || p->pixels == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) {
            if (talk) {
                EgLog("disp: escape present refused, width", p->width);
            }
            return STATUS_INVALID_PARAMETER;
        }
        // D1b-4k: flags bit 1 = copy only rows [reserved, height) (rows the UMD saw change);
        // the rows below `reserved` are not mapped by the UMD and must not be touched.
        ULONG y0 = (p->flags & ELISH_ESCAPE_PRESENT_ROWS) ? p->reserved : 0;
        if (y0 >= h) {
            return STATUS_SUCCESS;
        }
        EgFbFront0();                       // D1b-6b: CPU frames go to buffer 0
        __try {
            const UCHAR *src = (const UCHAR *)(ULONG_PTR)p->pixels;
            ProbeForRead((PVOID)(src + (SIZE_T)y0 * p->pitch),
                         (SIZE_T)p->pitch * (h - 1 - y0) + (SIZE_T)w * 4u, 1);
            if (rot != D3DKMDT_VPPR_IDENTITY) {
                EgRotCopy(ad, rot, src + (SIZE_T)y0 * p->pitch, p->pitch, 0, y0, w, h - y0, (p->flags & 1u) != 0);
            } else if (ad->SystemDisplay == 0) {
                DbyBltRectCopy(
                    (PUCHAR)ad->Fb + (SIZE_T)y0 * EG_FB_PITCH,
                    EG_FB_PITCH,
                    src + (SIZE_T)y0 * p->pitch,
                    p->pitch,
                    w,
                    h - y0,
                    (p->flags & 1u) ? TRUE : FALSE,
                    FALSE,
                    &ad->SystemDisplay);
            }
            (VOID)y;
            (VOID)x;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            st = GetExceptionCode();
        }
        InterlockedIncrement(&ad->Copies);
        if (talk) {
            EgLog("disp: escape present, width x height", ((ULONG64)p->width << 32) | p->height);
            EgLog("disp:   pitch / flags", ((ULONG64)p->pitch << 32) | p->flags);
            EgLog("disp:   rotation used", rot);
            EgLog("disp:   status", (ULONG)st);
            EgLogFlushNow();
        }
        return NT_SUCCESS(st) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }

    // D1b-5b: compare framebuffer rows with the caller's copy of the frame (diagnostics).
    if (a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= sizeof(struct elish_escape_fbcheck) &&
        ((const struct elish_escape_fbcheck *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_FBCHECK_MAGIC) {
        struct elish_escape_fbcheck *c = (struct elish_escape_fbcheck *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        ULONG r, x, nrows = c->nrows < 32 ? c->nrows : 32;
        NTSTATUS st = STATUS_SUCCESS;

        if (ad == NULL || ad->Fb == NULL || c->pixels == 0 || c->pitch < EG_FB_W * 4u ||
            KeGetCurrentIrql() != PASSIVE_LEVEL || g_FbFront != 0 /* D1b-6b: buffer 0 not shown */) {
            return STATUS_INVALID_PARAMETER;
        }
        c->mismatches = c->bad_rows = 0;
        c->first_y = c->first_x = c->fb_value = c->src_value = 0;
        __try {
            for (r = 0; r < nrows; r++) {
                ULONG y = c->rows[r];
                const ULONG *src;
                const volatile ULONG *fb;
                BOOLEAN bad = FALSE;
                if (y >= EG_FB_H) {
                    continue;
                }
                src = (const ULONG *)(ULONG_PTR)(c->pixels + (ULONG64)y * c->pitch);
                ProbeForRead((PVOID)src, EG_FB_W * 4u, 1);
                fb = (const volatile ULONG *)(ad->Fb + (SIZE_T)y * EG_FB_PITCH);
                for (x = 0; x < EG_FB_W; x++) {
                    ULONG s = src[x], f = fb[x];
                    if (c->flags & 1u) {
                        s = (s & 0x0000FF00u) | ((s & 0xFFu) << 16) | ((s >> 16) & 0xFFu);
                    }
                    if (((s ^ f) & 0x00FFFFFFu) != 0) {
                        if (c->mismatches == 0) {
                            c->first_y = y;
                            c->first_x = x;
                            c->fb_value = f;
                            c->src_value = src[x];
                        }
                        c->mismatches++;
                        bad = TRUE;
                    }
                }
                if (bad) {
                    c->bad_rows++;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            st = GetExceptionCode();
        }
        return NT_SUCCESS(st) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }

    // 0x0531: SM8250 DPU 6.0 1-3 plane hardware MPO3 commit via dedicated CB7 L3 pools
    if (a->pPrivateDriverData != NULL &&
        a->PrivateDriverDataSize >= sizeof(struct elish_escape_mpo3) &&
        ((const struct elish_escape_mpo3 *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_MPO3_MAGIC) {
        return EgMdssMpo3CommitUser((EG_ADAPTER *)hAdapter, (struct elish_escape_mpo3 *)a->pPrivateDriverData);
    }

    // 0x0542: DPIN escape - pin cpu_va in CB7 and bind to hKMAllocation WITHOUT touching DPU.
    if (a->pPrivateDriverData != NULL &&
        a->PrivateDriverDataSize >= sizeof(struct elish_escape_direct_pin) &&
        ((const struct elish_escape_direct_pin *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_DIRECT_PIN_MAGIC) {
        return EgMdssDirectPinUser((EG_ADAPTER *)hAdapter, (struct elish_escape_direct_pin *)a->pPrivateDriverData);
    }

    // 0x0518: zero-copy apps_smmu CB7 direct scanout of DWM's pre-rotated linear 1600x2560 Primary BO
    if (a->pPrivateDriverData != NULL &&
        a->PrivateDriverDataSize >= sizeof(struct elish_escape_direct_flip) &&
        ((const struct elish_escape_direct_flip *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_DIRECT_FLIP_MAGIC) {
        return EgMdssDirectFlipUser((EG_ADAPTER *)hAdapter, (struct elish_escape_direct_flip *)a->pPrivateDriverData);
    }

    // D1b-6b: double/triple buffering (query / flip / wait), see elish_abi.h.
    if (a->pPrivateDriverData != NULL &&
        a->PrivateDriverDataSize >= (sizeof(struct elish_escape_flip) - sizeof(unsigned long long)) &&
        ((const struct elish_escape_flip *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_FLIP_MAGIC) {
        struct elish_escape_flip *q = (struct elish_escape_flip *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        static volatile LONG flogged;
        ULONG w = 0;
        ULONG maxBuf = g_FbTriple ? 2u : 1u;

        if (ad == NULL || !ad->Display || ad->Fb == NULL || ad->SystemDisplay != 0 || !g_DisplayEnable ||
            KeGetCurrentIrql() != PASSIVE_LEVEL || !EgHwFbOk(&ad->Hw) || !EgFlipInit()) {
            return STATUS_NOT_SUPPORTED;
        }
        if (q->buffer == ELISH_FLIP_QUERY) {
            // nothing more
        } else if (q->buffer == ELISH_FLIP_WAIT) {
            w = EgFlipWait(q->max_wait_us < 50000u ? q->max_wait_us : 50000u);
        } else if (q->buffer <= maxBuf) {
            w = EgFlipWait(20000);          // the previous flip must have latched
            EgFlipWrite(q->buffer);
            InterlockedIncrement(&g_EflpFlips);
            if (InterlockedIncrement(&flogged) <= 6) {
                EgLog("flip: buffer", q->buffer);
                EgLog("flip:   waited us before", w);
                EgLogFlushNow();
            }
        } else {
            return STATUS_INVALID_PARAMETER;
        }
        q->version = g_FbTriple ? 2u : 1u;
        q->front = (unsigned)g_FbFront;
        q->pending = EgFlipPending() ? 1u : 0u;
        q->waited_us = w;
        q->timeouts = (unsigned)g_FlipTimeouts;
        q->gpu_va1 = ELISH_FB1_GPU_VA;
        if (a->PrivateDriverDataSize >= sizeof(struct elish_escape_flip)) {
            q->gpu_va2 = g_FbTriple ? ELISH_FB2_GPU_VA : 0ull;
        }
        return STATUS_SUCCESS;
    }

    // D1b-6a: panel scan position (INTF_1 line counter), see elish_abi.h.
    if (a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= sizeof(struct elish_escape_scanpos) &&
        ((const struct elish_escape_scanpos *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_SCANPOS_MAGIC) {
        struct elish_escape_scanpos *q = (struct elish_escape_scanpos *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        return EgScanPos(ad, q);
    }

    // R2: the committed path rotation, for elishumd's rotated GPU presents (see elish_abi.h).
    if (a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= sizeof(struct elish_escape_rot) &&
        ((const struct elish_escape_rot *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_ROT_MAGIC) {
        struct elish_escape_rot *q = (struct elish_escape_rot *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        if (ad == NULL) {
            return STATUS_NOT_SUPPORTED;
        }
        q->version = 1;
        q->rotation = EgRot(ad);
        q->reserved = 0;
        return STATUS_SUCCESS;
    }

    // D1b-5: is the framebuffer mapped for the GPU (ELISH_FB_GPU_VA)?  In/out.
    if (a->pPrivateDriverData != NULL && a->PrivateDriverDataSize >= sizeof(struct elish_escape_fbinfo) &&
        ((const struct elish_escape_fbinfo *)a->pPrivateDriverData)->magic == ELISH_ESCAPE_FBINFO_MAGIC) {
        struct elish_escape_fbinfo *q = (struct elish_escape_fbinfo *)a->pPrivateDriverData;
        EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
        static volatile LONG qlogged;
        BOOLEAN ok = ad != NULL && ad->Display && ad->Fb != NULL && ad->SystemDisplay == 0 &&
                     EgHwFbOk(&ad->Hw);

        if (InterlockedIncrement(&qlogged) <= 8) {
            EgLog("fbmap: escape query, answer", ok);
            EgLogFlushNow();
        }
        if (!ok) {
            return STATUS_NOT_SUPPORTED;
        }
        q->version = 1;
        q->width = EG_FB_W;
        q->height = EG_FB_H;
        q->pitch = EG_FB_PITCH;
        q->format = D3DDDIFMT_A8R8G8B8;
        q->gpu_va = ELISH_FB_GPU_VA;
        q->size = EG_FB_SIZE;
        return STATUS_SUCCESS;
    }

    if (m == NULL || a->PrivateDriverDataSize < sizeof(*m) || m->magic != ELISH_ESCAPE_LOG_MAGIC) {
        return STATUS_NOT_SUPPORTED;
    }
    n = InterlockedIncrement(&next) - 1;
    if (n < 0 || n >= 96) {
        return STATUS_SUCCESS;
    }
    for (i = 0; i < sizeof(m->text) && i < sizeof(msgs[0]) - 1 && m->text[i] != '\0'; i++) {
        CHAR c = m->text[i];
        msgs[n][i] = (c >= 0x20 && c < 0x7F) ? c : '?';
    }
    msgs[n][i] = '\0';
    EgLog(msgs[n], m->pid);
    EgLogFlushNow();
    return STATUS_SUCCESS;
}

static const CHAR *EgDecodeFaultBlock(ULONG fsynr1, ULONG uchePf)
{
    static const CHAR *const kUcheClientsA6xx[16] = {
        "VFD", "SP", "VSC", "VPC",
        "HLSQ", "PC", "LRZ", "TP",
        "TSE", "RAS", "RB", "CCU",
        "UCHE", "UCHE", "UCHE", "UCHE"
    };
    ULONG mid = fsynr1 & 0xFFu;
    ULONG client = uchePf & 0x7Fu;

    if (mid == 0u) { return "CP"; }
    if (mid == 4u) { return "CCU"; }
    if (mid == 5u) { return "FlagCache"; }
    if (mid == 6u) { return "CDP"; }
    if (mid == 7u) { return "GMU"; }
    if (mid == 1u || mid == 3u) {
        return (client < 16u) ? kUcheClientsA6xx[client] : "UCHE";
    }
    if (mid == 2u) { return "UCHE_LPAC"; }
    return "UNKNOWN";
}

static NTSTATUS APIENTRY EgCollectDbgInfo(HANDLE hAdapter, const DXGKARG_COLLECTDBGINFO *a)
{
    EG_TRACE("ddi CollectDbgInfo");
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    if (a != NULL && a->pBuffer != NULL && a->BufferSize > 0) {
        if (ad != NULL) {
            EG_HW *hw = &ad->Hw;
            ULONG rbbm = 0u, int0 = 0u, rptr = 0u, wptr = 0u, cpFault = 0u, ib1Rem = 0u, uchePf = 0u;
            ULONG64 ib1Base = 0ull, smmuFar = 0ull, ttbr0 = 0ull;
            ULONG fsr = 0u, fsynr0 = 0u, fsynr1 = 0u;
            const CHAR *faultBlk = "NONE";
            if (hw->Gpu != NULL) {
                rbbm = EgGpuRead(hw, EG_RBBM_STATUS);
                int0 = EgGpuRead(hw, EG_RBBM_INT_0_STATUS);
                rptr = EgHwReadRptr(hw);
                wptr = EgGpuRead(hw, EG_CP_RB_WPTR);
                cpFault = EgGpuRead(hw, EG_CP_HW_FAULT);
                ib1Base = ((ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_HI) << 32) |
                          (ULONG64)EgGpuRead(hw, EG_CP_IB1_BASE_LO);
                ib1Rem = EgGpuRead(hw, EG_CP_IB1_REM_SIZE);
                uchePf = EgGpuRead(hw, EG_UCHE_CLIENT_PF);
            }
            if (hw->Smmu != NULL) {
                fsr = EgCbRead(hw, EG_CB_FSR);
                smmuFar = ((ULONG64)EgCbRead(hw, EG_CB_FAR_HI) << 32) |
                          (ULONG64)EgCbRead(hw, EG_CB_FAR_LO);
                fsynr0 = EgCbRead(hw, EG_CB_FSYNR0);
                fsynr1 = EgCbRead(hw, EG_CB_FSYNR1);
                ttbr0 = ((ULONG64)EgCbRead(hw, EG_CB_TTBR0_HI) << 32) |
                        (ULONG64)EgCbRead(hw, EG_CB_TTBR0_LO);
                if (fsr != 0u) {
                    faultBlk = EgDecodeFaultBlock(fsynr1, uchePf);
                }
            }
            {
                CHAR dpBuf[160];
                dpBuf[0] = 0;
                (VOID)DbyDpGetDebugSummary(dpBuf, sizeof(dpBuf));
                (VOID)RtlStringCbPrintfA((CHAR *)a->pBuffer, a->BufferSize,
                    "dbygpu build=0x055I n0=%ld/%ld n1=%ld/%ld n2=%ld/%ld rseq=%ld/%ld broken=%d tdr=%ld/%ld "
                    "rbbm=0x%08X int0=0x%08X rptr=0x%X wptr=0x%X cp_flt=0x%08X ib1=0x%llX/%u "
                    "smmu_fsr=0x%08X far=0x%llX fsynr=0x%08X/0x%08X uche_pf=0x%X ttbr0=0x%llX blk=%s "
                    "bo=%u/%lluMB irq=%d/%ld cb7=%ld slot=%ld %s\n",
                    ad->LastSubmittedFence[0], ad->LastCompletedFence[0],
                    ad->LastSubmittedFence[1], ad->LastCompletedFence[1],
                    ad->LastSubmittedFence[2], ad->LastCompletedFence[2],
                    ad->RenderSeqSubmitted, ad->RenderSeqCompleted,
                    hw->Broken ? 1 : 0,
                    ad->TdrCount, ad->TdrRecovered,
                    rbbm, int0, rptr, wptr, cpFault, ib1Base, ib1Rem,
                    fsr, smmuFar, fsynr0, fsynr1, uchePf, ttbr0, faultBlk,
                    g_DbyMsmState.active_bo_count,
                    (ULONG64)(g_DbyMsmState.total_bo_bytes >> 20),
                    hw->HasIrq ? 1 : 0, hw->IrqCount,
                    g_MdssSmmuStage1, g_MdssDirectActiveSlot, dpBuf);
            }
        } else {
            ((CHAR *)a->pBuffer)[0] = 0;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryCurrentFence(HANDLE hAdapter, DXGKARG_QUERYCURRENTFENCE *a)
{
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    UINT node = (a->NodeOrdinal < EG_NODE_COUNT) ? a->NodeOrdinal : 0u;
    EG_TRACE("ddi QueryCurrentFence");
    a->CurrentFence = (UINT)InterlockedCompareExchange(&ad->LastCompletedFence[node], 0, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgControlInterrupt(HANDLE hAdapter, const DXGK_INTERRUPT_TYPE type, BOOLEAN enable)
{
    EG_TRACE("ddi ControlInterrupt");
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;

    // D1b: the software vsync of the display thread follows CRTC_VSYNC.
    if (a != NULL && (type == DXGK_INTERRUPT_CRTC_VSYNC ||
        type == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY ||
        type == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)) {
        if (type != DXGK_INTERRUPT_CRTC_VSYNC) {
            InterlockedExchange(&a->VsyncMpoMode, enable ? 1 : 0);
        }
        InterlockedExchange(&a->VsyncOn, enable ? 1 : 0);
        {
            static volatile LONG logged;
            if (InterlockedIncrement(&logged) <= 16) {
                EgLog("disp: vsync interrupt enable", enable);
            }
        }
    }
    return STATUS_SUCCESS;
}

/* ---- 0x0527: WDDM 2.7 DDI callbacks (aligned with Adreno740-KMD) ---- */
static NTSTATUS APIENTRY EgControlInterrupt2(const HANDLE hAdapter, const DXGKARG_CONTROLINTERRUPT2 arg)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    if (a != NULL && (arg.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC ||
        arg.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY ||
        arg.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)) {
        BOOLEAN en = (arg.CrtcVsyncState == DXGK_VSYNC_ENABLE);
        if (arg.InterruptType != DXGK_INTERRUPT_CRTC_VSYNC) {
            InterlockedExchange(&a->VsyncMpoMode, en ? 1 : 0);
        }
        InterlockedExchange(&a->VsyncOn, en ? 1 : 0);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgControlInterrupt3(const HANDLE hAdapter, const DXGKARG_CONTROLINTERRUPT3 *arg)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    if (arg == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (a != NULL &&
        (arg->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC ||
         arg->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY ||
         arg->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)) {
        BOOLEAN en = (arg->CrtcVsyncState == DXGK_VSYNC_ENABLE);
        if (arg->VidPnSourceId == 0u) {
            if (arg->InterruptType != DXGK_INTERRUPT_CRTC_VSYNC) {
                InterlockedExchange(&a->VsyncMpoMode, en ? 1 : 0);
            }
            InterlockedExchange(&a->VsyncOn, en ? 1 : 0);
        } else if (arg->VidPnSourceId == 1u && g_DpEnable != 0u) {
            InterlockedExchange(&a->DpVsyncOn, en ? 1 : 0);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgValidateSubmitCommand(const HANDLE hAdapter, DXGKARG_VALIDATESUBMITCOMMAND *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(arg);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryDiagnosticTypesSupport(
    IN_CONST_PVOID MiniportDeviceContext,
    INOUT_PDXGKARG_QUERYDIAGNOSTICTYPESSUPPORT arg)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    if (arg != NULL) {
        arg->NoninvasiveTypes.Value = 0u;
        arg->InvasiveTypes.Value = 0u;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgControlDiagnosticReporting(
    IN_CONST_PVOID MiniportDeviceContext,
    IN_PDXGKARG_CONTROLDIAGNOSTICREPORTING arg)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(arg);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCollectDiagnosticInfo(
    IN_CONST_PDEVICE_OBJECT PhysicalDeviceObject,
    INOUT_PDXGKARG_COLLECTDIAGNOSTICINFO arg)
{
    UNREFERENCED_PARAMETER(PhysicalDeviceObject);
    if (arg != NULL) {
        arg->BufferSizeOut = 0u;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgControlModeBehavior(const HANDLE hAdapter, DXGKARG_CONTROLMODEBEHAVIOR *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg != NULL) {
        arg->Satisfied.Value = 0u;
        arg->NotSatisfied.Value = arg->Request.Value;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgUpdateMonitorLinkInfo(const HANDLE hAdapter, DXGKARG_UPDATEMONITORLINKINFO *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg != NULL) {
        RtlZeroMemory(&arg->MonitorLinkInfo, sizeof(arg->MonitorLinkInfo));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgDisplayDetectControl(const HANDLE hAdapter, const DXGKARG_DISPLAYDETECTCONTROL *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(arg);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryConnectionChange(const HANDLE hAdapter, DXGKARG_QUERYCONNECTIONCHANGE *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg != NULL) {
        RtlZeroMemory(arg, sizeof(*arg));
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetPalette(const HANDLE hAdapter, const DXGKARG_SETPALETTE *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(arg);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetVirtualMachineData(const HANDLE hAdapter, const DXGKARG_SETVIRTUALMACHINEDATA *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg != NULL && arg->hKmdVmWorkerProcess != NULL) {
        EG_PROCESS *proc = (EG_PROCESS *)arg->hKmdVmWorkerProcess;
        proc->IsVmProcess = TRUE;
        proc->IsLinuxVm = (arg->Flags.LinuxVirtualMachine != 0u) ? TRUE : FALSE;
        if (arg->pVmGuid != NULL) {
            proc->VmGuid = *arg->pVmGuid;
        }
        EgLog("ddi: SetVirtualMachineData isLinux", proc->IsLinuxVm ? 1 : 0);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgPowerRuntimeSetDeviceHandle(IN_CONST_HANDLE hAdapter, IN HANDLE DeviceHandle)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    if (a != NULL) {
        a->PowerDeviceHandle = DeviceHandle;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetMultiPlaneOverlayCaps(const HANDLE hAdapter, DXGKARG_GETMULTIPLANEOVERLAYCAPS *arg)
{
    LONG callNo;
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    callNo = InterlockedIncrement(&g_MpoCapsCalls);
    arg->MaxPlanes = DPU6_MPO_MAX_PLANES;
    arg->MaxRGBPlanes = DPU6_MPO_MAX_PLANES;
    arg->MaxYUVPlanes = 1u; /* VIG0+VIG1 NV12 CSC10 + QSEED3L */
    arg->OverlayCaps.Value = 0u;
    arg->OverlayCaps.StretchRGB = 1u;
    arg->OverlayCaps.StretchYUV = 1u;
    arg->OverlayCaps.BilinearFilter = 1u;
    arg->MaxStretchFactor = 8.0f;
    arg->MaxShrinkFactor = 0.25f;
    if (callNo <= 4) {
        EgLog("mpo: GetMultiPlaneOverlayCaps src / maxPlanes",
              ((ULONG64)arg->VidPnSourceId << 32) | arg->MaxPlanes);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgGetPostCompositionCaps(const HANDLE hAdapter, DXGKARG_GETPOSTCOMPOSITIONCAPS *arg)
{
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    arg->MaxStretchFactor = 1.0f;
    arg->MaxShrinkFactor = 1.0f;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgCheckMultiPlaneOverlaySupport3(const HANDLE hAdapter, DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *arg)
{
    static volatile LONG s_LogCnt = 0;
    ULONG i;
    LONG callNo;
    ULONG maxPlanes = (g_Dpu6Mpo.Initialized && g_MdssSmmuStage1 != 0 && g_MdssMpoL3Ready)
        ? DPU6_MPO_MAX_PLANES : 1u;
    UNREFERENCED_PARAMETER(hAdapter);
    if (arg == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    arg->Supported = FALSE;
    arg->ReturnInfo.Value = 0u;
    callNo = InterlockedIncrement(&g_MpoCheckCalls);
    if (arg->PlaneCount == 0u || arg->PlaneCount > maxPlanes ||
        arg->PostCompositionCount != 0u || arg->ppPlanes == NULL) {
        if (InterlockedIncrement(&s_LogCnt) <= 8) {
            EgLog("mpo3 chk rej hdr: call / cnt / post / max",
                  ((ULONG64)(ULONG)callNo << 40) |
                  ((ULONG64)(arg->PlaneCount & 0xFFu) << 24) |
                  ((ULONG64)(arg->PostCompositionCount & 0xFFu) << 8) |
                  (maxPlanes & 0xFFu));
        }
        return STATUS_SUCCESS;
    }
    ULONG vigNeeded = 0u;
    for (i = 0u; i < arg->PlaneCount; i++) {
        const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *p = arg->ppPlanes[i];
        const EG_ALLOCATION *al;
        BOOLEAN isYuv, isScaled;
        LONG sw, sh, dw, dh;
        if (p == NULL || p->VidPnSourceId != 0u ||
            p->PlaneAttributes.Rotation != D3DDDI_ROTATION_IDENTITY ||
            p->PlaneAttributes.Flags.Value != 0u) {
            if (p != NULL && InterlockedIncrement(&s_LogCnt) <= 8) {
                EgLog("mpo3 chk rej attr: i / rot / flg / srcid",
                      ((ULONG64)i << 48) |
                      ((ULONG64)((ULONG)p->PlaneAttributes.Rotation & 0xFFu) << 40) |
                      ((ULONG64)((ULONG)p->PlaneAttributes.Flags.Value & 0xFFFFFu) << 8) |
                      (p->VidPnSourceId & 0xFFu));
            }
            arg->ReturnInfo.FailingPlane = i;
            return STATUS_SUCCESS;
        }
        al = EgAsAlloc(p->hAllocation);
        isYuv = (al != NULL && al->Format == DPU6_FMT_NV12) ? TRUE : FALSE;
        /* 0x054D/0x0555: WDDM MPO3 LayerIndex==0 is TOP-MOST (DWM overlay with alpha punch-through
         * over lower video/app planes). Reject NV12 alpha, NoCopy, CPU-cached SYSMEM BOs on
         * multi-plane (6S Pro disp.c:9045 parity), or out-of-range LayerIndex. */
        if ((isYuv && p->PlaneAttributes.Blend.AlphaBlend != 0u) ||
            (arg->PlaneCount > 1u && al != NULL &&
             (al->NoCopy || (al->IsTopaz && al->Topaz.kind == TOPAZGPU_ALLOC_SYSMEM))) ||
            p->LayerIndex >= DPU6_MPO_MAX_PLANES) {
            if (InterlockedIncrement(&s_LogCnt) <= 8) {
                EgLog("mpo3 chk rej plane: cnt / lyr / yuv / nocopy",
                      ((ULONG64)arg->PlaneCount << 32) | ((ULONG64)(p->LayerIndex & 0xFFu) << 16) |
                      ((ULONG64)isYuv << 8) | ((al != NULL && al->NoCopy) ? 1u : 0u));
            }
            arg->ReturnInfo.FailingPlane = i;
            return STATUS_SUCCESS;
        }
        sw = p->PlaneAttributes.SrcRect.right - p->PlaneAttributes.SrcRect.left;
        sh = p->PlaneAttributes.SrcRect.bottom - p->PlaneAttributes.SrcRect.top;
        dw = p->PlaneAttributes.DstRect.right - p->PlaneAttributes.DstRect.left;
        dh = p->PlaneAttributes.DstRect.bottom - p->PlaneAttributes.DstRect.top;
        isScaled = (sw != dw || sh != dh) ? TRUE : FALSE;
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 ||
            dw * 4 < sw || dw > sw * 8 || dh * 4 < sh || dh > sh * 8 ||
            p->PlaneAttributes.DstRect.left < 0 || p->PlaneAttributes.DstRect.top < 0 ||
            p->PlaneAttributes.DstRect.right > (LONG)EG_FB_W ||
            p->PlaneAttributes.DstRect.bottom > (LONG)EG_FB_H) {
            if (InterlockedIncrement(&s_LogCnt) <= 8) {
                EgLog("mpo3 chk rej rect src: w / h / i / cnt",
                      ((ULONG64)(ULONG)(sw & 0xFFFF) << 40) |
                      ((ULONG64)(ULONG)(sh & 0xFFFF) << 24) |
                      ((ULONG64)(i & 0xFFu) << 8) |
                      (arg->PlaneCount & 0xFFu));
                EgLog("mpo3 chk rej rect dst: l / t / r / b",
                      ((ULONG64)(ULONG)(p->PlaneAttributes.DstRect.left & 0xFFFF) << 48) |
                      ((ULONG64)(ULONG)(p->PlaneAttributes.DstRect.top & 0xFFFF) << 32) |
                      ((ULONG64)(ULONG)(p->PlaneAttributes.DstRect.right & 0xFFFF) << 16) |
                      (ULONG)(p->PlaneAttributes.DstRect.bottom & 0xFFFF));
            }
            arg->ReturnInfo.FailingPlane = i;
            return STATUS_SUCCESS;
        }
        if (isYuv && ((p->PlaneAttributes.SrcRect.left & 1) != 0 || (p->PlaneAttributes.SrcRect.top & 1) != 0 ||
                      (sw & 1) != 0 || (sh & 1) != 0 || sw < 2 || sh < 2)) {
            arg->ReturnInfo.FailingPlane = i;
            return STATUS_SUCCESS;
        }
        if (isYuv || isScaled) {
            if (++vigNeeded > 1u) {
                arg->ReturnInfo.FailingPlane = i;
                return STATUS_SUCCESS;
            }
        }
        if (arg->PlaneCount == 1u && !isScaled && !isYuv &&
            (p->PlaneAttributes.DstRect.left != 0 || p->PlaneAttributes.DstRect.top != 0)) {
            if (InterlockedIncrement(&s_LogCnt) <= 8) {
                EgLog("mpo3 chk rej p1 pos: l / t",
                      ((ULONG64)(ULONG)(p->PlaneAttributes.DstRect.left & 0xFFFF) << 16) |
                      (ULONG)(p->PlaneAttributes.DstRect.top & 0xFFFF));
            }
            arg->ReturnInfo.FailingPlane = i;
            return STATUS_SUCCESS;
        }
    }
    arg->Supported = TRUE;
    InterlockedIncrement(&g_MpoCheckOk);
    if (InterlockedIncrement(&s_LogCnt) <= 8) {
        EgLog("mpo3 chk OK: call / cnt", ((ULONG64)(ULONG)callNo << 32) | arg->PlaneCount);
    }
    return STATUS_SUCCESS;
}

static BOOLEAN EgMapMpoPlaneAperture(ULONG planeSlot, LONGLONG segAddr, ULONG64 sizeBytes, ULONG *iovaOut)
{
    ULONG firstPage, pages, i, nb;
    if (planeSlot >= DPU6_MPO_MAX_PLANES || !g_MdssMpoL3Ready ||
        g_MdssSmmuStage1 == 0 || g_AppsSmmu == NULL || sizeBytes == 0) {
        return FALSE;
    }
    firstPage = (ULONG)((ULONG64)segAddr >> PAGE_SHIFT);
    pages = (ULONG)((sizeBytes + PAGE_SIZE - 1u) >> PAGE_SHIFT);
    if (pages == 0 || pages > EG_MDSS_DIRECT_L2_COUNT * 512u ||
        firstPage + pages > (EG_APERTURE_SIZE >> PAGE_SHIFT)) {
        return FALSE;
    }
    /* 0x0555: Populate ONLY the inactive bank whose L2 entries are permanently mapped to a
     * distinct IOVA range (Bank 0 = 0x50/52/54M, Bank 1 = 0x56/58/5AM) so live scanout is never torn. */
    nb = g_MdssMpoL3Bank[planeSlot] ^ 1u;
    for (i = 0; i < pages; i++) {
        PFN_NUMBER pfn = g_Aperture[firstPage + i];
        if (pfn == 0) {
            return FALSE;
        }
        g_MdssMpoL3Va[planeSlot][nb][i >> 9][i & 511u] = ((ULONG64)pfn << PAGE_SHIFT) | EG_MDSS_PTE_L3_PAGE_NC;
    }
    KeMemoryBarrier();
    g_MdssMpoL3Bank[planeSlot] = nb;
    *iovaOut = ((nb == 0u) ? 0x50000000u : 0x56000000u) + planeSlot * 0x02000000u;
    return TRUE;
}

static BOOLEAN EgCommitMpoLayersLocked(EG_ADAPTER *a, const EG_MPO_LAYER_STATE *layers, ULONG count)
{
    DPU6_MPO_PLANE hwPlanes[DPU6_MPO_MAX_PLANES];
    ULONG i, hwCount = 0u, frameBefore;

    if (a == NULL || layers == NULL || count == 0u || count > DPU6_MPO_MAX_PLANES ||
        !g_Dpu6Mpo.Initialized || g_MdssSmmuStage1 == 0 || !g_MdssMpoL3Ready) {
        return FALSE;
    }
    RtlZeroMemory(hwPlanes, sizeof(hwPlanes));
    for (i = 0u; i < count; i++) {
        const EG_MPO_LAYER_STATE *ls = &layers[i];
        ULONG iova = 0u;
        BOOLEAN pYuv = (ls->Format == DPU6_FMT_NV12) ? TRUE : FALSE;
        if (!ls->Enabled || ls->IsNoCopy || ls->IsSysmem ||
            ls->SegmentId != EG_APERTURE_ID || ls->Size == 0u ||
            !EgMapMpoPlaneAperture(hwCount, ls->SegmentAddress, ls->Size, &iova)) {
            return FALSE;
        }
        {
            DPU6_MPO_PLANE *hp = &hwPlanes[hwCount++];
            ULONG cs = ls->ColorSpaceType;
            hp->Enabled = TRUE;
            hp->AlphaBlend = ls->AlphaBlend;
            hp->LayerIndex = ls->LayerIndex;
            hp->Format = (ls->Format != 0u) ? ls->Format : DPU6_FMT_A8R8G8B8;
            hp->Iova = iova;
            hp->Pitch = (ls->Pitch != 0u) ? ls->Pitch : EG_FB_PITCH;
            if (pYuv) {
                hp->UvIova = iova + hp->Pitch * ls->Height;
                hp->UvPitch = hp->Pitch;
                hp->CscMode = (cs == 6u || cs == 7u) ? DPU6_CSC_601L :
                              (cs == 9u || cs == 22u) ? DPU6_CSC_709F : DPU6_CSC_709L;
            } else {
                hp->UvIova = 0u;
                hp->UvPitch = 0u;
                hp->CscMode = DPU6_CSC_NONE;
            }
            hp->SrcL = ls->SrcRect.left;
            hp->SrcT = ls->SrcRect.top;
            hp->SrcR = ls->SrcRect.right;
            hp->SrcB = ls->SrcRect.bottom;
            hp->DstL = ls->DstRect.left;
            hp->DstT = ls->DstRect.top;
            hp->DstR = ls->DstRect.right;
            hp->DstB = ls->DstRect.bottom;
            /* 0x054D: Apply ClipRect intersection if narrower than DstRect (6S Pro parity). */
            {
                const RECT *cr = &ls->ClipRect;
                LONG dw0 = hp->DstR - hp->DstL;
                LONG dh0 = hp->DstB - hp->DstT;
                LONG sw0 = hp->SrcR - hp->SrcL;
                LONG sh0 = hp->SrcB - hp->SrcT;
                if (cr->right > cr->left && cr->bottom > cr->top && dw0 > 0 && dh0 > 0) {
                    LONG cl = (cr->left > hp->DstL) ? cr->left : hp->DstL;
                    LONG ct = (cr->top > hp->DstT) ? cr->top : hp->DstT;
                    LONG crR = (cr->right < hp->DstR) ? cr->right : hp->DstR;
                    LONG cb = (cr->bottom < hp->DstB) ? cr->bottom : hp->DstB;
                    if (cl < crR && ct < cb &&
                        (cl != hp->DstL || ct != hp->DstT || crR != hp->DstR || cb != hp->DstB)) {
                        LONG nSrcL = hp->SrcL + (LONG)(((LONG64)(cl - hp->DstL) * sw0) / dw0);
                        LONG nSrcT = hp->SrcT + (LONG)(((LONG64)(ct - hp->DstT) * sh0) / dh0);
                        LONG nSrcR = hp->SrcL + (LONG)(((LONG64)(crR - hp->DstL) * sw0) / dw0);
                        LONG nSrcB = hp->SrcT + (LONG)(((LONG64)(cb - hp->DstT) * sh0) / dh0);
                        if (pYuv) {
                            nSrcL &= ~1; nSrcT &= ~1;
                            nSrcR = (nSrcR + 1) & ~1;
                            nSrcB = (nSrcB + 1) & ~1;
                        }
                        if (nSrcR > nSrcL && nSrcB > nSrcT) {
                            hp->SrcL = nSrcL; hp->SrcT = nSrcT;
                            hp->SrcR = nSrcR; hp->SrcB = nSrcB;
                            hp->DstL = cl; hp->DstT = ct;
                            hp->DstR = crR; hp->DstB = cb;
                        }
                    }
                }
            }
            hp->PresentId = ls->PresentId;
        }
    }
    if (hwCount == 0u) {
        return FALSE;
    }
    frameBefore = EgReadIntf1FrameSafe();
    KeMemoryBarrier();
    EgMdssSmmuTlbiCb();
    if (!Dpu6MpoCommitPlanes(&g_Dpu6Mpo, hwPlanes, hwCount)) {
        return FALSE;
    }
    InterlockedExchange(&g_FbFront, -1);
    InterlockedExchange(&g_MdssDirectArmedFrame, (LONG)frameBefore);
    InterlockedExchange(&g_MdssDirectArmedFlushMask, (LONG)DPU6_FLUSH_ALL_MPO);
    {
        ULONG k;
        for (k = 0u; k < DPU6_MPO_MAX_PLANES; k++) {
            g_MdssDirectArmedPresentIds[k] = InterlockedCompareExchange64(&a->MpoPendingPresentIds[k], 0, 0);
        }
        for (k = 0u; k < hwCount; k++) {
            ULONG lyr = hwPlanes[k].LayerIndex;
            if (lyr < DPU6_MPO_MAX_PLANES) {
                g_MdssDirectArmedPresentIds[lyr] = (LONG64)hwPlanes[k].PresentId;
            }
        }
        InterlockedExchange(&g_MdssDirectArmedPidLayer, 0);
        InterlockedExchange(&g_MdssDirectArmedPidCount, (LONG)DPU6_MPO_MAX_PLANES);
        KeMemoryBarrier();
        InterlockedExchange(&g_MdssDirectArmedPidValid, 1);
    }
    {
        LONG aseq = InterlockedIncrement(&g_MdssDirectArmSeqGen);
        if (aseq == 0) {
            aseq = InterlockedIncrement(&g_MdssDirectArmSeqGen);
        }
        InterlockedExchange(&g_MdssDirectArmSeq, aseq);
    }
    /* 0x0558/0x055H/0x055I: tag this armed multi-plane snapshot as compositor-owned when the
     * primary (top) layer allocation was created by DWM, and notify immediately at ARM time. */
    {
        BOOLEAN isComp = (layers[0].IsCompositor != FALSE);
        LONG mpoSubSeq = isComp
            ? ((layers[0].DirectSubSeq != 0) ? layers[0].DirectSubSeq : InterlockedCompareExchange(&g_DwmSubmitSeq, 0, 0))
            : 0;
        UINT mpoRenSeq = isComp
            ? ((layers[0].DirectFence != 0u) ? layers[0].DirectFence : (UINT)InterlockedCompareExchange(&g_DwmLastRenderSeq, 0, 0))
            : 0u;
        InterlockedExchange(&g_MdssDirectArmedDwm, isComp ? 1 : 0);
        InterlockedExchange(&g_MdssDirectArmedDwmSeq, mpoSubSeq);
        InterlockedExchange(&g_MdssDirectArmedDwmRenderSeq, (LONG)mpoRenSeq);
        InterlockedExchange(&g_MdssDirectArmed, 1);
        InterlockedExchange(&g_MdssDirectMode, 1);
        InterlockedExchange(&g_MdssDirectArmHoldTicks, 0);
        if (isComp) {
            EgDwmNotifyCompositorFlip(mpoSubSeq, mpoRenSeq);
        }
    }
    return TRUE;
}

static NTSTATUS APIENTRY EgSetVidPnSourceAddressWithMultiPlaneOverlay3(
    const HANDLE hAdapter, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *arg)
{
    EG_ADAPTER *a = (EG_ADAPTER *)hAdapter;
    EG_MPO_LAYER_STATE snapLayers[DPU6_MPO_MAX_PLANES];
    ULONG i, maxPlane = 0u, snapCount = 0u;
    BOOLEAN canHwMulti = (g_Dpu6Mpo.Initialized && g_MdssSmmuStage1 != 0 && g_MdssMpoL3Ready &&
                          InterlockedCompareExchange(&g_LutActive, 0, 0) == 0 &&
                          InterlockedCompareExchange(&a->PowerSuspended, 0, 0) == 0);
    BOOLEAN needMultiHw = FALSE;
    BOOLEAN allHwCapable = TRUE;
    BOOLEAN mpoHwHandled = FALSE;
    BOOLEAN directFlipped = FALSE;
    const EG_ALLOCATION *primDirectAl = NULL;
    ULONGLONG primDirectPid = 0ULL;

    if (a == NULL || arg == NULL || arg->ppPlanes == NULL || arg->PlaneCount == 0u || arg->VidPnSourceId != 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(snapLayers, sizeof(snapLayers));
    arg->OutputFlags.Value = 0u;
    InterlockedIncrement(&g_MpoPresentCalls);
    InterlockedExchange(&a->MpoActive, 1);

    /* 0x0555/0x0556: Update persistent g_MpoLayers[] (DIRQL-safe) so partial single-layer
     * Independent Flips preserve all other active planes (mirrors Xiaomi Pad 6S Pro disp.c:9169). */
    {
        KIRQL dfpIrql;
        BOOLEAN dfpLocked = EgDfpLockSafe(&dfpIrql);

        for (i = 0u; i < arg->PlaneCount; i++) {
            DXGK_MULTIPLANE_OVERLAY_PLANE3 *p = arg->ppPlanes[i];
            if (p == NULL) {
                continue;
            }
            p->OutputFlags.Value = 0u;
            if (p->LayerIndex < DPU6_MPO_MAX_PLANES) {
                a->MpoLayerIndices[p->LayerIndex] = p->LayerIndex;
                InterlockedExchange64(&a->MpoPendingPresentIds[p->LayerIndex], (LONG64)p->PresentId);
                if (p->LayerIndex + 1u > maxPlane) {
                    maxPlane = p->LayerIndex + 1u;
                }
            }
            if (!p->InputFlags.Enabled) {
                if (p->LayerIndex < DPU6_MPO_MAX_PLANES) {
                    g_MpoLayers[p->LayerIndex].Enabled = FALSE;
                }
                continue;
            }
            if (p->ContextCount > 0u && p->ppContextData != NULL && p->ppContextData[0] != NULL) {
                const EG_ALLOCATION *al = EgAsAlloc(p->ppContextData[0]->hAllocation);
                BOOLEAN isNoCopy = (al != NULL && al->NoCopy);
                BOOLEAN isSysmem = (al != NULL && al->IsTopaz && al->Topaz.kind == TOPAZGPU_ALLOC_SYSMEM);

                if (p->LayerIndex == 0u) {
                    InterlockedIncrement(&a->PrimarySeq);
                    a->PrimarySegment = p->ppContextData[0]->SegmentId;
                    a->PrimaryAddress = p->ppContextData[0]->SegmentAddress.QuadPart;
                    a->PrimaryPitch = (al != NULL) ? al->Pitch : 0;
                    a->PrimaryWidth = (al != NULL) ? al->Width : 0;
                    a->PrimaryHeight = (al != NULL) ? al->Height : 0;
                    a->PrimarySize = (al != NULL) ? al->Size : 0;
                    a->PrimaryNoCopy = isNoCopy ? 1 : 0;
                    a->PrimarySwapRb = (al != NULL &&
                        (al->Format == (ULONG)D3DDDIFMT_A8B8G8R8 || al->Format == (ULONG)D3DDDIFMT_X8B8G8R8)) ? 1 : 0;
                    InterlockedIncrement(&a->PrimarySeq);
                    if (arg->PlaneCount == 1u && al != NULL &&
                        InterlockedCompareExchange(&g_LutActive, 0, 0) == 0 &&
                        InterlockedCompareExchange(&a->DpCloneMode, 0, 0) == 0 &&
                        InterlockedCompareExchange(&a->PrimarySwapRb, 0, 0) == 0) {
                        primDirectAl = al;
                        primDirectPid = p->PresentId;
                    }
                } else if (arg->PlaneCount == 1u && al != NULL && primDirectAl == NULL) {
                    primDirectAl = al;
                    primDirectPid = p->PresentId;
                }

                if (p->LayerIndex < DPU6_MPO_MAX_PLANES && al != NULL) {
                    EG_MPO_LAYER_STATE *ls = &g_MpoLayers[p->LayerIndex];
                    ls->Enabled = TRUE;
                    ls->AlphaBlend = (p->PlaneAttributes.Blend.AlphaBlend != 0u) ? TRUE : FALSE;
                    ls->IsNoCopy = isNoCopy;
                    ls->IsSysmem = isSysmem;
                    ls->IsCompositor = (al->IsDwmOwned != FALSE);   /* 0x0558: DWM-created layer BO */
                    ls->DirectFence = (ULONG)InterlockedCompareExchange((volatile LONG *)&al->DirectFence, 0, 0);
                    ls->DirectDwm = (InterlockedCompareExchange((volatile LONG *)&al->DirectDwm, 0, 0) != 0);
                    ls->DirectSubSeq = InterlockedCompareExchange((volatile LONG *)&al->DirectSubSeq, 0, 0);
                    ls->LayerIndex = p->LayerIndex;
                    ls->SegmentId = p->ppContextData[0]->SegmentId;
                    ls->SegmentAddress = p->ppContextData[0]->SegmentAddress.QuadPart;
                    ls->Size = al->Size;
                    ls->Format = (al->Format != 0u) ? al->Format : DPU6_FMT_A8R8G8B8;
                    ls->Pitch = (al->Pitch != 0u) ? al->Pitch : EG_FB_PITCH;
                    ls->Height = al->Height;
                    ls->ColorSpaceType = (ULONG)p->PlaneAttributes.ColorSpaceType;
                    ls->SrcRect = p->PlaneAttributes.SrcRect;
                    ls->DstRect = p->PlaneAttributes.DstRect;
                    ls->ClipRect = p->PlaneAttributes.ClipRect;
                    ls->PresentId = p->PresentId;
                }
            }
        }

        for (i = 0u; i < DPU6_MPO_MAX_PLANES; i++) {
            if (g_MpoLayers[i].Enabled) {
                snapLayers[snapCount++] = g_MpoLayers[i];
                if (i + 1u > maxPlane) {
                    maxPlane = i + 1u;
                }
            }
        }
        EgDfpUnlockSafe(dfpLocked, dfpIrql);
    }

    if (maxPlane > a->MpoPlaneCount || snapCount > 1u) {
        a->MpoPlaneCount = (maxPlane > 0u) ? maxPlane : 1u;
    } else if (a->MpoPlaneCount == 0u) {
        a->MpoPlaneCount = 1u;
    }

    if (snapCount > 0u) {
        if (snapCount > 1u) {
            needMultiHw = TRUE;
        } else {
            const EG_MPO_LAYER_STATE *s0 = &snapLayers[0];
            if (s0->Format == DPU6_FMT_NV12 ||
                (s0->SrcRect.right - s0->SrcRect.left) != (s0->DstRect.right - s0->DstRect.left) ||
                (s0->SrcRect.bottom - s0->SrcRect.top) != (s0->DstRect.bottom - s0->DstRect.top)) {
                needMultiHw = TRUE;
            }
        }
        for (i = 0u; i < snapCount; i++) {
            const EG_MPO_LAYER_STATE *ls = &snapLayers[i];
            if (ls->IsNoCopy || ls->IsSysmem || ls->SegmentId != EG_APERTURE_ID || ls->Size == 0u) {
                allHwCapable = FALSE;
                break;
            }
        }
    }

    if (!EgIsDfpsFreezeActive() && canHwMulti && needMultiHw && allHwCapable && snapCount > 0u) {
        /* 0x0555: Multi-plane / YUV / scaled MPO3 with GPU RenderSeq fence check + async
         * worker fallback (never drop frames when busy, never overwrite live IOVA). */
        /* 0x0559: like the single-plane branch, do NOT force the global RenderSeqSubmitted here.
         * Take the maximum DirectFence over the active layers and use the matching watermark when
         * EVERY active layer's fence is the compositor's own (all layers DPIN'd by DWM).  If any
         * layer has no per-layer fence, or belongs to an App, keep the old global watermark
         * (conservative: unknown layers may be written by third-party GPU work). */
        UINT subFence = 0u;
        UINT doneFence;
        BOOLEAN fenceIsDwm = FALSE;
        BOOLEAN fenceDone;
        {
            ULONG li;
            BOOLEAN allDwm = TRUE;
            for (li = 0u; li < snapCount; li++) {
                UINT lf = snapLayers[li].DirectFence;
                if (lf == 0u || !snapLayers[li].DirectDwm) {
                    allDwm = FALSE;
                    break;
                }
                if ((LONG)(lf - subFence) > 0) {
                    subFence = lf;
                }
            }
            if (!allDwm || subFence == 0u) {
                subFence = (UINT)InterlockedCompareExchange(&a->RenderSeqSubmitted, 0, 0);
                fenceIsDwm = FALSE;
            } else {
                fenceIsDwm = TRUE;
            }
        }
        doneFence = fenceIsDwm
            ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
            : (UINT)InterlockedCompareExchange(&a->RenderSeqCompleted, 0, 0);
        fenceDone = (subFence == 0u || (LONG)(subFence - doneFence) <= 0);
        mpoHwHandled = TRUE;

        if (fenceDone && !EgFlipPending() && !EgIsNearVblankDeadline() &&
            InterlockedCompareExchange(&g_DfpHasJob, 0, 0) == 0 &&
            InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
            if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
                g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
                EgPromoteArmedPresentIds(a);
                { LONG prevDwmSeq0559 = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
                  UINT prevDwmRen055I = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
                  if (prevDwmSeq0559 != 0) EgDwmNotifyCompositorFlip(prevDwmSeq0559, prevDwmRen055I); }
                InterlockedExchange(&g_MdssDirectArmed, 0);
                InterlockedExchange(&g_MdssDirectArmSeq, 0);
                EgMdssDirectClearSuperseded();
            }
            if (!EgCommitMpoLayersLocked(a, snapLayers, snapCount)) {
                mpoHwHandled = FALSE;
            } else {
                InterlockedIncrement(&g_DfpMpoMultiImmediate);
            }
            InterlockedExchange(&g_DfpBusy, 0);
        } else if (InterlockedCompareExchange(&g_DfpInit, 0, 0) != 0 &&
                   InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0) {
            KIRQL dfpIrql;
            BOOLEAN dfpLocked;
            BOOLEAN wasPending = (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0);
            dfpLocked = EgDfpLockSafe(&dfpIrql);
            EgDfpSeqBegin();
            g_DfpFence = subFence;
            InterlockedExchange(&g_DfpFenceDwm, fenceIsDwm ? 1 : 0);   /* 0x0559: per-layer fence if all DWM */
            g_DfpEpoch = a->Epoch;
            g_DfpAdapter = a;
            g_DfpMpoCount = snapCount;
            RtlCopyMemory(g_DfpMpoLayers, snapLayers, snapCount * sizeof(EG_MPO_LAYER_STATE));
            InterlockedExchange(&g_DfpIsMpoMulti, 1);
            InterlockedExchange(&g_DfpPinMode, 0);
            (VOID)EgDfpNextJobId();
            g_MdssDirectQueuedSlot = -1;
            EgDfpSeqEnd();
            EgDfpUnlockSafe(dfpLocked, dfpIrql);
            InterlockedExchange(&g_DfpHasJob, 1);
            InterlockedExchange(&g_MdssDirectPending, 1);
            InterlockedExchange(&g_MdssDirectMode, 1);
            if (!wasPending) {
                InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
            }
            InterlockedIncrement(&g_DfpMpoMultiDeferred);
            EgDfpKickPublishedJob();
        } else {
            mpoHwHandled = FALSE;
        }
    } else if (!EgIsDfpsFreezeActive() && primDirectAl != NULL && snapCount <= 1u &&
               InterlockedCompareExchange(&a->PowerSuspended, 0, 0) == 0 &&
               g_MdssSmmuStage1 != 0 &&
               g_FlipState == 1) {
        /* 0x0544/0x0547 (D-C1): Single-plane DPIN zero-copy DirectFlip with RenderSeq fence wait. */
        LONG dSl = InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectSlot, 0, 0);
        ULONG dIova = (ULONG)InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectIova, 0, 0);
        LONG dGen = InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectGen, 0, 0);
        UINT dFence = (UINT)InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectFence, 0, 0);
        /* 0x0558 (2.1): NO global RenderSeqSubmitted override here any more.  It forced every
         * DWM flip to wait for whatever Edge/App batch had been submitted last (93 % deferred).
         * dFence is now the compositor's own per-process snapshot (EgMdssDirectPinUser) and is
         * compared against the matching watermark: g_DwmLastCompletedRenderSeq for a DWM fence,
         * the global RenderSeqCompleted for an App direct-scan fence. */
        BOOLEAN dFenceIsDwm = (InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectDwm, 0, 0) != 0);
        LONG dSubSeq = InterlockedCompareExchange((volatile LONG *)&primDirectAl->DirectSubSeq, 0, 0);
        UINT doneFence = dFenceIsDwm
            ? (UINT)InterlockedCompareExchange(&g_DwmLastCompletedRenderSeq, 0, 0)
            : (UINT)InterlockedCompareExchange(&a->RenderSeqCompleted, 0, 0);
        BOOLEAN fenceDone = (dFence == 0u || (LONG)(dFence - doneFence) <= 0);
        if (dSl >= 0 && dSl < (LONG)EG_MDSS_DIRECT_SLOTS && dIova != 0u && dGen != 0 &&
            g_MdssDirectCache[dSl].InUse &&
            InterlockedCompareExchange(&g_MdssDirectCache[dSl].PinGen, 0, 0) == dGen) {
            directFlipped = TRUE;
            /* 0x0559: WHY did this single-plane DWM flip miss the immediate path?  One counter per
             * reason (cumulative; perf deltas show the distribution).  The real condition below is
             * unchanged; this block only probes the same state just before it. */
            {
                BOOLEAN _immFence = fenceDone;
                BOOLEAN _immFlip = EgFlipPending();
                BOOLEAN _immVb = EgIsNearVblankDeadline();
                BOOLEAN _immJob = (InterlockedCompareExchange(&g_DfpHasJob, 0, 0) != 0);
                if (!(_immFence && !_immFlip && !_immVb && !_immJob)) {
                    if (!_immFence) InterlockedIncrement(&g_DfpImmFail[0]);
                    if (_immFlip) InterlockedIncrement(&g_DfpImmFail[1]);
                    if (_immVb) InterlockedIncrement(&g_DfpImmFail[2]);
                    if (_immJob) InterlockedIncrement(&g_DfpImmFail[3]);
                } else if (InterlockedCompareExchange(&g_DfpBusy, 0, 0) != 0) {
                    InterlockedIncrement(&g_DfpImmFail[4]);
                }
            }
            if (fenceDone && !EgFlipPending() && !EgIsNearVblankDeadline() &&
                InterlockedCompareExchange(&g_DfpHasJob, 0, 0) == 0 &&
                InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
                if (InterlockedCompareExchange(&g_MdssDirectArmed, 0, 0) != 0) {
                    g_MdssDirectLatchedAddr = g_MdssDirectArmedAddr;
                    EgPromoteArmedPresentIds(a);
                    { LONG prevDwmSeq0559 = InterlockedCompareExchange(&g_MdssDirectArmedDwmSeq, 0, 0);
                      UINT prevDwmRen055I = (UINT)InterlockedCompareExchange(&g_MdssDirectArmedDwmRenderSeq, 0, 0);
                      if (prevDwmSeq0559 != 0) EgDwmNotifyCompositorFlip(prevDwmSeq0559, prevDwmRen055I); }
                    InterlockedExchange(&g_MdssDirectArmed, 0);
                    InterlockedExchange(&g_MdssDirectArmSeq, 0);
                    EgMdssDirectClearSuperseded();
                }
                EgDirectFlipArmLocked(a, (ULONG)dSl, dIova, a->PrimaryAddress, TRUE, (LONG64)primDirectPid, dFenceIsDwm, dSubSeq, dFence);
                InterlockedExchange(&g_DfpBusy, 0);
                InterlockedIncrement(&g_DfpMpoImmediate);
            } else if (InterlockedCompareExchange(&g_DfpInit, 0, 0) != 0 &&
                       InterlockedCompareExchange(&g_DfpStop, 0, 0) == 0) {
                KIRQL dfpIrql;
                BOOLEAN dfpLocked;
                BOOLEAN wasPending = (InterlockedCompareExchange(&g_MdssDirectPending, 0, 0) != 0);
                dfpLocked = EgDfpLockSafe(&dfpIrql);
                EgDfpSeqBegin();
                g_DfpSlot = (ULONG)dSl;
                g_DfpIova = dIova;
                g_DfpFence = dFence;
                InterlockedExchange(&g_DfpFenceDwm, dFenceIsDwm ? 1 : 0);
                g_DfpDwmSubSeq = dSubSeq;
                g_DfpEpoch = a->Epoch;
                g_DfpPrimAddr = a->PrimaryAddress;
                g_DfpProc = NULL;
                g_DfpCpuVa = 0;
                g_DfpAdapter = a;
                InterlockedExchange(&g_DfpIsMpoMulti, 0);
                InterlockedExchange(&g_DfpPinMode, 1);
                InterlockedExchange(&g_DfpExpectPinGen, dGen);
                InterlockedExchange64(&g_DfpPresentId, (LONG64)primDirectPid);
                InterlockedExchange(&g_DfpHasPresentId, 1);
                (VOID)EgDfpNextJobId();
                g_MdssDirectQueuedSlot = dSl;
                EgDfpSeqEnd();
                EgDfpUnlockSafe(dfpLocked, dfpIrql);
                InterlockedExchange(&g_DfpHasJob, 1);
                InterlockedExchange(&g_MdssDirectPending, 1);
                InterlockedExchange(&g_MdssDirectMode, 1);
                if (!wasPending) {
                    InterlockedExchange(&g_MdssDirectPendHoldTicks, 0);
                }
                InterlockedIncrement(&g_DfpMpoDeferred);
                EgDfpKickPublishedJob();
            }
        }
    }
    if (!mpoHwHandled && !directFlipped) {
        if (g_Dpu6Mpo.MultiPlaneEngaged &&
            InterlockedCompareExchange(&g_DfpBusy, 1, 0) == 0) {
            Dpu6MpoRestoreSinglePlane(&g_Dpu6Mpo, (ULONG)EG_FB_PA);
            InterlockedExchange(&g_DfpBusy, 0);
        }
        InterlockedExchange(&g_MdssDirectMode, 0);
    }

    InterlockedIncrement(&a->Flips);
    /* 0x0555: Only wake legacy EgDisplayThread when MPO3 did NOT handle the frame in hardware
     * (or when Target 1 DP clone mirroring is active). */
    if ((!mpoHwHandled && !directFlipped) || InterlockedCompareExchange(&a->DpCloneMode, 0, 0) != 0) {
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL && a->Display) {
            KeSetEvent(&a->DisplayWake, 0, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryDependentEngineGroup(HANDLE hAdapter, DXGKARG_QUERYDEPENDENTENGINEGROUP *a)
{
    EG_TRACE("ddi QueryDependentEngineGroup");
    UNREFERENCED_PARAMETER(hAdapter);
    a->DependentNodeOrdinalMask = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgQueryEngineStatus(HANDLE hAdapter, DXGKARG_QUERYENGINESTATUS *a)
{
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    EG_TRACE("ddi QueryEngineStatus");
    if (a == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    a->EngineStatus.Value = 0;
    a->EngineStatus.Responsive = (ad != NULL && ad->Hw.Broken) ? 0u : 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgResetEngine(HANDLE hAdapter, DXGKARG_RESETENGINE *a)
{
    EG_TRACE("ddi ResetEngine");
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    LONG tdr;
    UINT node;
    if (ad == NULL || a == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    node = (a->NodeOrdinal < EG_NODE_COUNT) ? a->NodeOrdinal : 0u;
    tdr = InterlockedIncrement(&ad->TdrCount);

    EgLog("reset engine, node/sub", ((ULONG64)node << 32) | (ULONG)ad->LastSubmittedFence[node]);
    EgLog("  last completed", ad->LastCompletedFence[node]);
    EgLog("  tdr count", (ULONG)tdr);
    {
        UINT sub = (UINT)InterlockedCompareExchange(&ad->LastSubmittedFence[node], 0, 0);
        a->LastAbortedFenceId = sub;
        EgAdvanceAbortedFenceSync(ad, node, sub);
    }
    InterlockedIncrement(&ad->NodeEpoch[node]); // 0x0549: per-node queue drop
    if (tdr <= 3 && ad->Hw.Gpu != NULL) {
        if (ad->Hw.Broken || ad->InflightHead != ad->InflightTail) {
            InterlockedExchange(&ad->NeedHwReset, 1);
        } else {
            InterlockedIncrement(&ad->TdrRecovered);
            EgLog("  tdr engine soft recovery ok", (ULONG)ad->TdrRecovered);
        }
    } else {
        ad->Hw.Broken = TRUE;
    }
    KeSetEvent(&ad->WorkEvent, 0, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgSetPowerComponentFState(HANDLE hAdapter, UINT component, UINT fstate)
{
    EG_TRACE("ddi SetPowerComponentFState");
    EG_ADAPTER *ad = (EG_ADAPTER *)hAdapter;
    if (component == 0u) {
        GmuDcvsNotifyFState(fstate);
    }
    if (ad != NULL && ad->Dxgk.DxgkCbCompleteFStateTransition != NULL) {
        ad->Dxgk.DxgkCbCompleteFStateTransition(ad->Dxgk.DeviceHandle, component);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY EgPowerRuntimeControlRequest(HANDLE hAdapter, LPCGUID code, PVOID in,
                                                      SIZE_T inSize, PVOID out, SIZE_T outSize,
                                                      PSIZE_T written)
{
    EG_TRACE("ddi PowerRuntimeControlRequest");
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(in);
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(out);
    UNREFERENCED_PARAMETER(outSize);
    if (written != NULL) {
        *written = 0;
    }
    return STATUS_SUCCESS;
}

// ---- entry ------------------------------------------------------------------------------
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    DRIVER_INITIALIZATION_DATA init;
    NTSTATUS status;
    OBJECT_ATTRIBUTES oa;

    KeInitializeEvent(&g_LogLock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&g_LogWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_MdssDirectLock, SynchronizationEvent, TRUE);
    EgDwmComposeInit();                     /* 0x0558: spinlock/event/DPC initialized exactly once */
    EgHiWaitInit();                         /* 0x0559: high-res wait timer (EX_TIMER_HIGH_RESOLUTION) */
    EgLog("dbygpu v2 Phase 5 driver entry (0x055I), build", 0x0562);
    KeInitializeSpinLock(&g_DbyMsmLock);
    DbyMsmStateInit(&g_DbyMsmState);
    g_DbyMsmState.bo_cap_bytes = (ULONG64)EgComputeSharedGpuCommitLimit();
    g_DbyCrashGuarded = DbyCheckCrashGuardDisabled();
    if (g_DbyCrashGuarded) {
        EgLog("dbygpu: CRASH GUARD ACTIVE (C:\\dbygpu\\gpu.disable)", 1);
    }   // 0x0416 K1: 120 Hz mode + vsync (Parameters\RefreshHz 60/120, default 120), vsync on a high-resolution timer; 0x0415 B1: GPU bring-up + DDR vote from the KMD (gpu_boot.c) when the PEP says it is decoupled (SelfBringup 0/1/2); 0x0414 G4b: log every 100 ms for 3 min, reload in one boot logs to -r/-rb files (volatile load counter), DriverUnload stops adapter threads; 0x0413 G4a: DriverUnload wrapped (log thread always stopped, also after a failed DxgkInitialize), log written at DriverEntry; G4: GPU load (batch wall permille per 200 ms) to the PEP's DDR vote via \Callback\ElishGpuLoad, perf window 30 s; 0x0411 G3: GPU perf counters (clock, busy, memory busy) + dxgkrnl in-flight logged per 10 s window, preempt logs capped at 16; 0x0410 G2: batch waits on a high-resolution timer after 300 us (was 12 ms stall-poll); 0x040F R9: DescribeAllocation returns the primary's mode rotation (elish_primary_info v2); 0x040E R8: source mode always the panel shape, any rotation accepted with it; 0x040D R7: rotations offered again, no rotation in the driver (dwm pre-rotates); 0x040C R6: rotation off (identity only, 90/180/270 rejected), log ring kept; 0x040B R5: log ring after 1280 entries, IsSupportedVidPn accepts mismatched rotation/source; 0x040A R4: source mode set always portrait + landscape, rotation logs; 0x0409 R3: rotation support always 0/90/180/270; 0x0408 R2: escape EROT (rotation for elishumd's GPU rotation); 0x0407 R1: rotated paths (landscape), CPU rotation into the framebuffer; 0x0406 D1b-6z9: batch completion stall-polled up to 12 ms (was 1 ms, then timer-tick sleeps); 0x0405 D1b-6m: RedirectedFlip presents accepted (empty DMA); 0x0404 D1b-6f: cross-adapter GDI surfaces get 128 B pitch / 4-row height; 0x0403 D1b-6c: UCHE + CCU invalidate before every submission; 0x0402 D1b-6b: double buffering (EFLP, 32 MiB GPU window); 0x0401 D1b-6a: scan position escape (INTF_1), D1b-5c cache flags removed; 0x0400 D1b-4a: runtime primaries (elish_primary_info), DescribeAllocation, flips skip the escape-fed primary; 0x0313:   // D1b-3e: escape present (UMD frame -> fb); 0x0312: Present Blt into the framebuffer (0x0311: + present/source-address allocation logs (0x0310: display behind DisplayEnable, D1a probe compiled out)
    KeInitializeSpinLock(&g_SyncFallbackLock);
    EgCountLoad(registry);                  // G4b: before the first file write (picks the file names)
    EgSaveSvcRegPath(registry);             // 0x054E: remember service key for PanelScaling persist
    EgLog("load number in this boot", g_LoadNo);
    g_DisplayEnable = EgReadDisplayEnable(registry);
    g_FbHz = EgReadRefreshHz(registry);          // K1  // D1b: 1 = take the screen (default off)
    g_LogEnable = EgReadLogEnable(registry);     // 0x053E: opt-in disk log (default 0)
    g_HwPreemptEnable = EgReadHwPreemptEnable(registry); // 0x0549: opt-in HW 4-ring preempt (default 0)
    g_NativeBrightness = (EgReadParamDword(registry, L"NativeBrightness", 1u) != 0u) ? 1u : 0u;
    g_PofxEnable = (EgReadParamDword(registry, L"PofxEnable", 0u) != 0u) ? 1u : 0u;
    g_DfpsEnable = (EgReadParamDword(registry, L"DfpsEnable", 0u) != 0u) ? 1u : 0u;
    g_DpEnable = (EgReadParamDword(registry, L"DpEnable", 1u) != 0u) ? 1u : 0u;
    g_GmuIfpcEnable = (EgReadParamDword(registry, L"IfpcEnable", 0u) != 0u) ? 1u : 0u;
    {
        ULONG psVal = EgReadParamDword(registry, L"PanelScaling", 0u);
        g_DbyMsmState.stretch_fill = (psVal != 0u) ? 1u : 0u;
        InterlockedExchange(&g_ActiveScaling,
            (psVal != 0u) ? (LONG)D3DKMDT_VPPS_STRETCHED : (LONG)D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX);
    }
    g_ActiveHz = g_FbHz;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (g_LogEnable != 0 &&
        NT_SUCCESS(PsCreateSystemThread(&g_LogThread, THREAD_ALL_ACCESS, &oa, NULL, NULL,
                                        EgLogThread, NULL))) {
        ObReferenceObjectByHandle(g_LogThread, SYNCHRONIZE, *PsThreadType, KernelMode,
                                  &g_LogThreadObj, NULL);
        ZwClose(g_LogThread);
    }

    RtlZeroMemory(&init, sizeof(init));
    init.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_7;
    init.DxgkDdiAddDevice = EgAddDevice;
    init.DxgkDdiStartDevice = EgStartDevice;
    init.DxgkDdiStopDevice = EgStopDevice;
    init.DxgkDdiRemoveDevice = EgRemoveDevice;
    init.DxgkDdiDispatchIoRequest = EgDispatchIoRequest;
    init.DxgkDdiInterruptRoutine = EgInterruptRoutine;
    init.DxgkDdiDpcRoutine = EgDpcRoutine;
    init.DxgkDdiQueryChildRelations = EgQueryChildRelations;
    init.DxgkDdiQueryChildStatus = EgQueryChildStatus;
    init.DxgkDdiQueryDeviceDescriptor = EgQueryDeviceDescriptor;
    init.DxgkDdiSetPowerState = EgSetPowerState;
    init.DxgkDdiNotifyAcpiEvent = EgNotifyAcpiEvent;
    init.DxgkDdiResetDevice = EgResetDevice;
    init.DxgkDdiUnload = EgUnload;
    init.DxgkDdiQueryInterface = EgQueryInterface;
    init.DxgkDdiControlEtwLogging = EgControlEtwLogging;
    init.DxgkDdiQueryAdapterInfo = EgQueryAdapterInfo;
    init.DxgkDdiCreateDevice = EgCreateDevice;
    init.DxgkDdiCreateAllocation = EgCreateAllocation;
    init.DxgkDdiDestroyAllocation = EgDestroyAllocation;
    init.DxgkDdiDescribeAllocation = EgDescribeAllocation;
    init.DxgkDdiGetStandardAllocationDriverData = EgGetStandardAllocationDriverData;
    init.DxgkDdiPatch = EgPatch;
    init.DxgkDdiSubmitCommand = EgSubmitCommand;
    init.DxgkDdiPreemptCommand = EgPreemptCommand;
    init.DxgkDdiBuildPagingBuffer = EgBuildPagingBuffer;
    init.DxgkDdiResetFromTimeout = EgResetFromTimeout;
    init.DxgkDdiRestartFromTimeout = EgRestartFromTimeout;
    init.DxgkDdiEscape = EgEscape;
    init.DxgkDdiCollectDbgInfo = EgCollectDbgInfo;
    init.DxgkDdiQueryCurrentFence = EgQueryCurrentFence;
    init.DxgkDdiControlInterrupt = EgControlInterrupt;
    // D1b display DDIs (only called when StartDevice reports a source, i.e. DisplayEnable = 1).
    init.DxgkDdiIsSupportedVidPn = EgIsSupportedVidPn;
    init.DxgkDdiRecommendFunctionalVidPn = EgRecommendFunctionalVidPn;
    init.DxgkDdiEnumVidPnCofuncModality = EgEnumVidPnCofuncModality;
    init.DxgkDdiSetVidPnSourceAddress = EgSetVidPnSourceAddress;
    init.DxgkDdiSetVidPnSourceVisibility = EgSetVidPnSourceVisibility;
    init.DxgkDdiCommitVidPn = EgCommitVidPn;
    init.DxgkDdiUpdateActiveVidPnPresentPath = EgUpdateActiveVidPnPresentPath;
    init.DxgkDdiRecommendMonitorModes = EgRecommendMonitorModes;
    init.DxgkDdiRecommendVidPnTopology = EgRecommendVidPnTopology;
    init.DxgkDdiGetScanLine = EgGetScanLine;
    init.DxgkDdiQueryVidPnHWCapability = EgQueryVidPnHWCapability;
    init.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = EgStopDeviceAndReleasePostDisplayOwnership;
    init.DxgkDdiSystemDisplayEnable = EgSystemDisplayEnable;
    init.DxgkDdiSystemDisplayWrite = EgSystemDisplayWrite;
    init.DxgkDdiSetPointerPosition = EgSetPointerPosition;
    init.DxgkDdiSetPointerShape = EgSetPointerShape;
    init.DxgkDdiSetPalette = EgSetPalette;
    init.DxgkDdiDestroyDevice = EgDestroyDevice;
    init.DxgkDdiOpenAllocation = EgOpenAllocation;
    init.DxgkDdiCloseAllocation = EgCloseAllocation;
    init.DxgkDdiRender = EgRender;
    init.DxgkDdiPresent = EgPresent;
    init.DxgkDdiCreateContext = EgCreateContext;
    init.DxgkDdiDestroyContext = EgDestroyContext;
    init.DxgkDdiCancelCommand = EgCancelCommand;
    init.DxgkDdiQueryDependentEngineGroup = EgQueryDependentEngineGroup;
    init.DxgkDdiQueryEngineStatus = EgQueryEngineStatus;
    init.DxgkDdiResetEngine = EgResetEngine;
    init.DxgkDdiSetPowerComponentFState = EgSetPowerComponentFState;
    init.DxgkDdiPowerRuntimeControlRequest = EgPowerRuntimeControlRequest;
    init.DxgkDdiGetNodeMetadata = EgGetNodeMetadata;
    init.DxgkDdiSubmitCommandVirtual = EgSubmitCommandVirtual;
    init.DxgkDdiCreateProcess = EgCreateProcess;
    init.DxgkDdiDestroyProcess = EgDestroyProcess;
    init.DxgkDdiCalibrateGpuClock = EgCalibrateGpuClock;
    init.DxgkDdiSetStablePowerState = EgSetStablePowerState;
    init.DxgkDdiStopCapture = EgStopCapture;
    init.DxgkDdiCreateOverlay = EgCreateOverlay;
    init.DxgkDdiUpdateOverlay = EgUpdateOverlay;
    init.DxgkDdiFlipOverlay = EgFlipOverlay;
    init.DxgkDdiDestroyOverlay = EgDestroyOverlay;
    init.DxgkDdiSetRootPageTable = EgSetRootPageTable;
    init.DxgkDdiGetRootPageTableSize = EgGetRootPageTableSize;
    /* 0x0527: WDDM 2.7 DDIs (aligned with Adreno740-KMD) */
    init.DxgkDdiControlInterrupt2 = EgControlInterrupt2;
    init.DxgkDdiControlInterrupt3 = EgControlInterrupt3;
    init.DxgkDdiValidateSubmitCommand = EgValidateSubmitCommand;
    init.DxgkDdiQueryDiagnosticTypesSupport = EgQueryDiagnosticTypesSupport;
    init.DxgkDdiControlDiagnosticReporting = EgControlDiagnosticReporting;
    init.DxgkDdiCollectDiagnosticInfo = EgCollectDiagnosticInfo;
    init.DxgkDdiControlModeBehavior = EgControlModeBehavior;
    init.DxgkDdiUpdateMonitorLinkInfo = EgUpdateMonitorLinkInfo;
    init.DxgkDdiDisplayDetectControl = EgDisplayDetectControl;
    init.DxgkDdiQueryConnectionChange = EgQueryConnectionChange;
    init.DxgkDdiSetVirtualMachineData = EgSetVirtualMachineData;
    init.DxgkDdiPowerRuntimeSetDeviceHandle = EgPowerRuntimeSetDeviceHandle;
    init.DxgkDdiGetMultiPlaneOverlayCaps = EgGetMultiPlaneOverlayCaps;
    init.DxgkDdiGetPostCompositionCaps = EgGetPostCompositionCaps;
    init.DxgkDdiCheckMultiPlaneOverlaySupport3 = EgCheckMultiPlaneOverlaySupport3;
    init.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = EgSetVidPnSourceAddressWithMultiPlaneOverlay3;

    status = DxgkInitialize(driver, registry, &init);
    EgLog("DxgkInitialize status", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        // G4a: the image is unmapped right after a failed DriverEntry - the log thread must go first.
        EgStopLogThread();
        return status;
    }
    // G4a (lgsu6 bluescreen 0xCE in elishgpu.sys): the driver can be unloaded without
    // DxgkDdiUnload ever running (device failed before AddDevice), leaving the log thread in the
    // unloaded image.  Wrap dxgkrnl's DriverUnload so the thread is always stopped, and write the
    // log once now so a boot that dies early still leaves a file.
    g_DxgkDriverUnload = driver->DriverUnload;
    driver->DriverUnload = EgDriverUnload;
    EgLog("driver unload wrapped", g_DxgkDriverUnload != NULL);
    // B1: the GPU bring-up (CX power, GMU, HFI, GX, CP, zap) and the DDR vote now start here, in
    // their own thread, when the PEP of this boot no longer does them (gpu_boot.c).
    EgBootStart(registry, g_LoadNo, EgLog);
    EgLogFlushNow();
    return status;
}
