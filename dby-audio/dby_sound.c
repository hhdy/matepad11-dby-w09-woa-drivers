/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Mi Pad 5 Pro (elish) ADSP Real-Time Audio Engine:
 * SMMU 0x1801 + TLMM WEST MI2S2 + AFE 0x1004 + ADM + ASM + WaveRT Cyclic Buffer Feeder
 */
#include "dby_hw.h"

#define ELISH_MIC_BRINGUP 1
#define ELISH_DEBUG_LOG   1

#define TLMM_WEST_PHYS      0x0F100000ULL
#define TLMM_SIZE           0x00100000u
#define SMMU_PHYS           0x15000000ULL
#define SMMU_SIZE           0x00100000u
#define AUDIO_STREAM_SID    0x1801u
#define AUDIO_STREAM_BITS   (1ULL << 32)

#define GPIO_CFG(pin)       ((pin) * 0x1000u)
#define GPIO_IO(pin)        ((pin) * 0x1000u + 4u)
#define CFG_8MA             (3u << 6)
#define CFG_12MA            (5u << 6)
#define CFG_OUTPUT          (1u << 9)

#define APR_SVC_AFE         4u
#define APR_SVC_ASM         7u
#define APR_SVC_ADM         8u
#define APR_BASIC_RSP       0x000110E8u

#define AFE_PORT_PRI_TDM_RX 0x9000u
#define AFE_PORT_TERT_MI2S  AFE_PORT_PRI_TDM_RX
#define AFE_CMD_START       0x000100E5u
#define AFE_CMD_STOP        0x000100E6u
#define AFE_CMD_SET_PARAM2  0x000100EFu
#define AFE_SVC_SET_PARAM   0x000100F3u
#define AFE_MOD_I2S         0x0001020Cu
#define AFE_MOD_TDM         0x0001028Au
#define AFE_PARAM_TDM_CFG   0x0001029Du
#define AFE_PARAM_SLOT_MAP  0x00010297u
#define AFE_MOD_CLOCK       0x0001028Fu
#define AFE_PARAM_CLOCK     0x00010290u
#define AFE_CLK_PRI_TDM_IBIT 0x0200u

#define ADM_CMD_OPEN_V5     0x00010326u
#define ADM_RSP_OPEN_V5     0x00010329u
#define ADM_CMD_CLOSE_V5    0x00010327u
#define ADM_CMD_ROUTE_V5    0x00010325u

#define ASM_CMD_MAP         0x00010D92u
#define ASM_RSP_MAP         0x00010D93u
#define ASM_CMD_UNMAP       0x00010D94u
#define ASM_CMD_OPEN_WR_V3  0x00010DB3u
#define ASM_CMD_FMT_V2      0x00010D98u
#define ASM_CMD_RUN_V2      0x00010DAAu
#define ASM_CMD_WRITE_V2    0x00010DABu
#define ASM_EVT_WR_DONE_V2  0x00010D99u
#define ASM_CMD_OPEN_RD_V3  0x00010DB4u
#define ASM_CMD_ENCDEC_CFG  0x00010C10u
#define ASM_PARAM_ENC_CFG   0x00010DA3u
#define ASM_CMD_READ_V2     0x00010DACu
#define ASM_EVT_RD_DONE_V2  0x00010D9Au
#define ASM_CMD_CLOSE       0x00010BCDu
#define AFE_PORT_TX_CDC_DMA3 0xB037u
#define AFE_PARAM_CDC_DMA   0x000102B8u

#define RATE                48000u
#define PERIODS             6u
#define PERIOD_FRAMES       480u /* 10 ms at 48 kHz */
#define PERIOD_BYTES        (PERIOD_FRAMES * 4u) /* 1920 bytes */
#define BUFFER_BYTES        (PERIODS * 8192u)    /* 24 KiB */
#define SESSION             1u
#define STREAM_PORT         ((SESSION << 8) | 1u)
#define SESSION_CAP         2u
#define STREAM_PORT_CAP     ((SESSION_CAP << 8) | 1u)
#define WRITE_TOKEN         0x80000000u
#define READ_TOKEN          0x40000000u

static volatile u8 *g_tlmm_west;
static u32 g_pin_cfg[4], g_pin_io[4];
static BOOLEAN g_pins_on;

static u8 *g_dma_va;
static u64 g_dma_dsp_addr;
static u32 g_map_handle, g_copp;
static BOOLEAN g_hw_open, g_afe_on, g_mapped, g_copp_open, g_stream_open;
static volatile LONG g_returned_mask, g_written_done;

/* Playback thread state */
static KMUTEX g_play_lock;
static BOOLEAN g_play_lock_init;
static PETHREAD g_play_thread;
static volatile LONG g_play_stop;
static u8 *g_cyclic_buf;
static u32 g_cyclic_size;
static volatile LONG64 g_play_pos;
static volatile LONG64 g_play_qpc;
static LONG64 g_qpc_freq;
static KSPIN_LOCK g_pos_lock;
static BOOLEAN g_pos_lock_init;
static PKEVENT g_play_notify_evs[4];
static PKEVENT g_cap_notify_evs[4];
static volatile LONG g_play_notify_count = 0;
static volatile LONG g_cap_notify_count = 0;
static volatile LONG g_vol_atten = 128; /* -16 dB default */
static volatile LONG g_vol_dirty = 0;

/* Capture state (WCD9380 + SWR2 + TX_CODEC_DMA_TX_3) */
static u8 *g_cap_dma_va;
static u64 g_cap_dma_dsp_addr;
static u32 g_cap_map_handle, g_cap_copp;
static u16 g_cap_port = AFE_PORT_TX_CDC_DMA3;
static BOOLEAN g_mic_ready, g_cap_afe_on, g_cap_mapped, g_cap_copp_open, g_cap_stream_open;
static volatile LONG g_cap_returned_mask;
static KMUTEX g_cap_lock;
static BOOLEAN g_cap_lock_init;
static PETHREAD g_cap_thread;
static volatile LONG g_cap_stop;
static u8 *g_cap_cyclic_buf;
static u32 g_cap_cyclic_size;
static volatile LONG64 g_cap_pos;
static volatile u32 g_rd_evt_op, g_rd_evt_w0, g_rd_evt_w1;

static BOOLEAN smmu_setup_audio_bypass(void)
{
    volatile u8 *smmu = (volatile u8 *)elish_map_io(SMMU_PHYS, SMMU_SIZE, FALSE);
    if (!smmu) return FALSE;
    u32 idr0 = elish_rd32(smmu, 0x020), idr1 = elish_rd32(smmu, 0x024);
    u32 matches = idr0 & 0xffu, num_cb = idr1 & 0xffu;
    u32 page_sz = (idr1 >> 31) ? 0x10000u : 0x1000u;
    u32 num_pages = 2u << ((idr1 >> 28) & 7u);
    BOOLEAN used_cb[128] = { FALSE };
    u32 free_idx = 0xFFFFFFFFu;
    BOOLEAN covered = FALSE;
    for (u32 n = 0; n < matches && n < 128u; n++) {
        u32 smr = elish_rd32(smmu, 0x800 + 4 * n), s2cr = elish_rd32(smmu, 0xc00 + 4 * n);
        if (smr & ELISH_BIT(31)) {
            if ((s2cr & 0xffu) < 128u) used_cb[s2cr & 0xffu] = TRUE;
            u32 id = smr & 0x7fffu, mask = (smr >> 16) & 0x7fffu;
            if (((id ^ AUDIO_STREAM_SID) & ~mask) == 0) covered = TRUE;
        } else if (n >= 12u && free_idx == 0xFFFFFFFFu) {
            free_idx = n;
        }
    }
    BOOLEAN ok = covered;
    if (!covered && free_idx != 0xFFFFFFFFu) {
        u32 free_cb = 0xFFFFFFFFu;
        for (u32 cb = 12u; cb < num_cb && cb < 128u; cb++) {
            u32 cb_off = (num_pages + cb) * page_sz;
            if (cb_off + 0x1000u > SMMU_SIZE) break;
            if (!used_cb[cb] && (elish_rd32(smmu, cb_off) & 1u) == 0) { free_cb = cb; break; }
        }
        if (free_cb != 0xFFFFFFFFu) {
            u32 cb_off = (num_pages + free_cb) * page_sz;
            elish_wr32(smmu, page_sz + 0x800u + 4u * free_cb, 1u);
            elish_wr32(smmu, page_sz + 4u * free_cb, 0x0001F300u);
            elish_wr32(smmu, cb_off, 0x00C00060u);
            elish_wr32(smmu, 0xc00u + 4u * free_idx, free_cb);
            elish_wr32(smmu, 0x800u + 4u * free_idx, 0x80000000u | AUDIO_STREAM_SID);
            elish_wr32(smmu, 0x060u, 0u);
            elish_wr32(smmu, 0x070u, 0u);
            for (u32 w = 0; w < 1000u && (elish_rd32(smmu, 0x074u) & 1u); w++) elish_spin_us(1);
            u32 rb_smr = elish_rd32(smmu, 0x800u + 4u * free_idx);
            u32 rb_s2  = elish_rd32(smmu, 0xc00u + 4u * free_idx);
            elish_log("sound: SMMU SID 0x1801 idx=%u cb=%u SMR=0x%x S2CR=0x%x\n", free_idx, free_cb, rb_smr, rb_s2);
            ok = (rb_smr == (0x80000000u | AUDIO_STREAM_SID)) && ((rb_s2 & 0x300ffu) == free_cb);
        }
    }
    elish_unmap_io((void *)smmu, SMMU_SIZE);
    return ok;
}

static BOOLEAN apr_cmd(const char *what, u8 svc, u16 port, u32 op, const void *pay, u32 len, u32 wanted, ELISH_APR_ANSWER *out)
{
    ELISH_APR_ANSWER local;
    if (!out) out = &local;
    if (!elish_adsp_apr(svc, port, 0, op, pay, len, 1000, out)) {
        elish_log("sound: %s (op 0x%x) TIMEOUT\n", what, op);
        return FALSE;
    }
    if (out->opcode == APR_BASIC_RSP && out->words[0] == op) {
        if (out->words[1] != 0) elish_log("sound: %s REFUSED err=%u\n", what, out->words[1]);
        return out->words[1] == 0 && wanted == 0;
    }
    return wanted != 0 && out->opcode == wanted;
}

static BOOLEAN asm_events(u8 svc, u16 port, u32 op, u32 tok, const u32 *pay, u32 len)
{
    UNREFERENCED_PARAMETER(port);
    UNREFERENCED_PARAMETER(pay);
    UNREFERENCED_PARAMETER(len);
    if (svc != APR_SVC_ASM) return FALSE;
    if ((op == ASM_EVT_WR_DONE_V2 || op == APR_BASIC_RSP) && (tok & WRITE_TOKEN)) {
        InterlockedIncrement(&g_written_done);
        InterlockedOr(&g_returned_mask, (LONG)(1u << (tok & 31u)));
        return TRUE;
    }
    if ((op == ASM_EVT_RD_DONE_V2 || op == APR_BASIC_RSP) && (tok & READ_TOKEN)) {
        g_rd_evt_op = op;
        g_rd_evt_w0 = pay ? pay[0] : 0;
        g_rd_evt_w1 = pay ? pay[1] : 0;
        InterlockedOr(&g_cap_returned_mask, (LONG)(1u << (tok & 31u)));
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN pins_enable(void)
{
    static const struct { u32 pin, cfg, io; } pins[4] = {
        { 138, (1u << 2) | CFG_12MA, 0 }, /* mi2s0_sck (pri_tdm_clk) */
        { 141, (1u << 2) | CFG_12MA, 0 }, /* mi2s0_ws  (pri_tdm_sync) */
        { 139, (1u << 2) | CFG_12MA, 0 }, /* mi2s0_data0 (pri_tdm_din) */
        { 140, (1u << 2) | CFG_8MA,  0 }, /* mi2s0_data1 (pri_tdm_dout) */
    };
    if (!g_tlmm_west) {
        g_tlmm_west = (volatile u8 *)elish_map_io(TLMM_WEST_PHYS, TLMM_SIZE, FALSE);
        if (!g_tlmm_west) return FALSE;
    }
    for (u32 i = 0; i < 4; i++) {
        g_pin_cfg[i] = elish_rd32(g_tlmm_west, GPIO_CFG(pins[i].pin));
        g_pin_io[i]  = elish_rd32(g_tlmm_west, GPIO_IO(pins[i].pin));
        elish_wr32(g_tlmm_west, GPIO_IO(pins[i].pin), pins[i].io);
        elish_wr32(g_tlmm_west, GPIO_CFG(pins[i].pin), pins[i].cfg);
    }
    g_pins_on = TRUE;
    return TRUE;
}

static void pins_disable(void)
{
    static const u32 pins[4] = { 138, 141, 139, 140 };
    if (g_pins_on && g_tlmm_west) {
        for (u32 i = 0; i < 4; i++) {
            elish_wr32(g_tlmm_west, GPIO_CFG(pins[i]), g_pin_cfg[i]);
            elish_wr32(g_tlmm_west, GPIO_IO(pins[i]), g_pin_io[i] & 2u);
        }
        g_pins_on = FALSE;
    }
    if (g_tlmm_west) { elish_unmap_io((void *)g_tlmm_west, TLMM_SIZE); g_tlmm_west = NULL; }
}

static BOOLEAN afe_start(void)
{
    #pragma pack(push, 1)
    struct { u32 mod, param; u16 sz, rsv; } hdr;
    /* afe_param_id_tdm_cfg (36 B): 4-slot 32-bit inverted 1-slot sync internal-master PRIMARY TDM RX 0
     * sync_mode=2, sync_src=1, data_out=0, inv_sync=1, delay=0 (aligns 1:1 with TFA9874 0x21=0xC1F3 TDMDEL=1). */
    struct {
        u32 ver, num_ch, rate, bw;
        u16 fmt, sync_mode, sync_src, nslots, data_out, inv_sync, delay, slot_width;
        u32 slot_mask;
    } tdm = { 1, 4, RATE, 16, 0, 2, 1, 4, 0, 1, 0, 32, 0x0Fu };
    struct {
        u32 ver; u16 num_ch, bw, align, rsv; u16 map[8];
    } smap = { 1, 4, 16, 0, 0, { 0, 4, 8, 12, 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu } };
    struct { u32 ver, id, hz; u16 attr, root; u32 en; } clk = { 1, AFE_CLK_PRI_TDM_IBIT, RATE * 32u * 4u, 1, 0, 1 };
    #pragma pack(pop)
    u8 pkt[80];

    RtlZeroMemory(pkt, sizeof(pkt));
    *(u16 *)pkt = AFE_PORT_PRI_TDM_RX;
    *(u16 *)(pkt + 2) = (u16)(sizeof(hdr) + sizeof(tdm));
    hdr.mod = AFE_MOD_I2S; hdr.param = AFE_PARAM_TDM_CFG; hdr.sz = sizeof(tdm); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &tdm, sizeof(tdm));
    BOOLEAN tdm_ok = FALSE;
    for (u32 r = 0; r < 3; r++) {
        if (apr_cmd("AFE PRI_TDM cfg", APR_SVC_AFE, 0, AFE_CMD_SET_PARAM2, pkt, 16 + sizeof(hdr) + sizeof(tdm), 0, NULL)) {
            tdm_ok = TRUE;
            break;
        }
        elish_sleep_ms(300);
    }
    if (!tdm_ok) return FALSE;

    RtlZeroMemory(pkt, sizeof(pkt));
    *(u16 *)pkt = AFE_PORT_PRI_TDM_RX;
    *(u16 *)(pkt + 2) = (u16)(sizeof(hdr) + sizeof(smap));
    hdr.mod = AFE_MOD_TDM; hdr.param = AFE_PARAM_SLOT_MAP; hdr.sz = sizeof(smap); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &smap, sizeof(smap));
    if (!apr_cmd("AFE PRI_TDM smap(TDM)", APR_SVC_AFE, 0, AFE_CMD_SET_PARAM2, pkt, 16 + sizeof(hdr) + sizeof(smap), 0, NULL)) {
        hdr.mod = AFE_MOD_I2S;
        RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
        (void)apr_cmd("AFE PRI_TDM smap(I2S)", APR_SVC_AFE, 0, AFE_CMD_SET_PARAM2, pkt, 16 + sizeof(hdr) + sizeof(smap), 0, NULL);
    }

    RtlZeroMemory(pkt, sizeof(pkt));
    *(u32 *)pkt = (u32)(sizeof(hdr) + sizeof(clk));
    hdr.mod = AFE_MOD_CLOCK; hdr.param = AFE_PARAM_CLOCK; hdr.sz = sizeof(clk); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &clk, sizeof(clk));
    if (!apr_cmd("AFE PRI_TDM CLK on", APR_SVC_AFE, 0, AFE_SVC_SET_PARAM, pkt, 16 + sizeof(hdr) + sizeof(clk), 0, NULL))
        return FALSE;

    u16 st[2] = { AFE_PORT_PRI_TDM_RX, 0 };
    if (!apr_cmd("AFE PRI_TDM START", APR_SVC_AFE, 0, AFE_CMD_START, st, sizeof(st), 0, NULL))
        return FALSE;
    g_afe_on = TRUE;
    return TRUE;
}

static BOOLEAN stream_open_hw(void)
{
    PHYSICAL_ADDRESS low, high, bound = { 0 };
    /* Allocate strictly below 0xFE000000 inside RAM Partition [0xD0000000, 0xFDFFFFFF]
     * so (pa + 0xC000) never touches/wraps 0x1_0000_0000 (which caused ASM MAP err=1 on 0xFFFF4000!). */
    low.QuadPart  = 0xD0000000LL;
    high.QuadPart = 0xFDFFFFFFLL;
    g_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(BUFFER_BYTES, low, high, bound, MmNonCached);
    if (!g_dma_va) {
        low.QuadPart  = 0xC0000000LL;
        high.QuadPart = 0xCE000000LL;
        g_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(BUFFER_BYTES, low, high, bound, MmNonCached);
    }
    if (!g_dma_va) {
        low.QuadPart  = 0;
        high.QuadPart = 0xFEFFFFFFLL;
        g_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(BUFFER_BYTES, low, high, bound, MmNonCached);
    }
    if (!g_dma_va) return FALSE;
    RtlZeroMemory(g_dma_va, BUFFER_BYTES);
    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(g_dma_va);
    g_dma_dsp_addr = (u64)pa.QuadPart | AUDIO_STREAM_BITS;
    elish_log("sound: pb alloc pa=0x%llx dsp_addr=0x%llx\n", (u64)pa.QuadPart, g_dma_dsp_addr);

    #pragma pack(push, 1)
    struct { u16 pool, regions; u32 prop; u32 lo, hi, sz; } map = {
        3, 1, 0, (u32)g_dma_dsp_addr, (u32)(g_dma_dsp_addr >> 32), BUFFER_BYTES
    };
    struct { u16 flags, mode, ep1, ep2; u32 topo; u16 ch, bits; u32 rate; u8 chmap[8]; } open = {
        0, 1, AFE_PORT_PRI_TDM_RX, 0xffff, 0x00010312u, 4, 16, RATE, { 1, 2, 3, 4, 0, 0, 0, 0 }
    };
    struct { u32 mat, sess; u16 sid, copps; u16 copp[2]; } route = { 0, 1, SESSION, 1, { 0, 0 } };
    struct { u32 flags; u16 sink, bits; u32 topo, fmt; } wr = { 0, 0, 16, 0x00010c68u, 0x00010da5u };
    struct { u32 sz; u16 ch, bits; u32 rate; u16 is_sig, rsv; u8 chmap[8]; } fmt = {
        20, 4, 16, RATE, 1, 0, { 1, 2, 3, 4, 0, 0, 0, 0 }
    };
    #pragma pack(pop)
    u32 run[3] = { 0, 0, 0 };
    ELISH_APR_ANSWER ans;

    BOOLEAN map_ok = FALSE;
    for (u32 r = 0; r < 10; r++) {
        if (apr_cmd("ASM MAP", APR_SVC_ASM, 0, ASM_CMD_MAP, &map, sizeof(map), ASM_RSP_MAP, &ans)) {
            map_ok = TRUE;
            break;
        }
        elish_sleep_ms(250);
    }
    if (!map_ok) {
        /* Fallback: try raw physical address without AUDIO_STREAM_BITS in case ADSP rejects SID bit */
        g_dma_dsp_addr = (u64)pa.QuadPart;
        map.lo = (u32)g_dma_dsp_addr;
        map.hi = (u32)(g_dma_dsp_addr >> 32);
        elish_log("sound: retrying ASM MAP with raw pa=0x%llx\n", g_dma_dsp_addr);
        if (apr_cmd("ASM MAP RAW", APR_SVC_ASM, 0, ASM_CMD_MAP, &map, sizeof(map), ASM_RSP_MAP, &ans)) {
            map_ok = TRUE;
        }
    }
    if (!map_ok) return FALSE;
    g_mapped = TRUE; g_map_handle = ans.words[0];
#if ELISH_DEBUG_LOG
    elish_log("sound: pb map=0x%x addr=0x%llx\n", g_map_handle, g_dma_dsp_addr);
#endif

    if (!apr_cmd("ADM OPEN", APR_SVC_ADM, AFE_PORT_TERT_MI2S, ADM_CMD_OPEN_V5, &open, sizeof(open), ADM_RSP_OPEN_V5, &ans) ||
        ans.words[0] != 0) return FALSE;
    g_copp_open = TRUE; g_copp = ans.words[1] & 0xffffu;
    route.copp[0] = (u16)g_copp;

    if (!apr_cmd("ASM OPEN", APR_SVC_ASM, STREAM_PORT, ASM_CMD_OPEN_WR_V3, &wr, sizeof(wr), 0, NULL)) return FALSE;
    g_stream_open = TRUE;

    return apr_cmd("ADM ROUTE", APR_SVC_ADM, 0, ADM_CMD_ROUTE_V5, &route, sizeof(route), 0, NULL) &&
           apr_cmd("ASM FMT", APR_SVC_ASM, STREAM_PORT, ASM_CMD_FMT_V2, &fmt, sizeof(fmt), 0, NULL) &&
           apr_cmd("ASM RUN", APR_SVC_ASM, STREAM_PORT, ASM_CMD_RUN_V2, run, sizeof(run), 0, NULL);
}


/* ---------------- Stage 1 WCD9380 + SoundWire Probe (opt-in: \SystemRoot\Temp\elish_mic_probe.flag) ---------------- */
#define AFE_CMD_HW_VOTE         0x000100F4u
#define AFE_CMD_HW_DEVOTE       0x000100F6u
#define AFE_HW_MACRO_BLOCK      0x3u
#define AFE_HW_DCODEC_BLOCK     0x4u
#define AFE_CLK_VA_CORE_MCLK    0x30Bu
#define AFE_CLK_TX_CORE_MCLK    0x30Cu
#define AFE_CLK_TX_CORE_NPL     0x30Du
#define AFE_CLK_RX_CORE_MCLK    0x30Eu
#define AFE_CLK_RX_CORE_NPL     0x30Fu
#define AFE_CLK_VA_CORE_2X_MCLK 0x310u
#define TLMM_SOUTH_PHYS         0x0F500000ULL
#define WCD_RST_PIN             32u
#define RXMACRO_PHYS            0x03200000ULL
#define SWR1_PHYS               0x03210000ULL
#define TXMACRO_PHYS            0x03220000ULL
#define SWR2_PHYS               0x03230000ULL
#define VAMACRO_PHYS            0x03370000ULL
#define LPASS_TLMM_PHYS         0x033C0000ULL
#define MACRO_SIZE              0x1000u
#define SWR_SIZE                0x2000u
#define LPASS_TLMM_SIZE         0x10000u

static u32 g_mic_h_macro, g_mic_h_dcodec;

static BOOLEAN mic_flag_exists(void)
{
    UNICODE_STRING u; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&u, L"\\SystemRoot\\Temp\\elish_mic_probe.flag");
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT))) {
        ZwClose(h);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN afe_set_lpass_clk(u32 clk_id, u32 hz, u32 en)
{
    #pragma pack(push, 1)
    struct { u32 mod, param; u16 sz, rsv; } hdr;
    struct { u32 ver, id, hz; u16 attr, root; u32 en; } clk = { 1, clk_id, hz, 1, 0, en };
    #pragma pack(pop)
    u8 pkt[64];
    RtlZeroMemory(pkt, sizeof(pkt));
    *(u32 *)pkt = (u32)(sizeof(hdr) + sizeof(clk));
    hdr.mod = AFE_MOD_CLOCK; hdr.param = AFE_PARAM_CLOCK; hdr.sz = sizeof(clk); hdr.rsv = 0;
    RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
    RtlCopyMemory(pkt + 16 + sizeof(hdr), &clk, sizeof(clk));
    return elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_SVC_SET_PARAM, pkt, 16 + sizeof(hdr) + sizeof(clk), 1000, NULL);
}

static s32 read_cap_peak(void)
{
    u32 rd2[5] = { (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), g_cap_map_handle, 3840u, 0u };
    ELISH_APR_ANSWER a2;
    if (!elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | 0u, ASM_CMD_READ_V2, rd2, sizeof(rd2), 250, &a2) ||
        a2.opcode != ASM_EVT_RD_DONE_V2) return -1;
    const s16 *sp = (const s16 *)g_cap_dma_va;
    s32 pk = 0;
    for (u32 i = 0; i < 3840u / 2u; i++) {
        s32 v = sp[i] < 0 ? -sp[i] : sp[i];
        if (v > pk) pk = v;
    }
    return pk;
}

static BOOLEAN swr_wait_wr_space(volatile u8 *swr, u32 max_used)
{
    for (u32 w = 0; w < 200u; w++) {
        u32 cnt = (elish_rd32(swr, 0x30Cu) >> 8) & 0x1Fu;
        if (cnt <= max_used) return TRUE;
        elish_spin_us(50);
    }
    return FALSE;
}

static u32 swr_rd_reg(volatile u8 *swr, u16 reg, u8 cid)
{
    /* Flush any stale read FIFO entries */
    for (u32 f = 0; f < 16u; f++) {
        u32 st = elish_rd32(swr, 0x30Cu);
        if (((st >> 22) & 0x1Fu) == 0u) break;
        (void)elish_rd32(swr, 0x318u);
    }
    (void)swr_wait_wr_space(swr, 12u);
    elish_wr32(swr, 0x304u, ((u32)reg & 0xFFFFu) | ((u32)cid << 16) | (1u << 20));
    for (u32 t = 0; t < 200u; t++) {
        u32 st = elish_rd32(swr, 0x30Cu);
        if (((st >> 22) & 0x1Fu) > 0u) {
            u32 v = elish_rd32(swr, 0x318u);
            if (((v >> 8) & 0xFu) == cid) return v & 0xFFu;
        }
        elish_spin_us(50);
    }
    return 0xFFu;
}

static void elish_mic_stage1_probe(void)
{
    elish_log("mic-probe: starting Stage 1 (LPASS clk + WCD9380 rst + SoundWire enum)\n");

    #pragma pack(push, 1)
    struct { u32 block_id; char name[8]; } vote = { 0, "elish" };
    struct { u32 block_id; u32 handle; } devote = { 0, 0 };
    #pragma pack(pop)
    ELISH_APR_ANSWER ans;
    u32 h_macro = 0, h_dcodec = 0;

    vote.block_id = AFE_HW_MACRO_BLOCK;
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        h_macro = ans.words[0];
        g_mic_h_macro = h_macro;
        elish_log("mic-probe: MACRO vote rsp op=0x%x handle=0x%x\n", ans.opcode, h_macro);
    } else {
        elish_log("mic-probe: MACRO vote TIMEOUT\n");
    }

    vote.block_id = 2u; /* AFE_HW_AVTIMER_BLOCK */
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        elish_log("mic-probe: AVTIMER vote rsp op=0x%x handle=0x%x\n", ans.opcode, ans.words[0]);
    }
    vote.block_id = AFE_HW_DCODEC_BLOCK;
    if (elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_VOTE, &vote, sizeof(vote), 1000, &ans)) {
        h_dcodec = ans.words[0];
        g_mic_h_dcodec = h_dcodec;
        elish_log("mic-probe: DCODEC vote rsp op=0x%x handle=0x%x\n", ans.opcode, h_dcodec);
    } else {
        elish_log("mic-probe: DCODEC vote TIMEOUT\n");
    }

    /* Configure LPASS LPI TLMM pins 0..2 (TX SWR) and 3..5 (RX SWR) to func 1 */
    volatile u8 *lpi = (volatile u8 *)elish_map_io(LPASS_TLMM_PHYS, LPASS_TLMM_SIZE, FALSE);
    if (lpi) {
        static const u32 lpi_cfg[6] = { 0x04u, 0x06u, 0x06u, 0x04u, 0x06u, 0x06u };
        u32 before0 = elish_rd32(lpi, 0x0000u), before3 = elish_rd32(lpi, 0x3000u);
        for (u32 p = 0; p < 6; p++) {
            elish_wr32(lpi, p * 0x1000u, lpi_cfg[p]);
        }
        elish_dsb();
        elish_log("mic-probe: lpi_tlmm p0=0x%x->0x%x p3=0x%x->0x%x\n",
                  before0, elish_rd32(lpi, 0x0000u), before3, elish_rd32(lpi, 0x3000u));
        elish_unmap_io((void *)lpi, LPASS_TLMM_SIZE);
    }

    elish_log("mic-probe: clk tx_mclk=%u tx_npl=%u rx_mclk=%u rx_npl=%u va_mclk=%u va_2x=%u dcdc=%u im0=%u im1=%u\n",
        afe_set_lpass_clk(AFE_CLK_TX_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_TX_CORE_NPL,  19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_RX_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_RX_CORE_NPL,  19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_VA_CORE_MCLK, 19200000u, 1),
        afe_set_lpass_clk(AFE_CLK_VA_CORE_2X_MCLK, 19200000u, 1),
        afe_set_lpass_clk(0x306u, 19200000u, 1),
        afe_set_lpass_clk(0x307u, 19200000u, 1),
        afe_set_lpass_clk(0x308u, 19200000u, 1));
    volatile u8 *aon = (volatile u8 *)elish_map_io(0x033A0000ULL, 0x1000u, FALSE);
    if (aon) {
        elish_log("mic-probe: aoncc_gfm=0x%x\n", elish_rd32(aon, 0x0000u));
        elish_unmap_io((void *)aon, 0x1000u);
    }
    volatile u8 *vam = (volatile u8 *)elish_map_io(VAMACRO_PHYS, MACRO_SIZE, FALSE);
    if (vam) {
        /* SM8250 Bolero v2.1: qcom,fs-gen-sequence = <0x3000 1 0x3004 1 0x3080 2> + VA_TOP_CSR_SWR_CTRL (0x30DC)=0x0A */
        elish_wr32(vam, 0x0000u, elish_rd32(vam, 0x0000u) | 1u);
        elish_wr32(vam, 0x0004u, elish_rd32(vam, 0x0004u) | 1u);
        elish_wr32(vam, 0x0080u, elish_rd32(vam, 0x0080u) | 2u); /* VA_TOP_CSR_TOP_CFG0: FS_GEN enable! */
        elish_wr32(vam, 0x00DCu, (elish_rd32(vam, 0x00DCu) & ~0x0Fu) | 0x0Au); /* VA_TOP_CSR_SWR_CTRL = 0x0A */
        elish_wr32(vam, 0x0400u, 0x24u); /* VA TX0_PATH_CTL */
        elish_wr32(vam, 0x0480u, 0x24u); /* VA TX1_PATH_CTL */
        elish_log("mic-probe: vamacro mclk=0x%x fsgen=0x%x top=0x%x swrctl=0x%x p0=0x%x\n",
                  elish_rd32(vam, 0x0000u), elish_rd32(vam, 0x0004u),
                  elish_rd32(vam, 0x0080u), elish_rd32(vam, 0x00DCu),
                  elish_rd32(vam, 0x0400u));
        elish_unmap_io((void *)vam, MACRO_SIZE);
    }

    volatile u8 *tlmm_s = (volatile u8 *)elish_map_io(TLMM_SOUTH_PHYS, TLMM_SIZE, FALSE);
    if (tlmm_s) {
        elish_wr32(tlmm_s, GPIO_IO(WCD_RST_PIN), 0u);
        elish_wr32(tlmm_s, GPIO_CFG(WCD_RST_PIN), CFG_OUTPUT);
        elish_sleep_ms(20);
        elish_wr32(tlmm_s, GPIO_IO(WCD_RST_PIN), 2u);
        elish_sleep_ms(20);
        elish_unmap_io((void *)tlmm_s, TLMM_SIZE);
        elish_log("mic-probe: WCD9380 GPIO 32 reset pulsed\n");
    }

    /* Enable MCLK + SWR clock/reset inside rxmacro (0x03200000) and txmacro (0x03220000) */
    volatile u8 *rxm = (volatile u8 *)elish_map_io(RXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (rxm) {
        elish_wr32(rxm, 0x0100u, elish_rd32(rxm, 0x0100u) | 1u);
        elish_wr32(rxm, 0x0104u, elish_rd32(rxm, 0x0104u) | 1u);
        elish_wr32(rxm, 0x0108u, 2u);
        elish_sleep_ms(1);
        elish_wr32(rxm, 0x0108u, 1u);
        elish_log("mic-probe: rxmacro mclk=0x%x swr=0x%x\n", elish_rd32(rxm, 0x0100u), elish_rd32(rxm, 0x0108u));
        elish_unmap_io((void *)rxm, MACRO_SIZE);
    }
    volatile u8 *txm = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (txm) {
        elish_wr32(txm, 0x0000u, elish_rd32(txm, 0x0000u) | 1u);
        elish_wr32(txm, 0x0004u, elish_rd32(txm, 0x0004u) | 1u);
        elish_wr32(txm, 0x0008u, 2u);
        elish_sleep_ms(1);
        elish_wr32(txm, 0x0008u, 1u);
        elish_log("mic-probe: txmacro mclk=0x%x fs=0x%x swr=0x%x\n", elish_rd32(txm, 0x0000u), elish_rd32(txm, 0x0004u), elish_rd32(txm, 0x0008u));
        elish_unmap_io((void *)txm, MACRO_SIZE);
    }

    /* Only swr2(TX) at 0x03230000 is needed for microphones; skip swr1(RX) and do NOT unmask 0x204/IRQ_PULSE! */
    {
        volatile u8 *swr = (volatile u8 *)elish_map_io(SWR2_PHYS, SWR_SIZE, FALSE);
        if (!swr) {
            elish_log("mic-probe: swr2(TX) map failed\n");
        } else {
            u32 ver = elish_rd32(swr, 0x00u);
            u32 par = elish_rd32(swr, 0x100u);
            elish_wr32(swr, 0x04u, elish_rd32(swr, 0x04u) | 1u);
            elish_wr32(swr, 0x314u, 0x80000007u);
            elish_wr32(swr, 0x101Cu, (5u << 16) | (1u << 3) | 7u);
            elish_wr32(swr, 0x1048u, (elish_rd32(swr, 0x1048u) & ~(0x1Fu << 17)) | (0x1Fu << 17));
            elish_wr32(swr, 0x500u, 1u);
            elish_wr32(swr, 0x1044u, 2u); /* SWRM_MCP_BUS_CLK_START */
            elish_sleep_ms(60);
            u32 csts = elish_rd32(swr, 0x14u);
            u32 msts = elish_rd32(swr, 0x104Cu);
            u32 slv  = elish_rd32(swr, 0x1090u);
            elish_log("mic-probe: swr2(TX) ver=0x%x params=0x%x csts=0x%x msts=0x%x slv_sts=0x%x\n",
                      ver, par, csts, msts, slv);
            for (u32 m = 0; m < 4; m++) {
                u32 id1 = elish_rd32(swr, 0x530u + 8u * m);
                u32 id2 = elish_rd32(swr, 0x534u + 8u * m);
                if (id1 || id2) elish_log("mic-probe: swr2(TX) dev[%u] id1=0x%08x id2=0x%08x\n", m, id1, id2);
            }
            if ((slv & 0xCu) != 0) {
                /* swr2(TX) dev_num = 1 enumerated: configure WCD938x + SoundWire TX Master Ports 2 & 3 */
                u8 wcid = 1;
                #define SWR_WR(r, v) do { \
                    (void)swr_wait_wr_space(swr, 12u); \
                    elish_wr32(swr, 0x300u, ((u32)(r) & 0xFFFFu) | ((u32)wcid << 16) | (1u << 20) | (((u32)(v) & 0xFFu) << 24)); \
                    wcid = (wcid < 14u) ? (u8)(wcid + 1u) : 1u; \
                    elish_spin_us(120); \
                } while (0)
                u32 r_ch1 = swr_rd_reg(swr, 0x300Eu, 1);
                u32 r_slp = swr_rd_reg(swr, 0x3103u, 2);
                elish_log("mic: wcd9380 pre ch1=0x%02x sleep_ctl=0x%02x\n", r_ch1, r_slp);

                /* 1. Exact Huawei wcd938x_init_reg() + wcd938x_enable_micbias() + wcd938x_codec_enable_adc() */
                SWR_WR(0x3103u, 0x1Eu); /* WCD938X_SLEEP_CTL: set bits [3:1] */
                SWR_WR(0x3103u, 0x9Eu); /* WCD938X_SLEEP_CTL: bit7 = 1 */
                elish_sleep_ms(2);
                SWR_WR(0x3103u, 0xDEu); /* WCD938X_SLEEP_CTL: bit6 = 1 (wake analog core!) */
                elish_sleep_ms(2);
                SWR_WR(0x312Au, 0x00u); /* WCD938X_LDORXTX_CONFIG: clear bit4 (enable internal RX/TX LDO) */
                SWR_WR(0x3029u, 0x85u); /* WCD938X_BIAS_VBG_FINE_ADJ: [7:4]=0x8 */
                SWR_WR(0x3001u, 0x80u); /* WCD938X_ANA_BIAS: ANALOG_BIAS_EN (bit7=1) */
                SWR_WR(0x3001u, 0xC0u); /* WCD938X_ANA_BIAS: + PRECHRG (bit6=1) */
                elish_sleep_ms(10);
                SWR_WR(0x3001u, 0x80u); /* WCD938X_ANA_BIAS: clear PRECHRG, KEEP ANALOG_BIAS_EN=1! */

                SWR_WR(0x345Bu, 0x06u); /* WCD938X_DIGITAL_CDC_DMIC_CTL: set bit1 */
                SWR_WR(0x31E1u, 0x14u); /* WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2CASC_ULP */
                SWR_WR(0x31DFu, 0x08u); /* WCD938X_TX_COM_NEW_INT_TXFE_ICTRL_STG2MAIN_ULP */
                SWR_WR(0x34D0u, 0x55u); /* WCD938X_DIGITAL_TX_REQ_FB_CTL_0 */
                SWR_WR(0x34D1u, 0x44u); /* WCD938X_DIGITAL_TX_REQ_FB_CTL_1 */
                SWR_WR(0x34D2u, 0x11u); /* WCD938X_DIGITAL_TX_REQ_FB_CTL_2 */
                SWR_WR(0x34D3u, 0x00u); /* WCD938X_DIGITAL_TX_REQ_FB_CTL_3 */
                SWR_WR(0x34D4u, 0x00u); /* WCD938X_DIGITAL_TX_REQ_FB_CTL_4 */
                SWR_WR(0x308Fu, 0xFAu); /* WCD938X_TX_3_4_TEST_BLK_EN2: clear bit0 */

                /* MICB1..4 test controls + clocks + 1.8V enable */
                SWR_WR(0x306Bu, 0xFAu); SWR_WR(0x306Eu, 0xFAu); SWR_WR(0x3071u, 0xFAu); SWR_WR(0x3074u, 0xFAu);
                SWR_WR(0x306Cu, 0x01u); SWR_WR(0x306Fu, 0x01u); SWR_WR(0x3072u, 0x01u); SWR_WR(0x3075u, 0x01u);

                SWR_WR(0x345Au, 0x0Fu); /* WCD938X_DIGITAL_CDC_AMIC_CTL: all 4 channels = AMIC */
                SWR_WR(0x3405u, 0x00u); /* WCD938X_DIGITAL_SWR_TX_CLK_RATE: 9.6MHz (0x00 per wcd938x.c:208!) */
                SWR_WR(0x3408u, 0x38u); /* WCD938X_DIGITAL_CDC_ANA_CLK_CTL: TX_CLK + DIV2 + DIV4 */
                SWR_WR(0x3417u, 0x1Fu); /* WCD938X_DIGITAL_CDC_ANA_TX_CLK_CTL: bit0 TX_SC_CLK_EN=1! */
                SWR_WR(0x3022u, 0x50u); /* WCD938X_ANA_MICB1 */
                SWR_WR(0x3023u, 0x50u); /* WCD938X_ANA_MICB2 */
                SWR_WR(0x3025u, 0x50u); /* WCD938X_ANA_MICB3 */
                SWR_WR(0x3026u, 0x50u); /* WCD938X_ANA_MICB4 */
                elish_sleep_ms(10);
                SWR_WR(0x3127u, 0x80u); /* WCD938X_TX_NEW_AMIC_MUX_CFG */
                SWR_WR(0x300Fu, 0x74u); /* HPF1_INIT + HPF2_INIT + vol=20 */
                SWR_WR(0x3011u, 0x74u); /* HPF3_INIT + HPF4_INIT + vol=20 */
                SWR_WR(0x3410u, 0x33u); /* WCD938X_DIGITAL_CDC_TX_ANA_MODE_0_1: TXD0+TXD1=NORMAL */
                SWR_WR(0x3411u, 0x33u); /* WCD938X_DIGITAL_CDC_TX_ANA_MODE_2_3: TXD2+TXD3=NORMAL */
                SWR_WR(0x3409u, 0xF0u); /* WCD938X_DIGITAL_CDC_DIG_CLK_CTL: TXD0..3_CLK_EN */
                elish_sleep_ms(5);
                SWR_WR(0x300Eu, 0x34u); /* ANA_TX_CH1: bit5=1 (default) + ADC1 vol=20 (+20 dB) */
                SWR_WR(0x300Fu, 0x14u); /* ANA_TX_CH2: ADC2 vol=20, HPF1/2_INIT=0 */
                SWR_WR(0x3010u, 0x34u); /* ANA_TX_CH3: bit5=1 (default) + ADC3 vol=20 */
                SWR_WR(0x3011u, 0x14u); /* ANA_TX_CH4: ADC4 vol=20, HPF3/4_INIT=0 */

                /* Read back to verify WCD938x writes landed */
                u32 rb_bias  = swr_rd_reg(swr, 0x3001u, 3);
                u32 rb_slp   = swr_rd_reg(swr, 0x3103u, 4);
                u32 rb_txclk = swr_rd_reg(swr, 0x3417u, 5);
                u32 rb_ch1   = swr_rd_reg(swr, 0x300Eu, 6);
                elish_log("mic: wcd9380 post bias=0x%02x sleep=0x%02x txclk=0x%02x ch1=0x%02x\n",
                          rb_bias, rb_slp, rb_txclk, rb_ch1);

                /* 2. Configure SoundWire TX Slave Ports 1 & 2 <-> Master Ports 2 & 3 on inactive bank (1-bit PDM!) */
                u32 nb = (elish_rd32(swr, 0x104Cu) & 1u) ^ 1u;
                u32 sb = 0x10u * nb;
                u32 mb = 0x40u * nb;

                SWR_WR(0x0120u + sb, 0x03u);
                SWR_WR(0x0122u + sb, 0x01u);
                SWR_WR(0x0124u + sb, 0x01u);
                SWR_WR(0x0125u + sb, 0x00u);
                SWR_WR(0x0128u + sb, 0x00u);

                SWR_WR(0x0220u + sb, 0x03u);
                SWR_WR(0x0222u + sb, 0x01u);
                SWR_WR(0x0224u + sb, 0x00u);
                SWR_WR(0x0225u + sb, 0x00u);
                SWR_WR(0x0228u + sb, 0x01u);

                elish_wr32(swr, 0x1224u + mb, 0x03000101u);
                elish_wr32(swr, 0x1228u + mb, 0x00u);
                elish_wr32(swr, 0x1234u + mb, 0xF0u);

                elish_wr32(swr, 0x1324u + mb, 0x03000001u);
                elish_wr32(swr, 0x1328u + mb, 0x01u);
                elish_wr32(swr, 0x1334u + mb, 0xF0u);

                (void)swr_wait_wr_space(swr, 0u);
                elish_wr32(swr, 0x101Cu + mb, (5u << 16) | (1u << 3) | 7u);
                elish_wr32(swr, 0x300u, (0x00E0u + sb) | (0x0u << 16) | (0xFu << 20) | (0x01u << 24));
                (void)swr_wait_wr_space(swr, 0u);
                elish_wr32(swr, 0x300u, (0x0060u + sb) | (0xFu << 16) | (0xFu << 20) | (0x0Fu << 24));
                (void)swr_wait_wr_space(swr, 0u);
                elish_sleep_ms(15);

                u32 dp1ps = swr_rd_reg(swr, 0x0104u, 7);
                u32 dp2ps = swr_rd_reg(swr, 0x0204u, 8);
                u32 dp1ce = swr_rd_reg(swr, (u16)(0x0120u + sb), 9);
                u32 dp2ce = swr_rd_reg(swr, (u16)(0x0220u + sb), 10);
                elish_log("mic: swr2 post_bs nb=%u msts=0x%x csts=0x%x intr=0x%x fifo=0x%x p2=0x%x p3=0x%x dp1=0x%x(ce=%x) dp2=0x%x(ce=%x)\n",
                          nb, elish_rd32(swr, 0x104Cu), elish_rd32(swr, 0x14u),
                          elish_rd32(swr, 0x200u), elish_rd32(swr, 0x30Cu),
                          elish_rd32(swr, 0x1224u + mb), elish_rd32(swr, 0x1324u + mb),
                          dp1ps, dp1ce, dp2ps, dp2ce);
                #undef SWR_WR
            }
            elish_unmap_io((void *)swr, SWR_SIZE);
        }
    }

    /* 3. Configure Bolero TX-Macro (0x03220000): FS_GEN (TOP_CFG0=0x02) + SWR_CTRL=0x0A + DEC0..3 = SWR_MIC + AMIC HPF=0x01 */
    txm = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
    if (txm) {
        elish_wr32(txm, 0x0090u, 0x01u); /* CDC_TX_TOP_CSR_FREQ_MCLK = 9.6 MHz */
        elish_wr32(txm, 0x0000u, elish_rd32(txm, 0x0000u) | 1u);
        elish_wr32(txm, 0x0004u, elish_rd32(txm, 0x0004u) | 1u);
        elish_wr32(txm, 0x0008u, 0x01u); /* SWR_CLK_EN */
        elish_wr32(txm, 0x0080u, elish_rd32(txm, 0x0080u) | 0x02u); /* live_12gb.dts fs-gen-sequence: TOP_CFG0 |= 0x02! */
        elish_wr32(txm, 0x0088u, (elish_rd32(txm, 0x0088u) & ~0x0Fu) | 0x0Au); /* tx_macro_init: SWR_CTRL |= 0x0A */
        elish_wr32(txm, 0x00D0u, 0x00u); /* CDC_TX_TOP_CSR_SWR_AMIC0_CTL */
        elish_wr32(txm, 0x00D4u, 0x00u); /* CDC_TX_TOP_CSR_SWR_AMIC1_CTL */
        elish_wr32(txm, 0x042Cu, (elish_rd32(txm, 0x042Cu) & ~0x3Fu) | 0x0Au); /* TX0_PATH_SEC7 */
        /* CRITICAL: ADC_MUXn_CFG1 bit0 = 1 selects SWR_MIC (0 selects non-existent MSM_DMIC!) */
        elish_wr32(txm, 0x0100u, 0x01u); /* ADC_MUX0_CFG0: SMIC0=ADC0 (WCD ADC1 / AMIC1) */
        elish_wr32(txm, 0x0104u, 0x01u); /* ADC_MUX0_CFG1: DEC0=SWR_MIC */
        elish_wr32(txm, 0x0108u, 0x02u); /* ADC_MUX1_CFG0: SMIC1=ADC1 (WCD ADC2 / AMIC3) */
        elish_wr32(txm, 0x010Cu, 0x01u); /* ADC_MUX1_CFG1: DEC1=SWR_MIC */
        elish_wr32(txm, 0x0110u, 0x03u); /* ADC_MUX2_CFG0: SMIC2=ADC2 (WCD ADC3 / AMIC4) */
        elish_wr32(txm, 0x0114u, 0x01u); /* ADC_MUX2_CFG1: DEC2=SWR_MIC */
        elish_wr32(txm, 0x0118u, 0x04u); /* ADC_MUX3_CFG0: SMIC3=ADC3 (WCD ADC4 / AMIC5) */
        elish_wr32(txm, 0x011Cu, 0x01u); /* ADC_MUX3_CFG1: DEC3=SWR_MIC */
        /* TX0..3 PATH_CFG0 = 0x10 (AMIC mode, bit7=0), VOL_CTL = +12 dB (0x0C), PATH_CTL = 0x24 (CLK_EN + 48kHz + unmute) */
        for (u32 d = 0; d < 4; d++) {
            u32 off = 0x80u * d;
            elish_wr32(txm, 0x0404u + off, 0x10u);
            elish_wr32(txm, 0x040Cu + off, 0x0Cu);
            elish_wr32(txm, 0x0400u + off, 0x24u);
            elish_wr32(txm, 0x0418u + off, 0x02u); /* tx_macro_tx_hpf_corner_freq_callback: 0x02 -> 0x01! */
        }
        elish_sleep_ms(5);
        for (u32 d = 0; d < 4; d++) {
            elish_wr32(txm, 0x0418u + 0x80u * d, 0x01u); /* AMIC HPF enable = 0x01 (NOT 0x00!) */
        }
        elish_log("mic: txmacro p0=0x%x p1=0x%x top=0x%x swrctl=0x%x m0=0x%x/%x m1=0x%x/%x sec2=0x%x\n",
                  elish_rd32(txm, 0x0400u), elish_rd32(txm, 0x0480u),
                  elish_rd32(txm, 0x0080u), elish_rd32(txm, 0x0088u),
                  elish_rd32(txm, 0x0100u), elish_rd32(txm, 0x0104u),
                  elish_rd32(txm, 0x0108u), elish_rd32(txm, 0x010Cu),
                  elish_rd32(txm, 0x0418u));
        elish_unmap_io((void *)txm, MACRO_SIZE);
    }

    /* Open ADSP TX_CODEC_DMA_TX_3 (0xB037) + MultiMedia2 (Session 2) */
    do {
        PHYSICAL_ADDRESS low, high, bound = { 0 };
        low.QuadPart  = 0xD0000000LL;
        high.QuadPart = 0xFDFFFFFFLL;
        g_cap_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(49152u, low, high, bound, MmNonCached);
        if (!g_cap_dma_va) {
            low.QuadPart  = 0xC0000000LL;
            high.QuadPart = 0xCE000000LL;
            g_cap_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(49152u, low, high, bound, MmNonCached);
        }
        if (!g_cap_dma_va) {
            low.QuadPart  = 0;
            high.QuadPart = 0xFEFFFFFFLL;
            g_cap_dma_va = (u8 *)MmAllocateContiguousMemorySpecifyCache(49152u, low, high, bound, MmNonCached);
        }
        if (!g_cap_dma_va) break;
        RtlZeroMemory(g_cap_dma_va, 49152u);
        g_cap_dma_dsp_addr = (u64)MmGetPhysicalAddress(g_cap_dma_va).QuadPart | AUDIO_STREAM_BITS;
        elish_log("mic: cap alloc pa=0x%llx dsp_addr=0x%llx\n",
                  (u64)MmGetPhysicalAddress(g_cap_dma_va).QuadPart, g_cap_dma_dsp_addr);

        #pragma pack(push, 1)
        struct { u16 pool, regions; u32 prop; u32 lo, hi, sz; } cmap = {
            3, 1, 0, (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), 49152u
        };
        struct { u32 mod, param; u16 sz, rsv; } hdr;
        struct { u32 ver, rate; u16 bits, fmt, ch, ch_mask; } cdc = { 1, RATE, 16, 0, 2, 3 };
        #pragma pack(pop)
        ELISH_APR_ANSWER cans;
        if (!apr_cmd("ASM CAP MAP", APR_SVC_ASM, 0, ASM_CMD_MAP, &cmap, sizeof(cmap), ASM_RSP_MAP, &cans)) break;
        g_cap_mapped = TRUE; g_cap_map_handle = cans.words[0];
        elish_log("mic: cap map=0x%x addr=0x%llx\n", g_cap_map_handle, g_cap_dma_dsp_addr);

        /* TX_CODEC_DMA_TX_3 = 0xB037 (TX_AIF1_CAP, verified in Huawei kona.c:7454 & apr_audio-v2.h) */
        static const u16 cands[] = { 0xB037u, 0xB031u };
        u8 pkt[64];
        for (u32 ci = 0; ci < (u32)(sizeof(cands) / sizeof(cands[0])); ci++) {
            u16 cap_port = cands[ci];
            RtlZeroMemory(pkt, sizeof(pkt));
            *(u16 *)pkt = cap_port;
            *(u16 *)(pkt + 2) = (u16)(sizeof(hdr) + sizeof(cdc));
            hdr.mod = AFE_MOD_I2S; hdr.param = AFE_PARAM_CDC_DMA; hdr.sz = sizeof(cdc); hdr.rsv = 0;
            RtlCopyMemory(pkt + 16, &hdr, sizeof(hdr));
            RtlCopyMemory(pkt + 16 + sizeof(hdr), &cdc, sizeof(cdc));
            ELISH_APR_ANSWER ans;
            if (!elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_SET_PARAM2, pkt, 16 + sizeof(hdr) + sizeof(cdc), 1000, &ans) ||
                !(ans.opcode == APR_BASIC_RSP && ans.words[0] == AFE_CMD_SET_PARAM2 && ans.words[1] == 0)) {
                elish_log("mic: probe port=0x%x err=%u\n", cap_port, ans.words[1]);
                continue;
            }
            elish_log("mic: probe port=0x%x ACCEPTED\n", cap_port);
            g_cap_port = cap_port;
            u16 st[2] = { cap_port, 0 };
            if (!apr_cmd("AFE CDC_DMA START", APR_SVC_AFE, 0, AFE_CMD_START, st, sizeof(st), 0, NULL)) continue;
            g_cap_afe_on = TRUE;

            #pragma pack(push, 1)
            struct { u16 flags, mode, ep1, ep2; u32 topo; u16 ch, bits; u32 rate; u8 chmap[8]; } copen = {
                0, 2, cap_port, 0xffff, 0x00010312u, 2, 16, RATE, { 1, 2, 0, 0, 0, 0, 0, 0 }
            };
            struct { u32 mat, sess; u16 sid, copps; u16 copp[2]; } croute = { 1, 1, SESSION_CAP, 1, { 0, 0 } };
            struct { u32 flags, src, topo, enc; u16 bits, rsv; } crd = { 0, 0, 0x00010C68u, 0x00010DA5u, 16, 0 };
            #pragma pack(pop)
            u32 run[3] = { 0, 0, 0 };
            if (apr_cmd("ADM CAP OPEN", APR_SVC_ADM, cap_port, ADM_CMD_OPEN_V5, &copen, sizeof(copen), ADM_RSP_OPEN_V5, &cans) &&
                cans.words[0] == 0) {
                g_cap_copp_open = TRUE; g_cap_copp = cans.words[1] & 0xffffu;
                croute.copp[0] = (u16)g_cap_copp;
                if (apr_cmd("ASM CAP OPEN_RD", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_OPEN_RD_V3, &crd, sizeof(crd), 0, NULL)) {
                    g_cap_stream_open = TRUE;
                    struct {
                        u32 param_id, param_size, frames_per_buf, enc_cfg_blk_size;
                        u16 ch, bits; u32 rate; u16 is_sig, rsv; u8 chmap[8];
                    } enc = {
                        ASM_PARAM_ENC_CFG, 28u, 0u, 20u, 2u, 16u, RATE, 1u, 0u, { 1, 2, 0, 0, 0, 0, 0, 0 }
                    };
                    if (apr_cmd("ADM CAP ROUTE", APR_SVC_ADM, 0, ADM_CMD_ROUTE_V5, &croute, sizeof(croute), 0, NULL) &&
                        apr_cmd("ASM CAP ENC", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_ENCDEC_CFG, &enc, sizeof(enc), 0, NULL) &&
                        apr_cmd("ASM CAP RUN", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_RUN_V2, run, sizeof(run), 0, NULL)) {
                        u32 trd[5] = { (u32)g_cap_dma_dsp_addr, (u32)(g_cap_dma_dsp_addr >> 32), g_cap_map_handle, 3840u, 0u };
                        ELISH_APR_ANSWER rans;
                        BOOLEAN got = elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | 0u, ASM_CMD_READ_V2, trd, sizeof(trd), 250, &rans);
                        elish_log("mic: sync read(0x%x) sz=3840 got=%u op=0x%x w0=0x%x w1=0x%x\n",
                                  cap_port, got, got ? rans.opcode : 0, got ? rans.words[0] : 0, got ? rans.words[1] : 0);
                        if (got && rans.opcode == ASM_EVT_RD_DONE_V2) {
                            read_cap_peak();
                            s32 pk12 = read_cap_peak();
                            volatile u8 *txp = (volatile u8 *)elish_map_io(TXMACRO_PHYS, MACRO_SIZE, FALSE);
                            s32 pk34 = -1;
                            if (txp) {
                                /* Keep CFG1=0x01 (SWR_MIC!) while testing ADC3/4 vs ADC1/2 */
                                elish_wr32(txp, 0x0100u, 0x03u); elish_wr32(txp, 0x0104u, 0x01u);
                                elish_wr32(txp, 0x0108u, 0x04u); elish_wr32(txp, 0x010Cu, 0x01u);
                                read_cap_peak();
                                pk34 = read_cap_peak();
                                elish_log("mic: SWR_MIC peak(0x%x) adc12=%d adc34=%d\n", cap_port, pk12, pk34);
                                if (pk34 > pk12 && pk34 > 50) {
                                    /* keep ADC3/4 (AMIC4+AMIC5) */
                                } else {
                                    /* restore ADC1/2 (AMIC1+AMIC3) */
                                    elish_wr32(txp, 0x0100u, 0x01u); elish_wr32(txp, 0x0104u, 0x01u);
                                    elish_wr32(txp, 0x0108u, 0x02u); elish_wr32(txp, 0x010Cu, 0x01u);
                                }
                                elish_unmap_io((void *)txp, MACRO_SIZE);
                            }
                            g_mic_ready = TRUE;
                            break;
                        }
                    }
                }
            }
            if (g_cap_stream_open) { apr_cmd("ASM CAP CLOSE", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_CLOSE, NULL, 0, 0, NULL); g_cap_stream_open = FALSE; }
            if (g_cap_copp_open)   { apr_cmd("ADM CAP CLOSE", APR_SVC_ADM, (u16)g_cap_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL); g_cap_copp_open = FALSE; }
            if (g_cap_afe_on)      { apr_cmd("AFE CAP STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL); g_cap_afe_on = FALSE; }
        }
        if (g_mic_ready) elish_log("mic: WCD9380 + port 0x%x capture READY\n", g_cap_port);
    } while (0);
    if (!g_mic_ready) elish_log("mic: capture path not ready (speakers unaffected)\n");

    UNREFERENCED_PARAMETER(devote);
}

BOOLEAN elish_sound_open(void)
{
    if (!g_play_lock_init) {
        KeInitializeMutex(&g_play_lock, 0);
        g_play_lock_init = TRUE;
    }
    if (!g_cap_lock_init) {
        KeInitializeMutex(&g_cap_lock, 0);
        g_cap_lock_init = TRUE;
    }
    if (g_hw_open) return TRUE;
#if ELISH_DEBUG_LOG
    elish_log("sound: opening DBY-W09 v1.0.0.8 (VA_MACRO FS_GEN/SWR_CTRL + WCD938x 9.6MHz + hot-restart safe)\n");
#endif
    if (!elish_adsp_start()) { elish_adsp_stop(); return FALSE; }
    elish_sleep_ms(500);
    elish_adsp_set_events(asm_events);
    if (!smmu_setup_audio_bypass() || !pins_enable()) {
        elish_sound_close();
        return FALSE;
    }
    if (!afe_start()) {
        elish_log("sound: retrying ADSP cold-start once...\n");
        elish_adsp_stop();
        elish_sleep_ms(300);
        if (!elish_adsp_start()) { elish_adsp_stop(); pins_disable(); return FALSE; }
        elish_sleep_ms(500);
        elish_adsp_set_events(asm_events);
        if (!afe_start()) {
            elish_sound_close();
            return FALSE;
        }
    }
    if (!stream_open_hw()) {
        elish_log("sound: stream_open_hw failed, retrying ADSP cold-start once...\n");
        elish_sound_close();
        elish_sleep_ms(400);
        if (!elish_adsp_start()) { elish_adsp_stop(); return FALSE; }
        elish_sleep_ms(1000);
        elish_adsp_set_events(asm_events);
        if (!smmu_setup_audio_bypass() || !pins_enable() || !afe_start() || !stream_open_hw()) {
            elish_sound_close();
            return FALSE;
        }
    }
    if (!elish_speaker_prepare()) {
        elish_sound_close();
        return FALSE;
    }
#if ELISH_MIC_BRINGUP
    elish_mic_stage1_probe();
#endif
    g_hw_open = TRUE;
#if ELISH_DEBUG_LOG
    elish_log("sound: hardware ready for WaveRT playback\n");
#endif
    return TRUE;
}

static u32 vol_gain_q15(u32 atten_eighths_db)
{
    /* Coarse-to-fine 1/8 dB -> Q15 linear gain table (every 6 dB = /2, 48 steps per 6 dB) */
    static const u16 frac_q15[48] = {
        32768, 32300, 31838, 31383, 30934, 30492, 30056, 29627,
        29204, 28786, 28375, 27969, 27569, 27175, 26787, 26404,
        26027, 25655, 25288, 24927, 24570, 24219, 23873, 23532,
        23196, 22864, 22537, 22215, 21898, 21585, 21276, 20972,
        20672, 20377, 20086, 19799, 19516, 19237, 18962, 18691,
        18424, 18161, 17901, 17645, 17393, 17145, 16900, 16658
    };
    if (atten_eighths_db >= 768u) return 0u;
    u32 shifts = atten_eighths_db / 48u;
    u32 rem = atten_eighths_db % 48u;
    return (u32)frac_q15[rem] >> shifts;
}

static BOOLEAN g_use_sine = FALSE;
static u32 g_sine_phase = 0;
static u32 g_nz_logs = 0;
static s32 g_stat_src_pk = 0;
static s32 g_stat_dst_pk = 0;
static u32 g_stat_underrun = 0;
static u32 g_stat_ticks = 0;
static u32 g_stat_logs = 0;

static void ensure_pos_lock(void)
{
    if (!g_pos_lock_init) {
        KeInitializeSpinLock(&g_pos_lock);
        g_pos_lock_init = TRUE;
    }
}

void elish_sound_set_notify_count(BOOLEAN capture, u32 notify_count)
{
    if (capture) InterlockedExchange(&g_cap_notify_count, (LONG)notify_count);
    else         InterlockedExchange(&g_play_notify_count, (LONG)notify_count);
}

BOOLEAN elish_sound_register_notify(BOOLEAN capture, PKEVENT ev)
{
    if (!ev) return FALSE;
    ensure_pos_lock();
    PKEVENT *evs = capture ? g_cap_notify_evs : g_play_notify_evs;
    KIRQL irql;
    BOOLEAN ok = FALSE;
    KeAcquireSpinLock(&g_pos_lock, &irql);
    for (u32 i = 0; i < 4; i++) {
        if (evs[i] == ev) { ok = TRUE; break; }
    }
    if (!ok) {
        for (u32 i = 0; i < 4; i++) {
            if (!evs[i]) { evs[i] = ev; ok = TRUE; break; }
        }
    }
    KeReleaseSpinLock(&g_pos_lock, irql);
    return ok;
}

void elish_sound_unregister_notify(BOOLEAN capture, PKEVENT ev)
{
    if (!ev || !g_pos_lock_init) return;
    PKEVENT *evs = capture ? g_cap_notify_evs : g_play_notify_evs;
    KIRQL irql;
    KeAcquireSpinLock(&g_pos_lock, &irql);
    for (u32 i = 0; i < 4; i++) {
        if (evs[i] == ev) evs[i] = NULL;
    }
    KeReleaseSpinLock(&g_pos_lock, irql);
}

static void notify_signal(BOOLEAN capture)
{
    if (!g_pos_lock_init) return;
    PKEVENT *evs = capture ? g_cap_notify_evs : g_play_notify_evs;
    KIRQL irql;
    KeAcquireSpinLock(&g_pos_lock, &irql);
    for (u32 i = 0; i < 4; i++) {
        if (evs[i]) KeSetEvent(evs[i], IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&g_pos_lock, irql);
}

static void maybe_signal_notify(BOOLEAN capture, u32 prev_off, u32 cur_off, u32 buf_sz, u32 notify_count)
{
    if (!notify_count || buf_sz < notify_count) return;
    u32 seg = buf_sz / notify_count;
    if (!seg) return;
    if (cur_off < prev_off || (prev_off / seg) != (cur_off / seg)) {
        notify_signal(capture);
    }
}

typedef struct { s32 b0, b1, b2, a1, a2; } BIQUAD_Q28;
typedef struct { s64 z1, z2; } BIQUAD_STATE;

/* MatePad 11 (DBY-W09) 48 kHz 3-band speaker EQ (Q28 fixed-point, zero FPU):
 *   0: 110 Hz 2nd-order HPF (Q=0.707) — protects small speaker cones from sub-bass excursion
 *   1: 210 Hz Peaking +3.0 dB (Q=1.0) — warm mid-bass body
 *   2: 3800 Hz High-Shelf +2.0 dB (S=0.8) — vocal/treble clarity & air */
static const BIQUAD_Q28 g_eq_bands[3] = {
    { 265716218, -531432436, 265716218, -531404890, 263024526 },
    { 269701310, -530533487, 261032687, -530533487, 262298541 },
    { 324140265, -425250772, 152983793, -332454260, 115892090 },
};
static BIQUAD_STATE g_eq_st[2][3]; /* [L/R][band] */

static __forceinline s32 biquad_run_q28(const BIQUAD_Q28 *c, BIQUAD_STATE *st, s32 x)
{
    s64 acc = ((s64)c->b0 * (s64)x) + st->z1;
    s32 y = (s32)(acc >> 28);
    st->z1 = ((s64)c->b1 * (s64)x) - ((s64)c->a1 * (s64)y) + st->z2;
    st->z2 = ((s64)c->b2 * (s64)x) - ((s64)c->a2 * (s64)y);
    return y;
}

static __forceinline s32 dby_eq_limit_sample(u32 ch, s16 in)
{
    s32 x = (s32)in;
    x = biquad_run_q28(&g_eq_bands[0], &g_eq_st[ch][0], x);
    x = biquad_run_q28(&g_eq_bands[1], &g_eq_st[ch][1], x);
    x = biquad_run_q28(&g_eq_bands[2], &g_eq_st[ch][2], x);
    /* +2.5 dB loudness pre-gain (1.3333x = 43690 / 32768) */
    x = (s32)(((s64)x * 43690LL) >> 15);
    /* C1-continuous soft-limiter above 22000 (-3.5 dBFS), asymptotic ceiling +-29000 (-1.06 dBFS) */
    s32 ax = x < 0 ? -x : x;
    if (ax > 22000) {
        s32 ex = ax - 22000;
        s32 lim = 22000 + (s32)((7000LL * (s64)ex) / (s64)(ex + 7000));
        x = x < 0 ? -lim : lim;
    }
    return x;
}

static s32 g_cur_gain_q15 = -1;
static s16 g_last_out_l = 0;
static s16 g_last_out_r = 0;
static BOOLEAN g_did_boot_diag_dump = FALSE;

static BOOLEAN flag_exists(PCWSTR path)
{
    UNICODE_STRING u; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&u, path);
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT))) {
        ZwClose(h);
        return TRUE;
    }
    return FALSE;
}

static void fill_period_from_cyclic(u32 p, u32 *read_off)
{
    static const s16 sine48[48] = {
           0,  261,  518,  765, 1000, 1218, 1414, 1587,
        1732, 1848, 1932, 1983, 2000, 1983, 1932, 1848,
        1732, 1587, 1414, 1218, 1000,  765,  518,  261,
           0, -261, -518, -765,-1000,-1218,-1414,-1587,
       -1732,-1848,-1932,-1983,-2000,-1983,-1932,-1848,
       -1732,-1587,-1414,-1218,-1000, -765, -518, -261
    };
    u8 stereo_tmp[PERIOD_BYTES];
    s16 *dst4 = (s16 *)(g_dma_va + 4096u * p);
    u32 out_bytes = PERIOD_FRAMES * 8u; /* 4 ch * 16-bit = 3840 bytes */
    if (g_use_sine) {
        for (u32 i = 0; i < PERIOD_FRAMES; i++) {
            s16 v = sine48[g_sine_phase];
            g_sine_phase = (g_sine_phase + 1u) % 48u;
            dst4[4u * i + 0u] = v;
            dst4[4u * i + 1u] = v;
            dst4[4u * i + 2u] = v;
            dst4[4u * i + 3u] = v;
        }
    } else if (!g_cyclic_buf || !g_cyclic_size) {
        RtlZeroMemory(dst4, out_bytes);
    } else {
        u32 off = *read_off;
        u32 first = g_cyclic_size - off;
        if (first >= PERIOD_BYTES) {
            RtlCopyMemory(stereo_tmp, g_cyclic_buf + off, PERIOD_BYTES);
            off += PERIOD_BYTES;
            if (off >= g_cyclic_size) off = 0;
        } else {
            RtlCopyMemory(stereo_tmp, g_cyclic_buf + off, first);
            RtlCopyMemory(stereo_tmp + first, g_cyclic_buf, PERIOD_BYTES - first);
            off = PERIOD_BYTES - first;
        }
        *read_off = off;

        u32 gain = vol_gain_q15((u32)InterlockedCompareExchange(&g_vol_atten, 0, 0));
        const s16 *src2 = (const s16 *)stereo_tmp;
        if (g_nz_logs < 6u) {
            s16 mn = 32767, mx = -32768;
            BOOLEAN has_nz = FALSE;
            for (u32 i = 0; i < PERIOD_FRAMES * 2u; i++) {
                if (src2[i] != 0) has_nz = TRUE;
                if (src2[i] < mn) mn = src2[i];
                if (src2[i] > mx) mx = src2[i];
            }
            if (has_nz) {
                g_nz_logs++;
                elish_log("sound: nz#%u p=%u off=%u pos=%lld atten=%d gain=%u mn=%d mx=%d s=[%d,%d,%d,%d]\n",
                          g_nz_logs, p, *read_off, (long long)g_play_pos,
                          (int)g_vol_atten, gain, (int)mn, (int)mx,
                          src2[0], src2[1], src2[2], src2[3]);
            }
        }
        s32 target_gain = (s32)gain;
        if (g_cur_gain_q15 < 0) g_cur_gain_q15 = 0;
        s32 cur_gain = g_cur_gain_q15;
        s16 last_l = 0, last_r = 0;
        for (u32 i = 0; i < PERIOD_FRAMES; i++) {
            if (cur_gain < target_gain) {
                cur_gain += 32;
                if (cur_gain > target_gain) cur_gain = target_gain;
            } else if (cur_gain > target_gain) {
                cur_gain -= 32;
                if (cur_gain < target_gain) cur_gain = target_gain;
            }
            s16 sl = src2[2u * i], sr = src2[2u * i + 1u];
            s32 asl = sl < 0 ? -sl : sl, asr = sr < 0 ? -sr : sr;
            if (asl > g_stat_src_pk) g_stat_src_pk = asl;
            if (asr > g_stat_src_pk) g_stat_src_pk = asr;
            s32 el = dby_eq_limit_sample(0u, sl);
            s32 er = dby_eq_limit_sample(1u, sr);
            s32 ls = (el * cur_gain) >> 15;
            s32 rs = (er * cur_gain) >> 15;
            if (ls > 32767) ls = 32767; else if (ls < -32768) ls = -32768;
            if (rs > 32767) rs = 32767; else if (rs < -32768) rs = -32768;
            s16 l = (s16)ls, r = (s16)rs;
            last_l = l; last_r = r;
            s32 al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
            if (al > g_stat_dst_pk) g_stat_dst_pk = al;
            if (ar > g_stat_dst_pk) g_stat_dst_pk = ar;
            /* DBY-W09 landscape stereo mapping across 4 speakers [amp0..3]:
             * slots 0 & 2 = Left pair, slots 1 & 3 = Right pair */
            dst4[4u * i + 0u] = l;
            dst4[4u * i + 1u] = r;
            dst4[4u * i + 2u] = l;
            dst4[4u * i + 3u] = r;
        }
        g_cur_gain_q15 = cur_gain;
        g_last_out_l = last_l;
        g_last_out_r = last_r;
    }
    elish_dsb();
    u32 wr[8] = { (u32)(g_dma_dsp_addr + 4096u * p), (u32)((g_dma_dsp_addr + 4096u * p) >> 32),
                  g_map_handle, out_bytes, p, 0, 0, 0 };
    elish_adsp_apr(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | p, ASM_CMD_WRITE_V2, wr, sizeof(wr), 0, NULL);
}

static VOID PlayHrTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
}

static BOOLEAN g_did_speaker_warmup = FALSE;

static void PlaybackThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
#if ELISH_DEBUG_LOG
    elish_log("sound: playback thread started\n");
#endif

    if (!g_did_speaker_warmup) {
        /* Prime ADSP TDM TX with clean digital zeros before energizing TFA9874 amps
         * so TDM BCLK/WS/DATA0 are steady silence during staged Class-D power-on. */
        u32 out_bytes = PERIOD_FRAMES * 8u;
        InterlockedExchange(&g_returned_mask, 0);
        InterlockedExchange(&g_written_done, 0);
        RtlZeroMemory(g_dma_va, BUFFER_BYTES);
        elish_dsb();
        u32 warmup_inflight = 0;
        for (u32 p = 0; p < PERIODS; p++) {
            u32 wr[8] = { (u32)(g_dma_dsp_addr + 4096u * p), (u32)((g_dma_dsp_addr + 4096u * p) >> 32),
                          g_map_handle, out_bytes, p, 0, 0, 0 };
            elish_adsp_apr(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | p, ASM_CMD_WRITE_V2, wr, sizeof(wr), 0, NULL);
            warmup_inflight++;
        }
        elish_sleep_ms(5);
        if (!elish_speaker_start()) {
            elish_log("sound: elish_speaker_start failed\n");
            PsTerminateSystemThread(STATUS_UNSUCCESSFUL);
            return;
        }
        for (u32 w = 0; w < 40u && warmup_inflight > 0; w++) {
            elish_adsp_pump();
            LONG back = InterlockedExchange(&g_returned_mask, 0);
            for (u32 p = 0; p < PERIODS; p++) {
                if (back & (1 << p)) warmup_inflight--;
            }
            if (warmup_inflight > 0) elish_sleep_ms(2);
        }
        g_did_speaker_warmup = TRUE;
    } else {
        if (!elish_speaker_start()) {
            elish_log("sound: elish_speaker_start failed\n");
            PsTerminateSystemThread(STATUS_UNSUCCESSFUL);
            return;
        }
    }
    elish_speaker_volume((u32)InterlockedCompareExchange(&g_vol_atten, 0, 0), 2);
    InterlockedExchange(&g_vol_dirty, 0);

    InterlockedExchange(&g_returned_mask, 0);
    InterlockedExchange(&g_written_done, 0);
    g_use_sine = flag_exists(L"\\SystemRoot\\Temp\\elish_sine.flag");
    g_sine_phase = 0;
    RtlZeroMemory(g_eq_st, sizeof(g_eq_st));
    g_cur_gain_q15 = 0; /* Always fade in smoothly from 0 on stream start */
    g_last_out_l = 0;
    g_last_out_r = 0;
    g_nz_logs = 0;
    g_stat_logs = 0;
    u32 read_off = 0;
    u32 in_flight = 0;
    const u32 prefill_periods = 2u; /* 20 ms in ADSP (2 of 6 ring slots), matching WaveRT FifoSize (3840 B) */
    u32 head_p = 0;
    u32 next_p = 0;
    u32 notify_count = (u32)InterlockedCompareExchange(&g_play_notify_count, 0, 0);

    for (u32 i = 0; i < prefill_periods; i++) {
        fill_period_from_cyclic(next_p, &read_off);
        next_p = (next_p + 1u) % PERIODS;
        in_flight++;
    }
    {
        KIRQL irql;
        KeAcquireSpinLock(&g_pos_lock, &irql);
        g_play_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
        KeReleaseSpinLock(&g_pos_lock, irql);
    }

    KEVENT hr_ev;
    KeInitializeEvent(&hr_ev, NotificationEvent, FALSE);
    PEX_TIMER hr_timer = ExAllocateTimer(PlayHrTimerCb, &hr_ev, EX_TIMER_HIGH_RESOLUTION);
    EXT_SET_PARAMETERS hr_params;
    ExInitializeSetTimerParameters(&hr_params);

    u32 health_ticks = 0;
    BOOLEAN did_mid_dump = FALSE;
    while (!InterlockedCompareExchange(&g_play_stop, 0, 0)) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_returned_mask, 0);
        if (back) {
            u32 completed = 0;
            u32 start_p = head_p;
            for (u32 n = 0; n < PERIODS; n++) {
                u32 p = (start_p + n) % PERIODS;
                if (!(back & (1 << p))) continue;
                back &= ~(1 << p);
                in_flight--;
                completed++;
                if (!InterlockedCompareExchange(&g_play_stop, 0, 0)) {
                    fill_period_from_cyclic(next_p, &read_off);
                    next_p = (next_p + 1u) % PERIODS;
                    in_flight++;
                }
                head_p = (p + 1u) % PERIODS;
            }
            if (completed) {
                KIRQL irql;
                u32 prev_pos_mod, cur_pos_mod;
                KeAcquireSpinLock(&g_pos_lock, &irql);
                prev_pos_mod = g_cyclic_size ? (u32)((u64)g_play_pos % g_cyclic_size) : 0;
                g_play_pos += (LONG64)completed * (LONG64)PERIOD_BYTES;
                cur_pos_mod = g_cyclic_size ? (u32)((u64)g_play_pos % g_cyclic_size) : 0;
                g_play_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
                KeReleaseSpinLock(&g_pos_lock, irql);
                maybe_signal_notify(FALSE, prev_pos_mod, cur_pos_mod, g_cyclic_size, notify_count);
            }
        }
        if (in_flight == 0) g_stat_underrun++;
        if (++g_stat_ticks >= 500u) {
            g_stat_ticks = 0;
            if (g_stat_logs < 4u) {
                g_stat_logs++;
                elish_log("sound: stat infl=%u done=%ld atten=%d src_pk=%d dst_pk=%d ur=%u nc=%u\n",
                          in_flight, g_written_done, (int)g_vol_atten,
                          g_stat_src_pk, g_stat_dst_pk, g_stat_underrun, notify_count);
            }
            g_stat_src_pk = 0;
            g_stat_dst_pk = 0;
        }
        if (!g_did_boot_diag_dump && g_written_done >= 10) {
            g_did_boot_diag_dump = TRUE;
            elish_speaker_diag_dump();
        }
        if (InterlockedExchange(&g_vol_dirty, 0)) {
            elish_speaker_volume((u32)InterlockedCompareExchange(&g_vol_atten, 0, 0), 1);
        }
        if (++health_ticks >= 5000) {
            health_ticks = 0;
            if (!elish_speaker_healthy()) break;
        }
        if (hr_timer) {
            KeClearEvent(&hr_ev);
            ExSetTimer(hr_timer, -20000LL, 0, &hr_params); /* 2 ms */
            KeWaitForSingleObject(&hr_ev, Executive, KernelMode, FALSE, NULL);
        } else {
            elish_sleep_ms(2);
        }
    }

    if (hr_timer) ExDeleteTimer(hr_timer, TRUE, FALSE, NULL);

    /* Smoothly decay the last emitted sample to exact 0 over 128 samples (~2.7 ms) without reading stale cyclic data */
    {
        s16 *dst4 = (s16 *)(g_dma_va + 4096u * next_p);
        u32 out_bytes = PERIOD_FRAMES * 8u;
        RtlZeroMemory(dst4, out_bytes);
        if (g_last_out_l != 0 || g_last_out_r != 0) {
            for (u32 i = 0; i < 128u; i++) {
                s32 w = (s32)(128u - 1u - i);
                s16 l = (s16)(((s32)g_last_out_l * w) / 128);
                s16 r = (s16)(((s32)g_last_out_r * w) / 128);
                dst4[4u * i + 0u] = l;
                dst4[4u * i + 1u] = r;
                dst4[4u * i + 2u] = l;
                dst4[4u * i + 3u] = r;
            }
            g_last_out_l = 0;
            g_last_out_r = 0;
        }
        elish_dsb();
        u32 wr[8] = { (u32)(g_dma_dsp_addr + 4096u * next_p), (u32)((g_dma_dsp_addr + 4096u * next_p) >> 32),
                      g_map_handle, out_bytes, next_p, 0, 0, 0 };
        elish_adsp_apr(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | next_p, ASM_CMD_WRITE_V2, wr, sizeof(wr), 0, NULL);
        next_p = (next_p + 1u) % PERIODS;
        in_flight++;
    }

    /* Drain remaining in-flight periods briefly (up to 100 ms) */
    for (u32 w = 0; w < 50 && in_flight > 0; w++) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_returned_mask, 0);
        for (u32 p = 0; p < PERIODS; p++) if (back & (1 << p)) in_flight--;
        elish_sleep_ms(2);
    }

    /* Keep TFA9874 powered on between streams (ADSP outputs digital zeros when idle)
     * to avoid Class-D POWER_ON/POWER_OFF thump ("pop") on mute/unmute/stream transitions. */
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN elish_sound_start_playback(u8 *cyclic_buf, u32 cyclic_size)
{
    if (!g_hw_open) return FALSE;
    KeWaitForSingleObject(&g_play_lock, Executive, KernelMode, FALSE, NULL);
    if (g_play_thread) {
        KeReleaseMutex(&g_play_lock, FALSE);
        return TRUE;
    }
    if (!g_pos_lock_init) {
        KeInitializeSpinLock(&g_pos_lock);
        g_pos_lock_init = TRUE;
    }
    g_cyclic_buf = cyclic_buf;
    g_cyclic_size = cyclic_size;
    {
        KIRQL irql;
        LARGE_INTEGER freq;
        (void)KeQueryPerformanceCounter(&freq);
        KeAcquireSpinLock(&g_pos_lock, &irql);
        g_play_pos = 0;
        g_qpc_freq = freq.QuadPart;
        g_play_qpc = 0;
        KeReleaseSpinLock(&g_pos_lock, irql);
    }
    InterlockedExchange(&g_play_stop, 0);
    HANDLE th = NULL;
    NTSTATUS st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, PlaybackThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_play_thread, NULL);
        ZwClose(th);
    }
    KeReleaseMutex(&g_play_lock, FALSE);
    return NT_SUCCESS(st);
}

void elish_sound_stop_playback(void)
{
    if (!g_play_lock_init) return;
    KeWaitForSingleObject(&g_play_lock, Executive, KernelMode, FALSE, NULL);
    if (g_play_thread) {
        InterlockedExchange(&g_play_stop, 1);
        KeWaitForSingleObject(g_play_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_play_thread);
        g_play_thread = NULL;
    }
    g_cyclic_buf = NULL;
    g_cyclic_size = 0;
    KeReleaseMutex(&g_play_lock, FALSE);
}

u64 elish_sound_get_position(void)
{
    u32 sz = g_cyclic_size;
    if (!sz) return 0;
    u64 pos;
    LONG64 qpc0, freq, now = 0;
    if (g_pos_lock_init) {
        KIRQL irql;
        KeAcquireSpinLock(&g_pos_lock, &irql);
        pos = (u64)g_play_pos;
        qpc0 = g_play_qpc;
        freq = g_qpc_freq;
        now = KeQueryPerformanceCounter(NULL).QuadPart;
        KeReleaseSpinLock(&g_pos_lock, irql);
    } else {
        pos = (u64)g_play_pos;
        qpc0 = g_play_qpc;
        freq = g_qpc_freq;
        now = KeQueryPerformanceCounter(NULL).QuadPart;
    }
    if (freq > 0 && qpc0 > 0) {
        LONG64 dt = now - qpc0;
        if (dt > 0) {
            u64 extra = ((u64)dt * (u64)(RATE * 4u)) / (u64)freq;
            extra &= ~3ULL;
            if (extra > PERIOD_BYTES) extra = PERIOD_BYTES;
            pos += extra;
        }
    }
    return pos % sz;
}

static void queue_cap_read(u32 p)
{
    u64 addr = g_cap_dma_dsp_addr + 8192u * p;
    u32 rd[5] = { (u32)addr, (u32)(addr >> 32), g_cap_map_handle, 8192u, p };
    elish_adsp_apr(APR_SVC_ASM, STREAM_PORT_CAP, READ_TOKEN | p, ASM_CMD_READ_V2, rd, sizeof(rd), 0, NULL);
}

static void CaptureThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    elish_log("mic: capture thread started\n");
    InterlockedExchange(&g_cap_returned_mask, 0);
    u32 write_off = 0;

    for (u32 p = 1; p <= 2; p++) queue_cap_read(p);
    u32 peak_logs = 0;

    while (!InterlockedCompareExchange(&g_cap_stop, 0, 0)) {
        elish_adsp_pump();
        LONG back = InterlockedExchange(&g_cap_returned_mask, 0);
        if (back) {
            for (u32 p = 0; p < PERIODS; p++) {
                if (!(back & (1 << p))) continue;
                const u8 *src_buf = g_cap_dma_va + 8192u * p;
                if (peak_logs < 3 || (peak_logs % 25u == 0u && peak_logs < 200u)) {
                    const s16 *sp = (const s16 *)src_buf;
                    s32 pk = 0;
                    for (u32 i = 0; i < 8192u / 2u; i++) {
                        s32 a = sp[i] < 0 ? -sp[i] : sp[i];
                        if (a > pk) pk = a;
                    }
                    elish_log("mic: cap[%u] op=0x%x w0=0x%x w1=0x%x peak=%d\n",
                              peak_logs, g_rd_evt_op, g_rd_evt_w0, g_rd_evt_w1, pk);
                }
                peak_logs++;
                if (g_cap_cyclic_buf && g_cap_cyclic_size) {
                    u32 off = write_off;
                    u32 first = g_cap_cyclic_size - off;
                    if (first >= 8192u) {
                        RtlCopyMemory(g_cap_cyclic_buf + off, src_buf, 8192u);
                        off += 8192u;
                        if (off >= g_cap_cyclic_size) off = 0;
                    } else {
                        RtlCopyMemory(g_cap_cyclic_buf + off, src_buf, first);
                        RtlCopyMemory(g_cap_cyclic_buf, src_buf + first, 8192u - first);
                        off = 8192u - first;
                    }
                    u32 prev_off = write_off;
                    write_off = off;
                    InterlockedExchangeAdd64(&g_cap_pos, (LONG64)8192u);
                    maybe_signal_notify(TRUE, prev_off, write_off, g_cap_cyclic_size,
                                        (u32)InterlockedCompareExchange(&g_cap_notify_count, 0, 0));
                }
                if (!InterlockedCompareExchange(&g_cap_stop, 0, 0)) queue_cap_read(p);
            }
        }
        elish_sleep_ms(2);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN elish_sound_start_capture(u8 *cyclic_buf, u32 cyclic_size)
{
    if (!g_hw_open || !g_mic_ready) return FALSE;
    KeWaitForSingleObject(&g_cap_lock, Executive, KernelMode, FALSE, NULL);
    if (g_cap_thread) {
        KeReleaseMutex(&g_cap_lock, FALSE);
        return TRUE;
    }
    g_cap_cyclic_buf = cyclic_buf;
    g_cap_cyclic_size = cyclic_size;
    InterlockedExchange64(&g_cap_pos, 0);
    InterlockedExchange(&g_cap_stop, 0);
    HANDLE th = NULL;
    NTSTATUS st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, CaptureThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_cap_thread, NULL);
        ZwClose(th);
    }
    KeReleaseMutex(&g_cap_lock, FALSE);
    return NT_SUCCESS(st);
}

void elish_sound_stop_capture(void)
{
    if (!g_cap_lock_init) return;
    KeWaitForSingleObject(&g_cap_lock, Executive, KernelMode, FALSE, NULL);
    if (g_cap_thread) {
        InterlockedExchange(&g_cap_stop, 1);
        KeWaitForSingleObject(g_cap_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_cap_thread);
        g_cap_thread = NULL;
    }
    g_cap_cyclic_buf = NULL;
    g_cap_cyclic_size = 0;
    KeReleaseMutex(&g_cap_lock, FALSE);
}

u64 elish_sound_get_capture_position(void)
{
    u64 pos = (u64)InterlockedCompareExchange64(&g_cap_pos, 0, 0);
    u32 sz = g_cap_cyclic_size;
    return sz ? (pos % sz) : 0;
}

void elish_sound_set_volume(s32 db_16_16, BOOLEAN muted)
{
    /* Windows volume is in 1/65536 dB (-48*65536 .. 0). Attenuation is in 1/8 dB (0 .. 816). */
    u32 atten;
    if (muted || db_16_16 <= -48 * 65536) {
        atten = 816; /* mute */
    } else if (db_16_16 >= 0) {
        atten = 0;   /* full unity 0 dB */
    } else {
        u32 neg_db_eighths = (u32)((-(s64)db_16_16) >> 13); /* divide by 8192 = 65536/8 */
        atten = neg_db_eighths;
        if (atten > 816) atten = 816;
    }
    InterlockedExchange(&g_vol_atten, (LONG)atten);
    InterlockedExchange(&g_vol_dirty, 1);
}

void elish_sound_close(void)
{
    elish_sound_stop_capture();
    elish_sound_stop_playback();
    elish_speaker_shutdown();
    g_did_speaker_warmup = FALSE;
    BOOLEAN adsp_ok = TRUE;
    if (g_stream_open) { if (!apr_cmd("ASM CLOSE", APR_SVC_ASM, STREAM_PORT, ASM_CMD_CLOSE, NULL, 0, 0, NULL)) adsp_ok = FALSE; g_stream_open = FALSE; }
    if (g_copp_open)   { if (adsp_ok && !apr_cmd("ADM CLOSE", APR_SVC_ADM, (u16)g_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL)) adsp_ok = FALSE; g_copp_open = FALSE; }
    if (g_mapped)      { u32 h = g_map_handle; if (adsp_ok && !apr_cmd("ASM UNMAP", APR_SVC_ASM, 0, ASM_CMD_UNMAP, &h, sizeof(h), 0, NULL)) adsp_ok = FALSE; g_mapped = FALSE; }
    if (g_afe_on)      { u16 st[2] = { AFE_PORT_TERT_MI2S, 0 }; if (adsp_ok && !apr_cmd("AFE STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL)) adsp_ok = FALSE; g_afe_on = FALSE; }
    if (adsp_ok && g_mic_h_dcodec) { struct { u32 id, h; } d = { AFE_HW_DCODEC_BLOCK, g_mic_h_dcodec }; elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_DEVOTE, &d, sizeof(d), 0, NULL); }
    if (adsp_ok && g_mic_h_macro)  { struct { u32 id, h; } d = { AFE_HW_MACRO_BLOCK,  g_mic_h_macro  }; elish_adsp_apr(APR_SVC_AFE, 0, 0, AFE_CMD_HW_DEVOTE, &d, sizeof(d), 0, NULL); }
    g_mic_h_dcodec = 0; g_mic_h_macro = 0;
    pins_disable();
    if (g_cap_stream_open) { if (adsp_ok) apr_cmd("ASM CAP CLOSE", APR_SVC_ASM, STREAM_PORT_CAP, ASM_CMD_CLOSE, NULL, 0, 0, NULL); g_cap_stream_open = FALSE; }
    if (g_cap_copp_open)   { if (adsp_ok) apr_cmd("ADM CAP CLOSE", APR_SVC_ADM, (u16)g_cap_copp, ADM_CMD_CLOSE_V5, NULL, 0, 0, NULL); g_cap_copp_open = FALSE; }
    if (g_cap_mapped)      { u32 h = g_cap_map_handle; if (adsp_ok) apr_cmd("ASM CAP UNMAP", APR_SVC_ASM, 0, ASM_CMD_UNMAP, &h, sizeof(h), 0, NULL); g_cap_mapped = FALSE; }
    if (g_cap_afe_on)      { u16 st[2] = { g_cap_port, 0 }; if (adsp_ok) apr_cmd("AFE CAP STOP", APR_SVC_AFE, 0, AFE_CMD_STOP, st, sizeof(st), 0, NULL); g_cap_afe_on = FALSE; }
    g_mic_ready = FALSE;
    if (g_cap_dma_va) { MmFreeContiguousMemorySpecifyCache(g_cap_dma_va, 49152u, MmNonCached); g_cap_dma_va = NULL; }
    if (g_dma_va) { MmFreeContiguousMemorySpecifyCache(g_dma_va, BUFFER_BYTES, MmNonCached); g_dma_va = NULL; }
    elish_adsp_stop();
    g_hw_open = FALSE;
}
