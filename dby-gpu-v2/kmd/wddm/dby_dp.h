#pragma once
/*
 * dby_dp.h - SM8250 (Kona) USB-C DisplayPort Alt-Mode Controller & DPU6 INTF_0
 *
 * Pure ASCII, WDK ARM64 /W4 /WX clean.
 * Provides:
 *   - Clock-gated safe probing of SM8250 MDSS DP (0x0AE90000), DISP_CC (0x0AF00000),
 *     QMP Combo PHY v4 (0x088E9000), and DPU6 INTF_0 (0x0AE6B000) / CTL_2 (0x0AE18000).
 *   - Alt-Mode IPC callback receiver (\Callback\DbyDpAltMode & \Callback\WinShengDpAltMode)
 *     plus low-overhead HPD poll thread.
 *   - DP AUX native + I2C-over-AUX EDID (128/256B) reader & DTD parser.
 *   - DPCD 1.4 capability parsing, link config selector, and CR+EQ link training.
 *   - DP P0 timing / MSA / TU programming and independent Source 1 scanout management.
 */

#include <ntddk.h>

/* ============================================================================
 * SM8250 (Kona) DisplayPort Hardware Physical Addresses
 * ========================================================================== */
#define DBY_DP_PA                   0x0AE90000ULL
#define DBY_DP_SIZE                 0x00002000UL

#define DBY_DISP_CC_PA              0x0AF00000ULL
#define DBY_DISP_CC_SIZE            0x00020000UL

#define DBY_QMP_COMBO_PA            0x088E9000ULL
#define DBY_QMP_COMBO_SIZE          0x00002000UL

#define DBY_DPU_INTF0_PA            0x0AE6B000ULL
#define DBY_DPU_INTF0_SIZE          0x00001000UL

#define DBY_DPU_CTL2_PA             0x0AE18000ULL
#define DBY_DPU_CTL2_SIZE           0x00001000UL

/* SM8250 DISP_CC register offsets (verified from Linux dispcc-sm8250.c) */
#define DBY_DISPCC_DP_LINK_CMD_RCGR     0x10ECUL
#define DBY_DISPCC_DP_LINK_CFG_RCGR     0x10F0UL
#define DBY_DISPCC_DP_PIXEL_CMD_RCGR    0x1104UL
#define DBY_DISPCC_DP_PIXEL_CFG_RCGR    0x1108UL
#define DBY_DISPCC_DP_PIXEL_M           0x110CUL
#define DBY_DISPCC_DP_PIXEL_N           0x1110UL
#define DBY_DISPCC_DP_PIXEL_D           0x1114UL
#define DBY_DISPCC_MDSS_MDP_CBCR        0x200CUL
#define DBY_DISPCC_MDSS_DP_LINK_CBCR    0x2040UL
#define DBY_DISPCC_MDSS_DP_LINK_INTF    0x2044UL
#define DBY_DISPCC_MDSS_DP_PIXEL_CBCR   0x2048UL
#define DBY_DISPCC_MDSS_DP_AUX_CBCR     0x2054UL
#define DBY_DISPCC_MDSS_AHB_CBCR        0x2080UL
#define DBY_DISPCC_CBCR_CLK_ENABLE      (1UL << 0)
#define DBY_DISPCC_CBCR_CLK_OFF         (1UL << 31)
#define DBY_DP_MAX_MODES                16U

/* MDSS DP Controller sub-block offsets (from 0x0AE90000) */
#define DBY_DP_AHB_BASE             0x0000UL
#define DBY_DP_AUX_BASE             0x0200UL
#define DBY_DP_LINK_BASE            0x0400UL
#define DBY_DP_P0_BASE              0x1000UL

/* AHB registers */
#define DBY_DP_REG_HW_VERSION       0x0000UL
#define DBY_DP_REG_SW_RESET         0x0010UL
#define DBY_DP_REG_INTR_STATUS      0x0020UL
#define DBY_DP_REG_INTR_STATUS2     0x0024UL

/* AUX registers (relative to DBY_DP_AUX_BASE) */
#define DBY_DP_AUX_HPD_CTRL         0x0000UL
#define DBY_DP_AUX_HPD_INT_STATUS   0x0004UL
#define DBY_DP_AUX_HPD_INT_ACK      0x0008UL
#define DBY_DP_AUX_HPD_INT_MASK     0x000CUL
#define DBY_DP_AUX_CTRL             0x0030UL
#define DBY_DP_AUX_DATA             0x0034UL
#define DBY_DP_AUX_TRANS_CTRL       0x0038UL
#define DBY_DP_AUX_STATUS           0x0044UL
#define DBY_DP_AUX_LIMITS           0x0050UL

/* LINK registers (relative to DBY_DP_LINK_BASE) */
#define DBY_DP_MAINLINK_CTRL        0x0000UL
#define DBY_DP_STATE_CTRL           0x0004UL
#define DBY_DP_CONFIGURATION_CTRL   0x0008UL
#define DBY_DP_SOFTWARE_MVID        0x0010UL
#define DBY_DP_SOFTWARE_NVID        0x0018UL
#define DBY_DP_TOTAL_HOR_VER        0x001CUL
#define DBY_DP_START_HOR_VER        0x0020UL
#define DBY_DP_HSYNC_VSYNC_POL      0x0024UL
#define DBY_DP_ACTIVE_HOR_VER       0x0028UL
#define DBY_DP_MISC1_MISC0          0x002CUL
#define DBY_DP_VALID_BOUNDARY       0x0030UL
#define DBY_DP_VALID_BOUNDARY_2     0x0034UL
#define DBY_DP_LOGICAL2PHYSICAL     0x0038UL
#define DBY_DP_MAINLINK_READY       0x0040UL
#define DBY_DP_TU_CONFIG            0x005CUL
#define DBY_DP_MIN_HBLANK_PERIOD    0x00A4UL

/* DPCD standard addresses */
#define DBY_DPCD_REV                0x0000UL
#define DBY_DPCD_MAX_LINK_RATE      0x0001UL
#define DBY_DPCD_MAX_LANE_COUNT     0x0002UL
#define DBY_DPCD_MAX_DOWNSPREAD     0x0003UL
#define DBY_DPCD_TRAINING_AUX_RD    0x000EUL
#define DBY_DPCD_LINK_BW_SET        0x0100UL
#define DBY_DPCD_LANE_COUNT_SET     0x0101UL
#define DBY_DPCD_TRAINING_PATTERN   0x0102UL
#define DBY_DPCD_TRAINING_LANE0     0x0103UL
#define DBY_DPCD_DOWNSPREAD_CTRL    0x0107UL
#define DBY_DPCD_MAIN_LINK_CODING   0x0108UL
#define DBY_DPCD_LANE0_1_STATUS     0x0202UL
#define DBY_DPCD_LANE2_3_STATUS     0x0203UL
#define DBY_DPCD_LANE_ALIGN_STATUS  0x0204UL
#define DBY_DPCD_ADJUST_REQ_0_1     0x0206UL
#define DBY_DPCD_ADJUST_REQ_2_3     0x0207UL
#define DBY_DPCD_SET_POWER          0x0600UL

/* Link rate codes (multiples of 270 Mbps) */
#define DBY_DP_RATE_RBR             0x06U   /* 1.62 Gbps */
#define DBY_DP_RATE_HBR             0x0AU   /* 2.70 Gbps */
#define DBY_DP_RATE_HBR2            0x14U   /* 5.40 Gbps */
#define DBY_DP_RATE_HBR3            0x1EU   /* 8.10 Gbps */

/* Alt-Mode IPC 32-bit packed contract (6S Pro compatible) */
#define DBY_DP_ALTMODE_MAGIC        0xA5U

/* SM8250 QMP v4 Combo PHY offsets (from DBY_QMP_COMBO_PA = 0x088E9000) */
#define DBY_QMP_V4_DP_SERDES        0x1000UL
#define DBY_QMP_V4_DP_TXA           0x1200UL
#define DBY_QMP_V4_DP_TXB           0x1600UL
#define DBY_QMP_V4_DP_PHY           0x1A00UL
#define DBY_QMP_DP_PHY_CFG          0x0010UL
#define DBY_QMP_DP_PHY_CFG_1        0x0014UL
#define DBY_QMP_DP_PHY_PD_CTL       0x0018UL
#define DBY_QMP_DP_PHY_MODE         0x001CUL
#define DBY_QMP_DP_PHY_STATUS       0x00DCUL

/* SM8250 DPU6 DP Pipeline (INTF_0 + CTL_2 + VIG_2, isolated from DSI INTF_1 + CTL_0) */
#define DBY_DPU_VIG2_PA             0x0AE09000ULL
#define DBY_DPU_VIG2_SIZE           0x00001000UL
#define DBY_DPU_INTF_TIMING_EN      0x0000UL
#define DBY_DPU_INTF_HSYNC_CTL      0x0008UL
#define DBY_DPU_INTF_VSYNC_PER      0x000CUL
#define DBY_DPU_INTF_VSYNC_PW       0x0014UL
#define DBY_DPU_INTF_DISP_V_START   0x001CUL
#define DBY_DPU_INTF_DISP_V_END     0x0024UL
#define DBY_DPU_INTF_DISP_HCTL      0x003CUL
#define DBY_DPU_INTF_POLARITY       0x0050UL
#define DBY_DPU_INTF_PANEL_FMT      0x0090UL
#define DBY_DPU_CTL_FLUSH           0x0018UL
#define DBY_DPU_CTL_START           0x001CUL
#define DBY_DPU_SSPP_SRC_SIZE       0x0000UL
#define DBY_DPU_SSPP_SRC_IMG_SIZE   0x0004UL
#define DBY_DPU_SSPP_OUT_SIZE       0x000CUL
#define DBY_DPU_SSPP_SRC0_ADDR      0x0014UL
#define DBY_DPU_SSPP_SRC_YSTRIDE0   0x0024UL
#define DBY_DPU_SSPP_SRC_FORMAT     0x0030UL

/* DP Audio registers (relative to DBY_DP_LINK_BASE = 0x0400) */
#define DBY_DP_SDP_CFG              0x0228UL
#define DBY_DP_SDP_CFG2             0x022CUL
#define DBY_DP_AUDIO_TIMING_GEN     0x0230UL
#define DBY_DP_AUDIO_CFG            0x0234UL
#define DBY_DP_AUDIO_MAUD           0x0238UL
#define DBY_DP_AUDIO_NAUD           0x023CUL
#define DBY_DP_AUDIO_INFOFRAME_0    0x0240UL
#define DBY_DP_AUDIO_INFOFRAME_1    0x0244UL
#define DBY_DP_AUDIO_INFOFRAME_2    0x0248UL

typedef struct _DBY_DP_TIMING {
    ULONG Width;
    ULONG Height;
    ULONG HTotal;
    ULONG VTotal;
    ULONG HSyncWidth;
    ULONG VSyncWidth;
    ULONG HBackPorch;
    ULONG VBackPorch;
    ULONG PixelClkKhz;
    ULONG RefreshHz;
    BOOLEAN HSyncPositive;
    BOOLEAN VSyncPositive;
} DBY_DP_TIMING;

typedef struct _DBY_DP_LINK_CAPS {
    UCHAR DpcdRev;
    UCHAR MaxLinkRate;
    UCHAR MaxLaneCount;
    UCHAR EnhancedFraming;
    UCHAR Tps3Supported;
    UCHAR Tps4Supported;
    UCHAR AuxRdInterval;
} DBY_DP_LINK_CAPS;

typedef VOID (*PFN_DBY_DP_HPD_CALLBACK)(PVOID Context, BOOLEAN Connected);

/* Lifecycle & query API */
NTSTATUS DbyDpStart(PVOID CallbackContext, PFN_DBY_DP_HPD_CALLBACK HpdCallback);
VOID     DbyDpStop(VOID);
BOOLEAN  DbyDpIsConnected(VOID);
BOOLEAN  DbyDpIsStreamActive(VOID);
BOOLEAN  DbyDpGetEdid(UCHAR *OutEdid, ULONG MaxBytes, ULONG *OutBytes);
VOID     DbyDpGetPreferredMode(DBY_DP_TIMING *OutTiming);
VOID     DbyDpGetActiveTiming(DBY_DP_TIMING *OutTiming);
ULONG    DbyDpGetSupportedModes(DBY_DP_TIMING *OutModes, ULONG MaxModes);
BOOLEAN  DbyDpTimingFitsLink(const DBY_DP_TIMING *Timing);
NTSTATUS DbyDpEnableStream(ULONG Width, ULONG Height, ULONG RefreshHz);
VOID     DbyDpDisableStream(VOID);
VOID     DbyDpClearStaging(VOID);
BOOLEAN  DbyDpGetScanLine(ULONG *OutLine, BOOLEAN *OutInVblank);
VOID     DbyDpPresentCpu(const UCHAR *Src, ULONG SrcPitch, ULONG SrcWidth, ULONG SrcHeight);
VOID     DbyDpPresentCpuScaled(const UCHAR *Src, ULONG SrcPitch, ULONG SrcWidth, ULONG SrcHeight, BOOLEAN SwapRb);
ULONG    DbyDpGetDebugSummary(CHAR *Buf, ULONG BufSize);
