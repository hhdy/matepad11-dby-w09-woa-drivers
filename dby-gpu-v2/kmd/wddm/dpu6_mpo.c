/*
 * dpu6_mpo.c - SM8250 DPU 6.0 (DPU 6.2-class) Real Multi-Plane Hardware MPO3 Engine
 */
#include "dpu6_mpo.h"

static __forceinline ULONG DpuRd(volatile UCHAR *b, ULONG o)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(b + o));
}

static __forceinline VOID DpuWr(volatile UCHAR *b, ULONG o, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v);
}

typedef struct _DPU6_PIPE_DESC {
    UCHAR   CtlRegIdx;      /* 0=CTL_LAYER, 2=CTL_LAYER_EXT2 */
    UCHAR   CtlShift;
    UCHAR   CtlExtShift;
    UCHAR   FetchBit;
    ULONG   FlushBit;
} DPU6_PIPE_DESC;

static const DPU6_PIPE_DESC kDpu6Pipes[DPU6_MPO_MAX_PIPES] = {
    /* 0: VIG0 */ { 0u,  0u,  0u, 16u, DPU6_FLUSH_VIG0 },
    /* 1: VIG1 */ { 0u,  3u,  2u, 17u, DPU6_FLUSH_VIG1 },
    /* 2: DMA0 */ { 0u, 18u, 16u,  0u, DPU6_FLUSH_DMA0 },
    /* 3: DMA1 */ { 0u, 21u, 18u,  1u, DPU6_FLUSH_DMA1 },
    /* 4: DMA2 */ { 2u,  0u,  0u,  2u, DPU6_FLUSH_DMA2 },
    /* 5: DMA3 */ { 2u,  4u,  0u,  3u, DPU6_FLUSH_DMA3 },
};

static VOID Dpu6StagePipe(ULONG ctlLayer[3], ULONG pipeIdx, ULONG stageIdx)
{
    const DPU6_PIPE_DESC *d = &kDpu6Pipes[pipeIdx];
    ULONG stageVal = stageIdx + 2u; /* 0=NONE, 1=STAGE_BASE, 2=DPU_STAGE_0, 3=STAGE_1, 4=STAGE_2 */

    if (d->CtlRegIdx == 0u) {
        ctlLayer[0] |= (stageVal & 0x7u) << d->CtlShift;
        ctlLayer[1] |= ((stageVal >> 3) & 0x3u) << d->CtlExtShift;
    } else {
        ctlLayer[2] |= (stageVal & 0xFu) << d->CtlShift;
    }
}

typedef struct _DPU6_CSC10_CFG {
    ULONG mv[9];
    ULONG pre_bv[3];
    ULONG post_bv[3];
    ULONG pre_lv[6];
    ULONG post_lv[6];
} DPU6_CSC10_CFG;

static const DPU6_CSC10_CFG kDpu6Csc10_601L = {
    { 0x00012A00u, 0x00000000u, 0x00019880u,
      0x00012A00u, 0xFFFF9B80u, 0xFFFF3000u,
      0x00012A00u, 0x00020480u, 0x00000000u },
    { 0xFFC0u, 0xFE00u, 0xFE00u },
    { 0x0000u, 0x0000u, 0x0000u },
    { 0x0040u, 0x03ACu, 0x0040u, 0x03C0u, 0x0040u, 0x03C0u },
    { 0x0000u, 0x03FFu, 0x0000u, 0x03FFu, 0x0000u, 0x03FFu },
};

static const DPU6_CSC10_CFG kDpu6Csc10_709L = {
    { 0x00012A00u, 0x00000000u, 0x0001CB00u,
      0x00012A00u, 0xFFFFC980u, 0xFFFF7780u,
      0x00012A00u, 0x00021D00u, 0x00000000u },
    { 0xFFC0u, 0xFE00u, 0xFE00u },
    { 0x0000u, 0x0000u, 0x0000u },
    { 0x0040u, 0x03ACu, 0x0040u, 0x03C0u, 0x0040u, 0x03C0u },
    { 0x0000u, 0x03FFu, 0x0000u, 0x03FFu, 0x0000u, 0x03FFu },
};

static const DPU6_CSC10_CFG kDpu6Csc10_709F = {
    { 0x00010000u, 0x00000000u, 0x00019300u,
      0x00010000u, 0xFFFFD000u, 0xFFFF8800u,
      0x00010000u, 0x0001DB00u, 0x00000000u },
    { 0x0000u, 0xFE00u, 0xFE00u },
    { 0x0000u, 0x0000u, 0x0000u },
    { 0x0000u, 0x03FFu, 0x0000u, 0x03FFu, 0x0000u, 0x03FFu },
    { 0x0000u, 0x03FFu, 0x0000u, 0x03FFu, 0x0000u, 0x03FFu },
};

static VOID Dpu6WriteCsc10(volatile UCHAR *vig, ULONG cscMode)
{
    const DPU6_CSC10_CFG *cfg;
    ULONG b = DPU6_VIG_CSC10_COEFF_OFF;

    if (vig == NULL) {
        return;
    }
    if (cscMode == DPU6_CSC_NONE) {
        DpuWr(vig, DPU6_VIG_CSC10_OP_MODE, 0u);
        return;
    }
    cfg = (cscMode == DPU6_CSC_601L) ? &kDpu6Csc10_601L :
          (cscMode == DPU6_CSC_709F) ? &kDpu6Csc10_709F : &kDpu6Csc10_709L;

    DpuWr(vig, b + 0x00u, ((cfg->mv[0] >> 7) & 0x1FFFu) | (((cfg->mv[1] >> 7) & 0x1FFFu) << 16));
    DpuWr(vig, b + 0x04u, ((cfg->mv[2] >> 7) & 0x1FFFu) | (((cfg->mv[3] >> 7) & 0x1FFFu) << 16));
    DpuWr(vig, b + 0x08u, ((cfg->mv[4] >> 7) & 0x1FFFu) | (((cfg->mv[5] >> 7) & 0x1FFFu) << 16));
    DpuWr(vig, b + 0x0Cu, ((cfg->mv[6] >> 7) & 0x1FFFu) | (((cfg->mv[7] >> 7) & 0x1FFFu) << 16));
    DpuWr(vig, b + 0x10u, ((cfg->mv[8] >> 7) & 0x1FFFu));
    DpuWr(vig, b + 0x14u, (cfg->pre_lv[0] << 16) | cfg->pre_lv[1]);
    DpuWr(vig, b + 0x18u, (cfg->pre_lv[2] << 16) | cfg->pre_lv[3]);
    DpuWr(vig, b + 0x1Cu, (cfg->pre_lv[4] << 16) | cfg->pre_lv[5]);
    DpuWr(vig, b + 0x20u, (cfg->post_lv[0] << 16) | cfg->post_lv[1]);
    DpuWr(vig, b + 0x24u, (cfg->post_lv[2] << 16) | cfg->post_lv[3]);
    DpuWr(vig, b + 0x28u, (cfg->post_lv[4] << 16) | cfg->post_lv[5]);
    DpuWr(vig, b + 0x2Cu, cfg->pre_bv[0]);
    DpuWr(vig, b + 0x30u, cfg->pre_bv[1]);
    DpuWr(vig, b + 0x34u, cfg->pre_bv[2]);
    DpuWr(vig, b + 0x38u, cfg->post_bv[0]);
    DpuWr(vig, b + 0x3Cu, cfg->post_bv[1]);
    DpuWr(vig, b + 0x40u, cfg->post_bv[2]);
    DpuWr(vig, DPU6_VIG_CSC10_OP_MODE, 0x3u);
}

static VOID Dpu6EncodeFormat(
    const DPU6_MPO_HW *hw,
    ULONG d3dFmt,
    BOOLEAN alphaBlend,
    ULONG *outFmt,
    ULONG *outUnpack)
{
    if (d3dFmt == DPU6_FMT_NV12) {
        *outFmt = DPU6_HW_FMT_NV12;
        *outUnpack = DPU6_HW_UNPACK_NV12;
        return;
    }
    /* Start from boot-verified VIG0 32-bit BGRA/BGRX format & unpack pattern.
     * In DPU SSPP_SRC_FORMAT: bit 8 = ALPHA_ENABLE.
     * In SSPP_SRC_UNPACK: bytes [C3:C2:C1:C0] select component order (BGRA vs RGBA). */
    ULONG fmt = hw->BootVigFormat;
    ULONG unpack = hw->BootVigUnpack;

    if (alphaBlend) {
        fmt |= (1u << 8);
    } else {
        fmt &= ~(1u << 8);
    }
    if (d3dFmt == DPU6_FMT_A8B8G8R8 || d3dFmt == DPU6_FMT_X8B8G8R8) {
        /* Swap R (C2) and B (C0) in unpack pattern relative to BGRA */
        ULONG c0 = (unpack >> 0) & 0xFFu;
        ULONG c1 = (unpack >> 8) & 0xFFu;
        ULONG c2 = (unpack >> 16) & 0xFFu;
        ULONG c3 = (unpack >> 24) & 0xFFu;
        unpack = c2 | (c1 << 8) | (c0 << 16) | (c3 << 24);
    }
    *outFmt = fmt;
    *outUnpack = unpack;
}

BOOLEAN Dpu6MpoInit(
    DPU6_MPO_HW *hw,
    volatile UCHAR *ctlBase,
    const ULONG *ctlOffsets,
    ULONG ctlCount,
    volatile UCHAR *vig0,
    volatile UCHAR *vig1,
    ULONG panelW,
    ULONG panelH,
    DPU6_LOG_FN logFn)
{
    static const ULONG kSsppOffs[4] = {
        DPU6_SSPP_DMA0_OFF, DPU6_SSPP_DMA1_OFF, DPU6_SSPP_DMA2_OFF, DPU6_SSPP_DMA3_OFF
    };
    PHYSICAL_ADDRESS pa;
    ULONG i, c0;

    if (hw == NULL || ctlBase == NULL || ctlOffsets == NULL || ctlCount == 0u ||
        vig0 == NULL || vig1 == NULL || panelW < 2u || panelH < 2u) {
        return FALSE;
    }
    RtlZeroMemory(hw, sizeof(*hw));
    hw->PanelW = panelW;
    hw->PanelH = panelH;
    hw->CtlBase = ctlBase;
    hw->CtlCount = (ctlCount > 2u) ? 2u : ctlCount;
    for (i = 0; i < hw->CtlCount; i++) {
        hw->CtlOffsets[i] = ctlOffsets[i];
    }
    hw->Sspp[0] = vig0;
    hw->Sspp[1] = vig1;

    pa.QuadPart = (LONGLONG)(DPU6_MDP_BASE_PA + DPU6_LM0_OFF);
    hw->Lm0 = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)(DPU6_MDP_BASE_PA + DPU6_LM1_OFF);
    hw->Lm1 = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (hw->Lm0 == NULL || hw->Lm1 == NULL) {
        Dpu6MpoCleanup(hw);
        return FALSE;
    }

    pa.QuadPart = (LONGLONG)(DPU6_MDP_BASE_PA + DPU6_SSPP_VIG0_OFF);
    hw->VigExt[0] = (volatile UCHAR *)MmMapIoSpaceEx(pa, 2u * PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)(DPU6_MDP_BASE_PA + DPU6_SSPP_VIG1_OFF);
    hw->VigExt[1] = (volatile UCHAR *)MmMapIoSpaceEx(pa, 2u * PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (hw->VigExt[0] == NULL || hw->VigExt[1] == NULL) {
        Dpu6MpoCleanup(hw);
        return FALSE;
    }

    for (i = 0; i < 4u; i++) {
        pa.QuadPart = (LONGLONG)(DPU6_MDP_BASE_PA + kSsppOffs[i]);
        hw->Sspp[2u + i] = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (hw->Sspp[2u + i] == NULL) {
            Dpu6MpoCleanup(hw);
            return FALSE;
        }
    }

    /* Capture exact boot-configured CTL/VIG0/LM0/LM1 state */
    c0 = hw->CtlOffsets[0];
    hw->BootCtlLayer0 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_LM0);
    hw->BootCtlLayer1 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_LM1);
    hw->BootCtlExt0 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_EXT_LM0);
    hw->BootCtlExt1 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_EXT_LM1);
    hw->BootCtlExt2_0 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_EXT2_LM0);
    hw->BootCtlExt2_1 = DpuRd(ctlBase, c0 + DPU6_CTL_LAYER_EXT2_LM1);
    hw->BootFetchActive = DpuRd(ctlBase, c0 + DPU6_CTL_FETCH_PIPE_ACT);

    hw->BootVigFormat = DpuRd(vig0, DPU6_SSPP_SRC_FORMAT);
    hw->BootVigUnpack = DpuRd(vig0, DPU6_SSPP_SRC_UNPACK);
    hw->BootVigOpMode = DpuRd(vig0, DPU6_SSPP_SRC_OP_MODE);
    hw->BootDangerLut = DpuRd(vig0, DPU6_SSPP_DANGER_LUT);
    hw->BootSafeLut = DpuRd(vig0, DPU6_SSPP_SAFE_LUT);
    hw->BootQosCtrl = DpuRd(vig0, DPU6_SSPP_QOS_CTRL);
    hw->BootCreqLut0 = DpuRd(vig0, DPU6_SSPP_CREQ_LUT_0);
    hw->BootCreqLut1 = DpuRd(vig0, DPU6_SSPP_CREQ_LUT_1);
    hw->BootCdpCntl = DpuRd(vig0, DPU6_SSPP_CDP_CNTL);

    hw->BootLm0OpMode = DpuRd(hw->Lm0, DPU6_LM_OP_MODE);
    hw->BootLm1OpMode = DpuRd(hw->Lm1, DPU6_LM_OP_MODE);
    hw->BootLm0OutSize = DpuRd(hw->Lm0, DPU6_LM_OUT_SIZE);
    hw->BootLm1OutSize = DpuRd(hw->Lm1, DPU6_LM_OUT_SIZE);
    hw->BootLm0Border = DpuRd(hw->Lm0, DPU6_LM_BORDER_COLOR_0);
    hw->BootLm1Border = DpuRd(hw->Lm1, DPU6_LM_BORDER_COLOR_0);
    hw->BootLm0Stage0Op = DpuRd(hw->Lm0, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_OP);
    hw->BootLm0Stage0Alpha = DpuRd(hw->Lm0, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_ALPHA);
    hw->BootLm1Stage0Op = DpuRd(hw->Lm1, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_OP);
    hw->BootLm1Stage0Alpha = DpuRd(hw->Lm1, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_ALPHA);

    /* Pre-seed DMA0..DMA3 QoS/CDP LUTs from boot VIG0 so secondary planes never underrun @ 120 Hz */
    for (i = 2u; i < DPU6_MPO_MAX_PIPES; i++) {
        DpuWr(hw->Sspp[i], DPU6_SSPP_DANGER_LUT, hw->BootDangerLut);
        DpuWr(hw->Sspp[i], DPU6_SSPP_SAFE_LUT, hw->BootSafeLut);
        DpuWr(hw->Sspp[i], DPU6_SSPP_QOS_CTRL, hw->BootQosCtrl);
        DpuWr(hw->Sspp[i], DPU6_SSPP_CREQ_LUT_0, hw->BootCreqLut0);
        DpuWr(hw->Sspp[i], DPU6_SSPP_CREQ_LUT_1, hw->BootCreqLut1);
        DpuWr(hw->Sspp[i], DPU6_SSPP_CDP_CNTL, hw->BootCdpCntl);
    }

    hw->Initialized = TRUE;
    hw->MultiPlaneEngaged = FALSE;
    if (logFn != NULL) {
        logFn("dpu6_mpo: init ok, boot ctl_layer0 / fetch", ((ULONG64)hw->BootCtlLayer0 << 32) | hw->BootFetchActive);
        logFn("dpu6_mpo: boot vig0 fmt / unpack", ((ULONG64)hw->BootVigFormat << 32) | hw->BootVigUnpack);
    }
    return TRUE;
}

VOID Dpu6MpoCleanup(DPU6_MPO_HW *hw)
{
    ULONG i;
    if (hw == NULL) {
        return;
    }
    if (hw->Lm0 != NULL) {
        MmUnmapIoSpace((PVOID)hw->Lm0, PAGE_SIZE);
        hw->Lm0 = NULL;
    }
    if (hw->Lm1 != NULL) {
        MmUnmapIoSpace((PVOID)hw->Lm1, PAGE_SIZE);
        hw->Lm1 = NULL;
    }
    for (i = 0u; i < 2u; i++) {
        if (hw->VigExt[i] != NULL) {
            MmUnmapIoSpace((PVOID)hw->VigExt[i], 2u * PAGE_SIZE);
            hw->VigExt[i] = NULL;
        }
    }
    for (i = 2u; i < DPU6_MPO_MAX_PIPES; i++) {
        if (hw->Sspp[i] != NULL) {
            MmUnmapIoSpace((PVOID)hw->Sspp[i], PAGE_SIZE);
            hw->Sspp[i] = NULL;
        }
    }
    hw->MultiPlaneEngaged = FALSE;
    hw->LastFlushMask = 0u;
    hw->Initialized = FALSE;
}

static VOID Dpu6ProgramPipe(
    const DPU6_MPO_HW *hw,
    ULONG pipeIdx,
    ULONG iova,
    ULONG uvIova,
    ULONG pitch,
    ULONG uvPitch,
    ULONG format,
    ULONG cscMode,
    BOOLEAN alphaBlend,
    ULONG srcX, ULONG srcY, ULONG srcW, ULONG srcH,
    ULONG dstX, ULONG dstY, ULONG dstW, ULONG dstH,
    LONG phaseInitYh,
    ULONG peLrY,
    ULONG peLrUv)
{
    volatile UCHAR *s = (pipeIdx < 2u && hw->VigExt[pipeIdx] != NULL) ? hw->VigExt[pipeIdx] : hw->Sspp[pipeIdx];
    BOOLEAN isYuv = (format == DPU6_FMT_NV12) ? TRUE : FALSE;
    BOOLEAN scaled = (srcW != dstW || srcH != dstH) ? TRUE : FALSE;
    ULONG fmtReg = 0u, unpackReg = 0u;
    ULONG ystride0 = isYuv ? (((uvPitch ? uvPitch : pitch) & 0xFFFFu) << 16) | (pitch & 0xFFFFu) : (pitch & 0xFFFFu);
    ULONG reqY = ((srcH & 0xFFFFu) << 16) | (srcW & 0xFFFFu);
    ULONG reqUv = isYuv ? ((((srcH / 2u) & 0xFFFFu) << 16) | ((srcW / 2u) & 0xFFFFu)) : reqY;

    Dpu6EncodeFormat(hw, format, alphaBlend, &fmtReg, &unpackReg);
    DpuWr(s, DPU6_SSPP_SRC_SIZE, reqY);
    DpuWr(s, DPU6_SSPP_SRC_XY, ((srcY & 0xFFFFu) << 16) | (srcX & 0xFFFFu));
    DpuWr(s, DPU6_SSPP_OUT_SIZE, ((dstH & 0xFFFFu) << 16) | (dstW & 0xFFFFu));
    DpuWr(s, DPU6_SSPP_OUT_XY, ((dstY & 0xFFFFu) << 16) | (dstX & 0xFFFFu));
    DpuWr(s, DPU6_SSPP_SRC0_ADDR, iova);
    DpuWr(s, DPU6_SSPP_SRC1_ADDR, isYuv ? uvIova : 0u);
    DpuWr(s, DPU6_SSPP_SRC_YSTRIDE0, ystride0);
    DpuWr(s, DPU6_SSPP_SRC_YSTRIDE1, 0u);
    DpuWr(s, DPU6_SSPP_SRC_FORMAT, fmtReg);
    DpuWr(s, DPU6_SSPP_SRC_UNPACK, unpackReg);
    DpuWr(s, DPU6_SSPP_SRC_OP_MODE, (isYuv || scaled) ? (1u << 31) : hw->BootVigOpMode);
    /* Always write PE_* (with Dual-LM seam PE_LR when scaled) and clear SRC2/SRC3. */
    DpuWr(s, DPU6_SSPP_PE_C0_LR, peLrY);
    DpuWr(s, DPU6_SSPP_PE_C0_TB, 0u);
    DpuWr(s, DPU6_SSPP_PE_C0_REQ, reqY);
    DpuWr(s, DPU6_SSPP_PE_C1C2_LR, peLrUv);
    DpuWr(s, DPU6_SSPP_PE_C1C2_TB, 0u);
    DpuWr(s, DPU6_SSPP_PE_C1C2_REQ, reqUv);
    DpuWr(s, DPU6_SSPP_PE_C3_LR, peLrY);
    DpuWr(s, DPU6_SSPP_PE_C3_TB, 0u);
    DpuWr(s, DPU6_SSPP_PE_C3_REQ, reqY);
    DpuWr(s, 0x1Cu, 0u);  /* SRC2_ADDR */
    DpuWr(s, 0x20u, 0u);  /* SRC3_ADDR */
    DpuWr(s, 0xB4u, 0u);  /* DECIMATION */
    DpuWr(s, 0x170u, 0u); /* MULTIRECT */

    if (pipeIdx < 2u && hw->VigExt[pipeIdx] != NULL) {
        ULONG q = DPU6_VIG_QSEED_BASE;
        ULONG opMode = (1u << 14); /* 8-bit RGB/NV12 */
        if (alphaBlend) {
            opMode |= (1u << 10) | (1u << 29);
        }
        if (isYuv || scaled) {
            ULONG stepYh = (ULONG)((((ULONG64)srcW) << 21) / (ULONG64)(dstW ? dstW : 1u));
            ULONG stepYv = (ULONG)((((ULONG64)srcH) << 21) / (ULONG64)(dstH ? dstH : 1u));
            ULONG hsub = isYuv ? 2u : 1u;
            ULONG vsub = isYuv ? 2u : 1u;
            LONG phaseInitUh = isYuv ? (phaseInitYh / 2) : phaseInitYh;
            opMode |= (1u << 0) | (3u << 16) | (1u << 31); /* enable | DPU_SCALE_BIL | blend_cfg */
            if (isYuv) {
                opMode |= (1u << 12) | (3u << 24);
            }
            DpuWr(s, q + DPU6_QSEED_PHASE_INIT_YH, (ULONG)phaseInitYh);
            DpuWr(s, q + DPU6_QSEED_PHASE_INIT_YV, 0u);
            DpuWr(s, q + DPU6_QSEED_PHASE_INIT_UH, (ULONG)phaseInitUh);
            DpuWr(s, q + DPU6_QSEED_PHASE_INIT_UV, 0u);
            DpuWr(s, q + DPU6_QSEED_PHASE_STEP_YH, stepYh & 0xFFFFFFu);
            DpuWr(s, q + DPU6_QSEED_PHASE_STEP_YV, stepYv & 0xFFFFFFu);
            DpuWr(s, q + DPU6_QSEED_PHASE_STEP_UH, (stepYh / hsub) & 0xFFFFFFu);
            DpuWr(s, q + DPU6_QSEED_PHASE_STEP_UV, (stepYv / vsub) & 0xFFFFFFu);
            DpuWr(s, q + DPU6_QSEED_PRELOAD, 0x02040204u);
            DpuWr(s, q + DPU6_QSEED_SRC_Y_RGB, reqY);
            DpuWr(s, q + DPU6_QSEED_SRC_UV, reqUv);
            DpuWr(s, q + DPU6_QSEED_DST_SIZE, ((dstH & 0xFFFFu) << 16) | (dstW & 0xFFFFu));
        }
        DpuWr(s, q + DPU6_QSEED_OP_MODE, opMode);
        Dpu6WriteCsc10(s, isYuv ? (cscMode ? cscMode : DPU6_CSC_709L) : DPU6_CSC_NONE);
    }
}

BOOLEAN Dpu6MpoCommitPlanes(
    DPU6_MPO_HW *hw,
    const DPU6_MPO_PLANE *planes,
    ULONG planeCount)
{
    ULONG halfW, i, c;
    ULONG order[DPU6_MPO_MAX_PLANES];
    ULONG visCount = 0u;
    ULONG ctlLm0[3] = { DPU6_CTL_BORDER_OUT, 0u, 0u };
    ULONG ctlLm1[3] = { DPU6_CTL_BORDER_OUT, 0u, 0u };
    ULONG fetchAct = 0u;
    ULONG lmColor3Mask = 0u;
    ULONG flushMask = DPU6_FLUSH_LM0 | DPU6_FLUSH_LM1 | DPU6_FLUSH_CTL;

    if (hw == NULL || !hw->Initialized || planes == NULL || planeCount == 0u || planeCount > DPU6_MPO_MAX_PLANES) {
        return FALSE;
    }

    /* Collect enabled planes ordered bottom-to-top (highest LayerIndex = Stage 0, LayerIndex 0 = top-most) */
    for (i = 0u; i < planeCount; i++) {
        const DPU6_MPO_PLANE *cp = &planes[i];
        LONG sw, sh, dw, dh;
        if (!cp->Enabled || cp->Iova == 0u) {
            continue;
        }
        if (cp->SrcL < 0 || cp->SrcT < 0 || cp->DstL < 0 || cp->DstT < 0 ||
            cp->SrcR <= cp->SrcL || cp->SrcB <= cp->SrcT ||
            cp->DstR <= cp->DstL || cp->DstB <= cp->DstT ||
            (ULONG)cp->DstR > hw->PanelW || (ULONG)cp->DstB > hw->PanelH ||
            cp->Pitch == 0u || cp->Pitch > 65535u) {
            return FALSE;
        }
        if (cp->Format == DPU6_FMT_NV12 && cp->UvIova == 0u) {
            return FALSE;
        }
        sw = cp->SrcR - cp->SrcL;
        sh = cp->SrcB - cp->SrcT;
        dw = cp->DstR - cp->DstL;
        dh = cp->DstB - cp->DstT;
        if (dw > sw * 8 || dh > sh * 8 || sw > dw * 4 || sh > dh * 4) {
            return FALSE;
        }
        order[visCount++] = i;
    }
    if (visCount == 0u) {
        return FALSE;
    }
    for (i = 0u; i + 1u < visCount; i++) {
        ULONG j;
        for (j = i + 1u; j < visCount; j++) {
            if (planes[order[i]].LayerIndex < planes[order[j]].LayerIndex) {
                ULONG tmp = order[i];
                order[i] = order[j];
                order[j] = tmp;
            }
        }
    }

    halfW = hw->PanelW / 2u;

    /* Fast path 1: single full-screen 1:1 RGB plane -> identical to boot VIG0+VIG1 */
    if (visCount == 1u &&
        planes[order[0]].Format != DPU6_FMT_NV12 &&
        planes[order[0]].DstL == 0 && planes[order[0]].DstT == 0 &&
        (ULONG)planes[order[0]].DstR == hw->PanelW && (ULONG)planes[order[0]].DstB == hw->PanelH &&
        planes[order[0]].SrcL == 0 && planes[order[0]].SrcT == 0 &&
        (ULONG)planes[order[0]].SrcR == hw->PanelW && (ULONG)planes[order[0]].SrcB == hw->PanelH) {
        Dpu6MpoRestoreSinglePlane(hw, planes[order[0]].Iova);
        hw->CommitsSingle++;
        return TRUE;
    }

    /* Fast path 2 (0x054A D-H4): Address-only iFlip when multi-plane layout is unchanged */
    if (hw->MultiPlaneEngaged && visCount == hw->LastPlaneCount) {
        BOOLEAN sameLayout = TRUE;
        for (i = 0u; i < visCount; i++) {
            const DPU6_MPO_PLANE *a = &planes[order[i]];
            const DPU6_MPO_PLANE *b = &hw->LastPlanes[i];
            if (a->LayerIndex != b->LayerIndex || a->Format != b->Format ||
                a->Pitch != b->Pitch || a->UvPitch != b->UvPitch ||
                a->AlphaBlend != b->AlphaBlend || a->CscMode != b->CscMode ||
                a->SrcL != b->SrcL || a->SrcT != b->SrcT || a->SrcR != b->SrcR || a->SrcB != b->SrcB ||
                a->DstL != b->DstL || a->DstT != b->DstT || a->DstR != b->DstR || a->DstB != b->DstB) {
                sameLayout = FALSE;
                break;
            }
        }
        if (sameLayout) {
            ULONG fastFlush = 0u;
            for (i = 0u; i < visCount; i++) {
                const DPU6_MPO_PLANE *p = &planes[order[i]];
                ULONG pmask = hw->LastPipeMask[i];
                ULONG pi;
                for (pi = 0u; pi < DPU6_MPO_MAX_PIPES; pi++) {
                    if ((pmask & (1u << pi)) != 0u) {
                        volatile UCHAR *s = (pi < 2u && hw->VigExt[pi] != NULL) ? hw->VigExt[pi] : hw->Sspp[pi];
                        DpuWr(s, DPU6_SSPP_SRC0_ADDR, p->Iova);
                        if (p->Format == DPU6_FMT_NV12) {
                            DpuWr(s, DPU6_SSPP_SRC1_ADDR, p->UvIova);
                        }
                        fastFlush |= kDpu6Pipes[pi].FlushBit;
                    }
                }
                hw->LastPlanes[i].Iova = p->Iova;
                hw->LastPlanes[i].UvIova = p->UvIova;
            }
            if (fastFlush != 0u) {
                KeMemoryBarrier();
                for (c = 0u; c < hw->CtlCount; c++) {
                    DpuWr(hw->CtlBase, hw->CtlOffsets[c] + DPU6_CTL_FLUSH, fastFlush);
                }
            }
            hw->CommitsFastFlip++;
            return TRUE;
        }
    }

    /* Assign Pair 0 (VIG0+VIG1) strictly to any NV12 or scaled plane; reject 2nd VIG requirement cleanly. */
    ULONG vigOwner = 0u;
    ULONG vigNeedCount = 0u;
    BOOLEAN anyYuv = FALSE, anyScaled = FALSE;
    for (i = 0u; i < visCount; i++) {
        const DPU6_MPO_PLANE *p = &planes[order[i]];
        BOOLEAN pYuv = (p->Format == DPU6_FMT_NV12) ? TRUE : FALSE;
        BOOLEAN pSc = ((p->SrcR - p->SrcL) != (p->DstR - p->DstL) ||
                       (p->SrcB - p->SrcT) != (p->DstB - p->DstT)) ? TRUE : FALSE;
        if (pYuv || pSc) {
            if (vigNeedCount == 0u) {
                vigOwner = i;
            }
            vigNeedCount++;
            if (pYuv) anyYuv = TRUE;
            if (pSc) anyScaled = TRUE;
        }
    }
    if (vigNeedCount > 1u) {
        return FALSE;
    }

    /* Program each visible plane onto Pair 0 (VIG0+VIG1), Pair 1 (DMA0+DMA1), Pair 2 (DMA2+DMA3) */
    ULONG nextDmaPair = 1u;
    for (i = 0u; i < visCount; i++) {
        const DPU6_MPO_PLANE *p = &planes[order[i]];
        ULONG pairIdx = (i == vigOwner) ? 0u : nextDmaPair++;
        ULONG leftPipe = pairIdx * 2u;
        ULONG rightPipe = leftPipe + 1u;
        ULONG srcX = (ULONG)p->SrcL;
        ULONG srcY = (ULONG)p->SrcT;
        ULONG srcW = (ULONG)(p->SrcR - p->SrcL);
        ULONG srcH = (ULONG)(p->SrcB - p->SrcT);
        ULONG dstX = (ULONG)p->DstL;
        ULONG dstY = (ULONG)p->DstT;
        ULONG dstW = (ULONG)(p->DstR - p->DstL);
        ULONG dstH = (ULONG)(p->DstB - p->DstT);
        BOOLEAN isOpaqueFmt = (p->Format == DPU6_FMT_X8R8G8B8 || p->Format == DPU6_FMT_X8B8G8R8 || p->Format == DPU6_FMT_NV12);
        BOOLEAN effAlpha = (p->AlphaBlend && !isOpaqueFmt && i != 0u) ? TRUE : FALSE;
        ULONG blendOp = effAlpha ? DPU6_BLEND_OP_PREMULTI : DPU6_BLEND_OP_OPAQUE;
        ULONG stageOff = DPU6_LM_STAGE0_BASE + i * DPU6_LM_STAGE_STRIDE;

        /* Program blend stage on both LM_0 and LM_1 */
        lmColor3Mask |= (1u << (i + 1u)); /* BIT(DPU_STAGE_0 + i) */
        DpuWr(hw->Lm0, stageOff + DPU6_LM_BLEND_OP, blendOp);
        DpuWr(hw->Lm0, stageOff + DPU6_LM_BLEND_ALPHA, DPU6_BLEND_ALPHA_OPAQUE);
        DpuWr(hw->Lm1, stageOff + DPU6_LM_BLEND_OP, blendOp);
        DpuWr(hw->Lm1, stageOff + DPU6_LM_BLEND_ALPHA, DPU6_BLEND_ALPHA_OPAQUE);

        if (dstX < halfW && (dstX + dstW) > halfW) {
            /* Crosses Dual-LM seam (x = halfW): split cleanly across leftPipe (LM_0) and rightPipe (LM_1) */
            ULONG leftDstW = halfW - dstX;
            ULONG rightDstW = dstW - leftDstW;
            ULONG leftSrcW = (srcW == dstW) ? leftDstW : (ULONG)(((ULONG64)srcW * leftDstW) / dstW);
            if (p->Format == DPU6_FMT_NV12) {
                if (srcW < 4u) {
                    return FALSE;
                }
                leftSrcW &= ~1u;
                if (leftSrcW < 2u) leftSrcW = 2u;
                if (leftSrcW >= srcW) leftSrcW = (srcW - 2u) & ~1u;
                if (leftSrcW < 2u || (srcW - leftSrcW) < 2u) {
                    return FALSE;
                }
            }
            ULONG rightSrcW = srcW - leftSrcW;
            LONG rightPhaseYh = 0;
            ULONG leftPeLrY = 0u, rightPeLrY = 0u;
            ULONG leftPeLrUv = 0u, rightPeLrUv = 0u;
            if (srcW != dstW) {
                /* 0x054A (D-H5): Dual-LM QSEED3L subpixel phase continuation + PE_LR seam guard */
                ULONG fullStepYh = (ULONG)((((ULONG64)srcW) << 21) / (ULONG64)(dstW ? dstW : 1u));
                LONG64 exactPos = (LONG64)leftDstW * (LONG64)fullStepYh;
                LONG64 intPos = ((LONG64)leftSrcW) << 21;
                rightPhaseYh = (LONG)(exactPos - intPos);
                leftPeLrY = (1u << 16);   /* +1px right overfetch on left pipe */
                rightPeLrY = 1u;          /* +1px left overfetch on right pipe */
                if (p->Format == DPU6_FMT_NV12) {
                    leftPeLrUv = (1u << 16);
                    rightPeLrUv = 1u;
                }
            }

            Dpu6ProgramPipe(hw, leftPipe, p->Iova, p->UvIova, p->Pitch, p->UvPitch,
                            p->Format, p->CscMode, effAlpha,
                            srcX, srcY, leftSrcW, srcH, dstX, dstY, leftDstW, dstH,
                            0, leftPeLrY, leftPeLrUv);
            Dpu6StagePipe(ctlLm0, leftPipe, i);
            fetchAct |= (1u << kDpu6Pipes[leftPipe].FetchBit);
            flushMask |= kDpu6Pipes[leftPipe].FlushBit;

            Dpu6ProgramPipe(hw, rightPipe, p->Iova, p->UvIova, p->Pitch, p->UvPitch,
                            p->Format, p->CscMode, effAlpha,
                            srcX + leftSrcW, srcY, rightSrcW, srcH, 0u, dstY, rightDstW, dstH,
                            rightPhaseYh, rightPeLrY, rightPeLrUv);
            Dpu6StagePipe(ctlLm1, rightPipe, i);
            fetchAct |= (1u << kDpu6Pipes[rightPipe].FetchBit);
            flushMask |= kDpu6Pipes[rightPipe].FlushBit;
            hw->LastPipeMask[i] = (1u << leftPipe) | (1u << rightPipe);
        } else if (dstX < halfW) {
            /* Purely on left LM_0 */
            Dpu6ProgramPipe(hw, leftPipe, p->Iova, p->UvIova, p->Pitch, p->UvPitch,
                            p->Format, p->CscMode, effAlpha,
                            srcX, srcY, srcW, srcH, dstX, dstY, dstW, dstH,
                            0, 0u, 0u);
            Dpu6StagePipe(ctlLm0, leftPipe, i);
            fetchAct |= (1u << kDpu6Pipes[leftPipe].FetchBit);
            flushMask |= kDpu6Pipes[leftPipe].FlushBit;
            hw->LastPipeMask[i] = (1u << leftPipe);
        } else {
            /* Purely on right LM_1 (local X = dstX - halfW) */
            Dpu6ProgramPipe(hw, rightPipe, p->Iova, p->UvIova, p->Pitch, p->UvPitch,
                            p->Format, p->CscMode, effAlpha,
                            srcX, srcY, srcW, srcH, dstX - halfW, dstY, dstW, dstH,
                            0, 0u, 0u);
            Dpu6StagePipe(ctlLm1, rightPipe, i);
            fetchAct |= (1u << kDpu6Pipes[rightPipe].FetchBit);
            flushMask |= kDpu6Pipes[rightPipe].FlushBit;
            hw->LastPipeMask[i] = (1u << rightPipe);
        }
        hw->LastPlanes[i] = *p;
    }

    /* Program LM_OUT_SIZE, black border, and Color3 output on active blend stages. */
    {
        ULONG lmOutSz = ((hw->PanelH & 0xFFFFu) << 16) | (halfW & 0xFFFFu);
        DpuWr(hw->Lm0, DPU6_LM_OUT_SIZE, lmOutSz);
        DpuWr(hw->Lm1, DPU6_LM_OUT_SIZE, lmOutSz);
        DpuWr(hw->Lm0, DPU6_LM_BORDER_COLOR_0, 0u);
        DpuWr(hw->Lm1, DPU6_LM_BORDER_COLOR_0, 0u);
    }
    DpuWr(hw->Lm0, DPU6_LM_OP_MODE, (hw->BootLm0OpMode & 0xC0000000u) | lmColor3Mask);
    DpuWr(hw->Lm1, DPU6_LM_OP_MODE, (hw->BootLm1OpMode & 0xC0000000u) | lmColor3Mask);
    flushMask |= hw->LastFlushMask; /* Ensure any previously active detached DMA pipe flushes cleanly. */

    /* Commit CTL layer staging + fetch active (only if boot CTL uses it) + atomic CTL_FLUSH */
    for (c = 0u; c < hw->CtlCount; c++) {
        ULONG co = hw->CtlOffsets[c];
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_LM0, ctlLm0[0]);
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_LM1, ctlLm1[0]);
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT_LM0, ctlLm0[1]);
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT_LM1, ctlLm1[1]);
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT2_LM0, ctlLm0[2]);
        DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT2_LM1, ctlLm1[2]);
        if (hw->BootFetchActive != 0u) {
            DpuWr(hw->CtlBase, co + DPU6_CTL_FETCH_PIPE_ACT, fetchAct);
        }
    }
    KeMemoryBarrier();
    for (c = 0u; c < hw->CtlCount; c++) {
        DpuWr(hw->CtlBase, hw->CtlOffsets[c] + DPU6_CTL_FLUSH, flushMask);
    }
    hw->MultiPlaneEngaged = TRUE;
    hw->LastPlaneCount = visCount;
    hw->LastFlushMask = flushMask;
    hw->CommitsMulti++;
    if (anyYuv) hw->CommitsYuv++;
    if (anyScaled) hw->CommitsScaled++;
    return TRUE;
}

ULONG Dpu6MpoRestoreSinglePlaneEx(
    DPU6_MPO_HW *hw,
    ULONG iovaOrPa,
    ULONG format,
    ULONG pitch)
{
    ULONG c, halfW, useFmt, usePitch, flushMask;
    if (hw == NULL || !hw->Initialized) {
        return 0u;
    }
    halfW = hw->PanelW / 2u;
    useFmt = (format != 0u) ? format : DPU6_FMT_X8R8G8B8;
    usePitch = (pitch != 0u) ? pitch : (hw->PanelW * 4u);

    if (hw->MultiPlaneEngaged) {
        /* Restore exact boot VIG0+VIG1 geometry & CTL/LM staging so DMA pipes, QSEED3L, and CSC10 cleanly detach */
        Dpu6ProgramPipe(hw, 0u, iovaOrPa, 0u, usePitch, 0u, useFmt, DPU6_CSC_NONE, FALSE,
                        0u, 0u, halfW, hw->PanelH, 0u, 0u, halfW, hw->PanelH, 0, 0u, 0u);
        Dpu6ProgramPipe(hw, 1u, iovaOrPa, 0u, usePitch, 0u, useFmt, DPU6_CSC_NONE, FALSE,
                        halfW, 0u, hw->PanelW - halfW, hw->PanelH, 0u, 0u, hw->PanelW - halfW, hw->PanelH, 0, 0u, 0u);
        DpuWr(hw->Lm0, DPU6_LM_OUT_SIZE, hw->BootLm0OutSize);
        DpuWr(hw->Lm1, DPU6_LM_OUT_SIZE, hw->BootLm1OutSize);
        DpuWr(hw->Lm0, DPU6_LM_BORDER_COLOR_0, hw->BootLm0Border);
        DpuWr(hw->Lm1, DPU6_LM_BORDER_COLOR_0, hw->BootLm1Border);
        DpuWr(hw->Lm0, DPU6_LM_OP_MODE, hw->BootLm0OpMode);
        DpuWr(hw->Lm1, DPU6_LM_OP_MODE, hw->BootLm1OpMode);
        DpuWr(hw->Lm0, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_OP, hw->BootLm0Stage0Op);
        DpuWr(hw->Lm0, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_ALPHA, hw->BootLm0Stage0Alpha);
        DpuWr(hw->Lm1, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_OP, hw->BootLm1Stage0Op);
        DpuWr(hw->Lm1, DPU6_LM_STAGE0_BASE + DPU6_LM_BLEND_ALPHA, hw->BootLm1Stage0Alpha);
        for (c = 0u; c < hw->CtlCount; c++) {
            ULONG co = hw->CtlOffsets[c];
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_LM0, hw->BootCtlLayer0);
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_LM1, hw->BootCtlLayer1);
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT_LM0, hw->BootCtlExt0);
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT_LM1, hw->BootCtlExt1);
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT2_LM0, hw->BootCtlExt2_0);
            DpuWr(hw->CtlBase, co + DPU6_CTL_LAYER_EXT2_LM1, hw->BootCtlExt2_1);
            DpuWr(hw->CtlBase, co + DPU6_CTL_FETCH_PIPE_ACT, hw->BootFetchActive);
        }
        KeMemoryBarrier();
        flushMask = DPU6_FLUSH_ALL_MPO | hw->LastFlushMask;
        for (c = 0u; c < hw->CtlCount; c++) {
            DpuWr(hw->CtlBase, hw->CtlOffsets[c] + DPU6_CTL_FLUSH, flushMask);
        }
        hw->MultiPlaneEngaged = FALSE;
        hw->LastPlaneCount = 0u;
        hw->LastFlushMask = 0u;
        hw->Restores++;
        return flushMask;
    } else {
        /* Already in boot single-plane layout: just update VIG0/VIG1 SRC0_ADDR + flush */
        flushMask = DPU6_FLUSH_VIG0 | DPU6_FLUSH_VIG1;
        DpuWr(hw->Sspp[0], DPU6_SSPP_SRC0_ADDR, iovaOrPa);
        DpuWr(hw->Sspp[1], DPU6_SSPP_SRC0_ADDR, iovaOrPa);
        KeMemoryBarrier();
        for (c = 0u; c < hw->CtlCount; c++) {
            DpuWr(hw->CtlBase, hw->CtlOffsets[c] + DPU6_CTL_FLUSH, flushMask);
        }
        return flushMask;
    }
}

ULONG Dpu6MpoRestoreSinglePlane(
    DPU6_MPO_HW *hw,
    ULONG iovaOrPa)
{
    return Dpu6MpoRestoreSinglePlaneEx(hw, iovaOrPa, DPU6_FMT_X8R8G8B8, hw != NULL ? hw->PanelW * 4u : 0u);
}
