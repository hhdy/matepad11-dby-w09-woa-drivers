// elish: the HFI message channel to the GMU, after Linux v6.6 a6xx_hfi.c.
//
// Layout inside the 16 KB region the GMU sees at HfiGmuAddress:
//   +0x0000  table header, then one queue header per queue
//   +0x1000  queue 0, commands from us to the GMU
//   +0x2000  queue 1, responses from the GMU to us
// Each queue is a ring of 1024 dwords.  After writing to the command ring we poke the
// GMU, and we poll its interrupt status for the answer instead of taking an interrupt.
//
// This file only does the smallest round trip: ask the GMU its firmware version.  The
// perf and bandwidth tables, which the GMU wants before it will do real work, come next.
#include <ntddk.h>

#include "gmu_regs.h"
#include "gmu_boot.h"
#include "gmu_hfi.h"
#include "dby_tsens.h"

VOID (*g_HfiPollHook)(PVOID Context) = NULL;
PVOID g_HfiPollContext = NULL;

// Q1b (2026-12-11): DDR bandwidth through the GMU (pipa method), so no apps RSC TCS is needed
// (QualcommPEP owns those).  0 = one "off" level as before; 1 = second level with the G4 "linux"
// BCM votes, voted together with the GPU frequency.  Set by gpu_boot.c from GmuDdrVote.
ULONG g_HfiDdrLevel = 0;
ULONG g_GmuIfpcEnable = 0;

#define GMU_HOST2GMU_INTR_SET   R(0x5194u)
#define GMU_GMU2HOST_INTR_CLR   R(0x5191u)
#define GMU_GMU2HOST_INTR_INFO  R(0x5192u)
#define GMU_GMU2HOST_INTR_MASK  R(0x5193u)
#define GMU_INTR_INFO_MSGQ      0x00000001u
#define GMU_INTR_INFO_CM3_FAULT 0x00800000u

#define HFI_QUEUE_COUNT         2u
#define HFI_QUEUE_DWORDS        (0x1000u / 4u)
#define HFI_QUEUE_0_OFFSET      0x1000u
#define HFI_QUEUE_1_OFFSET      0x2000u

#define HFI_MSG_CMD             0u
#define HFI_H2F_MSG_FW_VERSION  1u
#define HFI_H2F_MSG_BW_TABLE    3u
#define HFI_H2F_MSG_PERF_TABLE  4u
#define HFI_H2F_MSG_START       10u
#define HFI_H2F_MSG_CORE_FW_START 14u
#define HFI_F2H_MSG_ERROR       100u

#define HFI_HEADER_ID(h)        ((h) & 0xFFu)
#define HFI_HEADER_SIZE(h)      (((h) >> 8) & 0xFFu)
#define HFI_HEADER_SEQNUM(h)    (((h) >> 20) & 0xFFFu)

// The version we claim to speak, the value Linux sends (1.10).
#define HFI_SUPPORTED_VERSION   ((1u << 28) | (1u << 19) | (1u << 17))

#define HFI_RESPONSE_DWORDS     19u     // header, ret_header, error, 16 payload

typedef struct _HFI_STATE {
    GMU_CONTEXT *Gmu;
    HFI_QUEUE_HEADER *Headers;
    ULONG *Command;
    ULONG *Response;
    ULONG Seqnum;
} HFI_STATE;

static ULONG GmuRead(GMU_CONTEXT *gmu, ULONG reg)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(gmu->Mmio + reg));
}

static VOID GmuWrite(GMU_CONTEXT *gmu, ULONG reg, ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(gmu->Mmio + reg), value);
}

static VOID HfiQueueInit(HFI_QUEUE_HEADER *header, ULONG iova, ULONG id)
{
    RtlZeroMemory(header, sizeof(*header));
    header->Iova = iova;
    header->Type = (10u << 8) | id;
    header->Status = 1;
    header->Size = HFI_QUEUE_DWORDS;
    header->RxWatermark = 1;
    header->TxWatermark = 1;
    header->RxRequest = 1;
}

// Lay out the table and the two queues in the shared region.
static VOID HfiLayout(HFI_STATE *hfi)
{
    GMU_CONTEXT *gmu = hfi->Gmu;
    UCHAR *base = gmu->HfiVirtual;
    HFI_TABLE_HEADER *table = (HFI_TABLE_HEADER *)base;

    RtlZeroMemory(base, HFI_QUEUE_1_OFFSET + 0x1000u);
    hfi->Headers = (HFI_QUEUE_HEADER *)(base + sizeof(*table));
    hfi->Command = (ULONG *)(base + HFI_QUEUE_0_OFFSET);
    hfi->Response = (ULONG *)(base + HFI_QUEUE_1_OFFSET);

    table->Version = 0;
    table->Size = (sizeof(*table) + HFI_QUEUE_COUNT * sizeof(HFI_QUEUE_HEADER)) / 4;
    table->Qhdr0Offset = sizeof(*table) / 4;
    table->QhdrSize = sizeof(HFI_QUEUE_HEADER) / 4;
    table->NumQueues = HFI_QUEUE_COUNT;
    table->ActiveQueues = HFI_QUEUE_COUNT;

    HfiQueueInit(&hfi->Headers[0], gmu->HfiGmuAddress + HFI_QUEUE_0_OFFSET, 0);
    HfiQueueInit(&hfi->Headers[1], gmu->HfiGmuAddress + HFI_QUEUE_1_OFFSET, 1);
    KeMemoryBarrier();
}

// Put a message on the command ring and poke the GMU.  Non-legacy queues are padded to
// a multiple of four dwords with a filler the GMU firmware expects.
static BOOLEAN HfiWrite(HFI_STATE *hfi, const ULONG *data, ULONG dwords)
{
    HFI_QUEUE_HEADER *header = &hfi->Headers[0];
    ULONG readIdx = header->ReadIndex;
    ULONG index = header->WriteIndex;
    ULONG padded = (dwords + 3u) & ~3u;
    ULONG space;
    ULONG i;

    if (readIdx >= HFI_QUEUE_DWORDS || index >= HFI_QUEUE_DWORDS || dwords == 0 || padded >= HFI_QUEUE_DWORDS) {
        header->Dropped++;
        return FALSE;
    }
    space = (readIdx - index - 1u) % HFI_QUEUE_DWORDS;
    if (space < padded) {
        header->Dropped++;
        return FALSE;
    }
    for (i = 0; i < dwords; i++) {
        hfi->Command[index] = data[i];
        index = (index + 1u) % HFI_QUEUE_DWORDS;
    }
    while (index % 4u != 0u) {
        hfi->Command[index] = 0xFAFAFAFAu;
        index = (index + 1u) % HFI_QUEUE_DWORDS;
    }
    KeMemoryBarrier();
    header->WriteIndex = index;
    KeMemoryBarrier();
    GmuWrite(hfi->Gmu, GMU_HOST2GMU_INTR_SET, 0x01);
    return TRUE;
}

// Take one message off the response ring.  Returns its size in dwords, 0 if empty.
static ULONG HfiRead(HFI_STATE *hfi, ULONG *data, ULONG dwords)
{
    HFI_QUEUE_HEADER *header = &hfi->Headers[1];
    ULONG index = *(volatile ULONG *)&header->ReadIndex;
    ULONG writeIdx = *(volatile ULONG *)&header->WriteIndex;
    ULONG avail, padded, size, i;

    if (index >= HFI_QUEUE_DWORDS || writeIdx >= HFI_QUEUE_DWORDS) {
        header->ReadIndex = 0;
        KeMemoryBarrier();
        return 0;
    }
    if (index == writeIdx) {
        header->RxRequest = 1;
        KeMemoryBarrier();
        return 0;
    }
    KeMemoryBarrier();
    avail = (writeIdx - index) % HFI_QUEUE_DWORDS;
    size = HFI_HEADER_SIZE(hfi->Response[index]);
    padded = (size + 3u) & ~3u;
    if (size == 0 || size > dwords || padded > avail) {
        // Not something we can hold or truncated ring entry: drop to writeIdx.
        header->ReadIndex = writeIdx;
        KeMemoryBarrier();
        return 0;
    }
    for (i = 0; i < size; i++) {
        data[i] = hfi->Response[index];
        index = (index + 1u) % HFI_QUEUE_DWORDS;
    }
    index = (index + 3u) & ~3u;
    header->ReadIndex = index % HFI_QUEUE_DWORDS;
    KeMemoryBarrier();
    return size;
}

// Send one message and wait up to 200 ms for its acknowledgement.
static BOOLEAN HfiSend(HFI_STATE *hfi, ULONG id, ULONG *message, ULONG dwords,
                       ULONG *payload, ULONG payloadDwords)
{
    GMU_CONTEXT *gmu = hfi->Gmu;
    ULONG response[HFI_RESPONSE_DWORDS];
    ULONG seqnum = (++hfi->Seqnum) % 0xFFFu;
    ULONG wait, size, i, chunk;
    ULONG info = 0;

    if (seqnum == 0u) {
        seqnum = (++hfi->Seqnum) % 0xFFFu;
        if (seqnum == 0u) {
            seqnum = 1u;
            hfi->Seqnum = 1u;
        }
    }

    // Drain any stale/unsolicited responses before sending a new command so a single
    // late ACK can never permanently desync the response ring off-by-one.
    while (HfiRead(hfi, response, HFI_RESPONSE_DWORDS) != 0) {}
    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, GMU_INTR_INFO_MSGQ);

    message[0] = (seqnum << 20) | (HFI_MSG_CMD << 16) | (dwords << 8) | id;
    gmu->Log(gmu->LogContext, "hfi send id", id);
    if (!HfiWrite(hfi, message, dwords)) {
        gmu->Log(gmu->LogContext, "hfi command queue full", 0);
        return FALSE;
    }

    gmu->Log(gmu->LogContext, "hfi cmd wr", hfi->Headers[0].WriteIndex);
    if (g_HfiPollHook != NULL) {
        g_HfiPollHook(g_HfiPollContext);
    }
    // Fast-poll at 20 us for the first 2 ms (typical GMU ACK is 20-80 us), then 100 us.
    // Only break when the response ring is actually non-empty; a premature/spurious MSGQ
    // interrupt (or ARM64 write-ordering delay before Headers[1].WriteIndex is visible)
    // must NOT abort the 200 ms wait and trigger "hfi response queue empty".
    for (wait = 0; wait < 100; wait++) {
        info = GmuRead(gmu, GMU_GMU2HOST_INTR_INFO);
        if (*(volatile ULONG *)&hfi->Headers[1].WriteIndex !=
            *(volatile ULONG *)&hfi->Headers[1].ReadIndex) {
            break;
        }
        if ((info & GMU_INTR_INFO_MSGQ) != 0) {
            GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, GMU_INTR_INFO_MSGQ);
            KeMemoryBarrier();
            if (*(volatile ULONG *)&hfi->Headers[1].WriteIndex !=
                *(volatile ULONG *)&hfi->Headers[1].ReadIndex) {
                break;
            }
        }
        KeStallExecutionProcessor(20);
    }
    chunk = 0;
    if (wait == 100) {
        for (chunk = 0; chunk < 40; chunk++) {
            for (wait = 0; wait < 50; wait++) {
                info = GmuRead(gmu, GMU_GMU2HOST_INTR_INFO);
                if (*(volatile ULONG *)&hfi->Headers[1].WriteIndex !=
                    *(volatile ULONG *)&hfi->Headers[1].ReadIndex) {
                    if ((info & GMU_INTR_INFO_MSGQ) == 0) {
                        gmu->Log(gmu->LogContext, "hfi answer seen without interrupt", wait);
                    }
                    break;
                }
                if ((info & GMU_INTR_INFO_MSGQ) != 0) {
                    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, GMU_INTR_INFO_MSGQ);
                    KeMemoryBarrier();
                    if (*(volatile ULONG *)&hfi->Headers[1].WriteIndex !=
                        *(volatile ULONG *)&hfi->Headers[1].ReadIndex) {
                        break;
                    }
                }
                KeStallExecutionProcessor(100);
            }
            if (wait < 50) {
                break;
            }
            gmu->Log(gmu->LogContext, "hfi cmd rd", hfi->Headers[0].ReadIndex);
            if (g_HfiPollHook != NULL) {
                g_HfiPollHook(g_HfiPollContext);
            }
            if ((chunk & 7u) == 7u) {
                gmu->Log(gmu->LogContext, "hfi intr", info);
            }
        }
    }
    if (chunk == 40) {
        // Nothing came back.  What the GMU did with our message is in the queue
        // headers: a command read index that moved means it read the message.
        gmu->Log(gmu->LogContext, "hfi no answer, intr info",
                 GmuRead(gmu, GMU_GMU2HOST_INTR_INFO));
        gmu->Log(gmu->LogContext, "hfi cmd status", hfi->Headers[0].Status);
        gmu->Log(gmu->LogContext, "hfi cmd read index", hfi->Headers[0].ReadIndex);
        gmu->Log(gmu->LogContext, "hfi cmd write index", hfi->Headers[0].WriteIndex);
        gmu->Log(gmu->LogContext, "hfi cmd dropped", hfi->Headers[0].Dropped);
        gmu->Log(gmu->LogContext, "hfi rsp status", hfi->Headers[1].Status);
        gmu->Log(gmu->LogContext, "hfi rsp read index", hfi->Headers[1].ReadIndex);
        gmu->Log(gmu->LogContext, "hfi rsp write index", hfi->Headers[1].WriteIndex);
        gmu->Log(gmu->LogContext, "hfi ctrl status now",
                 GmuRead(gmu, GMU_HFI_CTRL_STATUS));
        gmu->Log(gmu->LogContext, "hfi gmu version info",
                 GmuRead(gmu, GMU_HFI_VERSION_INFO));
        return FALSE;
    }
    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, GMU_INTR_INFO_MSGQ);
    KeMemoryBarrier();

    // Several messages may be waiting: ours is the one carrying our sequence number.
    for (i = 0; i < 8; i++) {
        size = HfiRead(hfi, response, HFI_RESPONSE_DWORDS);
        if (size == 0) {
            gmu->Log(gmu->LogContext, "hfi response queue empty", 0);
            return FALSE;
        }
        if (HFI_HEADER_ID(response[0]) == HFI_F2H_MSG_ERROR) {
            gmu->Log(gmu->LogContext, "hfi gmu reported error", response[1]);
            continue;
        }
        if (size < 3 || ((response[0] >> 16) & 0xFu) != 1u ||
            HFI_HEADER_SEQNUM(response[1]) != seqnum) {
            gmu->Log(gmu->LogContext, "hfi unexpected message", response[0]);
            continue;
        }
        if (response[2] != 0) {
            gmu->Log(gmu->LogContext, "hfi message returned error", response[2]);
            return FALSE;
        }
        if (payload != NULL) {
            ULONG copy = size - 3u;

            if (copy > payloadDwords) {
                copy = payloadDwords;
            }
            RtlCopyMemory(payload, &response[3], copy * sizeof(ULONG));
        }
        gmu->Log(gmu->LogContext, "hfi acked id", id);
        return TRUE;
    }
    gmu->Log(gmu->LogContext, "hfi no matching answer", seqnum);
    return FALSE;
}

// The operating points the GMU may pick from, and the RPMh voltage level each needs.
// From Linux sm8250.dtsi gpu_opp_table and gmu_opp_table, with the levels from
// include/dt-bindings/power/qcom-rpmpd.h.  Only the points every speed bin supports
// (opp-supported-hw 0xf) are listed: this tablet's bin is unknown, and 587 and 670 MHz
// are not offered on all of them.  Ascending, as Linux builds the table.
typedef struct _GMU_OPP {
    ULONG FreqKhz;
    ULONG Level;
} GMU_OPP;

// v0.32: index 0 is the "off" level (0 Hz, vote 0), as Linux a6xx_gmu_build_freq_table
// puts it first in both tables ("The OPP table doesn't contain the off frequency level").
// v0.30/v0.31 sent the tables without it: perf and bw were ACKed, then CORE_FW_START hit
// a firmware assert (log record 0x000c02fa, FW_INIT_RESULT 0x100 -> 0x900) 0.35 ms in.
static const GMU_OPP g_gpuOpps[] = {
    { 0, 0 },               // 0: off
    { 305000, 64 },         // 1: LOW_SVS (idle)
    { 400000, 128 },        // 2: SVS
    { 441600, 144 },        // 3: SVS_L0
    { 490000, 192 },        // 4: SVS_L1 (mid)
    { 525000, 224 },        // 5: SVS_L2
    { 587000, 256 },        // 6: NOM (587 MHz max)
};
#define ELISH_GPU_PERF_IDLE_INDEX 1u
#define ELISH_GPU_PERF_MID_INDEX  4u
#define ELISH_GPU_PERF_MAX_INDEX  6u
#define ELISH_GPU_PERF_INDEX      ELISH_GPU_PERF_MAX_INDEX
C_ASSERT(ELISH_GPU_PERF_INDEX < RTL_NUMBER_OF(g_gpuOpps));
static const GMU_OPP g_gmuOpps[] = {
    { 0, 0 },               // off
    { 200000, 48 },         // MIN_SVS
};

// The voltage levels each rail offers, from this tablet's own cmd-db dump
// (outputs/acpi-reference/elish-cmddb.bin, parsed offline).
static const USHORT g_gfxLevels[] = { 0, 48, 64, 128, 144, 192, 224, 256, 320, 384, 416 };
static const USHORT g_cxLevels[]  = { 0, 16, 64, 128, 192, 256, 320, 384, 416 };
static const USHORT g_mxLevels[]  = { 0, 16, 128, 192, 224, 256, 320, 384, 416 };

// Linux a6xx_gmu_rpmh_arc_votes_init: the primary index is the first level that is at
// least the one asked for; the secondary is the same in the MX list, falling back to the
// highest non-zero below it.  The vote carries the primary level and both indexes.
static ULONG GmuArcVote(const USHORT *primary, ULONG primaryCount, ULONG level)
{
    ULONG pindex = 0, sindex = 0, j;

    for (j = 0; j < primaryCount; j++) {
        if (primary[j] >= level) {
            pindex = j;
            break;
        }
    }
    for (j = 0; j < RTL_NUMBER_OF(g_mxLevels); j++) {
        if (g_mxLevels[j] >= level) {
            sindex = j;
            break;
        }
        if (g_mxLevels[j] != 0) {
            sindex = j;
        }
    }
    return ((ULONG)primary[pindex] << 16) | (sindex << 8) | pindex;
}

// HFI_H2F_MSG_PERF_TABLE, the layout of struct a6xx_hfi_msg_perf_table.
#pragma pack(push, 4)
typedef struct _HFI_PERF_GX_LEVEL {
    ULONG Vote;
    ULONG Acd;
    ULONG Freq;
} HFI_PERF_GX_LEVEL;

typedef struct _HFI_PERF_LEVEL {
    ULONG Vote;
    ULONG Freq;
} HFI_PERF_LEVEL;

typedef struct _HFI_MSG_PERF_TABLE {
    ULONG Header;
    ULONG NumGpuLevels;
    ULONG NumGmuLevels;
    HFI_PERF_GX_LEVEL GxVotes[16];
    HFI_PERF_LEVEL CxVotes[4];
} HFI_MSG_PERF_TABLE;

typedef struct _HFI_MSG_BW_TABLE {
    ULONG Header;
    ULONG BwLevelNum;
    ULONG CnocCmdsNum;
    ULONG DdrCmdsNum;
    ULONG CnocWaitBitmask;
    ULONG DdrWaitBitmask;
    ULONG CnocCmdsAddrs[6];
    ULONG CnocCmdsData[2][6];
    ULONG DdrCmdsAddrs[8];
    ULONG DdrCmdsData[16][8];
} HFI_MSG_BW_TABLE;

typedef struct _HFI_MSG_CORE_FW_START {
    ULONG Header;
    ULONG Handle;
} HFI_MSG_CORE_FW_START;
#pragma pack(pop)

static BOOLEAN HfiSendPerfTable(HFI_STATE *hfi)
{
    HFI_MSG_PERF_TABLE msg;
    ULONG i;

    RtlZeroMemory(&msg, sizeof(msg));
    msg.NumGpuLevels = RTL_NUMBER_OF(g_gpuOpps);
    msg.NumGmuLevels = RTL_NUMBER_OF(g_gmuOpps);
    for (i = 0; i < RTL_NUMBER_OF(g_gpuOpps); i++) {
        msg.GxVotes[i].Vote = GmuArcVote(g_gfxLevels, RTL_NUMBER_OF(g_gfxLevels),
                                         g_gpuOpps[i].Level);
        msg.GxVotes[i].Acd = 0xFFFFFFFFu;       // no ACD, as Linux sends
        msg.GxVotes[i].Freq = g_gpuOpps[i].FreqKhz;
    }
    for (i = 0; i < RTL_NUMBER_OF(g_gmuOpps); i++) {
        msg.CxVotes[i].Vote = GmuArcVote(g_cxLevels, RTL_NUMBER_OF(g_cxLevels),
                                         g_gmuOpps[i].Level);
        msg.CxVotes[i].Freq = g_gmuOpps[i].FreqKhz;
    }
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi gpu levels", msg.NumGpuLevels);
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi gmu levels", msg.NumGmuLevels);
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi gx vote 0", msg.GxVotes[0].Vote);
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi gx vote 1", msg.GxVotes[1].Vote);
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi cx vote 0", msg.CxVotes[0].Vote);
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi cx vote 1", msg.CxVotes[1].Vote);
    return HfiSend(hfi, HFI_H2F_MSG_PERF_TABLE, (ULONG *)&msg,
                   sizeof(msg) / sizeof(ULONG), NULL, 0);
}

// Linux a650_build_bw_table: one "off" entry, no bus scaling yet.
static BOOLEAN HfiSendBwTable(HFI_STATE *hfi)
{
    HFI_MSG_BW_TABLE msg;

    RtlZeroMemory(&msg, sizeof(msg));
    msg.BwLevelNum = 1;
    msg.DdrCmdsNum = 3;
    msg.DdrWaitBitmask = 0x01;
    msg.DdrCmdsAddrs[0] = 0x50000;
    msg.DdrCmdsAddrs[1] = 0x50004;
    msg.DdrCmdsAddrs[2] = 0x5007C;
    msg.DdrCmdsData[0][0] = 0x40000000;
    msg.DdrCmdsData[0][1] = 0x40000000;
    msg.DdrCmdsData[0][2] = 0x40000000;
    msg.CnocCmdsNum = 1;
    msg.CnocWaitBitmask = 0x01;
    msg.CnocCmdsAddrs[0] = 0x500A4;
    msg.CnocCmdsData[0][0] = 0x40000000;
    msg.CnocCmdsData[1][0] = 0x60000001;
    if (g_HfiDdrLevel != 0u) {
        // 0x0551: 5-level SM8250 BCM curve (MC0=0x50000 / SH0=0x50004 / ACV=0x5007C, verified elish cmd-db):
        //   0: off (0x40000000)
        //   1: low active  (25% BW, ACV off)
        //   2: mid active  (50% BW, ACV off)
        //   3: high active (75% BW, ACV off)
        //   4: peak        (Kona OPP peak 10690 / 7216, or 0x3FFF max if GmuDdrVote>=2) + ACV=8
        ULONG mcPeak = (g_HfiDdrLevel >= 2u) ? 0x3FFFu : 10690u;
        ULONG shPeak = (g_HfiDdrLevel >= 2u) ? 0x3FFFu : 7216u;
        ULONG lvl;
        msg.BwLevelNum = 5;
        for (lvl = 1u; lvl <= 4u; lvl++) {
            ULONG mc = (mcPeak * lvl) / 4u;
            ULONG sh = (shPeak * lvl) / 4u;
            msg.DdrCmdsData[lvl][0] = (1u << 30) | (1u << 29) | (mc << 14) | mc;
            msg.DdrCmdsData[lvl][1] = (1u << 30) | (1u << 29) | (sh << 14) | sh;
            msg.DdrCmdsData[lvl][2] = (lvl == 4u)
                ? ((1u << 30) | (1u << 29) | (8u << 14) | 8u)
                : 0x40000000u;
        }
    }
    hfi->Gmu->Log(hfi->Gmu->LogContext, "hfi bw levels (Q1b GmuDdrVote)", msg.BwLevelNum);
    return HfiSend(hfi, HFI_H2F_MSG_BW_TABLE, (ULONG *)&msg,
                   sizeof(msg) / sizeof(ULONG), NULL, 0);
}

// v0.25 runs HFI in three steps with a pause (the caller's monitor) between them, to find
// which one starts the countdown to the reset that v0.19-v0.23 hit and v0.24 (no HFI) did
// not.  The state lives here between the calls.
static HFI_STATE g_hfi;
static GMU_CONTEXT g_hfiGmuCopy;
static BOOLEAN g_hfiReady = FALSE;
static volatile LONG g_hfiCurrentPerf = 0;
static volatile LONG g_hfiCurrentBw = 0;
static KMUTEX g_hfiDcvsLock;
static BOOLEAN g_hfiLockInit = FALSE;
static KEVENT g_dcvsStopEvent;
static KEVENT g_dcvsWakeEvent;
static BOOLEAN g_dcvsInit = FALSE;
static PETHREAD g_dcvsThread = NULL;
static volatile LONG g_dcvsSubmitSeq = 0;
static volatile LONG g_dcvsBoostCount = 0;
static volatile LONG g_dcvsIdleCount = 0;
static VOID GmuHfiNullLog(PVOID c, const CHAR *m, ULONG v) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(v); }

// v0.29: lay out the table and queues BEFORE the GMU boots.  v0.28 proved the GMU reads
// the queue table once, at boot (that is why HFI_CTRL_STATUS was already 1): with the
// layout done afterwards it had cached whatever stale bytes the fresh pages held, and on
// the doorbell it went for the command queue at 0x203a2020 (ASCII "  : ") -- a fault on an
// unmapped address, which with faults terminating reset the SoC.  Linux does the same:
/* Called while the hardware DCVS mutex excludes the vote thread. */
VOID GmuHfiDetach(VOID)
{
    if (!g_hfiLockInit) return;
    KeWaitForSingleObject(&g_hfiDcvsLock, Executive, KernelMode, FALSE, NULL);
    g_hfiReady = FALSE;
    RtlZeroMemory(&g_hfi, sizeof(g_hfi));
    RtlZeroMemory(&g_hfiGmuCopy, sizeof(g_hfiGmuCopy));
    KeReleaseMutex(&g_hfiDcvsLock, FALSE);
}

// a6xx_hfi_init lays the queues out at probe, long before a6xx_gmu_fw_start.
VOID GmuHfiPrepare(GMU_CONTEXT *gmu)
{
    if (!g_hfiLockInit) { KeInitializeMutex(&g_hfiDcvsLock, 0); g_hfiLockInit = TRUE; }
    RtlZeroMemory(&g_hfi, sizeof(g_hfi));
    g_hfiGmuCopy = *gmu;
    g_hfi.Gmu = &g_hfiGmuCopy;
    HfiLayout(&g_hfi);
    gmu->Log(gmu->LogContext, "hfi queues laid out (before boot) at", gmu->HfiGmuAddress);
    gmu->Log(gmu->LogContext, "hfi qhdr0 iova", g_hfi.Headers[0].Iova);
    gmu->Log(gmu->LogContext, "hfi qhdr1 iova", g_hfi.Headers[1].Iova);
}

// Step 1: clear and unmask the GMU-to-host interrupts (the layout is GmuHfiPrepare's job).
VOID GmuHfiStep1Unmask(GMU_CONTEXT *gmu)
{
    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, 0xFFFFFFFFu);
    GmuWrite(gmu, GMU_GMU2HOST_INTR_MASK, 0);
    gmu->Log(gmu->LogContext, "hfi step 1 unmasked, mask now", GmuRead(gmu, GMU_GMU2HOST_INTR_MASK));
}

// Step 2: HFI_CTRL_INIT and wait for the GMU to say the channel is up.
BOOLEAN GmuHfiStep2CtrlInit(GMU_CONTEXT *gmu)
{
    ULONG value = 0, wait;

    GmuWrite(gmu, GMU_HFI_CTRL_INIT, 1);
    for (wait = 0; wait < 100; wait++) {
        value = GmuRead(gmu, GMU_HFI_CTRL_STATUS);
        if ((value & 1u) != 0) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    gmu->Log(gmu->LogContext, "hfi step 2 ctrl status", value);
    return (value & 1u) != 0;
}

// Step 3: one message, the perf table, and the 200 ms watch on the read index.
BOOLEAN GmuHfiStep3Send(GMU_CONTEXT *gmu)
{
    gmu->Log(gmu->LogContext, "hfi step 3 send", 0);
    return HfiSendPerfTable(&g_hfi);
}

// v0.30: the rest of Linux's non-legacy start, one message per call so the caller can
// watch between them.  4 = bw table, 5 = core fw start, 6 = start.
BOOLEAN GmuHfiStepMessage(GMU_CONTEXT *gmu, ULONG step)
{
    HFI_MSG_CORE_FW_START coreStart;
    ULONG message[2];
    ULONG vote[4];

    gmu->Log(gmu->LogContext, "hfi step", step);
    switch (step) {
    case 4:
        return HfiSendBwTable(&g_hfi);
    case 5:
        RtlZeroMemory(&coreStart, sizeof(coreStart));
        return HfiSend(&g_hfi, HFI_H2F_MSG_CORE_FW_START, (ULONG *)&coreStart,
                       sizeof(coreStart) / sizeof(ULONG), NULL, 0);
    case 6:
        message[1] = 0;
        if (!HfiSend(&g_hfi, HFI_H2F_MSG_START, message, 1, NULL, 0)) {
            return FALSE;
        }
        gmu->Log(gmu->LogContext, "hfi sequence complete, version info",
                 GmuRead(gmu, GMU_HFI_VERSION_INFO));
        return TRUE;
    case 7:
        // Linux a6xx_hfi_set_freq (HFI_H2F_MSG_GX_BW_PERF_VOTE = 30): ack_type 1.
        // Index 6 = 587 MHz NOM (highest OPP for SM8250 A650).
        vote[1] = 1;
        vote[2] = ELISH_GPU_PERF_INDEX;
        gmu->Log(gmu->LogContext, "hfi gpu perf index", ELISH_GPU_PERF_INDEX);
        gmu->Log(gmu->LogContext, "  khz", g_gpuOpps[ELISH_GPU_PERF_INDEX].FreqKhz);
        vote[3] = (g_HfiDdrLevel != 0u) ? 4u : 0u;     // 0x0551: 5-level bw table (0=off..4=peak)
        gmu->Log(gmu->LogContext, "hfi bw index", vote[3]);
        if (HfiSend(&g_hfi, 30, vote, 4, NULL, 0)) {
            g_hfiGmuCopy.Log = GmuHfiNullLog;
            g_hfiGmuCopy.LogContext = NULL;
            g_hfiReady = TRUE;
            InterlockedExchange(&g_hfiCurrentPerf, (LONG)ELISH_GPU_PERF_INDEX);
            InterlockedExchange(&g_hfiCurrentBw, (LONG)vote[3]);
            return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

static volatile LONG g_dcvsFState = 0;
static volatile LONG g_dcvsFStateTransitions = 0;
static volatile LONG g_dcvsSuspended = 0;
static volatile LONG g_dcvsHfiFails = 0;
static volatile LONG g_dcvsPowerDirty = 0;
static volatile LONG64 g_dcvsLastSubmitTime = 0;
static volatile UCHAR *g_dcvsGpuMmio = NULL;
static volatile UCHAR *g_dcvsGpuccMmio = NULL;

VOID GmuDcvsSetGpuMmio(volatile UCHAR *GpuMmio, volatile UCHAR *GpuccMmio) {
    g_dcvsGpuMmio = GpuMmio;
    g_dcvsGpuccMmio = GpuccMmio;
}

static ULONGLONG GmuDcvsReadBusyCycles(VOID) {
    volatile UCHAR *gpu = g_dcvsGpuMmio;
    volatile UCHAR *gpucc = g_dcvsGpuccMmio;
    ULONG hi, lo, hi2, n;
    if (gpu == NULL || gpucc == NULL) return 0ULL;
    if ((READ_REGISTER_ULONG((volatile ULONG *)(gpucc + 0x100Cu)) & 0x80000000u) == 0u) return 0ULL;
    /* RBBM_PERFCTR_RBBM(0) at dword 0x041C/0x041D = PERF_RBBM_STATUS_MASKED (GPU busy cycles) */
    hi = READ_REGISTER_ULONG((volatile ULONG *)(gpu + 0x041Du * 4u));
    for (n = 0; n < 4u; n++) {
        lo = READ_REGISTER_ULONG((volatile ULONG *)(gpu + 0x041Cu * 4u));
        hi2 = READ_REGISTER_ULONG((volatile ULONG *)(gpu + 0x041Du * 4u));
        if (hi2 == hi) break;
        hi = hi2;
    }
    return ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
}

static ULONG GmuDcvsFreqKhzToOpp(ULONGLONG desiredKhz, ULONG maxPerf) {
    ULONG idx;
    if (maxPerf < ELISH_GPU_PERF_IDLE_INDEX) maxPerf = ELISH_GPU_PERF_IDLE_INDEX;
    if (maxPerf > ELISH_GPU_PERF_MAX_INDEX) maxPerf = ELISH_GPU_PERF_MAX_INDEX;
    for (idx = ELISH_GPU_PERF_IDLE_INDEX; idx <= maxPerf; idx++) {
        if ((ULONGLONG)g_gpuOpps[idx].FreqKhz >= desiredKhz) {
            return idx;
        }
    }
    return maxPerf;
}

static ULONG GmuDcvsOppToBw(ULONG perfIdx, ULONG bwMid, ULONG bwPeak) {
    if (bwPeak == 0u) return 0u;
    if (perfIdx >= ELISH_GPU_PERF_MAX_INDEX) return bwPeak;
    if (perfIdx >= 5u) return (bwPeak >= 3u) ? 3u : bwPeak;
    if (perfIdx >= 3u) return bwMid;
    if (perfIdx >= 2u) return 1u;
    return 0u;
}

// Phase 4: Runtime Kona GMU DCVS scaling (SM8250 OPP indices 1..6 = 305..587 MHz, BW 0..4)
BOOLEAN GmuHfiSetPerfLevel(ULONG PerfIndex, ULONG BwIndex)
{
    ULONG vote[4];
    ULONG maxBw = (g_HfiDdrLevel != 0u) ? 4u : 0u;

    if (!g_hfiReady || g_hfi.Gmu == NULL) {
        return FALSE;
    }
    if (PerfIndex < 1u || PerfIndex >= RTL_NUMBER_OF(g_gpuOpps)) {
        return FALSE;
    }
    if (BwIndex > maxBw) {
        BwIndex = maxBw;
    }
    if (!g_hfiLockInit) return FALSE;
    KeWaitForSingleObject(&g_hfiDcvsLock, Executive, KernelMode, FALSE, NULL);
    if (!g_hfiReady || !g_hfi.Gmu) {
        KeReleaseMutex(&g_hfiDcvsLock, FALSE);
        return FALSE;
    }
    if ((LONG)PerfIndex == InterlockedCompareExchange(&g_hfiCurrentPerf, 0, 0) &&
        (LONG)BwIndex == InterlockedCompareExchange(&g_hfiCurrentBw, 0, 0)) {
        KeReleaseMutex(&g_hfiDcvsLock, FALSE);
        return TRUE;
    }
    vote[0] = 0; vote[1] = 1; vote[2] = PerfIndex; vote[3] = BwIndex;
    if (!HfiSend(&g_hfi, 30, vote, 4, NULL, 0)) {
        InterlockedIncrement(&g_dcvsHfiFails);
        KeReleaseMutex(&g_hfiDcvsLock, FALSE);
        return FALSE;
    }
    InterlockedExchange(&g_hfiCurrentPerf, (LONG)PerfIndex);
    InterlockedExchange(&g_hfiCurrentBw, (LONG)BwIndex);
    KeReleaseMutex(&g_hfiDcvsLock, FALSE);
    return TRUE;
}

ULONG GmuHfiGetCurrentPerfIndex(VOID) { return (ULONG)InterlockedCompareExchange(&g_hfiCurrentPerf, 0, 0); }
ULONG GmuHfiGetCurrentFreqKhz(VOID) {
    ULONG i = GmuHfiGetCurrentPerfIndex();
    return i < RTL_NUMBER_OF(g_gpuOpps) ? g_gpuOpps[i].FreqKhz : 0;
}
VOID GmuDcvsNotifySubmit(VOID) {
    ULONG maxBw = (g_HfiDdrLevel != 0u) ? 4u : 0u;
    InterlockedExchange64(&g_dcvsLastSubmitTime, (LONG64)KeQueryInterruptTime());
    InterlockedIncrement(&g_dcvsSubmitSeq);
    if (g_dcvsInit && (GmuHfiGetCurrentPerfIndex() < ELISH_GPU_PERF_MAX_INDEX ||
        (maxBw != 0u && (ULONG)InterlockedCompareExchange(&g_hfiCurrentBw, 0, 0) < maxBw))) {
        KeSetEvent(&g_dcvsWakeEvent, 0, FALSE);
    }
}
VOID GmuDcvsNotifyFState(ULONG FState) {
    if (FState > 2u) FState = 2u;
    if (InterlockedExchange(&g_dcvsFState, (LONG)FState) != (LONG)FState)
        InterlockedIncrement(&g_dcvsFStateTransitions);
    InterlockedExchange(&g_dcvsPowerDirty, 1);
    if (g_dcvsInit) KeSetEvent(&g_dcvsWakeEvent, 0, FALSE);
}
VOID GmuDcvsSetFStateSync(ULONG FState) {
    ULONG maxBw = (g_HfiDdrLevel != 0u) ? 4u : 0u;
    ULONG bwMid = (g_HfiDdrLevel != 0u) ? 2u : 0u;
    ULONG maxPerf = DbyTsensGetMaxPerf(ELISH_GPU_PERF_MAX_INDEX);
    if (FState > 2u) FState = 2u;
    if (InterlockedExchange(&g_dcvsFState, (LONG)FState) != (LONG)FState)
        InterlockedIncrement(&g_dcvsFStateTransitions);
    if (!g_hfiReady) return;
    if (FState == 0u) {
        ULONG tgtPerf = (ELISH_GPU_PERF_MAX_INDEX < maxPerf) ? ELISH_GPU_PERF_MAX_INDEX : maxPerf;
        ULONG tgtBw = (tgtPerf >= ELISH_GPU_PERF_MAX_INDEX) ? maxBw : bwMid;
        (VOID)GmuHfiSetPerfLevel(tgtPerf, tgtBw);
    } else if (FState == 1u) {
        ULONG tgtPerf = (ELISH_GPU_PERF_MID_INDEX < maxPerf) ? ELISH_GPU_PERF_MID_INDEX : maxPerf;
        (VOID)GmuHfiSetPerfLevel(tgtPerf, bwMid);
    } else {
        (VOID)GmuHfiSetPerfLevel(ELISH_GPU_PERF_IDLE_INDEX, 0u);
    }
}
LONG GmuDcvsGetTempMc(VOID) { return DbyTsensGetPeakMc(); }
ULONG GmuDcvsGetCoolState(VOID) { return DbyTsensGetCoolState(); }
VOID GmuDcvsSetSuspended(BOOLEAN Suspended) {
    InterlockedExchange(&g_dcvsSuspended, Suspended ? 1 : 0);
    InterlockedExchange(&g_dcvsPowerDirty, 1);
    if (g_dcvsInit) KeSetEvent(&g_dcvsWakeEvent, 0, FALSE);
}
VOID GmuDcvsGetStats(ULONG *p, ULONG *f, ULONG *b, ULONG *id, ULONG *sq) {
    if (p) *p = GmuHfiGetCurrentPerfIndex(); if (f) *f = GmuHfiGetCurrentFreqKhz();
    if (b) *b = (ULONG)g_dcvsBoostCount; if (id) *id = (ULONG)g_dcvsIdleCount; if (sq) *sq = (ULONG)g_dcvsSubmitSeq;
}
VOID GmuDcvsGetPowerStats(ULONG *fs, ULONG *tr, ULONG *susp, ULONG *fails) {
    if (fs) *fs = (ULONG)g_dcvsFState; if (tr) *tr = (ULONG)g_dcvsFStateTransitions;
    if (susp) *susp = (ULONG)g_dcvsSuspended; if (fails) *fails = (ULONG)g_dcvsHfiFails;
}
/* 0x054A (G-H2): Mainline simple_ondemand DCVS matching Xiaomi 6S Pro (20 ms poll,
 * upthreshold=28%, downdifferential=10%, 12x20ms=240ms hysteresis, 1-OPP smooth step-down)
 * over SM8250's 7 OPP levels (305..587 MHz) + TSENS thermal ceiling enforcement. */
#define A650_DEVFREQ_POLL_MS          20ULL
#define A650_DFSO_UPTHRESHOLD         28ULL
#define A650_DFSO_DOWNDIFFERENTIAL    10ULL

/* 0x054D: Track autonomous GMU F-states (F0=active, F1=light idle, F2=deep idle/BW=0)
 * when WDDM PoFx runtime PM is off, mirroring 6S Pro autonomous GX idle state tracking. */
static VOID GmuDcvsUpdateAutoFState(ULONG perfIdx, ULONG bwIdx, BOOLEAN suspended) {
    LONG targetFs;
    if (suspended || (perfIdx <= ELISH_GPU_PERF_IDLE_INDEX && bwIdx == 0u)) {
        targetFs = 2;
    } else if (perfIdx <= ELISH_GPU_PERF_IDLE_INDEX) {
        targetFs = 1;
    } else {
        targetFs = 0;
    }
    if (InterlockedExchange(&g_dcvsFState, targetFs) != targetFs) {
        InterlockedIncrement(&g_dcvsFStateTransitions);
    }
}

static VOID GmuDcvsThreadProc(PVOID Ctx) {
    PVOID objs[2] = { &g_dcvsStopEvent, &g_dcvsWakeEvent };
    LONG lastSeq = g_dcvsSubmitSeq;
    ULONG bwPeak = (g_HfiDdrLevel != 0u) ? 4u : 0u;
    ULONG bwMid  = (g_HfiDdrLevel != 0u) ? 2u : 0u;
    ULONG backoffTicks = 0u;
    ULONG lowTicks = 0u;
    ULONGLONG lastBusy = 0ULL;
    LARGE_INTEGER freq, lastQpc;
    LARGE_INTEGER pollTimeout;
    pollTimeout.QuadPart = -200000LL; // 20 ms simple_ondemand polling interval
    (VOID)KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) freq.QuadPart = 19200000LL;
    lastQpc.QuadPart = 0;
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        ULONG curPerf = GmuHfiGetCurrentPerfIndex();
        ULONG curBw = (ULONG)InterlockedCompareExchange(&g_hfiCurrentBw, 0, 0);
        BOOLEAN atIdle = (g_dcvsSuspended != 0) ||
                         (curPerf <= ELISH_GPU_PERF_IDLE_INDEX && curBw == 0u);
        NTSTATUS st = KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE,
                                               atIdle ? NULL : &pollTimeout, NULL);
        if (st == STATUS_WAIT_0) break;
        if (backoffTicks > 0u) {
            backoffTicks--;
            if (st == STATUS_TIMEOUT) continue;
        }
        LONG dirty = InterlockedExchange(&g_dcvsPowerDirty, 0);
        LONG peakMc = 25000;
        ULONG coolState = 0u, maxPerf;
        DbyTsensPoll(&peakMc, &coolState);
        maxPerf = DbyTsensGetMaxPerf(ELISH_GPU_PERF_MAX_INDEX);
        curPerf = GmuHfiGetCurrentPerfIndex();
        curBw = (ULONG)InterlockedCompareExchange(&g_hfiCurrentBw, 0, 0);
        if (g_dcvsSuspended != 0) {
            lastQpc.QuadPart = 0;
            lowTicks = 0u;
            if ((curPerf > ELISH_GPU_PERF_IDLE_INDEX || curBw != 0u) &&
                GmuHfiSetPerfLevel(ELISH_GPU_PERF_IDLE_INDEX, 0)) {
                InterlockedIncrement(&g_dcvsIdleCount);
            }
            GmuDcvsUpdateAutoFState(ELISH_GPU_PERF_IDLE_INDEX, 0u, TRUE);
            continue;
        }
        /* Enforce SM8250 TSENS thermal ceiling immediately. */
        if (curPerf > maxPerf) {
            ULONG tbw = GmuDcvsOppToBw(maxPerf, bwMid, bwPeak);
            if (GmuHfiSetPerfLevel(maxPerf, tbw)) {
                curPerf = maxPerf;
                curBw = tbw;
                InterlockedIncrement(&g_dcvsIdleCount);
            }
        }
        LONG seq = g_dcvsSubmitSeq;
        if (seq != lastSeq) {
            ULONG burst = (ULONG)(seq - lastSeq);
            lastSeq = seq;
            lowTicks = 0u;
            if (curPerf <= ELISH_GPU_PERF_IDLE_INDEX) {
                ULONG tgtPerf = (burst >= 3u) ? ELISH_GPU_PERF_MAX_INDEX : ELISH_GPU_PERF_MID_INDEX;
                if (tgtPerf > maxPerf) tgtPerf = maxPerf;
                ULONG tgtBw = GmuDcvsOppToBw(tgtPerf, bwMid, bwPeak);
                if (GmuHfiSetPerfLevel(tgtPerf, tgtBw)) {
                    curPerf = tgtPerf;
                    curBw = tgtBw;
                    InterlockedIncrement(&g_dcvsBoostCount);
                    GmuDcvsUpdateAutoFState(curPerf, curBw, FALSE);
                } else {
                    backoffTicks = 4u;
                }
                lastQpc = KeQueryPerformanceCounter(NULL);
                lastBusy = GmuDcvsReadBusyCycles();
                continue;
            }
        }
        ULONGLONG nowInt = KeQueryInterruptTime();
        ULONGLONG lastSub = (ULONGLONG)InterlockedCompareExchange64(&g_dcvsLastSubmitTime, 0, 0);
        ULONGLONG idle100ns = (lastSub != 0 && nowInt >= lastSub) ? (nowInt - lastSub) : 0ULL;
        if (dirty != 0) {
            LONG fs = g_dcvsFState;
            ULONG target = curPerf;
            ULONG tbw = curBw;
            if (fs == 0) {
                target = maxPerf;
                tbw = GmuDcvsOppToBw(target, bwMid, bwPeak);
            } else if (fs == 1) {
                target = (ELISH_GPU_PERF_MID_INDEX <= maxPerf) ? ELISH_GPU_PERF_MID_INDEX : maxPerf;
                tbw = GmuDcvsOppToBw(target, bwMid, bwPeak);
            } else if (idle100ns >= 2400000ULL) {
                target = ELISH_GPU_PERF_IDLE_INDEX;
                tbw = 0u;
            }
            if ((target != curPerf || tbw != curBw) && GmuHfiSetPerfLevel(target, tbw)) {
                if (target == ELISH_GPU_PERF_MAX_INDEX) InterlockedIncrement(&g_dcvsBoostCount);
                else if (target == ELISH_GPU_PERF_IDLE_INDEX) InterlockedIncrement(&g_dcvsIdleCount);
            }
            continue;
        }
        if (st == STATUS_TIMEOUT) {
            LARGE_INTEGER nowQpc = KeQueryPerformanceCounter(NULL);
            ULONGLONG curBusy = GmuDcvsReadBusyCycles();
            if (g_dcvsGpuMmio != NULL && lastQpc.QuadPart > 0 && nowQpc.QuadPart > lastQpc.QuadPart && curBusy >= lastBusy) {
                ULONGLONG elapsedUs = ((ULONGLONG)(nowQpc.QuadPart - lastQpc.QuadPart) * 1000000ULL) / (ULONGLONG)freq.QuadPart;
                if (elapsedUs >= A650_DEVFREQ_POLL_MS * 1000ULL) {
                    ULONGLONG dBusy = curBusy - lastBusy;
                    ULONGLONG curKhz = (curPerf < RTL_NUMBER_OF(g_gpuOpps) && g_gpuOpps[curPerf].FreqKhz > 0u)
                                       ? (ULONGLONG)g_gpuOpps[curPerf].FreqKhz : 305000ULL;
                    ULONGLONG busyUs = (dBusy * 1000ULL) / curKhz;
                    ULONGLONG desiredKhz;
                    ULONG targetIdx;
                    lastQpc = nowQpc;
                    lastBusy = curBusy;
                    if (busyUs > elapsedUs) busyUs = elapsedUs;

                    if (busyUs * 100ULL > elapsedUs * A650_DFSO_UPTHRESHOLD) {
                        desiredKhz = (ULONGLONG)g_gpuOpps[maxPerf].FreqKhz;
                    } else if (busyUs * 100ULL > elapsedUs * (A650_DFSO_UPTHRESHOLD - A650_DFSO_DOWNDIFFERENTIAL)) {
                        desiredKhz = curKhz;
                    } else {
                        ULONGLONG b = (busyUs * curKhz) / elapsedUs;
                        desiredKhz = (b * 100ULL) / (A650_DFSO_UPTHRESHOLD - (A650_DFSO_DOWNDIFFERENTIAL / 2ULL));
                    }
                    targetIdx = GmuDcvsFreqKhzToOpp(desiredKhz, maxPerf);
                    if (targetIdx < curPerf) {
                        /* 12 x 20ms = 240ms sustained low-busy hysteresis + smooth 1-OPP step-down */
                        if (++lowTicks < 12u) {
                            targetIdx = curPerf;
                        } else {
                            lowTicks = 0u;
                            if (curPerf > ELISH_GPU_PERF_IDLE_INDEX && targetIdx < curPerf - 1u) {
                                targetIdx = curPerf - 1u;
                            }
                        }
                    } else {
                        lowTicks = 0u;
                    }
                    if (targetIdx != curPerf) {
                        ULONG tbw = GmuDcvsOppToBw(targetIdx, bwMid, bwPeak);
                        if (GmuHfiSetPerfLevel(targetIdx, tbw)) {
                            if (targetIdx > curPerf) InterlockedIncrement(&g_dcvsBoostCount);
                            else if (targetIdx == ELISH_GPU_PERF_IDLE_INDEX) InterlockedIncrement(&g_dcvsIdleCount);
                            curPerf = targetIdx;
                            curBw = tbw;
                            GmuDcvsUpdateAutoFState(curPerf, curBw, FALSE);
                        } else {
                            backoffTicks = 4u;
                        }
                    } else if (curPerf <= ELISH_GPU_PERF_IDLE_INDEX && curBw != 0u && idle100ns >= 2400000ULL) {
                        /* 0x054D: After 240 ms at idle OPP, drop DDR BW vote to 0 and enter F2 deep idle. */
                        if (GmuHfiSetPerfLevel(ELISH_GPU_PERF_IDLE_INDEX, 0u)) {
                            curBw = 0u;
                            InterlockedIncrement(&g_dcvsIdleCount);
                            GmuDcvsUpdateAutoFState(curPerf, 0u, FALSE);
                        } else {
                            backoffTicks = 4u;
                        }
                    } else {
                        GmuDcvsUpdateAutoFState(curPerf, curBw, FALSE);
                    }
                }
            } else {
                lastQpc = nowQpc;
                lastBusy = curBusy;
                if (idle100ns >= 15000000ULL && (curPerf > ELISH_GPU_PERF_IDLE_INDEX || curBw != 0u)) {
                    if (GmuHfiSetPerfLevel(ELISH_GPU_PERF_IDLE_INDEX, 0u)) {
                        InterlockedIncrement(&g_dcvsIdleCount);
                        GmuDcvsUpdateAutoFState(ELISH_GPU_PERF_IDLE_INDEX, 0u, FALSE);
                    }
                }
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
VOID GmuDcvsStart(VOID) {
    HANDLE h = NULL; OBJECT_ATTRIBUTES oa;
    if (!g_hfiReady || g_dcvsThread != NULL) return;
    DbyTsensInit();
    KeInitializeEvent(&g_dcvsStopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_dcvsWakeEvent, SynchronizationEvent, FALSE);
    g_dcvsInit = TRUE;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, GmuDcvsThreadProc, NULL))) {
        (VOID)ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&g_dcvsThread, NULL);
        ZwClose(h);
    } else g_dcvsInit = FALSE;
}
VOID GmuDcvsStop(VOID) {
    if (!g_dcvsInit) return;
    g_dcvsInit = FALSE; KeSetEvent(&g_dcvsStopEvent, IO_NO_INCREMENT, FALSE);
    if (g_dcvsThread != NULL) { KeWaitForSingleObject(g_dcvsThread, Executive, KernelMode, FALSE, NULL); ObDereferenceObject(g_dcvsThread); g_dcvsThread = NULL; }
    DbyTsensCleanup();
}

// v0.33: Linux a6xx_gmu_set_oob(GMU_OOB_GPU_SET), new style: request bit 30, ack bit 31.
// The GMU powers the GX rail and keeps it on until the request is cleared.
BOOLEAN GmuHfiOobGpuSet(GMU_CONTEXT *gmu)
{
    ULONG value = 0, wait;

    GmuWrite(gmu, GMU_HOST2GMU_INTR_SET, 1u << 30);
    for (wait = 0; wait < 1000; wait++) {           // Linux: 10 ms; here up to 100 ms
        value = GmuRead(gmu, GMU_GMU2HOST_INTR_INFO);
        if ((value & (1u << 31)) != 0) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    gmu->Log(gmu->LogContext, "oob gpu set waits", wait);
    gmu->Log(gmu->LogContext, "oob gpu set intr info", value);
    if ((value & (1u << 31)) == 0) {
        return FALSE;
    }
    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, 1u << 31);
    return TRUE;
}

BOOLEAN GmuHfiStart(GMU_CONTEXT *gmu, ULONG *version)
{
    HFI_STATE hfi;
    HFI_MSG_CORE_FW_START coreStart;
    ULONG message[2];
    ULONG value, wait;

    if (gmu == NULL || gmu->HfiVirtual == NULL) {
        return FALSE;
    }
    RtlZeroMemory(&hfi, sizeof(hfi));
    hfi.Gmu = gmu;
    HfiLayout(&hfi);
    gmu->Log(gmu->LogContext, "hfi queues laid out at", gmu->HfiGmuAddress);

    // Nothing is masked: we poll the status register, and a masked bit might not show
    // there.  CM3_FAULT in particular has to be visible, it is how the GMU says its
    // firmware died.
    GmuWrite(gmu, GMU_GMU2HOST_INTR_CLR, 0xFFFFFFFFu);
    GmuWrite(gmu, GMU_GMU2HOST_INTR_MASK, 0);

    GmuWrite(gmu, GMU_HFI_CTRL_INIT, 1);
    for (wait = 0; wait < 100; wait++) {
        value = GmuRead(gmu, GMU_HFI_CTRL_STATUS);
        if ((value & 1u) != 0) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    gmu->Log(gmu->LogContext, "hfi ctrl status", value);
    if ((value & 1u) == 0) {
        return FALSE;
    }

    // What the GMU is being shown, and what it says before we poke it.  If the table is
    // wrong the GMU has no way to find the rings, and nothing else we log would say so.
    gmu->Log(gmu->LogContext, "hfi table size", ((HFI_TABLE_HEADER *)gmu->HfiVirtual)->Size);
    gmu->Log(gmu->LogContext, "hfi qhdr0 iova", hfi.Headers[0].Iova);
    gmu->Log(gmu->LogContext, "hfi qhdr0 type", hfi.Headers[0].Type);
    gmu->Log(gmu->LogContext, "hfi qhdr1 iova", hfi.Headers[1].Iova);
    gmu->Log(gmu->LogContext, "hfi intr info before send",
             GmuRead(gmu, GMU_GMU2HOST_INTR_INFO));

    // Linux's order for the a650 family (a6xx_hfi_start, non-legacy): the two tables
    // first, then the two starts.  v0.14 sent FW_VERSION instead, which belongs to the
    // legacy path; the GMU never answered and the tablet froze.
    if (!HfiSendPerfTable(&hfi)) {
        return FALSE;
    }
    if (!HfiSendBwTable(&hfi)) {
        return FALSE;
    }
    RtlZeroMemory(&coreStart, sizeof(coreStart));
    if (!HfiSend(&hfi, HFI_H2F_MSG_CORE_FW_START, (ULONG *)&coreStart,
                 sizeof(coreStart) / sizeof(ULONG), NULL, 0)) {
        return FALSE;
    }
    message[1] = 0;
    if (!HfiSend(&hfi, HFI_H2F_MSG_START, message, 1, NULL, 0)) {
        return FALSE;
    }
    if (version != NULL) {
        *version = GmuRead(gmu, GMU_HFI_VERSION_INFO);
    }
    gmu->Log(gmu->LogContext, "hfi sequence complete", 0);
    return TRUE;
}
