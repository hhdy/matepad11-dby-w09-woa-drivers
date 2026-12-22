/*
 * dpu6_mpo.h - SM8250 DPU 6.0 (DPU 6.2-class) Real Multi-Plane Hardware MPO3 Engine
 *
 * Verified against Linux mainline drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_6_0_sm8250.h,
 * dpu_hw_ctl.c, dpu_hw_lm.c, and dpu_hw_sspp.c:
 *   - MDP_BASE_PA = 0x0AE01000 (MDSS 0x0AE00000 + 0x1000)
 *   - Dual-LM Source Split: LM_0 (0x44000) + LM_1 (0x45000), panel 1600x2560 @ 120 Hz (half = 800)
 *   - 3 SSPP Pairs (3 simultaneous hardware overlay planes):
 *       Pair 0: VIG0 (0x04000) + VIG1 (0x06000)  [Primary / Bottom]
 *       Pair 1: DMA0 (0x24000) + DMA1 (0x26000)  [Overlay 1]
 *       Pair 2: DMA2 (0x28000) + DMA3 (0x2A000)  [Overlay 2]
 */
#pragma once

#include <ntddk.h>

#define DPU6_MPO_MAX_PLANES         3u
#define DPU6_MPO_MAX_PIPES          6u

#define DPU6_MDP_BASE_PA            0x0AE01000ull
#define DPU6_LM0_OFF                0x44000u
#define DPU6_LM1_OFF                0x45000u
#define DPU6_SSPP_VIG0_OFF          0x04000u
#define DPU6_SSPP_VIG1_OFF          0x06000u
#define DPU6_SSPP_DMA0_OFF          0x24000u
#define DPU6_SSPP_DMA1_OFF          0x26000u
#define DPU6_SSPP_DMA2_OFF          0x28000u
#define DPU6_SSPP_DMA3_OFF          0x2A000u

/* CTL register offsets (relative to active CTL_n base inside 0x0AE02000) */
#define DPU6_CTL_LAYER_LM0          0x000u
#define DPU6_CTL_LAYER_LM1          0x004u
#define DPU6_CTL_FLUSH              0x018u
#define DPU6_CTL_LAYER_EXT_LM0      0x040u
#define DPU6_CTL_LAYER_EXT_LM1      0x044u
#define DPU6_CTL_LAYER_EXT2_LM0     0x070u
#define DPU6_CTL_LAYER_EXT2_LM1     0x074u
#define DPU6_CTL_FETCH_PIPE_ACT     0x0FCu

#define DPU6_CTL_BORDER_OUT         (1u << 24)
#define DPU6_FLUSH_VIG0             (1u << 0)
#define DPU6_FLUSH_VIG1             (1u << 1)
#define DPU6_FLUSH_LM0              (1u << 6)
#define DPU6_FLUSH_LM1              (1u << 7)
#define DPU6_FLUSH_DMA0             (1u << 11)
#define DPU6_FLUSH_DMA1             (1u << 12)
#define DPU6_FLUSH_CTL              (1u << 17)
#define DPU6_FLUSH_DMA2             (1u << 24)
#define DPU6_FLUSH_DMA3             (1u << 25)
#define DPU6_FLUSH_ALL_MPO          (DPU6_FLUSH_VIG0 | DPU6_FLUSH_VIG1 | DPU6_FLUSH_DMA0 | \
                                     DPU6_FLUSH_DMA1 | DPU6_FLUSH_DMA2 | DPU6_FLUSH_DMA3 | \
                                     DPU6_FLUSH_LM0 | DPU6_FLUSH_LM1 | DPU6_FLUSH_CTL)

/* Layer Mixer register offsets */
#define DPU6_LM_OP_MODE             0x000u
#define DPU6_LM_OUT_SIZE            0x004u
#define DPU6_LM_BORDER_COLOR_0      0x008u
#define DPU6_LM_STAGE0_BASE         0x020u
#define DPU6_LM_STAGE_STRIDE        0x018u
#define DPU6_LM_BLEND_OP            0x000u
#define DPU6_LM_BLEND_ALPHA         0x004u

#define DPU6_BLEND_OP_OPAQUE        0x00000100u
#define DPU6_BLEND_OP_PREMULTI      0x00000600u
#define DPU6_BLEND_ALPHA_OPAQUE     0x00FF0000u

/* SSPP register offsets */
#define DPU6_SSPP_SRC_SIZE          0x000u
#define DPU6_SSPP_SRC_XY            0x008u
#define DPU6_SSPP_OUT_SIZE          0x00Cu
#define DPU6_SSPP_OUT_XY            0x010u
#define DPU6_SSPP_SRC0_ADDR         0x014u
#define DPU6_SSPP_SRC1_ADDR         0x018u
#define DPU6_SSPP_SRC_YSTRIDE0      0x024u
#define DPU6_SSPP_SRC_YSTRIDE1      0x028u
#define DPU6_SSPP_SRC_FORMAT        0x030u
#define DPU6_SSPP_SRC_UNPACK        0x034u
#define DPU6_SSPP_SRC_OP_MODE       0x038u
#define DPU6_SSPP_DANGER_LUT        0x060u
#define DPU6_SSPP_SAFE_LUT          0x064u
#define DPU6_SSPP_QOS_CTRL          0x06Cu
#define DPU6_SSPP_CREQ_LUT_0        0x074u
#define DPU6_SSPP_CREQ_LUT_1        0x078u
#define DPU6_SSPP_PE_C0_LR          0x100u
#define DPU6_SSPP_PE_C0_TB          0x104u
#define DPU6_SSPP_PE_C0_REQ         0x108u
#define DPU6_SSPP_PE_C1C2_LR        0x110u
#define DPU6_SSPP_PE_C1C2_TB        0x114u
#define DPU6_SSPP_PE_C1C2_REQ       0x118u
#define DPU6_SSPP_PE_C3_LR          0x120u
#define DPU6_SSPP_PE_C3_TB          0x124u
#define DPU6_SSPP_PE_C3_REQ         0x128u
#define DPU6_SSPP_CDP_CNTL          0x134u

/* VIG-only QSEED3L (0x0A00) and CSC10 (0x1A00) inside 8 KB VIG0/VIG1 MMIO block */
#define DPU6_VIG_QSEED_BASE         0x0A00u
#define DPU6_QSEED_OP_MODE          0x004u
#define DPU6_QSEED_PHASE_STEP_YH    0x010u
#define DPU6_QSEED_PHASE_STEP_YV    0x014u
#define DPU6_QSEED_PHASE_STEP_UH    0x018u
#define DPU6_QSEED_PHASE_STEP_UV    0x01Cu
#define DPU6_QSEED_PRELOAD          0x020u
#define DPU6_QSEED_SRC_Y_RGB        0x040u
#define DPU6_QSEED_SRC_UV           0x044u
#define DPU6_QSEED_DST_SIZE         0x048u
#define DPU6_QSEED_PHASE_INIT_YH    0x090u
#define DPU6_QSEED_PHASE_INIT_YV    0x094u
#define DPU6_QSEED_PHASE_INIT_UH    0x098u
#define DPU6_QSEED_PHASE_INIT_UV    0x09Cu

#define DPU6_VIG_CSC10_OP_MODE      0x1A00u
#define DPU6_VIG_CSC10_COEFF_OFF    0x1A04u

/* Linear NV12 SSPP format / unpack (mainline dpu_hw_sspp.c + mdp_format.c) */
#define DPU6_HW_FMT_NV12            0x0192923Fu
#define DPU6_HW_UNPACK_NV12         0x00000201u

/* D3DDDIFORMAT subset supported natively by DPU 6.0 SSPPs */
#define DPU6_FMT_A8R8G8B8           21u
#define DPU6_FMT_X8R8G8B8           22u
#define DPU6_FMT_A8B8G8R8           32u
#define DPU6_FMT_X8B8G8R8           33u
#define DPU6_FMT_NV12               0x3231564Eu

#define DPU6_CSC_NONE               0u
#define DPU6_CSC_601L               1u
#define DPU6_CSC_709L               2u
#define DPU6_CSC_709F               3u

typedef struct _DPU6_MPO_PLANE {
    BOOLEAN Enabled;
    BOOLEAN AlphaBlend;
    ULONG   LayerIndex;
    ULONG   Format;
    ULONG   Iova;
    ULONG   UvIova;
    ULONG   Pitch;
    ULONG   UvPitch;
    ULONG   CscMode;
    LONG    SrcL, SrcT, SrcR, SrcB;
    LONG    DstL, DstT, DstR, DstB;
    ULONGLONG PresentId;
} DPU6_MPO_PLANE;

typedef struct _DPU6_MPO_HW {
    BOOLEAN         Initialized;
    BOOLEAN         MultiPlaneEngaged;
    ULONG           PanelW;
    ULONG           PanelH;
    volatile UCHAR  *CtlBase;
    ULONG           CtlOffsets[2];
    ULONG           CtlCount;
    volatile UCHAR  *Lm0;
    volatile UCHAR  *Lm1;
    volatile UCHAR  *Sspp[DPU6_MPO_MAX_PIPES]; /* 0:VIG0, 1:VIG1, 2:DMA0, 3:DMA1, 4:DMA2, 5:DMA3 */
    volatile UCHAR  *VigExt[2];                /* 8 KB mappings for VIG0/VIG1 (QSEED3L + CSC10) */
    /* Boot snapshot from VIG0/CTL/LM so single-plane restore is bit-exact */
    ULONG           BootCtlLayer0;
    ULONG           BootCtlLayer1;
    ULONG           BootCtlExt0;
    ULONG           BootCtlExt1;
    ULONG           BootCtlExt2_0;
    ULONG           BootCtlExt2_1;
    ULONG           BootFetchActive;
    ULONG           BootVigFormat;
    ULONG           BootVigUnpack;
    ULONG           BootVigOpMode;
    ULONG           BootDangerLut;
    ULONG           BootSafeLut;
    ULONG           BootQosCtrl;
    ULONG           BootCreqLut0;
    ULONG           BootCreqLut1;
    ULONG           BootCdpCntl;
    ULONG           BootLm0OpMode;
    ULONG           BootLm1OpMode;
    ULONG           BootLm0OutSize;
    ULONG           BootLm1OutSize;
    ULONG           BootLm0Border;
    ULONG           BootLm1Border;
    ULONG           BootLm0Stage0Op;
    ULONG           BootLm0Stage0Alpha;
    ULONG           BootLm1Stage0Op;
    ULONG           BootLm1Stage0Alpha;
    /* 0x054A (D-H4): Cached layout for address-only iFlip fast path */
    ULONG           LastPlaneCount;
    DPU6_MPO_PLANE  LastPlanes[DPU6_MPO_MAX_PLANES];
    ULONG           LastPipeMask[DPU6_MPO_MAX_PLANES];
    /* Telemetry & previous commit flush mask for clean pipe detachment */
    ULONG           LastFlushMask;
    ULONG           CommitsSingle;
    ULONG           CommitsMulti;
    ULONG           CommitsFastFlip;
    ULONG           CommitsYuv;
    ULONG           CommitsScaled;
    ULONG           Restores;
} DPU6_MPO_HW;

typedef VOID (*DPU6_LOG_FN)(const char *msg, ULONG64 val);

BOOLEAN Dpu6MpoInit(
    DPU6_MPO_HW *hw,
    volatile UCHAR *ctlBase,
    const ULONG *ctlOffsets,
    ULONG ctlCount,
    volatile UCHAR *vig0,
    volatile UCHAR *vig1,
    ULONG panelW,
    ULONG panelH,
    DPU6_LOG_FN logFn);

VOID Dpu6MpoCleanup(DPU6_MPO_HW *hw);

BOOLEAN Dpu6MpoCommitPlanes(
    DPU6_MPO_HW *hw,
    const DPU6_MPO_PLANE *planes,
    ULONG planeCount);

ULONG Dpu6MpoRestoreSinglePlane(
    DPU6_MPO_HW *hw,
    ULONG iovaOrPa);

ULONG Dpu6MpoRestoreSinglePlaneEx(
    DPU6_MPO_HW *hw,
    ULONG iovaOrPa,
    ULONG format,
    ULONG pitch);
