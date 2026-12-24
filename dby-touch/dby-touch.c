/*
 * dby-touch.c - Huawei MatePad 11 (DBY-W09, SM8250) Novatek NT36523 THP SPI HID Touch Driver.
 *
 * v1.0.0.2: Integrates dby-w09-kernel patches 0111, 0113, and 0117:
 *   - Unified HarmonyOS libtsa axis mapping: px = (node + 0.5) * res / nodes (fixes ~25-50 px upward offset)
 *   - Edge centroid bias correction lookup table (fixes ~17 px inward pull at panel edges)
 *   - Per-node dynamic baseline (16-frame warmup, +/-1 idle tracking, freeze >= 300, reset <= -300)
 *   - 5x5 peak-window centroid (threshold 300, grow/window 200, palm_ref 600, palm_area 16)
 *   - Outer-ring single-node AFE transient rejection & 2-frame zero-contact hold
 *
 * Hardware topology (verified against DBY-W09 live_12gb.dts, Huawei Kona kernel & dby-w09-port):
 *   - ACPI node : ACPI\DBYT3652 (PEP-free; UEFI preboot enables QUP2 SE0 GCC clocks & pinmux)
 *   - SPI bus   : QUP2 SE0 (spi14) GENI SPI at 0x00880000 (len 0x4000), pins GPIO 40..43 (SOUTH, func 1)
 *   - IRQ GPIO  : TLMM_SOUTH GPIO 39 at 0x0F527000 (active-low falling edge, pull-up)
 *   - RST GPIO  : TLMM_NORTH GPIO 98 at 0x0F962000 (active-high release; low holds IC in reset)
 *   - Firmware  : \SystemRoot\System32\drivers\NT36523_THP1300.bin (flash-less SRAM download)
 *   - AFE frame : 0x20 SPI read (0xC83 bytes) -> 2B preamble + 4B status + 1598x16-bit (32x50) nodes
 */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <hidport.h>
#include <ntstrsafe.h>

#define LOG(fmt, ...) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "dby-touch: " fmt "\n", __VA_ARGS__)

/* Expected DBY-W09 MMIO physical addresses */
#define DBY_SPI14_PHYS           0x00880000ULL
#define DBY_TLMM_IRQ_PHYS        0x0F527000ULL   /* GPIO 39 (TLMM_SOUTH + 39*0x1000) */
#define DBY_TLMM_RST_PHYS        0x0F962000ULL   /* GPIO 98 (TLMM_NORTH + 98*0x1000) */
#define DBY_TLMM_HALL_PHYS       0x0F971000ULL   /* GPIO 113 (TLMM_NORTH + 113*0x1000, huawei,hall_0 lid active-low) */
#define DBY_TLMM_HALL_KB_PHYS    0x0F979000ULL   /* GPIO 121 (TLMM_NORTH + 121*0x1000, huawei,hall_1 keyboard dock active-low) */
#define DBY_TLMM_HALL_PEN_PHYS   0x0F917000ULL   /* GPIO 23  (TLMM_NORTH + 23*0x1000,  huawei,hall_2 M-Pencil attach active-low) */
#define DBY_TLMM_HALL_SZ         0x00001000u

/* QUPv3 GENI SE registers */
#define GENI_FORCE_DEFAULT_REG   0x020u
#define GENI_OUTPUT_CTRL         0x024u
#define GENI_CGC_CTRL            0x028u
#define GENI_STATUS              0x040u
#define GENI_SER_M_CLK_CFG       0x048u
#define GENI_SER_S_CLK_CFG       0x04Cu
#define GENI_FW_REVISION_RO      0x068u
#define GENI_CLK_SEL             0x07Cu
#define SE_SPI_CPHA              0x224u
#define SE_SPI_LOOPBACK          0x22Cu
#define SE_SPI_CPOL              0x230u
#define SE_SPI_DEMUX_OUTPUT_INV  0x24Cu
#define SE_SPI_DEMUX_SEL         0x250u
#define SE_GENI_BYTE_GRAN        0x254u
#define SE_GENI_DMA_MODE_EN      0x258u
#define SE_SPI_TRANS_CFG         0x25Cu
#define SE_GENI_TX_PACKING_CFG0  0x260u
#define SE_GENI_TX_PACKING_CFG1  0x264u
#define SE_SPI_WORD_LEN          0x268u
#define SE_SPI_TX_TRANS_LEN      0x26Cu
#define SE_SPI_RX_TRANS_LEN      0x270u
#define SE_SPI_PRE_POST_CMD_DLY  0x274u
#define SE_GENI_RX_PACKING_CFG0  0x284u
#define SE_GENI_RX_PACKING_CFG1  0x288u
#define SE_GENI_M_CMD0           0x600u
#define SE_GENI_M_CMD_CTRL_REG   0x604u
#define SE_GENI_M_IRQ_STATUS     0x610u
#define SE_GENI_M_IRQ_EN         0x614u
#define SE_GENI_M_IRQ_CLEAR      0x618u
#define SE_GENI_S_IRQ_CLEAR      0x648u
#define SE_GENI_TX_FIFOn         0x700u
#define SE_GENI_RX_FIFOn         0x780u
#define SE_GENI_TX_FIFO_STATUS   0x800u
#define SE_GENI_RX_FIFO_STATUS   0x804u
#define SE_GENI_TX_WATERMARK_REG 0x80Cu
#define SE_GENI_RX_WATERMARK_REG 0x810u
#define SE_GENI_RX_RFR_WATERMARK 0x814u
#define SE_DMA_TX_IRQ_CLR        0xC44u
#define SE_DMA_RX_IRQ_CLR        0xD44u
#define SE_GSI_EVENT_EN          0xE18u
#define SE_IRQ_EN                0xE1Cu
#define SE_HW_PARAM_0            0xE24u
#define SE_DMA_GENERAL_CFG       0xE30u

#define M_CMD_DONE               (1u << 0)
#define M_CMD_ERR_MASK           0x3Eu
#define M_RX_FIFO_WM             (1u << 26)
#define M_RX_FIFO_LAST           (1u << 27)
#define M_TX_FIFO_WM             (1u << 30)
#define SPI_TX_ONLY              1u
#define SPI_FULL_DUPLEX          3u
#define TX_FIFO_WC_MSK           0x0FFFFFFFu
#define RX_FIFO_WC_MSK           0x01FFFFFFu
#define FIFO_DEPTH               16u

/* Novatek N9Z (NT36523 THP) registers & frame layout */
#define NVT_ROWS                 50u
#define NVT_COLS                 32u
#define NVT_NODE_COUNT           (NVT_ROWS * NVT_COLS)
#define NVT_FRAME_PREAMBLE       2u
#define NVT_FRAME_STATUS_BYTES   4u
#define NVT_FRAME_NODE_OFFSET    (NVT_FRAME_PREAMBLE + NVT_FRAME_STATUS_BYTES)
#define NVT_FRAME_NODES          (NVT_NODE_COUNT - NVT_FRAME_STATUS_BYTES / 2u)
#define NVT_FRAME_LEN            0xC83u
#define NVT_FRAME_LEN_PEN        3257u
#define NVT_CMD_GET_FRAME        0x20u
#define NVT_N9Z_CMD_ADDR         0x2FE50u
#define NVT_N9Z_CMD_STAMP_ADDR   0x2FE77u
#define NVT_CMD_PEN_STATUS       0xC2u
#define NVT_PAGE_WRITE           0xFFu
#define NVT_NODE_BASELINE        0x8000
#define NVT_AFE_WINDOW           0x1000
#define NVT_AFE_VALID_PCT        70u

#define NVT_SW_RESET_ADDR        0x3F0FEu
#define NVT_SW_RESET_IDLE        0xAAu
#define NVT_BOOTLOADER_ENTER     0x69u
#define NVT_TRIM_ID_ADDR         0x3F004u
#define NVT_REG_ILM_CRC          0x3F100u
#define NVT_REG_DLM_CRC          0x3F104u
#define NVT_REG_BOOT_READY       0x3F10Du
#define NVT_REG_ILM_LEN          0x3F118u
#define NVT_REG_ILM_DES          0x3F128u
#define NVT_REG_DLM_DES          0x3F12Cu
#define NVT_REG_DLM_LEN          0x3F130u
#define NVT_REG_BLD_CRC_EN       0x3F30Eu
#define NVT_REG_TX_AUTO_COPY     0x3F7E8u
#define NVT_REG_FW_DMA_INFO      0x3F7F1u
#define NVT_REG_CMD              0x2FE50u
#define NVT_REG_FW_STATUS        0x2FE60u
#define NVT_FW_START_CMD         0xAEu
#define NVT_FW_TX_BLOCK          0x13FDu
#define NVT_FW_SEG_MAX           16u
#define NVT_FW_MAX_SIZE          0x30000u

/* Touch solving tuning (patches 0111, 0113, 0117) */
#define NVT_BASE_FRAMES          16u
#define NVT_THRESHOLD            380
#define NVT_THRESHOLD_LOW        220
#define NVT_THRESHOLD_KEEP       240
#define NVT_THRESHOLD_KEEP_LOW   150
#define NVT_GROW_RADIUS          2
#define NVT_CENTROID_RADIUS      2
#define NVT_PALM_REF             600
#define NVT_PALM_AREA            28
#define NVT_PALM_EDGE_AREA       32
#define NVT_PALM_EDGE_MARGIN     4
#define NVT_PALM_MAX_CONTACTS    5u
#define NVT_EDGE_GHOST_AREA      6
#define NVT_NOISE_PEAK           450
#define NVT_TOUCH_HOLD_FRAMES    6u
#define NVT_CONTACT_MISS_MAX     2u
#define NVT_TAP_LOCK_PX          24             /* ~2.2 mm tap-stability deadzone (prevents tap -> short drag) */
#define NVT_TRACK_DIST_Q4        (16 * 16)      /* 16 nodes in 1/16-node units */
#define NVT_STACK_IDX_MASK       0x07FFu

#define MAX_CONTACTS             10u
#define RID_TOUCH                1u
#define RID_MAXCOUNT             2u
#define RID_KEYS                 3u
#define RID_KBD                  4u
#define RID_PEN                  5u
#define RID_SYS                  6u

/* PM8150 (SID 0) SPMI Arbiter v5 read-only Observer for Volume Up/Down + Power (KPDPWR) keys */
#define DBY_SPMI_CORE_PA         0x0C440000ULL
#define DBY_SPMI_CORE_SZ         0x00001200u
#define DBY_SPMI_OBS_PA          0x0E600000ULL
#define DBY_SPMI_OBS_SZ          0x00020000u
#define DBY_SPMI_MAX_APIDS       512u
#define DBY_PM8150_PPID_PON      0x0008u /* PM8150 PON (0x0810 bit0=KPDPWR, bit1=RESIN Vol-) */
#define DBY_PM8150_PPID_GPIO6    0x00C5u /* PM8150 GPIO6 (0xC510 bit0 active-low = Vol+) */

/* DBY-W09 Backlight I2C11 (qupv3_se11_i2c @0xA8C000 -> TLMM_SOUTH GPIO 60 SDA / GPIO 61 SCL) */
#define DBY_BL_TLMM_PA           0x0F53C000ULL
#define DBY_BL_TLMM_SZ           0x00002000u
#define DBY_BL_SDA_CFG           0x0000u
#define DBY_BL_SDA_IO            0x0004u
#define DBY_BL_SCL_CFG           0x1000u
#define DBY_BL_SCL_IO            0x1004u

/* Backlight Control Device IOCTLs (\\.\DbyBacklight) */
#define IOCTL_DBYBL_GET_INFO     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYBL_SET_PERCENT  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYBL_SET_POWER    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYPEN_SET_STATE   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYPEN_GET_STATS   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYHALL_GET_STATE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* DBY-W09 QUP2 SE0 RCG (gcc_qupv3_wrap2_s0_clk_src @ 0x0011E010, GPLL0_OUT_EVEN 300MHz src=6) */
#define DBY_GCC_WRAP2_S0_PAGE    0x0011E000ULL
#define DBY_GCC_WRAP2_S0_OFF     0x010u

#define IOCTL_DBYTOUCH_GET_PERF  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x830, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _DBY_TOUCH_PERF {
    LONGLONG qpcFreq;
    LONGLONG stall1x10Ticks;
    LONGLONG totalStepTicks;
    LONGLONG totalKeyTicks;
    LONGLONG totalXferTicks;
    LONGLONG totalProcTicks;
    LONGLONG maxXferTicks;
    LONGLONG lastXferTicks;
    LONGLONG lastStepTicks;
    LONGLONG totalXferIters;
    ULONG    pollCnt;
    ULONG    keyPollCnt;
    ULONG    xferCnt;
    ULONG    xferErrCnt;
    ULONG    irqLowCnt;
    ULONG    irqHighCnt;
    ULONG    validFrmCnt;
    ULONG    invalidFrmCnt;
    ULONG    lastXferIters;
    ULONG    lastXferLen;
    ULONG    lastWaitUs;
    ULONG    lastRetBranch;
    ULONG    flags; /* bit0=fwOk bit1=afeReady bit2=baseReady bit3=touchActive bit4=spiFastClk bit5=spiFastFallback bit6=penDesired bit7=hallPenDocked */
    ULONG    serMClkCfg;
    ULONG    serSClkCfg;
    ULONG    clkSel;
    ULONG    seHw0;
    ULONG    mIrqEn;
    ULONG    rxWm;
    ULONG    rxRfrWm;
    ULONG    spiMaxTxWaitIters;
    ULONG    totalXferStalls;
    ULONG    lastXferStalls;
    ULONG    rcgCmd;
    ULONG    rcgCfg;
    ULONG    rcgM;
    ULONG    rcgN;
    ULONG    rcgD;
    ULONG    rcgDfs;
    ULONG    rcgOrigCfg;
    ULONG    boostStage;
    ULONG    dfsCfg[8];
    ULONG    dfsM[8];
    ULONG    dfsN[8];
    ULONG    chosenDfsIdx;
    ULONG    chosenDfsHz;
    LONGLONG xferTxTicks;
    LONGLONG xferRxTicks;
    LONGLONG xferStallTicks;
    LONGLONG mmio100FenceTicks;
    LONGLONG mmio100NoFenceTicks;
} DBY_TOUCH_PERF;

typedef struct _DBY_HALL_STATE {
    ULONG lidClosed;
    ULONG kbAttached;
    ULONG penDocked;
    ULONG rawMask;
    ULONG lidChanges;
    ULONG kbChanges;
    ULONG penChanges;
} DBY_HALL_STATE;

typedef struct _DBY_PEN_STATE {
    ULONG connected;
    ULONG tipDown;
    ULONG pressure;
    ULONG buttons;
    ULONG dumpFrames;
} DBY_PEN_STATE;

typedef struct _DBY_PEN_STATS {
    ULONG penDesired;
    ULONG penAcked;
    ULONG penFrameCount;
    ULONG penTrailerNonZero;
    ULONG penDumpWritten;
    ULONG lastPenMagic;
    ULONG lastPressure;
    ULONG lastStatus;
} DBY_PEN_STATS;

typedef enum _DBY_BL_TYPE {
    BL_NONE     = 0,
    BL_LP8556   = 1, /* 0x2C: 12-bit 0..0xF5C, LSB 0x10, MSB 0x11[3:0], ctrl 0x01 bit0 */
    BL_SYH62758 = 2, /* 0x2E: 12-bit 0..0xF5C, LSB 0x10, MSB 0x11[3:0], ctrl 0x01 bit0 */
    BL_MP3314   = 3, /* 0x28: 16-bit 0..0xF5C2, MSB 0x00, LSB 0x01, ctrl 0x02 bit0 */
    BL_RT8555   = 4, /* 0x31: 10-bit 0..0x3FF, LSB 0x04, MSB 0x05[1:0], ctrl 0x00 bit0 */
    BL_RT4539   = 5  /* 0x3C: 12-bit 0..0xF5C, MSB 0x04[3:0], LSB 0x05, ctrl 0x0B */
} DBY_BL_TYPE;

typedef struct _DBY_BL_INFO {
    ULONG chipAddr;
    ULONG chipType;
    ULONG maxLevel;
    ULONG minLevel;
    ULONG curLevel;
    ULONG percent;
    ULONG blOff;
    ULONG rawCtrl;
} DBY_BL_INFO;
#define PANEL_W                  1600u
#define PANEL_H                  2560u
#define LX                       (PANEL_W - 1u) /* 1599 */
#define LY                       (PANEL_H - 1u) /* 2559 */
#define PEN_W                    (PANEL_W * 10u) /* 16000 (Huawei ASA/VHF 10x sub-pixel resolution) */
#define PEN_H                    (PANEL_H * 10u) /* 25600 */
#define PEN_LX                   (PEN_W - 1u)    /* 15999 */
#define PEN_LY                   (PEN_H - 1u)    /* 25599 */
#define PX                       1460u          /* physical 0.01 cm (146.0 x 234.4 mm from libtsa) */
#define PY                       2344u

/* Truncated-normal edge centroid bias table (patch 0113, 0..17/16 node) */
#define NVT_EDGE_FIX_STEPS       18u
static const INT16 g_EdgeFixTab[NVT_EDGE_FIX_STEPS] = {
    0, 0, 0, 0, 0, 0, 0, 1, 3, 5, 7, 8, 10, 11, 12, 14, 15, 16
};

typedef struct {
    ULONG binOff;
    ULONG sram;
    ULONG size;
    ULONG crc;
} NVT_FW_SEG;

typedef struct {
    BOOLEAN active;
    BOOLEAN unlocked;
    UCHAR   cid;
    UCHAR   miss;
    INT32   rowQ4;
    INT32   colQ4;
    USHORT  x;
    USHORT  y;
    USHORT  anchorX;
    USHORT  anchorY;
    LONG    filtX_Q8;
    LONG    filtY_Q8;
    LONG    speed_Q8;
    INT32   peak;
    INT32   maxPeak;
    INT32   area;
} NVT_CONTACT;

#pragma pack(push, 1)
typedef struct { UCHAR tip; UCHAR cid; USHORT x; USHORT y; } HID_CONTACT;
typedef struct { UCHAR rid; HID_CONTACT c[MAX_CONTACTS]; USHORT scan; UCHAR count; } TOUCH_REPORT;
typedef struct { UCHAR rid; UCHAR keys; } KEY_REPORT;
typedef struct { UCHAR rid; UCHAR mods; UCHAR resv; UCHAR keys[6]; } KBD_REPORT; /* v36: Boot Keyboard (Win+L lock + Left Shift wake) */
typedef struct { UCHAR rid; UCHAR bits; } SYS_REPORT; /* v36: System Control (bit0=System Sleep 0x82 for immediate Modern Standby) */
typedef struct { UCHAR rid; UCHAR flags; USHORT x; USHORT y; USHORT pressure; SCHAR tiltX; SCHAR tiltY; } PEN_REPORT;
#pragma pack(pop)

typedef struct _DEV_CTX {
    PUCHAR      se;
    ULONG       seLen;
    PUCHAR      tlmmIrq;
    ULONG       tlmmIrqLen;
    PUCHAR      tlmmRst;
    ULONG       tlmmRstLen;
    BOOLEAN     fwOk;
    BOOLEAN     afeReady;
    volatile BOOLEAN polling;
    WDFTIMER    poll;
    WDFQUEUE    readQ;
    USHORT      scan;
    UCHAR      *fwCache;
    ULONG       fwCacheLen;
    UCHAR      *spiTx;
    UCHAR      *spiRx;
    USHORT      base[NVT_NODE_COUNT];
    ULONG       baseSum[NVT_NODE_COUNT];
    BOOLEAN     baseReady;
    ULONG       baseCount;
    INT16       delta[NVT_NODE_COUNT];
    USHORT      stack[NVT_NODE_COUNT];
    UCHAR       visited[NVT_NODE_COUNT];
    NVT_CONTACT prev[MAX_CONTACTS];
    UCHAR       nextCid;
    ULONG       touchHold;
    BOOLEAN     touchActive;
    ULONG       deadFrames;
    LONGLONG    lastRecover;
    LONGLONG    palmLockUntil;
    BOOLEAN     palmSeen;
    /* Physical volume + power key polling via PM8150 SPMI Observer (read-only) */
    PUCHAR      spmiCore;
    PUCHAR      spmiObs;
    LONG        apidPon;
    LONG        apidVolUp;
    ULONG       keyTick;
    UCHAR       keyMask;
    UCHAR       keyCandMask;
    UCHAR       keyCandCount;
    BOOLEAN     pwrDown;
    UCHAR       pwrHighCount;
    UCHAR       pwrLowCount;
    LONGLONG    pwrDownAt;
    ULONG       freezeNoTouch;
    /* v1.0.0.7: IRQ watchdog & ghost/stuck-touch protection */
    ULONG       irqHighTicks;
    ULONG       spiFailStreak;
    ULONG       dropLogCnt;
    INT32       lastMaxDelta;
    INT32       lastMinDelta;
    BOOLEAN     irqWarned;
    USHORT      ghostX;
    USHORT      ghostY;
    LONGLONG    ghostHoldStart;
    ULONG       ghostTapCount;
    LONGLONG    ghostTapWinStart;
    BOOLEAN     ghostLastDown;
    UCHAR       kbdStage; /* 1 = send Win+L press, 2 = send release, 3 = Left Shift wake */
    UCHAR       sysStage; /* 1 = send System Sleep (0x82) press, 2 = release */
    ULONG       blOffCountdown;
    /* Backlight I2C11 (TLMM_SOUTH GPIO 60/61) */
    PUCHAR      blTlmm;
    KMUTEX      blLock;
    BOOLEAN     blLockInit;
    UCHAR       blAddr;
    DBY_BL_TYPE blType;
    ULONG       blMax;
    ULONG       blMin;
    ULONG       blLevel;
    ULONG       blPercent;
    UCHAR       blSavedCtrl;
    BOOLEAN     blOff;
    /* v1.0.0.8: M-Pencil (NT36523 0xC2 + raw pen frame capture + BLE pressure bridge) */
    volatile BOOLEAN penDesired;
    volatile BOOLEAN penCmdPending;
    BOOLEAN     penAcked;
    ULONG       penPressure;
    ULONG       penButtons;
    BOOLEAN     penTipDown;
    ULONG       penFrameCount;
    ULONG       penTrailerNonZero;
    volatile ULONG penDumpRemain;
    ULONG       penDumpWritten;
    ULONG       lastPenMagic;
    ULONG       lastPenCmdStatus;
    BOOLEAN     penWasDown;
    BOOLEAN     penHasPos;
    USHORT      penLastX;
    USHORT      penLastY;
    ULONG       penHitLogCnt;
    LONGLONG    penLastIoctlAt;
    ULONG       penPalmHoldTicks;
    ULONG       penLostFrames;
    LONGLONG    lastKeyPoll;
    ULONG       penIoctlLogCnt;
    ULONG       penMissLogCnt;
    LONG        penFiltX_Q8;
    LONG        penFiltY_Q8;
    LONG        penOutX_Q8;
    LONG        penOutY_Q8;
    LONG        penSpeed_Q8;
    USHORT      penMedX[3];
    USHORT      penMedY[3];
    UCHAR       penMedIdx;
    UCHAR       penMedCnt;
    /* v1.0.0.17: Huawei HPP3.0 4-subframe finger reassembly & HW cap probe */
    USHORT      fingerSub[NVT_NODE_COUNT];
    UCHAR       fingerSubMask;
    BOOLEAN     hwCapLogged;
    /* v1.0.0.19: Huawei HPP3.0 240Hz Hardware RF Stylus Solver (b2=195kHz tip, b1=139kHz ring) */
    BOOLEAN     penRfInRange;
    ULONG       penRfLogCnt;
    UCHAR       penFreq1;
    UCHAR       penFreq2;
    BOOLEAN     penFreqPending;
    ULONG       postC2LogCnt;
    /* v1.0.0.22: Zero-I/O RAM stroke ring buffer (flushed to diag log only after pen lift) */
    struct {
        USHORT sub, rfX, rfY, outX, outY;
        UCHAR  col, row;
        SHORT  tA[3], tB[3];
    } rfTrace[64];
    ULONG       rfTraceCnt;
    BOOLEAN     rfTraceFlushed;
    /* v1.0.0.23: HPP3.0 keep-alive re-arm (NT36523 exits A55A5AA5 after ~126 idle frames) */
    LONGLONG    lastPenRfAt;
    LONGLONG    lastPenRearmAt;
    ULONG       penRearmLogCnt;
    /* v1.0.0.26: Edge-triggered thp_afe_set_stylus_press (CA 05 hi lo) */
    BOOLEAN     penPressPending;
    USHORT      penPressVal;
    /* v1.0.0.28: 19.2MHz SPI auto-boost + dedicated LOW_REALTIME_PRIORITY 240Hz poll thread */
    BOOLEAN     spiFastClk;
    BOOLEAN     spiFastFallback;
    PETHREAD    pollThreadObj;
    KEVENT      pollStopEv;
    KEVENT      hrTickEv;
    PEX_TIMER   hrTimer;
    /* v1.0.0.29: System display power sync (GUID_CONSOLE_DISPLAY_STATE) + deep screen-off sleep */
    PVOID       dispPwrReg;
    volatile BOOLEAN dispOff;
    volatile BOOLEAN inD3;
    BOOLEAN     nvtInReset;
    LONGLONG    pwrWakeIgnoreUntil;
    /* v1.0.0.31: All 3 Huawei Hall sensors (TLMM_NORTH GPIO 113 lid, GPIO 121 keyboard dock, GPIO 23 M-Pencil) */
    PUCHAR      tlmmHall;
    BOOLEAN     hallClosed;
    BOOLEAN     hallCandClosed;
    LONGLONG    hallCandStartAt;
    ULONG       hallLidChanges;
    PUCHAR      tlmmHallKb;
    BOOLEAN     hallKbAttached;
    BOOLEAN     hallKbCand;
    LONGLONG    hallKbCandAt;
    ULONG       hallKbChanges;
    BOOLEAN     hallSlateSynced;
    LONGLONG    hallSlateRetryAt;
    PUCHAR      tlmmHallPen;
    BOOLEAN     hallPenDocked;
    BOOLEAN     hallPenCand;
    LONGLONG    hallPenCandAt;
    ULONG       hallPenChanges;
    /* v1.0.0.32: Adaptive idle poll backoff + Silver-core affinity to keep big cores 100% free */
    LONGLONG    lastActiveAt;
    /* v1.0.0.37: QUP2 SE0 RCG clock boost (32MHz from GPLL0_OUT_EVEN, matching HarmonyOS clk_summary) */
    BOOLEAN     rcgSaved;
    ULONG       rcgOrigCfg;
    ULONG       rcgOrigM;
    ULONG       rcgOrigN;
    ULONG       rcgOrigD;
    ULONG       spiBoostStage; /* 0=boot 1=boost/div2(probe) 2=boost/final */
    ULONG       chosenDfsIdx;
    ULONG       chosenDfsHz;
    LONGLONG    qpcFreq;
    /* Read-only perf diagnostics (IOCTL_DBYTOUCH_GET_PERF) */
    DBY_TOUCH_PERF perf;
} DEV_CTX, *PDEV_CTX;

/* GUID_CONSOLE_DISPLAY_STATE {6fe69556-704a-47a0-8f24-c28d936fda47} */
static const GUID DBY_GUID_CONSOLE_DISPLAY_STATE = {
    0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 }
};
/* GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE {317fc439-3f77-41c8-b09e-08ad63272aa3} */
static const GUID DBY_GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE = {
    0x317fc439, 0x3f77, 0x41c8, { 0xb0, 0x9e, 0x08, 0xad, 0x63, 0x27, 0x2a, 0xa3 }
};
static NTSTATUS DbyDispPowerCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context);

static PDEV_CTX g_blCtx = NULL;
static WDFDEVICE g_blCtrlDev = NULL;
static WDFFILEOBJECT g_penOwnerFile = NULL;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD DbyDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE DbyPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE DbyRelease;
EVT_WDF_DEVICE_D0_ENTRY DbyD0Entry;
EVT_WDF_DEVICE_D0_EXIT DbyD0Exit;
EVT_WDF_TIMER DbyPoll;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL DbyIoctl;
EVT_WDF_FILE_CLOSE DbyCtrlFileClose;

/* ---------------- Register & diagnostic helpers ---------------- */

static __forceinline ULONG RdSe(PDEV_CTX c, ULONG off) {
    return READ_REGISTER_ULONG((volatile ULONG *)(c->se + off));
}

static __forceinline VOID WrSe(PDEV_CTX c, ULONG off, ULONG v) {
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->se + off), v);
}

static __forceinline ULONG RdSeNF(PDEV_CTX c, ULONG off) {
    return READ_REGISTER_NOFENCE_ULONG((volatile ULONG *)(c->se + off));
}

static __forceinline VOID WrSeNF(PDEV_CTX c, ULONG off, ULONG v) {
    WRITE_REGISTER_NOFENCE_ULONG((volatile ULONG *)(c->se + off), v);
}

static VOID DiagLog(PCSTR line)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR buf[256];
    SIZE_T len = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    while (line[len] && len < sizeof(buf) - 3) {
        buf[len] = line[len];
        len++;
    }
    buf[len++] = '\r';
    buf[len++] = '\n';
    RtlInitUnicodeString(&us, L"\\SystemRoot\\Temp\\dby_touch_diag.txt");
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                                NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, buf, (ULONG)len, NULL, NULL);
        ZwClose(h);
    }
}

static VOID DiagDumpPenFrame(ULONG seq, ULONG kind, const UCHAR *data, ULONG len)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    ULONG hdr[3];

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    hdr[0] = seq;
    hdr[1] = kind;
    hdr[2] = len;
    RtlInitUnicodeString(&us, L"\\SystemRoot\\Temp\\dby_pen_frames.bin");
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                                NULL, 0))) {
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, hdr, sizeof(hdr), NULL, NULL);
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, (PVOID)data, len, NULL, NULL);
        ZwClose(h);
    }
}

static VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER dt;
    dt.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
}

static VOID SetResetPin(PDEV_CTX c, BOOLEAN high)
{
    if (!c->tlmmRst) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->tlmmRst + 0x0), (2u << 6) | (1u << 9));
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->tlmmRst + 0x4), high ? (1u << 1) : 0u);
}

static BOOLEAN ReadIrqLow(PDEV_CTX c)
{
    if (!c->tlmmIrq) return TRUE;
    return (READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmIrq + 0x4)) & 1u) == 0;
}

static VOID ResetDynamicBaseline(PDEV_CTX c)
{
    RtlZeroMemory(c->base, sizeof(c->base));
    RtlZeroMemory(c->baseSum, sizeof(c->baseSum));
    c->baseReady = FALSE;
    c->baseCount = 0;
}

/* ---------------- QUP2 SE0 GENI SPI (polled FIFO) ---------------- */

static VOID GeniPacking8(PDEV_CTX c)
{
    ULONG cfg[4] = { 0 }, i, idx = 7, cfg0, cfg1;
    for (i = 0; i < 4; i++) {
        cfg[i] = (idx << 5) | (1u << 4) | (7u << 1);
        idx = ((i + 1) * 8) + 7;
    }
    cfg[3] |= 1u;
    cfg0 = cfg[0] | (cfg[1] << 10);
    cfg1 = cfg[2] | (cfg[3] << 10);
    WrSe(c, SE_GENI_TX_PACKING_CFG0, cfg0);
    WrSe(c, SE_GENI_TX_PACKING_CFG1, cfg1);
    WrSe(c, SE_GENI_RX_PACKING_CFG0, cfg0);
    WrSe(c, SE_GENI_RX_PACKING_CFG1, cfg1);
    WrSe(c, SE_GENI_BYTE_GRAN, 0);
}

static NTSTATUS GeniInit(PDEV_CTX c)
{
    ULONG fw = RdSe(c, GENI_FW_REVISION_RO);
    ULONG proto = (fw >> 8) & 0xFFu;
    ULONG hw0 = RdSe(c, SE_HW_PARAM_0);
    CHAR dm[128];

    RtlStringCbPrintfA(dm, sizeof(dm), "GeniInit v2 fw=%08X proto=%lu hw0=%08X st=%08X",
                       fw, proto, hw0, RdSe(c, GENI_STATUS));
    DiagLog(dm);
    if (proto != 1u) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    WrSe(c, GENI_CGC_CTRL, RdSe(c, GENI_CGC_CTRL) | 0x7Fu);
    WrSe(c, SE_DMA_GENERAL_CFG, RdSe(c, SE_DMA_GENERAL_CFG) | 0xFu);
    WrSe(c, GENI_OUTPUT_CTRL, 0x7Fu);
    WrSe(c, GENI_FORCE_DEFAULT_REG, 1u);

    WrSe(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    WrSe(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    WrSe(c, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFu);
    WrSe(c, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFu);
    WrSe(c, SE_GENI_RX_WATERMARK_REG, 1u);
    WrSe(c, SE_GENI_RX_RFR_WATERMARK, 14u);
    WrSe(c, SE_GSI_EVENT_EN, 0u);
    WrSe(c, SE_GENI_DMA_MODE_EN, RdSe(c, SE_GENI_DMA_MODE_EN) & ~1u);
    WrSe(c, SE_IRQ_EN, RdSe(c, SE_IRQ_EN) | (1u << 2) | (1u << 3));
    WrSe(c, SE_GENI_M_IRQ_EN,
         RdSe(c, SE_GENI_M_IRQ_EN) | M_CMD_DONE | M_CMD_ERR_MASK |
         M_RX_FIFO_WM | M_RX_FIFO_LAST | M_TX_FIFO_WM);

    WrSe(c, SE_SPI_LOOPBACK, 0u);
    WrSe(c, SE_SPI_DEMUX_SEL, 0u);
    WrSe(c, SE_SPI_DEMUX_OUTPUT_INV, 0u);
    WrSe(c, SE_SPI_CPHA, 0u);
    WrSe(c, SE_SPI_CPOL, 0u);
    WrSe(c, SE_SPI_WORD_LEN, 8u - 4u);
    WrSe(c, SE_SPI_TRANS_CFG, RdSe(c, SE_SPI_TRANS_CFG) & ~(1u << 1));
    WrSe(c, SE_SPI_PRE_POST_CMD_DLY, 0u);
    GeniPacking8(c);

    WrSe(c, GENI_CLK_SEL, 0u);
    WrSe(c, GENI_SER_M_CLK_CFG, (2u << 4) | 1u);
    WrSe(c, GENI_SER_S_CLK_CFG, (2u << 4) | 1u);
    c->spiFastClk = FALSE;
    c->spiBoostStage = 0u;
    c->chosenDfsIdx = 0u;
    c->chosenDfsHz = 0u;
    return STATUS_SUCCESS;
}

static ULONG CalcRcg2Hz(ULONG cfg, ULONG mReg, ULONG nReg)
{
    ULONG src = (cfg >> 8) & 0x7u;
    ULONG rawDiv = cfg & 0x1Fu;
    ULONG hidDiv2 = (rawDiv == 0u) ? 2u : (rawDiv + 1u);
    ULONG mode = (cfg >> 12) & 0x3u;
    ULONGLONG parentHz = 0;
    ULONGLONG hz;
    if (cfg == 0u || cfg == 0xFFFFFFFFu) return 0u;
    if (src == 0u) parentHz = 19200000ULL;
    else if (src == 6u) parentHz = 300000000ULL;
    else return 0u;
    hz = (parentHz * 2ULL) / (ULONGLONG)hidDiv2;
    if (mode == 2u) {
        ULONG m = mReg & 0xFFFFu;
        ULONG nMinusM = (~nReg) & 0xFFFFu;
        ULONG n = m + nMinusM;
        if (m == 0u || n == 0u) return 0u;
        hz = (hz * (ULONGLONG)m) / (ULONGLONG)n;
    }
    return (hz > 0xFFFFFFFFULL) ? 0u : (ULONG)hz;
}

static VOID ReadS0DfsTable(ULONG dfsCfg[8], ULONG dfsM[8], ULONG dfsN[8])
{
    PHYSICAL_ADDRESS pa;
    PUCHAR p;
    ULONG i;
    for (i = 0; i < 8u; i++) dfsCfg[i] = dfsM[i] = dfsN[i] = 0xDEADBEEFu;
    pa.QuadPart = (LONGLONG)DBY_GCC_WRAP2_S0_PAGE;
    p = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (p) {
        PUCHAR base = p + DBY_GCC_WRAP2_S0_OFF;
        for (i = 0; i < 8u; i++) {
            dfsCfg[i] = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x1Cu + 4u * i));
            dfsM[i]   = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x5Cu + 4u * i));
            dfsN[i]   = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x9Cu + 4u * i));
        }
        MmUnmapIoSpace(p, 0x1000u);
    }
}

static BOOLEAN SelectDfsClock(PDEV_CTX c, ULONG maxHz, ULONG *outIdx, ULONG *outHz)
{
    ULONG dfsCfg[8], dfsM[8], dfsN[8];
    ULONG i, bestIdx = 0u, bestHz = 0u;
    ReadS0DfsTable(dfsCfg, dfsM, dfsN);
    for (i = 0; i < 8u; i++) {
        ULONG hz = CalcRcg2Hz(dfsCfg[i], dfsM[i], dfsN[i]);
        CHAR dm[128];
        RtlStringCbPrintfA(dm, sizeof(dm), "v38 DFS[%lu]: cfg=%08X m=%04X n=%04X -> %luHz",
            i, dfsCfg[i], dfsM[i] & 0xFFFFu, dfsN[i] & 0xFFFFu, hz);
        DiagLog(dm);
        if (hz > 19200000u && hz <= maxHz && hz > bestHz) {
            bestHz = hz;
            bestIdx = i;
        }
    }
    if (bestIdx == 0u || bestHz == 0u) return FALSE;
    *outIdx = bestIdx;
    *outHz = bestHz;
    /* Safely switch SE_GENI_CLK_SEL while serial engine is idle */
    WrSe(c, GENI_SER_M_CLK_CFG, (2u << 4)); /* disable SER_CLK during switch */
    WrSe(c, GENI_SER_S_CLK_CFG, (2u << 4));
    KeMemoryBarrier();
    WrSe(c, GENI_CLK_SEL, bestIdx);
    KeMemoryBarrier();
    WrSe(c, GENI_SER_M_CLK_CFG, (2u << 4) | 1u);
    WrSe(c, GENI_SER_S_CLK_CFG, (2u << 4) | 1u);
    c->spiFastClk = FALSE;
    c->chosenDfsIdx = bestIdx;
    c->chosenDfsHz = bestHz;
    {
        CHAR lm[96];
        RtlStringCbPrintfA(lm, sizeof(lm), "v38 DFS selected slot %lu (%luHz) div=2", bestIdx, bestHz);
        DiagLog(lm);
    }
    return TRUE;
}

static VOID ReadS0Rcg(PDEV_CTX c, ULONG *cmd, ULONG *cfg, ULONG *m, ULONG *n, ULONG *d, ULONG *dfs)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR p;
    UNREFERENCED_PARAMETER(c);
    *cmd = *cfg = *m = *n = *d = *dfs = 0xDEADBEEFu;
    pa.QuadPart = (LONGLONG)DBY_GCC_WRAP2_S0_PAGE;
    p = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (p) {
        volatile ULONG *r = (volatile ULONG *)(p + DBY_GCC_WRAP2_S0_OFF);
        *cmd = READ_REGISTER_ULONG(r + 0);
        *cfg = READ_REGISTER_ULONG(r + 1);
        *m   = READ_REGISTER_ULONG(r + 2);
        *n   = READ_REGISTER_ULONG(r + 3);
        *d   = READ_REGISTER_ULONG(r + 4);
        *dfs = READ_REGISTER_ULONG(r + 5);
        MmUnmapIoSpace(p, 0x1000u);
    }
}

/* Match dby-bt.c SetS6Clock: program gcc_qupv3_wrap2_s0_clk_src (@0x11E010) from GPLL0_OUT_EVEN (300MHz, src=6). */
static BOOLEAN SetS0Clock(PDEV_CTX c, ULONG m, ULONG n, ULONG hz)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR p;
    BOOLEAN ok = FALSE;
    pa.QuadPart = (LONGLONG)DBY_GCC_WRAP2_S0_PAGE;
    p = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (p) {
        volatile ULONG *r = (volatile ULONG *)(p + DBY_GCC_WRAP2_S0_OFF);
        ULONG cmd0 = READ_REGISTER_ULONG(r + 0);
        ULONG cfg0 = READ_REGISTER_ULONG(r + 1);
        ULONG dfs  = READ_REGISTER_ULONG(r + 5);
        ULONG t;
        CHAR lm[160];
        if (!c->rcgSaved) {
            c->rcgOrigCfg = cfg0;
            c->rcgOrigM   = READ_REGISTER_ULONG(r + 2);
            c->rcgOrigN   = READ_REGISTER_ULONG(r + 3);
            c->rcgOrigD   = READ_REGISTER_ULONG(r + 4);
            c->rcgSaved   = TRUE;
        }
        if (!(dfs & 1u) && !(cmd0 & 1u)) {
            WRITE_REGISTER_ULONG(r + 2, m);
            WRITE_REGISTER_ULONG(r + 3, (~(n - m)) & 0xFFFFu);
            WRITE_REGISTER_ULONG(r + 4, (~n) & 0xFFFFu);
            WRITE_REGISTER_ULONG(r + 1, (cfg0 & ~0x37FFu) | 1u | (6u << 8) | 0x2000u);
            KeMemoryBarrier();
            WRITE_REGISTER_ULONG(r + 0, cmd0 | 1u);
            for (t = 0; t < 500u && (READ_REGISTER_ULONG(r + 0) & 1u); t++) KeStallExecutionProcessor(1);
            ok = !(READ_REGISTER_ULONG(r + 0) & 1u);
        }
        RtlStringCbPrintfA(lm, sizeof(lm), "v37 RCG0 %luHz: cmd=%08X cfg=%08X->%08X dfs=%08X %s",
            hz, cmd0, cfg0, READ_REGISTER_ULONG(r + 1), dfs, ok ? "ok" : "SKIP/FAIL");
        DiagLog(lm);
        MmUnmapIoSpace(p, 0x1000u);
    }
    return ok;
}

static VOID RestoreS0Clock(PDEV_CTX c)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR p;
    if (!c->rcgSaved) return;
    pa.QuadPart = (LONGLONG)DBY_GCC_WRAP2_S0_PAGE;
    p = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (p) {
        volatile ULONG *r = (volatile ULONG *)(p + DBY_GCC_WRAP2_S0_OFF);
        ULONG t;
        WRITE_REGISTER_ULONG(r + 2, c->rcgOrigM);
        WRITE_REGISTER_ULONG(r + 3, c->rcgOrigN);
        WRITE_REGISTER_ULONG(r + 4, c->rcgOrigD);
        WRITE_REGISTER_ULONG(r + 1, c->rcgOrigCfg);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG(r + 0, READ_REGISTER_ULONG(r + 0) | 1u);
        for (t = 0; t < 500u && (READ_REGISTER_ULONG(r + 0) & 1u); t++) KeStallExecutionProcessor(1);
        DiagLog("v37 RCG0 restored to boot default");
        MmUnmapIoSpace(p, 0x1000u);
    }
}

static VOID GeniSetSpiDiv(PDEV_CTX c, ULONG div)
{
    WrSe(c, GENI_SER_M_CLK_CFG, (div << 4) | 1u);
    WrSe(c, GENI_SER_S_CLK_CFG, (div << 4) | 1u);
    c->spiFastClk = (div == 1u);
}

static NTSTATUS GeniXfer(PDEV_CTX c, const UCHAR *tx, UCHAR *rx, ULONG len)
{
    ULONG txw = 0, words = (len + 3u) / 4u, got = 0, st = 0, spin = 0;
    ULONG stalls = 0, iters = 0;
    LARGE_INTEGER t0, t1, ta, tb;
    LONGLONG txAcc = 0, rxAcc = 0, stAcc = 0;
    BOOLEAN track = (len >= NVT_FRAME_LEN);

    if (len == 0) return STATUS_INVALID_PARAMETER;
    if (track) t0 = KeQueryPerformanceCounter(NULL);
    WrSe(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    WrSeNF(c, SE_SPI_TX_TRANS_LEN, len);
    WrSeNF(c, SE_SPI_RX_TRANS_LEN, rx ? len : 0u);
    WrSe(c, SE_GENI_M_CMD0, (rx ? SPI_FULL_DUPLEX : SPI_TX_ONLY) << 27);

    /* Prime TX FIFO immediately so wire transfer begins right away */
    {
        ULONG space = (words < FIFO_DEPTH - 1u) ? words : (FIFO_DEPTH - 1u);
        ULONG n;
        if (track) ta = KeQueryPerformanceCounter(NULL);
        for (n = 0; n < space; n++) {
            ULONG off = txw * 4u, w;
            if (off + 4u <= len) {
                w = (ULONG)tx[off] | ((ULONG)tx[off + 1u] << 8) |
                    ((ULONG)tx[off + 2u] << 16) | ((ULONG)tx[off + 3u] << 24);
            } else {
                ULONG b;
                w = 0u;
                for (b = 0; b < 4u && off + b < len; b++) w |= (ULONG)tx[off + b] << (8u * b);
            }
            WrSeNF(c, SE_GENI_TX_FIFOn, w);
            txw++;
        }
        if (track) {
            tb = KeQueryPerformanceCounter(NULL);
            txAcc += (tb.QuadPart - ta.QuadPart);
        }
    }

    for (;;) {
        ULONG didWork = 0u;
        BOOLEAN ioDone;
        iters++;

        /* 1. Drain RX first so SPI wire keeps shifting while we read back words */
        if (rx && got < len) {
            ULONG wc;
            if (track) ta = KeQueryPerformanceCounter(NULL);
            wc = RdSeNF(c, SE_GENI_RX_FIFO_STATUS) & RX_FIFO_WC_MSK;
            if (wc > 0u) {
                ULONG k;
                for (k = 0; k < wc; k++) {
                    ULONG w = RdSeNF(c, SE_GENI_RX_FIFOn);
                    if (got + 4u <= len) {
                        rx[got]      = (UCHAR)(w);
                        rx[got + 1u] = (UCHAR)(w >> 8);
                        rx[got + 2u] = (UCHAR)(w >> 16);
                        rx[got + 3u] = (UCHAR)(w >> 24);
                        got += 4u;
                    } else {
                        ULONG b;
                        for (b = 0; b < 4u && got < len; b++, got++) {
                            rx[got] = (UCHAR)(w >> (8u * b));
                        }
                    }
                }
                didWork = 1u;
            }
            if (track) {
                tb = KeQueryPerformanceCounter(NULL);
                rxAcc += (tb.QuadPart - ta.QuadPart);
            }
        }

        /* 2. Refill TX FIFO burst without reading M_IRQ_STATUS afterward (avoids read-after-write bridge stall) */
        if (txw < words) {
            ULONG txwc;
            if (track) ta = KeQueryPerformanceCounter(NULL);
            txwc = RdSeNF(c, SE_GENI_TX_FIFO_STATUS) & TX_FIFO_WC_MSK;
            if (txwc < FIFO_DEPTH - 1u) {
                ULONG space = (FIFO_DEPTH - 1u) - txwc;
                ULONG rem = words - txw;
                ULONG n;
                if (space > rem) space = rem;
                for (n = 0; n < space; n++) {
                    ULONG off = txw * 4u, w;
                    if (off + 4u <= len) {
                        w = (ULONG)tx[off] | ((ULONG)tx[off + 1u] << 8) |
                            ((ULONG)tx[off + 2u] << 16) | ((ULONG)tx[off + 3u] << 24);
                    } else {
                        ULONG b;
                        w = 0u;
                        for (b = 0; b < 4u && off + b < len; b++) w |= (ULONG)tx[off + b] << (8u * b);
                    }
                    WrSeNF(c, SE_GENI_TX_FIFOn, w);
                    txw++;
                }
                didWork = 1u;
            }
            if (track) {
                tb = KeQueryPerformanceCounter(NULL);
                txAcc += (tb.QuadPart - ta.QuadPart);
            }
        }

        /* 3. Only poll M_IRQ_STATUS when transfer I/O is finished (or every 32nd iter for error check).
         *    Zero in-loop M_IRQ_CLEAR writes; final M_CMD_DONE clears all bits once. */
        ioDone = (txw >= words && (!rx || got >= len));
        if (ioDone || ((iters & 0x1Fu) == 0u)) {
            st = RdSeNF(c, SE_GENI_M_IRQ_STATUS);
            if (st & M_CMD_ERR_MASK) {
                if (RdSe(c, GENI_STATUS) & 1u) {
                    WrSe(c, SE_GENI_M_CMD_CTRL_REG, 1u << 2);
                    KeStallExecutionProcessor(100);
                }
                WrSe(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
                return STATUS_IO_DEVICE_ERROR;
            }
            if (ioDone && (st & M_CMD_DONE)) {
                WrSe(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
                if (track) {
                    LONGLONG dt;
                    t1 = KeQueryPerformanceCounter(NULL);
                    dt = t1.QuadPart - t0.QuadPart;
                    c->perf.lastXferTicks = dt;
                    c->perf.lastXferIters = iters;
                    c->perf.lastXferStalls = stalls;
                    c->perf.lastXferLen = len;
                    c->perf.totalXferIters += iters;
                    c->perf.totalXferStalls += stalls;
                    c->perf.xferTxTicks += txAcc;
                    c->perf.xferRxTicks += rxAcc;
                    c->perf.xferStallTicks += stAcc;
                    if (dt > c->perf.maxXferTicks) c->perf.maxXferTicks = dt;
                }
                return STATUS_SUCCESS;
            }
        }
        if (++spin > 800000u) break;
        if (!didWork) {
            if (track) ta = KeQueryPerformanceCounter(NULL);
            stalls++;
            KeStallExecutionProcessor(1);
            if (track) {
                tb = KeQueryPerformanceCounter(NULL);
                stAcc += (tb.QuadPart - ta.QuadPart);
            }
        }
    }

    WrSe(c, SE_GENI_M_CMD_CTRL_REG, 1u << 2);
    KeStallExecutionProcessor(100);
    WrSe(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu);
    return STATUS_IO_TIMEOUT;
}

/* ---------------- Novatek N9Z SPI & Firmware Download ---------------- */

static NTSTATUS NvtSetPage(PDEV_CTX c, ULONG addr)
{
    UCHAR tx[3] = {
        NVT_PAGE_WRITE,
        (UCHAR)((addr >> 15) & 0x7Fu),
        (UCHAR)((addr >> 7) & 0xFFu)
    };
    return GeniXfer(c, tx, NULL, 3u);
}

static NTSTATUS NvtWriteByte(PDEV_CTX c, ULONG addr, UCHAR val)
{
    UCHAR tx[2] = { (UCHAR)((addr & 0x7Fu) | 0x80u), val };
    NTSTATUS st = NvtSetPage(c, addr);
    return NT_SUCCESS(st) ? GeniXfer(c, tx, NULL, 2u) : st;
}

static NTSTATUS NvtWriteBuf(PDEV_CTX c, ULONG addr, const UCHAR *data, ULONG len)
{
    NTSTATUS st;
    if (len > NVT_FW_TX_BLOCK) return STATUS_INVALID_PARAMETER;
    st = NvtSetPage(c, addr);
    if (!NT_SUCCESS(st)) return st;
    c->spiTx[0] = (UCHAR)((addr & 0x7Fu) | 0x80u);
    RtlCopyMemory(c->spiTx + 1, data, len);
    return GeniXfer(c, c->spiTx, NULL, len + 1u);
}

static NTSTATUS NvtWriteU24(PDEV_CTX c, ULONG addr, ULONG v)
{
    UCHAR b[3] = { (UCHAR)(v & 0xFFu), (UCHAR)((v >> 8) & 0xFFu), (UCHAR)((v >> 16) & 0xFFu) };
    return NvtWriteBuf(c, addr, b, 3u);
}

static NTSTATUS NvtWriteU32(PDEV_CTX c, ULONG addr, ULONG v)
{
    UCHAR b[4] = {
        (UCHAR)(v & 0xFFu), (UCHAR)((v >> 8) & 0xFFu),
        (UCHAR)((v >> 16) & 0xFFu), (UCHAR)((v >> 24) & 0xFFu)
    };
    return NvtWriteBuf(c, addr, b, 4u);
}

static NTSTATUS NvtReadRaw(PDEV_CTX c, ULONG addr, UCHAR *buf, ULONG len)
{
    NTSTATUS st;
    if (len < 3u || len > NVT_FRAME_LEN) return STATUS_INVALID_PARAMETER;
    st = NvtSetPage(c, addr);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(c->spiTx, len);
    c->spiTx[0] = (UCHAR)(addr & 0x7Fu);
    return GeniXfer(c, c->spiTx, buf, len);
}

static NTSTATUS NvtSendLongCmd(PDEV_CTX c, UCHAR cmd, UCHAR sub, UCHAR p1, UCHAR p2, UCHAR *outPrev, UCHAR *outNew)
{
    UCHAR buf[4] = { 0 };
    UCHAR tx[7] = { 0 };
    UCHAR stamp = 0, idx = 0;
    NTSTATUS st = STATUS_IO_DEVICE_ERROR;
    ULONG attempt, poll;

    for (attempt = 0; attempt < 3u; attempt++) {
        RtlZeroMemory(buf, sizeof(buf));
        st = NvtReadRaw(c, NVT_N9Z_CMD_STAMP_ADDR, buf, 3u);
        if (!NT_SUCCESS(st)) continue;
        stamp = buf[2];

        st = NvtSetPage(c, NVT_N9Z_CMD_ADDR);
        if (!NT_SUCCESS(st)) continue;

        idx = (UCHAR)((stamp + 1u) & 0x0Fu);
        tx[0] = (UCHAR)((NVT_N9Z_CMD_ADDR & 0x7Fu) | 0x80u);
        tx[1] = cmd;
        tx[2] = sub;
        tx[3] = p1;
        tx[4] = p2;
        tx[5] = idx;
        tx[6] = (UCHAR)(~(tx[1] + tx[2] + tx[3] + tx[4] + tx[5]) + 1u);

        st = GeniXfer(c, tx, NULL, sizeof(tx));
        if (!NT_SUCCESS(st)) continue;

        st = STATUS_IO_TIMEOUT;
        for (poll = 0; poll < 8u; poll++) {
            SleepMs(2);
            RtlZeroMemory(buf, sizeof(buf));
            if (NT_SUCCESS(NvtReadRaw(c, NVT_N9Z_CMD_STAMP_ADDR, buf, 3u)) && buf[2] == idx) {
                st = STATUS_SUCCESS;
                break;
            }
        }
        if (NT_SUCCESS(st)) break;
    }
    if (outPrev) *outPrev = stamp;
    if (outNew)  *outNew  = idx;
    return st;
}

static NTSTATUS NvtSendPenStatus(PDEV_CTX c, BOOLEAN connected)
{
    UCHAR stamp = 0, idx = 0;
    UCHAR f1 = (c->penFreq1 > 0u && c->penFreq1 < 0xF2u) ? c->penFreq1 : 0x8Bu;
    UCHAR f2 = (c->penFreq2 > 0u && c->penFreq2 < 0xF2u) ? c->penFreq2 : 0xC3u;
    NTSTATUS stIdle = STATUS_SUCCESS, st, stId = STATUS_SUCCESS, stFreq = STATUS_SUCCESS;
    CHAR dm[180];

    if (connected) {
        /* v26: thp_afe_force_exit_idle (15 BB 00 00) before C2 so NT36523 reliably enters A55A5AA5 */
        stIdle = NvtSendLongCmd(c, 0x15u, 0xBBu, 0x00u, 0x00u, NULL, NULL);
        SleepMs(10);
    }
    st = NvtSendLongCmd(c, NVT_CMD_PEN_STATUS, 0xBBu, connected ? 0x01u : 0x00u, 0x00u, &stamp, &idx);
    if (connected && NT_SUCCESS(st)) {
        SleepMs(5);
        stId   = NvtSendLongCmd(c, 0xCAu, 0x04u, 0x05u, 0x00u, NULL, NULL);
        SleepMs(5);
        stFreq = NvtSendLongCmd(c, 0xCAu, 0x00u, f1, f2, NULL, NULL);
        c->penFreq1 = f1;
        c->penFreq2 = f2;
        c->penFreqPending = FALSE;
        if (c->penTipDown) {
            USHORT p = (USHORT)c->penPressure;
            SleepMs(3);
            (VOID)NvtSendLongCmd(c, 0xCAu, 0x05u, (UCHAR)(p >> 8), (UCHAR)(p & 0xFFu), NULL, NULL);
            c->penPressPending = FALSE;
        }
    }

    c->penAcked = NT_SUCCESS(st) ? connected : FALSE;
    c->lastPenCmdStatus = (ULONG)st;
    if (connected) {
        c->penPalmHoldTicks = 20u; /* mute transient post-C2 capacitive frames for ~80ms */
    }
    if (!connected || c->penRearmLogCnt < 4u) {
        if (connected) c->penRearmLogCnt++;
        RtlStringCbPrintfA(dm, sizeof(dm),
            "v26 NvtSendPenStatus(%u) IDLE=%08X C2=%08X CA04=%08X CA00(%02X,%02X)=%08X stamp=0x%02X->0x%02X",
            connected ? 1u : 0u, stIdle, st, stId, (ULONG)f1, (ULONG)f2, stFreq, stamp, idx);
        DiagLog(dm);
    }
    return st;
}

static ULONG RdLe32(const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

static USHORT RdLe16(const UCHAR *p)
{
    return (USHORT)((USHORT)p[0] | ((USHORT)p[1] << 8));
}

static NTSTATUS NvtParseFw(const UCHAR *fw, ULONG fwSize, NVT_FW_SEG *segs)
{
    ULONG pos = fwSize, end = 0, i;

    if (fwSize < 0x200u || fwSize > NVT_FW_MAX_SIZE) return STATUS_INVALID_IMAGE_FORMAT;
    for (i = 0; i < 0x31u; i++) {
        if (pos < 3u) break;
        if ((fw[pos - 3] == 'N' && fw[pos - 2] == 'V' && fw[pos - 1] == 'T') ||
            (fw[pos - 3] == 'M' && fw[pos - 2] == 'O' && fw[pos - 1] == 'D')) {
            end = pos;
            break;
        }
        if (pos <= 0x1000u) break;
        pos -= 0x1000u;
    }
    if (!end || end > fwSize || RdLe32(fw) >= end) return STATUS_INVALID_IMAGE_FORMAT;

    RtlZeroMemory(segs, sizeof(NVT_FW_SEG) * NVT_FW_SEG_MAX);
    segs[0].binOff = RdLe32(fw + 0x00); segs[0].sram = RdLe32(fw + 0x04);
    segs[0].size   = RdLe32(fw + 0x08); segs[0].crc  = RdLe32(fw + 0x18);
    segs[1].binOff = RdLe32(fw + 0x0C); segs[1].sram = RdLe32(fw + 0x10);
    segs[1].size   = RdLe32(fw + 0x14); segs[1].crc  = RdLe32(fw + 0x1C);
    for (i = 2; i < 5; i++) {
        const UCHAR *p = fw + 0x30 + (i - 2) * 0x10;
        segs[i].sram = RdLe32(p); segs[i].size = RdLe32(p + 4); segs[i].binOff = RdLe32(p + 8);
    }
    segs[14].sram = RdLe32(fw + 0xF0); segs[14].size = RdLe32(fw + 0xF4); segs[14].binOff = RdLe32(fw + 0xF8);
    if (fwSize >= 0x1000u && (UCHAR)(fw[fwSize - 0x1000u] + fw[fwSize - 0xFFFu]) == 0xFFu) {
        segs[15].sram = RdLe32(fw + 0x1F0); segs[15].size = RdLe32(fw + 0x1F4); segs[15].binOff = RdLe32(fw + 0x1F8);
    }
    for (i = 0; i < NVT_FW_SEG_MAX; i++) {
        if (!segs[i].size) continue;
        if ((ULONGLONG)segs[i].binOff + segs[i].size + 1ULL > end) return STATUS_INVALID_IMAGE_FORMAT;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NvtDownloadFw(PDEV_CTX c, const UCHAR *fw, ULONG fwSize)
{
    NVT_FW_SEG segs[NVT_FW_SEG_MAX];
    UCHAR buf[8];
    NTSTATUS st;
    ULONG i;

    st = NvtParseFw(fw, fwSize, segs);
    if (!NT_SUCCESS(st)) return st;

    st = NvtWriteByte(c, NVT_SW_RESET_ADDR, NVT_BOOTLOADER_ENTER);
    if (!NT_SUCCESS(st)) return st;
    SleepMs(10);

    st = NvtWriteU24(c, NVT_REG_ILM_DES, segs[0].sram);
    if (NT_SUCCESS(st)) st = NvtWriteU24(c, NVT_REG_ILM_LEN, segs[0].size);
    if (NT_SUCCESS(st)) st = NvtWriteU32(c, NVT_REG_ILM_CRC, segs[0].crc);
    if (NT_SUCCESS(st)) st = NvtWriteU24(c, NVT_REG_DLM_DES, segs[1].sram);
    if (NT_SUCCESS(st)) st = NvtWriteU24(c, NVT_REG_DLM_LEN, segs[1].size);
    if (NT_SUCCESS(st)) st = NvtWriteU32(c, NVT_REG_DLM_CRC, segs[1].crc);
    if (NT_SUCCESS(st)) st = NvtWriteByte(c, NVT_REG_TX_AUTO_COPY, NVT_BOOTLOADER_ENTER);
    if (!NT_SUCCESS(st)) return st;

    for (i = 0; i < NVT_FW_SEG_MAX; i++) {
        ULONG addr = segs[i].sram, off = 0, left;
        if (!segs[i].size) continue;
        left = segs[i].size + 1u;
        while (left > 0) {
            ULONG chunk = (left < NVT_FW_TX_BLOCK) ? left : NVT_FW_TX_BLOCK;
            st = NvtWriteBuf(c, addr, fw + segs[i].binOff + off, chunk);
            if (!NT_SUCCESS(st)) return st;
            addr += chunk; off += chunk; left -= chunk;
        }
    }

    for (i = 0; i < 200u; i++) {
        st = NvtReadRaw(c, NVT_REG_FW_DMA_INFO, buf, 3u);
        if (!NT_SUCCESS(st)) return st;
        if (buf[2] == 0) break;
        SleepMs(5);
    }
    if (i == 200u) return STATUS_IO_TIMEOUT;

    st = NvtReadRaw(c, NVT_REG_BLD_CRC_EN, buf, 3u);
    if (NT_SUCCESS(st)) st = NvtWriteByte(c, NVT_REG_BLD_CRC_EN, (UCHAR)(buf[2] | 0x80u));
    if (NT_SUCCESS(st)) st = NvtWriteByte(c, NVT_REG_FW_STATUS, 0u);
    if (NT_SUCCESS(st)) st = NvtWriteByte(c, NVT_REG_CMD, NVT_FW_START_CMD);
    if (NT_SUCCESS(st)) st = NvtReadRaw(c, NVT_REG_BOOT_READY, buf, 3u);
    if (NT_SUCCESS(st)) st = NvtWriteByte(c, NVT_REG_BOOT_READY, (UCHAR)(buf[2] | 0x01u));
    if (!NT_SUCCESS(st)) return st;

    SleepMs(15);
    for (i = 0; i < 200u; i++) {
        RtlZeroMemory(buf, sizeof(buf));
        st = NvtReadRaw(c, NVT_REG_FW_STATUS, buf, 8u);
        if (!NT_SUCCESS(st)) return st;
        if (buf[2] >= 0xA0u && buf[2] <= 0xAFu) {
            CHAR dm[80];
            RtlStringCbPrintfA(dm, sizeof(dm), "FW running status=0x%02X after %lu", buf[2], i);
            DiagLog(dm);
            return STATUS_SUCCESS;
        }
        SleepMs(10);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS LoadFile(PCWSTR path, UCHAR **buf, ULONG *len)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    FILE_STANDARD_INFORMATION fsi;
    NTSTATUS st;

    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fsi, sizeof(fsi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fsi.EndOfFile.QuadPart < 0x1000 || fsi.EndOfFile.QuadPart > NVT_FW_MAX_SIZE)) {
        st = STATUS_INVALID_IMAGE_FORMAT;
    }
    if (NT_SUCCESS(st)) {
        *len = fsi.EndOfFile.LowPart;
        *buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, *len, 'WFBD');
        if (!*buf) {
            st = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            st = ZwReadFile(h, NULL, NULL, NULL, &io, *buf, *len, NULL, NULL);
            if (!NT_SUCCESS(st)) {
                ExFreePool(*buf);
                *buf = NULL;
            }
        }
    }
    ZwClose(h);
    return st;
}

/* ---------------- 32x50 AFE Frame Solving (patches 0111 + 0113 + 0117) ---------------- */

static BOOLEAN NvtStatusValid(const UCHAR *buf)
{
    if (buf[0] != 0xFFu || buf[1] != 0xFFu || !(buf[2] & 0x40u)) return FALSE;
    return (UCHAR)((buf[2] & 0xBFu) + buf[3] + buf[4] + buf[5]) == 0u;
}

static BOOLEAN NvtPenFrame(const UCHAR *buf)
{
    return NvtStatusValid(buf) &&
           buf[NVT_FRAME_NODE_OFFSET + 0] == 0xA5u &&
           buf[NVT_FRAME_NODE_OFFSET + 1] == 0x5Au &&
           buf[NVT_FRAME_NODE_OFFSET + 2] == 0x5Au &&
           buf[NVT_FRAME_NODE_OFFSET + 3] == 0xA5u;
}

static BOOLEAN NvtFrameValid(const UCHAR *buf)
{
    ULONG i, near = 0;
    if (!NvtStatusValid(buf)) return FALSE;
    for (i = 0; i < NVT_FRAME_NODES; i++) {
        INT16 d = (INT16)(RdLe16(buf + NVT_FRAME_NODE_OFFSET + i * 2u) - NVT_NODE_BASELINE);
        if (d >= -NVT_AFE_WINDOW && d <= NVT_AFE_WINDOW) near++;
    }
    return (near * 100u) >= (NVT_FRAME_NODES * NVT_AFE_VALID_PCT);
}

static BOOLEAN NvtIsEdgeNode(INT32 row, INT32 col)
{
    return row <= 1 || row >= (INT32)NVT_ROWS - 2 ||
           col <= 1 || col >= (INT32)NVT_COLS - 2;
}

/* Undo truncated-normal centroid bias near the outer edges of the sense array (patch 0113). */
static LONGLONG NvtEdgeFixAxis(LONGLONG q14, ULONG nodes)
{
    LONGLONG idx, rev, last;
    if (q14 < 0 || nodes < 2u) return q14;
    idx = q14 / 1024LL;
    if (idx < (LONGLONG)NVT_EDGE_FIX_STEPS) {
        return (LONGLONG)g_EdgeFixTab[idx] * 1024LL;
    }
    last = (LONGLONG)(nodes - 1u) * 16384LL;
    rev = last - q14;
    if (rev >= 0 && rev < (LONGLONG)NVT_EDGE_FIX_STEPS * 1024LL) {
        return last - (LONGLONG)g_EdgeFixTab[rev / 1024LL] * 1024LL;
    }
    return q14;
}

/* HarmonyOS libtsa linear formula: px = (node + 0.5) * res / nodes (patch 0111). */
static USHORT NvtAxisPx(LONGLONG q14, ULONG res, ULONG nodes)
{
    LONGLONG px;
    if (q14 < 0) q14 = 0;
    px = (q14 * (LONGLONG)res) / ((LONGLONG)nodes * 16384LL);
    if (px < 0) px = 0;
    if ((ULONG)px >= res) px = (LONGLONG)(res - 1u);
    return (USHORT)px;
}

static BOOLEAN NvtEdgeGhost(const DEV_CTX *c, INT32 rowNode)
{
    INT32 r, col;
    INT32 r0 = (rowNode > 2) ? (rowNode - 2) : 0;
    INT32 r1 = (rowNode + 2 < (INT32)NVT_ROWS) ? (rowNode + 2) : ((INT32)NVT_ROWS - 1);
    for (r = r0; r <= r1; r++) {
        for (col = (INT32)NVT_COLS - 4; col < (INT32)NVT_COLS; col++) {
            ULONG idx = (ULONG)(r * (INT32)NVT_COLS + col);
            if (idx < NVT_FRAME_NODES && c->delta[idx] > NVT_THRESHOLD) return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN NvtNearActiveContact(const DEV_CTX *c, INT32 row, INT32 col)
{
    ULONG j;
    INT32 rQ4 = row << 4, cQ4 = col << 4;
    for (j = 0; j < MAX_CONTACTS; j++) {
        INT32 dr, dc;
        if (!c->prev[j].active) continue;
        dr = rQ4 - c->prev[j].rowQ4;
        dc = cQ4 - c->prev[j].colQ4;
        if (dr < 0) dr = -dr;
        if (dc < 0) dc = -dc;
        if (dr <= 48 && dc <= 48) return TRUE; /* within 3 sensor nodes of active contact */
    }
    return FALSE;
}

static ULONG NvtScanContacts(PDEV_CTX c, NVT_CONTACT *out)
{
    typedef struct {
        INT32 r;
        INT32 col;
        INT32 val;
        BOOLEAN keepMode;
    } NVT_PEAK;

    NVT_PEAK peaks[32];
    ULONG nPeaks = 0, i, p, a, found = 0, totalWarm = 0;
    INT32 accR[MAX_CONTACTS], accC[MAX_CONTACTS];
    /* Strict pen-mode palm rejection ONLY when pen is undocked and actively writing/just lifted */
    BOOLEAN penPalmMode = (c->penDesired && !c->hallPenDocked && (c->penTipDown || c->penPalmHoldTicks > 0u));

    c->palmSeen = FALSE;

    if (penPalmMode) {
        for (i = 0; i < NVT_FRAME_NODES; i++) {
            if (c->delta[i] >= 120) totalWarm++;
        }
        if (totalWarm >= 14u) {
            c->palmSeen = TRUE;
            return 0u; /* Resting palm/hand (even if split into multiple islands) */
        }
    }

    /* Step 1: Collect true 3x3 local maxima (deterministic plateau tie-break: > earlier, >= later) */
    for (i = 0; i < NVT_FRAME_NODES; i++) {
        INT32 r = (INT32)(i / NVT_COLS);
        INT32 col = (INT32)(i % NVT_COLS);
        INT32 v = c->delta[i];
        BOOLEAN keepMode = (c->touchActive && NvtNearActiveContact(c, r, col));
        INT32 seedThr = keepMode ? NVT_THRESHOLD_KEEP : NVT_THRESHOLD;
        INT32 dr, dc;
        BOOLEAN isMax = TRUE;

        if (v <= seedThr) continue;
        for (dr = -1; dr <= 1 && isMax; dr++) {
            INT32 rr = r + dr;
            if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
            for (dc = -1; dc <= 1; dc++) {
                INT32 cc = col + dc;
                ULONG nidx;
                INT32 nv;
                if ((dr == 0 && dc == 0) || cc < 0 || cc >= (INT32)NVT_COLS) continue;
                nidx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                if (nidx >= NVT_FRAME_NODES) continue;
                nv = c->delta[nidx];
                if (dr < 0 || (dr == 0 && dc < 0)) {
                    if (nv >= v) { isMax = FALSE; break; }
                } else {
                    if (nv > v) { isMax = FALSE; break; }
                }
            }
        }
        if (!isMax) continue;

        if (nPeaks < ARRAYSIZE(peaks)) {
            peaks[nPeaks].r = r;
            peaks[nPeaks].col = col;
            peaks[nPeaks].val = v;
            peaks[nPeaks].keepMode = keepMode;
            nPeaks++;
        } else {
            /* Replace smallest peak if this one is stronger */
            ULONG minIdx = 0, k;
            for (k = 1; k < nPeaks; k++) {
                if (peaks[k].val < peaks[minIdx].val) minIdx = k;
            }
            if (v > peaks[minIdx].val) {
                peaks[minIdx].r = r;
                peaks[minIdx].col = col;
                peaks[minIdx].val = v;
                peaks[minIdx].keepMode = keepMode;
            }
        }
    }

    /* Step 2: Sort candidate peaks descending by amplitude (strongest true finger center first) */
    for (p = 1; p < nPeaks; p++) {
        NVT_PEAK key = peaks[p];
        ULONG j = p;
        while (j > 0 && peaks[j - 1].val < key.val) {
            peaks[j] = peaks[j - 1];
            j--;
        }
        peaks[j] = key;
    }

    /* Step 3: Peak NMS + Saddle-valley check + 5x5 peak-window centroid */
    for (p = 0; p < nPeaks && found < MAX_CONTACTS; p++) {
        INT32 pr = peaks[p].r;
        INT32 pc = peaks[p].col;
        INT32 pv = peaks[p].val;
        BOOLEAN keepMode = peaks[p].keepMode;
        INT32 seedThr = keepMode ? NVT_THRESHOLD_KEEP : NVT_THRESHOLD;
        INT32 growThr = keepMode ? NVT_THRESHOLD_KEEP_LOW : NVT_THRESHOLD_LOW;
        INT32 wThr = (pv / 10 > growThr) ? (pv / 10) : growThr;
        BOOLEAN merged = FALSE;
        INT32 rr, cc, strong7 = 0, warm7 = 0, seed5 = 0;
        LONGLONG w2 = 0, sx2 = 0, sy2 = 0;
        INT32 rowC, colC, rowNode, colNode, edge;

        for (a = 0; a < found; a++) {
            INT32 dr = pr - accR[a];
            INT32 dc = pc - accC[a];
            INT32 dist2 = dr * dr + dc * dc;
            if (dist2 <= 5) {
                /* Within ~2.24 sensor nodes (~10.3mm): same fingertip plateau/shoulder */
                merged = TRUE;
                break;
            }
            if (dist2 <= 10) {
                /* 2.24..3.16 nodes: require a clear valley (<65% of smaller peak) to be 2 separate fingers */
                INT32 mr1 = (pr * 2 + accR[a]) / 3;
                INT32 mc1 = (pc * 2 + accC[a]) / 3;
                INT32 mr2 = (pr + accR[a] * 2) / 3;
                INT32 mc2 = (pc + accC[a] * 2) / 3;
                INT32 mv1 = c->delta[(ULONG)(mr1 * (INT32)NVT_COLS + mc1)];
                INT32 mv2 = c->delta[(ULONG)(mr2 * (INT32)NVT_COLS + mc2)];
                INT32 saddle = (mv1 < mv2) ? mv1 : mv2;
                if (saddle > (pv * 65) / 100) {
                    merged = TRUE;
                    break;
                }
            }
        }
        if (merged) continue;

        /* 7x7 palm density check around the true peak */
        for (rr = pr - 3; rr <= pr + 3; rr++) {
            if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
            for (cc = pc - 3; cc <= pc + 3; cc++) {
                ULONG widx;
                INT32 wd;
                if (cc < 0 || cc >= (INT32)NVT_COLS) continue;
                widx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                if (widx >= NVT_FRAME_NODES) continue;
                wd = c->delta[widx];
                if (wd > NVT_PALM_REF) strong7++;
                if (wd > growThr) warm7++;
            }
        }

        /* 5x5 peak-window weighted centroid */
        for (rr = pr - NVT_CENTROID_RADIUS; rr <= pr + NVT_CENTROID_RADIUS; rr++) {
            if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
            for (cc = pc - NVT_CENTROID_RADIUS; cc <= pc + NVT_CENTROID_RADIUS; cc++) {
                ULONG widx;
                INT32 wd;
                if (cc < 0 || cc >= (INT32)NVT_COLS) continue;
                widx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                if (widx >= NVT_FRAME_NODES) continue;
                wd = c->delta[widx];
                if (wd > seedThr) seed5++;
                if (wd <= wThr) continue;
                w2 += wd;
                sx2 += (LONGLONG)cc * wd * 16LL;
                sy2 += (LONGLONG)rr * wd * 16LL;
            }
        }
        if (w2 <= 0) continue;

        rowC = (INT32)((sy2 + w2 / 2) / w2);
        colC = (INT32)((sx2 + w2 / 2) / w2);
        rowNode = rowC >> 4;
        colNode = colC >> 4;
        edge = colNode;
        if ((INT32)NVT_COLS - 1 - colNode < edge) edge = (INT32)NVT_COLS - 1 - colNode;
        if (rowNode < edge) edge = rowNode;
        if ((INT32)NVT_ROWS - 1 - rowNode < edge) edge = (INT32)NVT_ROWS - 1 - rowNode;

        if (!keepMode && colNode == 0 && strong7 <= NVT_EDGE_GHOST_AREA && NvtEdgeGhost(c, rowNode)) continue;
        if (!keepMode && seed5 <= 1 && NvtIsEdgeNode(rowNode, colNode) && pv < NVT_NOISE_PEAK) continue;
        if (strong7 >= NVT_PALM_AREA) { c->palmSeen = TRUE; continue; }
        if (penPalmMode && (strong7 >= 6 || warm7 >= 12)) { c->palmSeen = TRUE; continue; }
        if (strong7 >= NVT_PALM_EDGE_AREA && edge <= NVT_PALM_EDGE_MARGIN) continue;

        accR[found] = pr;
        accC[found] = pc;
        out[found].active = TRUE;
        out[found].unlocked = FALSE;
        out[found].miss = 0u;
        out[found].rowQ4 = rowC;
        out[found].colQ4 = colC;
        out[found].peak = pv;
        out[found].maxPeak = pv;
        out[found].area = warm7;
        out[found].x = NvtAxisPx(NvtEdgeFixAxis((LONGLONG)colC * 1024LL, NVT_COLS) + 8192LL, PANEL_W, NVT_COLS);
        out[found].y = NvtAxisPx(NvtEdgeFixAxis((LONGLONG)rowC * 1024LL, NVT_ROWS) + 8192LL, PANEL_H, NVT_ROWS);
        found++;
    }
    if (penPalmMode && c->palmSeen) return 0u;
    return found;
}

/* ---------------- HID Multi-Touch Descriptor & Reporting ---------------- */

#define FINGER_COLL \
    0x05,0x0D, 0x09,0x22, 0xA1,0x02, \
      0x09,0x42, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x81,0x02, \
      0x95,0x07, 0x81,0x03, \
      0x09,0x51, 0x75,0x08, 0x95,0x01, 0x25,0x0F, 0x81,0x02, \
      0x05,0x01, 0x75,0x10, 0x55,0x0E, 0x65,0x11, \
      0x09,0x30, 0x26,(UCHAR)(LX & 0xFF),(UCHAR)(LX >> 8), 0x46,(UCHAR)(PX & 0xFF),(UCHAR)(PX >> 8), 0x81,0x02, \
      0x09,0x31, 0x26,(UCHAR)(LY & 0xFF),(UCHAR)(LY >> 8), 0x46,(UCHAR)(PY & 0xFF),(UCHAR)(PY >> 8), 0x81,0x02, \
      0x55,0x00, 0x65,0x00, 0x35,0x00, 0x45,0x00, \
    0xC0

static const UCHAR g_ReportDesc[] = {
    0x05,0x0D, 0x09,0x04, 0xA1,0x01, 0x85,RID_TOUCH,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    0x05,0x0D, 0x55,0x0C, 0x66,0x01,0x10, 0x47,0xFF,0xFF,0x00,0x00, 0x27,0xFF,0xFF,0x00,0x00,
    0x75,0x10, 0x95,0x01, 0x09,0x56, 0x81,0x02,
    0x55,0x00, 0x66,0x00,0x00, 0x45,0x00,
    0x09,0x54, 0x15,0x00, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x02,
    0x85,RID_MAXCOUNT, 0x09,0x55, 0x25,MAX_CONTACTS, 0x75,0x08, 0x95,0x01, 0xB1,0x02,
    0xC0,
    /* Top-Level Collection 2: Consumer Control (Physical Volume Up / Volume Down keys) */
    0x05,0x0C, 0x09,0x01, 0xA1,0x01,
      0x85,RID_KEYS,
      0x15,0x00, 0x25,0x01,
      0x75,0x01, 0x95,0x02,
      0x09,0xE9, /* Volume Increment */
      0x09,0xEA, /* Volume Decrement */
      0x81,0x02,
      0x75,0x06, 0x95,0x01,
      0x81,0x03,
    0xC0,
    /* Top-Level Collection 3: Standard HID Keyboard (v35: Win+L lock on lid/power + Left Shift wake) */
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
      0x85,RID_KBD,
      0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
      0x95,0x01, 0x75,0x08, 0x81,0x03,
      0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,
    0xC0,
    /* Top-Level Collection 4: Windows Ink Digitizer Pen (M-Pencil, 4096-level pressure) */
    0x05,0x0D, 0x09,0x02, 0xA1,0x01,
      0x85,RID_PEN,
      0x09,0x20, 0xA1,0x00,
        0x09,0x42, 0x09,0x44, 0x09,0x3C, 0x09,0x45, 0x09,0x32,
        0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x05, 0x81,0x02,
        0x95,0x03, 0x81,0x03,
        0x05,0x01, 0x75,0x10, 0x95,0x01, 0x55,0x0E, 0x65,0x11,
        0x09,0x30, 0x15,0x00, 0x26,(UCHAR)(PEN_LX & 0xFF),(UCHAR)(PEN_LX >> 8),
                   0x35,0x00, 0x46,(UCHAR)(PX & 0xFF),(UCHAR)(PX >> 8), 0x81,0x02,
        0x09,0x31, 0x15,0x00, 0x26,(UCHAR)(PEN_LY & 0xFF),(UCHAR)(PEN_LY >> 8),
                   0x35,0x00, 0x46,(UCHAR)(PY & 0xFF),(UCHAR)(PY >> 8), 0x81,0x02,
        0x55,0x00, 0x65,0x00, 0x35,0x00, 0x45,0x00,
        0x05,0x0D,
        0x09,0x30, 0x15,0x00, 0x26,0xFF,0x0F, 0x75,0x10, 0x95,0x01, 0x81,0x02,
        0x09,0x3D, 0x09,0x3E, 0x15,0xA6, 0x25,0x5A, 0x75,0x08, 0x95,0x02, 0x81,0x02,
      0xC0,
    0xC0,
    /* Top-Level Collection 5: System Control (v36: System Sleep 0x82 so lid-close/power-key enters real Modern Standby immediately) */
    0x05,0x01, 0x09,0x80, 0xA1,0x01,
      0x85,RID_SYS,
      0x15,0x00, 0x25,0x01,
      0x75,0x01, 0x95,0x01,
      0x09,0x82, /* System Sleep (bit 0) */
      0x81,0x02,
      0x75,0x07, 0x95,0x01,
      0x81,0x03,
    0xC0
};

static const HID_DESCRIPTOR g_HidDesc = {
    sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01, { 0x22, sizeof(g_ReportDesc) }
};

static NTSTATUS CopyOut(WDFREQUEST r, const VOID *src, size_t len)
{
    WDFMEMORY m;
    size_t cap;
    NTSTATUS st = WdfRequestRetrieveOutputMemory(r, &m);
    if (!NT_SUCCESS(st)) return st;
    WdfMemoryGetBuffer(m, &cap);
    if (cap < len) return STATUS_INVALID_BUFFER_SIZE;
    st = WdfMemoryCopyFromBuffer(m, 0, (PVOID)src, len);
    if (NT_SUCCESS(st)) WdfRequestSetInformation(r, len);
    return st;
}

static BOOLEAN SendReport(PDEV_CTX c, const TOUCH_REPORT *rep)
{
    WDFREQUEST r;
    NTSTATUS st;
    if (!c->readQ) return FALSE;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) return FALSE;
    st = CopyOut(r, rep, sizeof(*rep));
    WdfRequestComplete(r, st);
    return NT_SUCCESS(st);
}

static BOOLEAN SendPenReport(PDEV_CTX c, UCHAR flags, USHORT x, USHORT y, USHORT pressure)
{
    WDFREQUEST r;
    NTSTATUS st;
    PEN_REPORT rep;
    if (!c->readQ) return FALSE;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) return FALSE;
    rep.rid = RID_PEN;
    rep.flags = flags;
    rep.x = x;
    rep.y = y;
    rep.pressure = (pressure > 4095u) ? 4095u : pressure;
    rep.tiltX = 0;
    rep.tiltY = 0;
    st = CopyOut(r, &rep, sizeof(rep));
    WdfRequestComplete(r, st);
    return NT_SUCCESS(st);
}

static USHORT NvtMed3U16(USHORT a, USHORT b, USHORT c)
{
    if (a > b) { USHORT t = a; a = b; b = t; }
    if (b > c) { USHORT t = b; b = c; c = t; }
    if (a > b) { USHORT t = a; a = b; b = t; }
    return b;
}

static BOOLEAN NvtSolvePenTip(PDEV_CTX c, USHORT *outX, USHORT *outY, INT32 *outPeak)
{
    INT32 r, col, bestScore = -1000000, bestPeak = 0;
    BOOLEAN hasBest = FALSE;
    USHORT bestX = 0, bestY = 0;
    for (r = 0; r < (INT32)NVT_ROWS; r++) {
        for (col = 0; col < (INT32)NVT_COLS; col++) {
            ULONG idx = (ULONG)(r * (INT32)NVT_COLS + col);
            INT32 v, dr, dc, palmN = 0, max5 = 0, ringMax = 0;
            BOOLEAN isMax = TRUE;
            if (idx >= NVT_FRAME_NODES) continue;
            v = c->delta[idx];
            if (v < 60) continue;
            if (!c->penHasPos && v < 80) continue;
            /* Strict 3x3 local maximum */
            for (dr = -1; dr <= 1 && isMax; dr++) {
                INT32 rr = r + dr;
                if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
                for (dc = -1; dc <= 1; dc++) {
                    INT32 cc = col + dc;
                    ULONG nidx;
                    if ((dr == 0 && dc == 0) || cc < 0 || cc >= (INT32)NVT_COLS) continue;
                    nidx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                    if (nidx < NVT_FRAME_NODES && c->delta[nidx] > v) { isMax = FALSE; break; }
                }
            }
            if (!isMax) continue;
            /* 5x5 palm core exclusion & outer-ring sharpness check */
            for (dr = -2; dr <= 2; dr++) {
                INT32 rr = r + dr;
                if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
                for (dc = -2; dc <= 2; dc++) {
                    INT32 cc = col + dc;
                    ULONG nidx;
                    INT32 nv;
                    if (cc < 0 || cc >= (INT32)NVT_COLS) continue;
                    nidx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                    if (nidx >= NVT_FRAME_NODES) continue;
                    nv = c->delta[nidx];
                    if (nv > max5) max5 = nv;
                    if (nv >= 280) palmN++;
                    if (dr == -2 || dr == 2 || dc == -2 || dc == 2) {
                        if (nv > ringMax) ringMax = nv;
                    }
                }
            }
            if (max5 >= 480 || palmN >= 5) continue;                       /* Reject palm/finger core */
            if (ringMax >= 140 && ringMax >= (v * 85) / 100) continue;     /* Reject flat palm shoulder */
            /* Connected-component palm/fringe rejection: isolated M-Pencil tip is <= 10 nodes at delta>=75 */
            {
                USHORT q[16];
                ULONG qHead = 0, qLen = 0;
                BOOLEAN isPalmBlob = FALSE;
                INT32 bfsTh = (v / 3 > 75) ? (v / 3) : 75;
                if (bfsTh > 110) bfsTh = 110;
                q[qLen++] = (USHORT)idx;
                while (qHead < qLen && !isPalmBlob) {
                    USHORT curIdx = q[qHead++];
                    INT32 cr = (INT32)(curIdx / NVT_COLS);
                    INT32 cc2 = (INT32)(curIdx % NVT_COLS);
                    static const INT32 d4r[4] = { -1, 1, 0, 0 };
                    static const INT32 d4c[4] = { 0, 0, -1, 1 };
                    INT32 k;
                    for (k = 0; k < 4; k++) {
                        INT32 nr = cr + d4r[k], nc = cc2 + d4c[k];
                        USHORT nidx;
                        INT32 nv;
                        ULONG j;
                        BOOLEAN seen = FALSE;
                        if (nr < 0 || nr >= (INT32)NVT_ROWS || nc < 0 || nc >= (INT32)NVT_COLS) continue;
                        nidx = (USHORT)(nr * (INT32)NVT_COLS + nc);
                        if (nidx >= NVT_FRAME_NODES) continue;
                        nv = c->delta[nidx];
                        if (nv < bfsTh) continue;
                        if (nv >= 480) { isPalmBlob = TRUE; break; }
                        for (j = 0; j < qLen; j++) {
                            if (q[j] == nidx) { seen = TRUE; break; }
                        }
                        if (seen) continue;
                        if (qLen >= 11u) { isPalmBlob = TRUE; break; }
                        q[qLen++] = nidx;
                    }
                }
                if (isPalmBlob) continue;
            }
            {
                /* Full Q14 3x3 weighted centroid (no colQ4 quantization, 16000x25600 sub-pixel) */
                LONGLONG w2 = 0, sx2 = 0, sy2 = 0;
                LONGLONG colQ14, rowQ14;
                INT32 score, dist = 0;
                USHORT px, py;
                for (dr = -1; dr <= 1; dr++) {
                    INT32 rr = r + dr;
                    if (rr < 0 || rr >= (INT32)NVT_ROWS) continue;
                    for (dc = -1; dc <= 1; dc++) {
                        INT32 cc = col + dc;
                        ULONG nidx;
                        INT32 wd, wt;
                        if (cc < 0 || cc >= (INT32)NVT_COLS) continue;
                        nidx = (ULONG)(rr * (INT32)NVT_COLS + cc);
                        if (nidx >= NVT_FRAME_NODES) continue;
                        wd = c->delta[nidx];
                        if (wd <= 15) continue;
                        wt = wd - 15;
                        w2 += wt;
                        sx2 += (LONGLONG)cc * (LONGLONG)wt * 16384LL;
                        sy2 += (LONGLONG)rr * (LONGLONG)wt * 16384LL;
                    }
                }
                if (w2 <= 0) continue;
                colQ14 = (sx2 + w2 / 2) / w2;
                rowQ14 = (sy2 + w2 / 2) / w2;
                px = NvtAxisPx(NvtEdgeFixAxis(colQ14, NVT_COLS) + 8192LL, PEN_W, NVT_COLS);
                py = NvtAxisPx(NvtEdgeFixAxis(rowQ14, NVT_ROWS) + 8192LL, PEN_H, NVT_ROWS);
                if (c->penHasPos) {
                    INT32 dx = (INT32)px - (INT32)c->penLastX;
                    INT32 dy = (INT32)py - (INT32)c->penLastY;
                    if (dx < 0) dx = -dx;
                    if (dy < 0) dy = -dy;
                    dist = dx + dy;
                    if (v < 80 && dist > 1600) continue;
                    if (c->penLostFrames < 6u && dist > 2600) continue; /* Prevent teleportation */
                    score = 20000 - dist + (v * 5);
                } else {
                    score = v;
                }
                if (!hasBest || score > bestScore) {
                    hasBest = TRUE;
                    bestScore = score;
                    bestPeak = v;
                    bestX = px;
                    bestY = py;
                }
            }
        }
    }
    if (!hasBest) return FALSE;
    *outX = bestX;
    *outY = bestY;
    *outPeak = bestPeak;
    return TRUE;
}

/* v1.0.0.21: Huawei HPP3.0 Hardware RF Stylus Solver (240Hz, b2 = 195kHz Tip Electrode)
 * Layout verified from live NT36523 A5 5A 5A A5 frames (392 USHORTs @ payload+0x950):
 *   [0..191]   = 6 x 32 (Y-zone 0..5, X-col 0..31)
 *   [192..391] = 50 x 4 (Y-row 0..49, X-zone 0..3)
 * v21: Per-zone dynamic noise floor (eliminates adjacent-zone crosstalk), clean 5-tap centroid
 * across only active zones (>25% of peak), and raw 3-tap diagnostic output for S-curve audit.
 */
/* v25: Integer Q14 S-curve pitch correction (+0.050 * sin(2*pi*f), f in [-0.5, +0.5]).
 * Verified on 34 real diagonal RF frames: cuts max diagonal wave error from 0.60mm to 0.38mm. */
static LONGLONG NvtPenScurveFix(LONGLONG posQ14)
{
    static const SHORT sSinHalf[17] = {
        0, 160, 314, 456, 580, 682, 758, 804,
        820, 804, 758, 682, 580, 456, 314, 160, 0
    };
    LONGLONG nearest = ((posQ14 + 8192LL) >> 14) << 14;
    LONGLONG f = posQ14 - nearest;
    LONGLONG af = (f < 0) ? -f : f;
    ULONG idx, rem;
    LONGLONG corr;
    if (af >= 8192LL) return posQ14;
    idx = (ULONG)(af >> 9);
    rem = (ULONG)(af & 511LL);
    corr = (LONGLONG)sSinHalf[idx] +
           (((LONGLONG)sSinHalf[idx + 1u] - (LONGLONG)sSinHalf[idx]) * (LONGLONG)rem) / 512LL;
    return posQ14 + ((f < 0) ? -corr : corr);
}

static BOOLEAN NvtSolvePenRf(PDEV_CTX c, USHORT *outX, USHORT *outY, ULONG *outPkA, ULONG *outPkB,
                             ULONG *outCol, ULONG *outRow, LONG *outTapA, LONG *outTapB)
{
    const UCHAR *b2 = c->spiRx + NVT_FRAME_NODE_OFFSET + 0x950u;
    ULONG yz, col, r, xz;
    ULONG maxA = 0, bestYz = 0, bestCol = 0;
    ULONG maxB = 0, bestRow = 0, bestXz = 0;
    ULONG floorA[6], floorB[4], th;
    BOOLEAN useYz[6] = { 0 }, useXz[4] = { 0 };
    LONGLONG wA = 0, sA = 0, wB = 0, sB = 0;
    LONGLONG colQ14, rowQ14;
    INT32 dc, dr;

    /* Part A: 6 x 32 (X-col 0..31 across 6 Y-zones) */
    for (yz = 0; yz < 6u; yz++) {
        for (col = 0; col < 32u; col++) {
            ULONG v = (ULONG)RdLe16(b2 + (yz * 32u + col) * 2u);
            if (v > maxA) {
                maxA = v;
                bestYz = yz;
                bestCol = col;
            }
        }
    }
    /* Part B: 50 x 4 (Y-row 0..49 across 4 X-zones) */
    for (r = 0; r < 50u; r++) {
        for (xz = 0; xz < 4u; xz++) {
            ULONG v = (ULONG)RdLe16(b2 + (192u + r * 4u + xz) * 2u);
            if (v > maxB) {
                maxB = v;
                bestRow = r;
                bestXz = xz;
            }
        }
    }

    /* Per-zone far-field noise floor estimation (+20 margin) */
    for (yz = 0; yz < 6u; yz++) {
        floorA[yz] = ((ULONG)RdLe16(b2 + (yz * 32u + ((bestCol + 10u) & 31u)) * 2u) +
                      (ULONG)RdLe16(b2 + (yz * 32u + ((bestCol + 14u) & 31u)) * 2u) +
                      (ULONG)RdLe16(b2 + (yz * 32u + ((bestCol + 18u) & 31u)) * 2u) +
                      (ULONG)RdLe16(b2 + (yz * 32u + ((bestCol + 22u) & 31u)) * 2u)) / 4u + 20u;
    }
    for (xz = 0; xz < 4u; xz++) {
        floorB[xz] = ((ULONG)RdLe16(b2 + (192u + ((bestRow + 15u) % 50u) * 4u + xz) * 2u) +
                      (ULONG)RdLe16(b2 + (192u + ((bestRow + 20u) % 50u) * 4u + xz) * 2u) +
                      (ULONG)RdLe16(b2 + (192u + ((bestRow + 25u) % 50u) * 4u + xz) * 2u) +
                      (ULONG)RdLe16(b2 + (192u + ((bestRow + 30u) % 50u) * 4u + xz) * 2u)) / 4u + 20u;
    }

    /* Hysteresis: enter hover at 220 above floor, hold hover down to 140 above floor */
    th = c->penRfInRange ? 140u : 220u;
    if (maxA < floorA[bestYz] + th || maxB < floorB[bestXz] + th) {
        return FALSE;
    }

    /* Only include active zone + immediate neighbor if genuinely straddling (>25% of peak) */
    useYz[bestYz] = TRUE;
    if (bestYz > 0u) {
        ULONG vAdj = (ULONG)RdLe16(b2 + ((bestYz - 1u) * 32u + bestCol) * 2u);
        if (vAdj > floorA[bestYz - 1u] && (vAdj - floorA[bestYz - 1u]) * 4u >= (maxA - floorA[bestYz])) {
            useYz[bestYz - 1u] = TRUE;
        }
    }
    if (bestYz + 1u < 6u) {
        ULONG vAdj = (ULONG)RdLe16(b2 + ((bestYz + 1u) * 32u + bestCol) * 2u);
        if (vAdj > floorA[bestYz + 1u] && (vAdj - floorA[bestYz + 1u]) * 4u >= (maxA - floorA[bestYz])) {
            useYz[bestYz + 1u] = TRUE;
        }
    }

    useXz[bestXz] = TRUE;
    if (bestXz > 0u) {
        ULONG vAdj = (ULONG)RdLe16(b2 + (192u + bestRow * 4u + (bestXz - 1u)) * 2u);
        if (vAdj > floorB[bestXz - 1u] && (vAdj - floorB[bestXz - 1u]) * 4u >= (maxB - floorB[bestXz])) {
            useXz[bestXz - 1u] = TRUE;
        }
    }
    if (bestXz + 1u < 4u) {
        ULONG vAdj = (ULONG)RdLe16(b2 + (192u + bestRow * 4u + (bestXz + 1u)) * 2u);
        if (vAdj > floorB[bestXz + 1u] && (vAdj - floorB[bestXz + 1u]) * 4u >= (maxB - floorB[bestXz])) {
            useXz[bestXz + 1u] = TRUE;
        }
    }

    /* 5-tap X centroid using only active Y-zone(s) with per-zone floor */
    for (dc = -2; dc <= 2; dc++) {
        INT32 cc = (INT32)bestCol + dc;
        LONGLONG colSum = 0;
        if (cc >= 0 && cc < (INT32)NVT_COLS) {
            for (yz = 0; yz < 6u; yz++) {
                ULONG v;
                if (!useYz[yz]) continue;
                v = (ULONG)RdLe16(b2 + (yz * 32u + (ULONG)cc) * 2u);
                if (v > floorA[yz]) colSum += (LONGLONG)(v - floorA[yz]);
            }
        }
        if (dc >= -1 && dc <= 1 && outTapA) outTapA[dc + 1] = (LONG)colSum;
        if (colSum > 0) {
            wA += colSum;
            sA += (LONGLONG)cc * colSum * 16384LL;
        }
    }

    /* 5-tap Y centroid using only active X-zone(s) with per-zone floor */
    for (dr = -2; dr <= 2; dr++) {
        INT32 rr = (INT32)bestRow + dr;
        LONGLONG rowSum = 0;
        if (rr >= 0 && rr < (INT32)NVT_ROWS) {
            for (xz = 0; xz < 4u; xz++) {
                ULONG v;
                if (!useXz[xz]) continue;
                v = (ULONG)RdLe16(b2 + (192u + (ULONG)rr * 4u + xz) * 2u);
                if (v > floorB[xz]) rowSum += (LONGLONG)(v - floorB[xz]);
            }
        }
        if (dr >= -1 && dr <= 1 && outTapB) outTapB[dr + 1] = (LONG)rowSum;
        if (rowSum > 0) {
            wB += rowSum;
            sB += (LONGLONG)rr * rowSum * 16384LL;
        }
    }

    if (wA <= 0 || wB <= 0) return FALSE;
    colQ14 = NvtPenScurveFix((sA + wA / 2) / wA);
    rowQ14 = NvtPenScurveFix((sB + wB / 2) / wB);
    *outX = NvtAxisPx(NvtEdgeFixAxis(colQ14, NVT_COLS) + 8192LL, PEN_W, NVT_COLS);
    *outY = NvtAxisPx(NvtEdgeFixAxis(rowQ14, NVT_ROWS) + 8192LL, PEN_H, NVT_ROWS);
    *outPkA = maxA;
    *outPkB = maxB;
    if (outCol) *outCol = bestCol;
    if (outRow) *outRow = bestRow;
    return TRUE;
}

static LONG SpmiFindReadApid(PUCHAR core, USHORT ppid)
{
    ULONG count, n;
    if (!core) return -1;
    count = READ_REGISTER_ULONG((volatile ULONG *)(core + 0x04u)) & 0x7FFu;
    if (count == 0 || count > DBY_SPMI_MAX_APIDS) count = DBY_SPMI_MAX_APIDS;
    for (n = 0; n < count && (0x900u + 4u * n) < DBY_SPMI_CORE_SZ; n++) {
        ULONG map = READ_REGISTER_ULONG((volatile ULONG *)(core + 0x900u + 4u * n));
        if (map && (((map >> 8) & 0xFFFu) == ppid)) return (LONG)n;
    }
    return -1;
}

static BOOLEAN SpmiObsRead(PUCHAR obs, LONG apid, UCHAR regOff, UCHAR *out)
{
    ULONG off, st = 0, t;
    if (!obs || apid < 0) return FALSE;
    off = 0x80u * (ULONG)apid;
    if (off + 0x20u > DBY_SPMI_OBS_SZ) return FALSE;
    WRITE_REGISTER_ULONG((volatile ULONG *)(obs + off + 0x00u), (1u << 27) | ((ULONG)regOff << 4));
    KeMemoryBarrier();
    KeStallExecutionProcessor(2); /* allow arbiter to clear stale DONE bit */
    for (t = 0; t < 500u; t++) {
        st = READ_REGISTER_ULONG((volatile ULONG *)(obs + off + 0x08u));
        if (st & 1u) break;
        KeStallExecutionProcessor(1);
    }
    if ((st & 0x0Fu) != 0x01u) return FALSE;
    KeMemoryBarrier();
    *out = (UCHAR)(READ_REGISTER_ULONG((volatile ULONG *)(obs + off + 0x18u)) & 0xFFu);
    return TRUE;
}

/* ---- Bit-bang Open-Drain I2C11 (TLMM_SOUTH GPIO 60 SDA / GPIO 61 SCL) for DBY-W09 Backlight ---- */
static __inline VOID BlDelay(VOID) { KeStallExecutionProcessor(5); }

static __inline VOID BlSdaHi(PUCHAR b) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SDA_CFG), (3u << 6) | 3u); }
static __inline VOID BlSdaLo(PUCHAR b) {
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SDA_IO), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SDA_CFG), (1u << 9) | (3u << 6));
}
static __inline VOID BlSclHi(PUCHAR b) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SCL_CFG), (3u << 6) | 3u); }
static __inline VOID BlSclLo(PUCHAR b) {
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SCL_IO), 0u);
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SCL_CFG), (1u << 9) | (3u << 6));
}
static __inline BOOLEAN BlSdaRd(PUCHAR b) { return (READ_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SDA_IO)) & 1u) != 0u; }
static __inline BOOLEAN BlSclRd(PUCHAR b) { return (READ_REGISTER_ULONG((volatile ULONG *)(b + DBY_BL_SCL_IO)) & 1u) != 0u; }

static BOOLEAN BlSclHiWait(PUCHAR b)
{
    ULONG t;
    BlSclHi(b);
    for (t = 0; t < 200u; t++) {
        if (BlSclRd(b)) return TRUE;
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}

static VOID BlI2cStart(PUCHAR b)
{
    BlSdaHi(b); BlDelay();
    (VOID)BlSclHiWait(b); BlDelay();
    BlSdaLo(b); BlDelay();
    BlSclLo(b); BlDelay();
}

static VOID BlI2cStop(PUCHAR b)
{
    BlSdaLo(b); BlDelay();
    (VOID)BlSclHiWait(b); BlDelay();
    BlSdaHi(b); BlDelay();
}

static BOOLEAN BlI2cTxByte(PUCHAR b, UCHAR v)
{
    ULONG i;
    BOOLEAN ack;
    for (i = 0; i < 8u; i++) {
        if (v & 0x80u) BlSdaHi(b); else BlSdaLo(b);
        v <<= 1;
        BlDelay();
        if (!BlSclHiWait(b)) return FALSE;
        BlDelay();
        BlSclLo(b);
        BlDelay();
    }
    BlSdaHi(b);
    BlDelay();
    if (!BlSclHiWait(b)) return FALSE;
    BlDelay();
    ack = !BlSdaRd(b);
    BlSclLo(b);
    BlDelay();
    return ack;
}

static UCHAR BlI2cRxByte(PUCHAR b, BOOLEAN sendAck)
{
    ULONG i;
    UCHAR v = 0;
    BlSdaHi(b);
    for (i = 0; i < 8u; i++) {
        v <<= 1;
        BlDelay();
        (VOID)BlSclHiWait(b);
        BlDelay();
        if (BlSdaRd(b)) v |= 1u;
        BlSclLo(b);
        BlDelay();
    }
    if (sendAck) BlSdaLo(b); else BlSdaHi(b);
    BlDelay();
    (VOID)BlSclHiWait(b);
    BlDelay();
    BlSclLo(b);
    BlSdaHi(b);
    BlDelay();
    return v;
}

static BOOLEAN BlI2cWriteReg(PDEV_CTX c, UCHAR addr, UCHAR reg, UCHAR val)
{
    ULONG sdaCfg, sclCfg;
    BOOLEAN ok;
    if (!c || !c->blTlmm) return FALSE;
    sdaCfg = READ_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SDA_CFG));
    sclCfg = READ_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SCL_CFG));
    BlSdaHi(c->blTlmm); BlSclHi(c->blTlmm); BlDelay();
    BlI2cStart(c->blTlmm);
    ok = BlI2cTxByte(c->blTlmm, (UCHAR)(addr << 1)) &&
         BlI2cTxByte(c->blTlmm, reg) &&
         BlI2cTxByte(c->blTlmm, val);
    BlI2cStop(c->blTlmm);
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SDA_CFG), sdaCfg);
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SCL_CFG), sclCfg);
    return ok;
}

static BOOLEAN BlI2cReadReg(PDEV_CTX c, UCHAR addr, UCHAR reg, UCHAR *out)
{
    ULONG sdaCfg, sclCfg;
    BOOLEAN ok = FALSE;
    if (!c || !c->blTlmm || !out) return FALSE;
    sdaCfg = READ_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SDA_CFG));
    sclCfg = READ_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SCL_CFG));
    BlSdaHi(c->blTlmm); BlSclHi(c->blTlmm); BlDelay();
    BlI2cStart(c->blTlmm);
    if (BlI2cTxByte(c->blTlmm, (UCHAR)(addr << 1)) && BlI2cTxByte(c->blTlmm, reg)) {
        BlI2cStart(c->blTlmm);
        if (BlI2cTxByte(c->blTlmm, (UCHAR)((addr << 1) | 1u))) {
            *out = BlI2cRxByte(c->blTlmm, FALSE);
            ok = TRUE;
        }
    }
    BlI2cStop(c->blTlmm);
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SDA_CFG), sdaCfg);
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->blTlmm + DBY_BL_SCL_CFG), sclCfg);
    return ok;
}

static BOOLEAN BlWriteLevelLocked(PDEV_CTX c, ULONG lvl)
{
    BOOLEAN ok = FALSE;
    if (lvl > c->blMax) lvl = c->blMax;
    switch (c->blType) {
    case BL_LP8556:
    case BL_SYH62758:
        ok = BlI2cWriteReg(c, c->blAddr, 0x10u, (UCHAR)(lvl & 0xFFu)) &&
             BlI2cWriteReg(c, c->blAddr, 0x11u, (UCHAR)((lvl >> 8) & 0x0Fu));
        break;
    case BL_MP3314:
        /* MSB before LSB (live_12gb.dts: backlight_ic_set_msb_before_lsb = 1) */
        ok = BlI2cWriteReg(c, c->blAddr, 0x00u, (UCHAR)((lvl >> 8) & 0xFFu)) &&
             BlI2cWriteReg(c, c->blAddr, 0x01u, (UCHAR)(lvl & 0xFFu));
        break;
    case BL_RT8555:
        ok = BlI2cWriteReg(c, c->blAddr, 0x04u, (UCHAR)(lvl & 0xFFu)) &&
             BlI2cWriteReg(c, c->blAddr, 0x05u, (UCHAR)((lvl >> 8) & 0x03u));
        break;
    case BL_RT4539:
        /* MSB before LSB */
        ok = BlI2cWriteReg(c, c->blAddr, 0x04u, (UCHAR)((lvl >> 8) & 0x0Fu)) &&
             BlI2cWriteReg(c, c->blAddr, 0x05u, (UCHAR)(lvl & 0xFFu));
        break;
    default:
        break;
    }
    return ok;
}

static BOOLEAN BlSetPower(PDEV_CTX c, BOOLEAN on)
{
    BOOLEAN ok = FALSE;
    UCHAR ctrl;
    if (!c || c->blType == BL_NONE || !c->blLockInit) return FALSE;
    KeWaitForSingleObject(&c->blLock, Executive, KernelMode, FALSE, NULL);
    if (!on) {
        if (!c->blOff) {
            (VOID)BlWriteLevelLocked(c, 0u);
            switch (c->blType) {
            case BL_LP8556:
            case BL_SYH62758:
                ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0x85u;
                ok = BlI2cWriteReg(c, c->blAddr, 0x01u, (UCHAR)(ctrl & ~0x01u));
                break;
            case BL_MP3314:
                ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0x9Bu;
                ok = BlI2cWriteReg(c, c->blAddr, 0x02u, (UCHAR)(ctrl & ~0x01u));
                break;
            case BL_RT8555:
                ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0xC3u;
                ok = BlI2cWriteReg(c, c->blAddr, 0x00u, (UCHAR)(ctrl & ~0x01u));
                break;
            case BL_RT4539:
                ok = BlI2cWriteReg(c, c->blAddr, 0x0Bu, 0x00u);
                break;
            default:
                break;
            }
            c->blOff = TRUE;
        } else {
            ok = TRUE;
        }
    } else {
        switch (c->blType) {
        case BL_LP8556:
        case BL_SYH62758:
            ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0x85u;
            ok = BlI2cWriteReg(c, c->blAddr, 0x01u, (UCHAR)(ctrl | 0x01u));
            break;
        case BL_MP3314:
            ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0x9Bu;
            ok = BlI2cWriteReg(c, c->blAddr, 0x02u, (UCHAR)(ctrl | 0x01u));
            break;
        case BL_RT8555:
            ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0xC3u;
            ok = BlI2cWriteReg(c, c->blAddr, 0x00u, (UCHAR)(ctrl | 0x01u));
            break;
        case BL_RT4539:
            ctrl = c->blSavedCtrl ? c->blSavedCtrl : 0xBEu;
            ok = BlI2cWriteReg(c, c->blAddr, 0x0Bu, ctrl);
            break;
        default:
            break;
        }
        (VOID)BlWriteLevelLocked(c, c->blLevel ? c->blLevel : ((c->blMax * 65u) / 100u));
        c->blOff = FALSE;
    }
    KeReleaseMutex(&c->blLock, FALSE);
    return ok;
}

static BOOLEAN BlSetPercent(PDEV_CTX c, ULONG pct)
{
    ULONG lvl;
    BOOLEAN ok;
    if (!c || c->blType == BL_NONE || !c->blLockInit) return FALSE;
    if (pct < 1u) pct = 1u;
    if (pct > 100u) pct = 100u;
    lvl = c->blMin + ((c->blMax - c->blMin) * (pct - 1u)) / 99u;
    if (c->blOff) (VOID)BlSetPower(c, TRUE);
    KeWaitForSingleObject(&c->blLock, Executive, KernelMode, FALSE, NULL);
    ok = BlWriteLevelLocked(c, lvl);
    if (ok) {
        c->blLevel = lvl;
        c->blPercent = pct;
    }
    KeReleaseMutex(&c->blLock, FALSE);
    return ok;
}

static VOID BlProbeInit(PDEV_CTX c)
{
    static const struct { UCHAR addr; DBY_BL_TYPE type; ULONG maxL; ULONG minL; UCHAR ctrlReg; const char *name; } cands[] = {
        { 0x2Cu, BL_LP8556,   0x0F5Cu, 0x0030u, 0x01u, "LP8556"   },
        { 0x2Eu, BL_SYH62758, 0x0F5Cu, 0x0030u, 0x01u, "SYH62758" },
        { 0x28u, BL_MP3314,   0xF5C2u, 0x0300u, 0x02u, "MP3314"   },
        { 0x31u, BL_RT8555,   0x03FFu, 0x0010u, 0x00u, "RT8555"   },
        { 0x3Cu, BL_RT4539,   0x0F5Cu, 0x0030u, 0x0Bu, "RT4539"   }
    };
    ULONG i;
    CHAR msg[128];

    if (!c->blTlmm) return;
    KeWaitForSingleObject(&c->blLock, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < ARRAYSIZE(cands); i++) {
        UCHAR ctrl = 0, lo = 0, hi = 0;
        if (BlI2cReadReg(c, cands[i].addr, cands[i].ctrlReg, &ctrl)) {
            c->blAddr = cands[i].addr;
            c->blType = cands[i].type;
            c->blMax  = cands[i].maxL;
            c->blMin  = cands[i].minL;
            c->blSavedCtrl = ctrl;
            if (c->blType == BL_LP8556 || c->blType == BL_SYH62758) {
                (VOID)BlI2cReadReg(c, c->blAddr, 0x10u, &lo);
                (VOID)BlI2cReadReg(c, c->blAddr, 0x11u, &hi);
                c->blLevel = (ULONG)lo | (((ULONG)(hi & 0x0Fu)) << 8);
            } else if (c->blType == BL_MP3314) {
                (VOID)BlI2cReadReg(c, c->blAddr, 0x00u, &hi);
                (VOID)BlI2cReadReg(c, c->blAddr, 0x01u, &lo);
                c->blLevel = (ULONG)lo | (((ULONG)hi) << 8);
            } else if (c->blType == BL_RT8555) {
                (VOID)BlI2cReadReg(c, c->blAddr, 0x04u, &lo);
                (VOID)BlI2cReadReg(c, c->blAddr, 0x05u, &hi);
                c->blLevel = (ULONG)lo | (((ULONG)(hi & 0x03u)) << 8);
            } else if (c->blType == BL_RT4539) {
                (VOID)BlI2cReadReg(c, c->blAddr, 0x04u, &hi);
                (VOID)BlI2cReadReg(c, c->blAddr, 0x05u, &lo);
                c->blLevel = (ULONG)lo | (((ULONG)(hi & 0x0Fu)) << 8);
            }
            if (c->blLevel < c->blMin || c->blLevel > c->blMax) {
                c->blLevel = (c->blMax * 65u) / 100u;
            }
            c->blPercent = (c->blLevel * 100u) / c->blMax;
            if (c->blPercent < 1u) c->blPercent = 1u;
            c->blOff = FALSE;
            RtlStringCbPrintfA(msg, sizeof(msg), "v5 Backlight IC=%s @0x%02X ctrl=0x%02X cur=0x%X/%X (%lu%%)",
                               cands[i].name, c->blAddr, ctrl, c->blLevel, c->blMax, c->blPercent);
            DiagLog(msg);
            break;
        }
    }
    if (c->blType == BL_NONE) {
        DiagLog("v5 Backlight: no IC ACK on I2C11 (GPIO 60/61)");
    }
    KeReleaseMutex(&c->blLock, FALSE);
}

static VOID BlCtrlIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    PDEV_CTX c = g_blCtx;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    PVOID buf = NULL;
    size_t sz = 0;
    UNREFERENCED_PARAMETER(q);

    if (!c) {
        WdfRequestComplete(r, STATUS_DEVICE_NOT_READY);
        return;
    }

    switch (code) {
    case IOCTL_DBYBL_GET_INFO:
        if (outLen < sizeof(DBY_BL_INFO)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(DBY_BL_INFO), &buf, &sz);
        if (NT_SUCCESS(st)) {
            DBY_BL_INFO *info = (DBY_BL_INFO *)buf;
            info->chipAddr = c->blAddr;
            info->chipType = (ULONG)c->blType;
            info->maxLevel = c->blMax;
            info->minLevel = c->blMin;
            info->curLevel = c->blLevel;
            info->percent  = c->blPercent;
            info->blOff    = c->blOff ? 1u : 0u;
            info->rawCtrl  = c->blSavedCtrl;
            WdfRequestSetInformation(r, sizeof(DBY_BL_INFO));
        }
        break;
    case IOCTL_DBYBL_SET_PERCENT:
        if (inLen < sizeof(ULONG)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveInputBuffer(r, sizeof(ULONG), &buf, &sz);
        if (NT_SUCCESS(st)) {
            ULONG pct = *(ULONG *)buf;
            st = BlSetPercent(c, pct) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
        }
        break;
    case IOCTL_DBYBL_SET_POWER:
        if (inLen < sizeof(ULONG)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveInputBuffer(r, sizeof(ULONG), &buf, &sz);
        if (NT_SUCCESS(st)) {
            ULONG on = *(ULONG *)buf;
            st = BlSetPower(c, on != 0u) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
        }
        break;
    case IOCTL_DBYPEN_SET_STATE:
        if (inLen < sizeof(DBY_PEN_STATE)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveInputBuffer(r, sizeof(DBY_PEN_STATE), &buf, &sz);
        if (NT_SUCCESS(st)) {
            DBY_PEN_STATE *ps = (DBY_PEN_STATE *)buf;
            LARGE_INTEGER nowIoctl;
            BOOLEAN want = (ps->connected != 0u);
            KeQuerySystemTimePrecise(&nowIoctl);
            c->penLastIoctlAt = nowIoctl.QuadPart;
            if (want != c->penDesired || ps->dumpFrames > 0u) {
                c->penDesired = want;
                c->penCmdPending = TRUE;
            }
            if (!want) {
                if (g_penOwnerFile == WdfRequestGetFileObject(r)) g_penOwnerFile = NULL;
                c->penTipDown = FALSE;
                c->penPressure = 0u;
                c->penButtons = 0u;
                c->penPalmHoldTicks = 0u;
                c->fingerSubMask = 0u;
            } else {
                g_penOwnerFile = WdfRequestGetFileObject(r);
                BOOLEAN wasDown = c->penTipDown;
                ULONG pMin = wasDown ? 5u : 15u;
                UCHAR nf1 = (UCHAR)((ps->buttons >> 16) & 0xFFu);
                UCHAR nf2 = (UCHAR)((ps->buttons >> 24) & 0xFFu);
                c->penTipDown  = (ps->tipDown != 0u && ps->pressure >= pMin);
                c->penPressure = ps->pressure;
                c->penButtons  = ps->buttons & 0xFFFFu;
                if (nf1 > 0u && nf1 < 0xF2u && nf2 > 0u && nf2 < 0xF2u &&
                    (nf1 != c->penFreq1 || nf2 != c->penFreq2)) {
                    c->penFreq1 = nf1;
                    c->penFreq2 = nf2;
                    c->penFreqPending = TRUE;
                }
                if (c->penTipDown != wasDown) {
                    c->penPressVal = c->penTipDown ? (USHORT)c->penPressure : 0u;
                    c->penPressPending = TRUE;
                }
                if (c->penTipDown && !wasDown) {
                    /* v24: Only re-arm HPP3.0 on actual pen tip-down if NT36523 exited A55A5AA5 (>2s ago) */
                    if ((nowIoctl.QuadPart - c->lastPenRfAt) > 20000000LL &&
                        (nowIoctl.QuadPart - c->lastPenRearmAt) > 20000000LL) {
                        c->penCmdPending = TRUE;
                    }
                    if (c->penIoctlLogCnt < 6u) {
                        CHAR im[96];
                        c->penIoctlLogCnt++;
                        RtlStringCbPrintfA(im, sizeof(im), "v24 PEN_IOCTL_DOWN #%lu p=%lu f=%02X/%02X",
                            c->penIoctlLogCnt, ps->pressure, (ULONG)c->penFreq1, (ULONG)c->penFreq2);
                        DiagLog(im);
                    }
                }
            }
            if (ps->dumpFrames > 0u) {
                c->penDumpRemain = (ps->dumpFrames > 32u) ? 32u : ps->dumpFrames;
            }
            st = STATUS_SUCCESS;
        }
        break;
    case IOCTL_DBYPEN_GET_STATS:
        if (outLen < sizeof(DBY_PEN_STATS)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(DBY_PEN_STATS), &buf, &sz);
        if (NT_SUCCESS(st)) {
            DBY_PEN_STATS *stOut = (DBY_PEN_STATS *)buf;
            stOut->penDesired        = c->penDesired ? 1u : 0u;
            stOut->penAcked          = c->penAcked ? 1u : 0u;
            stOut->penFrameCount     = c->penFrameCount;
            stOut->penTrailerNonZero = c->penTrailerNonZero;
            stOut->penDumpWritten    = c->penDumpWritten;
            stOut->lastPenMagic      = c->lastPenMagic;
            stOut->lastPressure      = c->penPressure;
            stOut->lastStatus        = c->lastPenCmdStatus;
            WdfRequestSetInformation(r, sizeof(DBY_PEN_STATS));
            st = STATUS_SUCCESS;
        }
        break;
    case IOCTL_DBYHALL_GET_STATE:
        if (outLen < sizeof(DBY_HALL_STATE)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(DBY_HALL_STATE), &buf, &sz);
        if (NT_SUCCESS(st)) {
            DBY_HALL_STATE *hs = (DBY_HALL_STATE *)buf;
            ULONG raw = 0u;
            if (c->tlmmHall    && (READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x4))    & 1u)) raw |= 0x01u;
            if (c->tlmmHallKb  && (READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x4))  & 1u)) raw |= 0x02u;
            if (c->tlmmHallPen && (READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x4)) & 1u)) raw |= 0x04u;
            hs->lidClosed  = c->hallClosed     ? 1u : 0u;
            hs->kbAttached = c->hallKbAttached ? 1u : 0u;
            hs->penDocked  = c->hallPenDocked  ? 1u : 0u;
            hs->rawMask    = raw;
            hs->lidChanges = c->hallLidChanges;
            hs->kbChanges  = c->hallKbChanges;
            hs->penChanges = c->hallPenChanges;
            WdfRequestSetInformation(r, sizeof(DBY_HALL_STATE));
            st = STATUS_SUCCESS;
        }
        break;
    case IOCTL_DBYTOUCH_GET_PERF:
        if (outLen < sizeof(DBY_TOUCH_PERF)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(DBY_TOUCH_PERF), &buf, &sz);
        if (NT_SUCCESS(st)) {
            DBY_TOUCH_PERF *po = (DBY_TOUCH_PERF *)buf;
            LARGE_INTEGER freq, s0, s1;
            ULONG k;
            RtlCopyMemory(po, &c->perf, sizeof(DBY_TOUCH_PERF));
            (VOID)KeQueryPerformanceCounter(&freq);
            po->qpcFreq = freq.QuadPart;
            s0 = KeQueryPerformanceCounter(NULL);
            for (k = 0; k < 10u; k++) KeStallExecutionProcessor(1);
            s1 = KeQueryPerformanceCounter(NULL);
            po->stall1x10Ticks = s1.QuadPart - s0.QuadPart;
            po->flags = (c->fwOk ? 1u : 0u) |
                        (c->afeReady ? 2u : 0u) |
                        (c->baseReady ? 4u : 0u) |
                        (c->touchActive ? 8u : 0u) |
                        (c->spiFastClk ? 16u : 0u) |
                        (c->spiFastFallback ? 32u : 0u) |
                        (c->penDesired ? 64u : 0u) |
                        (c->hallPenDocked ? 128u : 0u);
            if (c->se) {
                volatile ULONG sink = 0;
                po->serMClkCfg = RdSe(c, GENI_SER_M_CLK_CFG);
                po->serSClkCfg = RdSe(c, GENI_SER_S_CLK_CFG);
                po->clkSel     = RdSe(c, GENI_CLK_SEL);
                po->seHw0      = RdSe(c, SE_HW_PARAM_0);
                po->mIrqEn     = RdSe(c, SE_GENI_M_IRQ_EN);
                po->rxWm       = RdSe(c, SE_GENI_RX_WATERMARK_REG);
                po->rxRfrWm    = RdSe(c, SE_GENI_RX_RFR_WATERMARK);
                s0 = KeQueryPerformanceCounter(NULL);
                for (k = 0; k < 100u; k++) sink ^= RdSe(c, SE_HW_PARAM_0);
                s1 = KeQueryPerformanceCounter(NULL);
                po->mmio100FenceTicks = s1.QuadPart - s0.QuadPart;
                s0 = KeQueryPerformanceCounter(NULL);
                for (k = 0; k < 100u; k++) sink ^= RdSeNF(c, SE_HW_PARAM_0);
                s1 = KeQueryPerformanceCounter(NULL);
                po->mmio100NoFenceTicks = s1.QuadPart - s0.QuadPart;
                UNREFERENCED_PARAMETER(sink);
            }
            ReadS0Rcg(c, &po->rcgCmd, &po->rcgCfg, &po->rcgM, &po->rcgN, &po->rcgD, &po->rcgDfs);
            ReadS0DfsTable(po->dfsCfg, po->dfsM, po->dfsN);
            po->rcgOrigCfg = c->rcgOrigCfg;
            po->boostStage = c->spiBoostStage;
            po->chosenDfsIdx = c->chosenDfsIdx;
            po->chosenDfsHz = c->chosenDfsHz;
            WdfRequestSetInformation(r, sizeof(DBY_TOUCH_PERF));
            st = STATUS_SUCCESS;
        }
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    WdfRequestComplete(r, st);
}

static VOID PollVolumeKeys(PDEV_CTX c, LONGLONG now)
{
    UCHAR pon = 0, g6 = 1, mask = 0;
    BOOLEAN pwrNow = FALSE;
    WDFREQUEST r;
    KEY_REPORT kr;
    KBD_REPORT kbd;
    NTSTATUS st;
    static ULONG keyLogs = 0;

    /* 1. Drive pending HID Keyboard report sequence (1=Win+L lock, 3=Left Shift wake, 2=release) */
    if (c->kbdStage != 0u && c->readQ) {
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) {
            RtlZeroMemory(&kbd, sizeof(kbd));
            kbd.rid = RID_KBD;
            if (c->kbdStage == 1u) {
                kbd.mods = 0x08u;    /* Left GUI (Win) */
                kbd.keys[0] = 0x0Fu; /* 'L' */
                c->kbdStage = 2u;
            } else if (c->kbdStage == 3u) {
                kbd.mods = 0x02u;    /* Left Shift wake tap */
                c->kbdStage = 2u;
            } else {
                c->kbdStage = 0u;
            }
            st = CopyOut(r, &kbd, sizeof(kbd));
            WdfRequestComplete(r, st);
            return;
        }
    }

    /* 1b. Drive pending System Control report sequence (1=System Sleep 0x82, 2=release) */
    if (c->sysStage != 0u && c->readQ) {
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) {
            SYS_REPORT sys;
            RtlZeroMemory(&sys, sizeof(sys));
            sys.rid = RID_SYS;
            if (c->sysStage == 1u) {
                sys.bits = 0x01u; /* System Sleep (0x82) */
                c->sysStage = 2u;
            } else {
                c->sysStage = 0u;
            }
            st = CopyOut(r, &sys, sizeof(sys));
            WdfRequestComplete(r, st);
            return;
        }
    }

    /* 2. Delayed System Sleep + backlight-off after Win+L lock completes */
    if (c->blOffCountdown > 0u) {
        if (--c->blOffCountdown == 0u) {
            c->sysStage = 1u; /* v36: trigger immediate Modern Standby (Event 506) even on AC */
            (VOID)BlSetPower(c, FALSE);
            DiagLog("v36 PwrKey/Lid: Win+L locked -> System Sleep (0x82) + BL OFF");
        }
    }

    if (!c->spmiObs || (c->apidPon < 0 && c->apidVolUp < 0)) return;
    if (c->apidVolUp >= 0 && SpmiObsRead(c->spmiObs, c->apidVolUp, 0x10u, &g6)) {
        /* PM8150 GPIO6 INT_RT_STS: valid values are 0x00 (pressed) or 0x01 (released) */
        if ((g6 & 0xFEu) == 0u && g6 == 0x00u) {
            UCHAR g6b = 0xFFu;
            KeStallExecutionProcessor(10);
            if (SpmiObsRead(c->spmiObs, c->apidVolUp, 0x10u, &g6b) && g6b == 0x00u) {
                mask |= 0x01u; /* Volume Up (GPIO6 active-low, double-read verified) */
            }
        }
    }
    if (c->apidPon >= 0 && SpmiObsRead(c->spmiObs, c->apidPon, 0x10u, &pon)) {
        /* PM8150 PON_INT_RT_STS: ignore impossible reserved bits / 0xFF bus noise */
        if (pon != 0xFFu && (pon & 0xF0u) == 0u && (pon & 0x03u) != 0u) {
            UCHAR ponb = 0xFFu;
            KeStallExecutionProcessor(10);
            if (SpmiObsRead(c->spmiObs, c->apidPon, 0x10u, &ponb) && ponb == pon) {
                if ((pon & 0x02u) != 0u) mask |= 0x02u; /* Volume Down (PON RESIN bit1) */
                pwrNow = (pon & 0x01u) != 0u;           /* Physical Power Key (PON KPDPWR bit0) */
            }
        }
    }

    /* 3. Physical Power Key handling:
     *    - While screen is OFF (blOff / dispOff / inD3): single double-read verified press wakes immediately
     *      via PoSetSystemState + BlSetPower(TRUE), ignoring release for 800ms.
     *    - While screen is ON: 2-sample (~48 ms) debounce short-press -> Win+L + backlight off. */
    if (c->blOff || c->dispOff || c->inD3) {
        if (pwrNow && now >= c->pwrWakeIgnoreUntil) {
            c->pwrWakeIgnoreUntil = now + 8000000LL; /* 800 ms guard against wake-release re-locking */
            c->pwrDown = FALSE;
            c->pwrHighCount = 0;
            c->pwrLowCount = 0;
            c->blOffCountdown = 0u;
            c->sysStage = 0u;
            c->dispOff = FALSE;
            c->kbdStage = 3u; /* v30: inject harmless Left Shift HID tap to exit Modern Standby on 1st press */
            c->lastKeyPoll = 0;
            PoSetSystemState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            (VOID)BlSetPower(c, TRUE);
            if (c->pollThreadObj) KeSetEvent(&c->hrTickEv, IO_NO_INCREMENT, FALSE);
            DiagLog("v30 PwrKey wake: Shift HID + PoSetSystemState + BL ON");
        }
        return;
    }

    if (now < c->pwrWakeIgnoreUntil) {
        c->pwrDown = FALSE;
        c->pwrHighCount = 0;
        c->pwrLowCount = 0;
    } else if (pwrNow) {
        c->pwrLowCount = 0;
        if (!c->pwrDown && ++c->pwrHighCount >= 2u) {
            c->pwrDown = TRUE;
            c->pwrDownAt = now;
        }
    } else {
        c->pwrHighCount = 0;
        if (c->pwrDown && ++c->pwrLowCount >= 2u) {
            LONGLONG held = now - c->pwrDownAt;
            c->pwrDown = FALSE;
            c->pwrLowCount = 0;
            if (held >= 400000LL && held < 15000000LL) { /* 40 ms after debounce (~90 ms total) .. 1.5 s */
                c->kbdStage = 1u;        /* Send Win+L immediately */
                c->blOffCountdown = 5u;  /* ~120 ms later turn off backlight IC */
                DiagLog("PwrKey short-press: Win+L lock -> screen off");
            }
        }
    }

    /* 4. Volume keys 4-sample (~96 ms) debounce + double-read against SPMI glitches */
    if (mask == c->keyMask) {
        c->keyCandCount = 0;
        return;
    }
    if (mask != c->keyCandMask) {
        c->keyCandMask = mask;
        c->keyCandCount = 1u;
        return;
    }
    if (++c->keyCandCount < 4u) return;
    c->keyCandCount = 0;

    if (!c->readQ) return;
    st = WdfIoQueueRetrieveNextRequest(c->readQ, &r);
    if (!NT_SUCCESS(st)) {
        if (keyLogs < 6u) {
            CHAR km[96];
            keyLogs++;
            RtlStringCbPrintfA(km, sizeof(km), "VolKey mask=0x%02X readQ empty st=%08X", mask, st);
            DiagLog(km);
        }
        return;
    }
    c->keyMask = mask;
    kr.rid = RID_KEYS;
    kr.keys = mask;
    st = CopyOut(r, &kr, sizeof(kr));
    WdfRequestComplete(r, st);
    if (keyLogs < 8u) {
        CHAR km[96];
        keyLogs++;
        RtlStringCbPrintfA(km, sizeof(km), "VolKey sent mask=0x%02X st=%08X", mask, st);
        DiagLog(km);
    }
}

static VOID DiagTouchDrop(PDEV_CTX c, PCSTR why, UCHAR cid, USHORT x, USHORT y, ULONG cnt)
{
    CHAR dm[192];
    if (c->dropLogCnt >= 40u) return;
    c->dropLogCnt++;
    RtlStringCbPrintfA(dm, sizeof(dm),
        "v11 DROP #%lu why=%s cid=%u x=%u y=%u cnt=%lu pk=%ld min=%ld hold=%lu irqH=%lu spiF=%lu palm=%u pen=%u/%u",
        c->dropLogCnt, why, (ULONG)cid, (ULONG)x, (ULONG)y, cnt,
        c->lastMaxDelta, c->lastMinDelta, c->touchHold, c->irqHighTicks, c->spiFailStreak,
        c->palmSeen ? 1u : 0u, c->penDesired ? 1u : 0u, c->hallPenDocked ? 1u : 0u);
    DiagLog(dm);
}

static VOID ReleaseAllContactsWhy(PDEV_CTX c, PCSTR why)
{
    TOUCH_REPORT rep;
    ULONG i, k = 0;

    RtlZeroMemory(&rep, sizeof(rep));
    rep.rid = RID_TOUCH;
    for (i = 0; i < MAX_CONTACTS; i++) {
        if (c->prev[i].active) {
            if (k == 0u && why) {
                DiagTouchDrop(c, why, c->prev[i].cid, c->prev[i].x, c->prev[i].y, 0u);
            }
            rep.c[k].tip = 0;
            rep.c[k].cid = c->prev[i].cid;
            rep.c[k].x = c->prev[i].x;
            rep.c[k].y = c->prev[i].y;
            k++;
            c->prev[i].active = FALSE;
        }
    }
    c->touchActive = FALSE;
    c->touchHold = 0;
    if (k > 0) {
        c->scan = (USHORT)(c->scan + 80u);
        rep.scan = c->scan;
        rep.count = (UCHAR)k;
        SendReport(c, &rep);
    }
}

static VOID ReleaseAllContacts(PDEV_CTX c)
{
    ReleaseAllContactsWhy(c, "rel");
}

static VOID ReportSolvedContacts(PDEV_CTX c, NVT_CONTACT *cur, ULONG count)
{
    BOOLEAN prevUsed[MAX_CONTACTS] = { 0 };
    NVT_CONTACT nextPrev[MAX_CONTACTS];
    TOUCH_REPORT rep;
    ULONG i, j, k = 0;

    RtlZeroMemory(nextPrev, sizeof(nextPrev));
    RtlZeroMemory(&rep, sizeof(rep));
    rep.rid = RID_TOUCH;

    ULONG nextCount = 0;
    for (i = 0; i < count; i++) {
        INT32 bestDist = NVT_TRACK_DIST_Q4 * NVT_TRACK_DIST_Q4;
        ULONG bestIdx = MAX_CONTACTS;
        for (j = 0; j < MAX_CONTACTS; j++) {
            INT32 dr, dc, dist;
            if (!c->prev[j].active || prevUsed[j]) continue;
            dr = cur[i].rowQ4 - c->prev[j].rowQ4;
            dc = cur[i].colQ4 - c->prev[j].colQ4;
            dist = dr * dr + dc * dc;
            if (dist < bestDist) {
                bestDist = dist;
                bestIdx = j;
            }
        }
        if (bestIdx < MAX_CONTACTS) {
            const NVT_CONTACT *pv = &c->prev[bestIdx];
            BOOLEAN liftoffPeel;
            prevUsed[bestIdx] = TRUE;
            cur[i].cid      = pv->cid;
            cur[i].unlocked = pv->unlocked;
            cur[i].anchorX  = pv->anchorX;
            cur[i].anchorY  = pv->anchorY;
            cur[i].filtX_Q8 = pv->filtX_Q8;
            cur[i].filtY_Q8 = pv->filtY_Q8;
            cur[i].speed_Q8 = pv->speed_Q8;
            cur[i].maxPeak  = (cur[i].peak > pv->maxPeak)
                                ? cur[i].peak
                                : (pv->unlocked ? (pv->maxPeak - (pv->maxPeak - cur[i].peak) / 64) : pv->maxPeak);

            /* Liftoff roll-off guard: freeze reported position during finger peel-off frames */
            liftoffPeel = (cur[i].peak < (pv->maxPeak * 35) / 100) ||
                          (pv->peak > 500 && cur[i].peak < (pv->peak * 60) / 100);
            if (liftoffPeel) {
                cur[i].x = pv->x;
                cur[i].y = pv->y;
            } else {
                BOOLEAN runFilter = cur[i].unlocked;
                if (!runFilter) {
                    LONG adx = (LONG)cur[i].x - (LONG)cur[i].anchorX;
                    LONG ady = (LONG)cur[i].y - (LONG)cur[i].anchorY;
                    if (adx * adx + ady * ady < (NVT_TAP_LOCK_PX * NVT_TAP_LOCK_PX)) {
                        cur[i].x = cur[i].anchorX;
                        cur[i].y = cur[i].anchorY;
                    } else {
                        cur[i].unlocked = TRUE;
                        runFilter = TRUE;
                    }
                }
                if (runFilter) {
                    LONG tx = ((LONG)cur[i].x) << 8;
                    LONG ty = ((LONG)cur[i].y) << 8;
                    LONG fdx = tx - cur[i].filtX_Q8;
                    LONG fdy = ty - cur[i].filtY_Q8;
                    LONG instMove, spd, a1, ox, oy;
                    if (fdx < 0) fdx = -fdx;
                    if (fdy < 0) fdy = -fdy;
                    instMove = fdx + fdy;
                    cur[i].speed_Q8 += ((instMove - cur[i].speed_Q8) * 96L) / 256L;
                    spd = cur[i].speed_Q8 >> 8;
                    /* Velocity-adaptive 1-Euro smoothing: crisp slow lines, zero-lag fast swipes */
                    if (spd <= 4L) a1 = 72L;
                    else if (spd < 24L) a1 = 72L + ((spd - 4L) * 168L) / 20L;
                    else a1 = 256L;
                    cur[i].filtX_Q8 += ((tx - cur[i].filtX_Q8) * a1) / 256L;
                    cur[i].filtY_Q8 += ((ty - cur[i].filtY_Q8) * a1) / 256L;
                    ox = (cur[i].filtX_Q8 + 128L) >> 8;
                    oy = (cur[i].filtY_Q8 + 128L) >> 8;
                    if (ox < 0) ox = 0;
                    if (ox >= (LONG)PANEL_W) ox = (LONG)(PANEL_W - 1u);
                    if (oy < 0) oy = 0;
                    if (oy >= (LONG)PANEL_H) oy = (LONG)(PANEL_H - 1u);
                    cur[i].x = (USHORT)ox;
                    cur[i].y = (USHORT)oy;
                }
            }
        } else {
            cur[i].cid      = (UCHAR)(c->nextCid++ % MAX_CONTACTS);
            cur[i].unlocked = FALSE;
            cur[i].anchorX  = cur[i].x;
            cur[i].anchorY  = cur[i].y;
            cur[i].filtX_Q8 = ((LONG)cur[i].x) << 8;
            cur[i].filtY_Q8 = ((LONG)cur[i].y) << 8;
            cur[i].speed_Q8 = 0L;
            cur[i].maxPeak  = cur[i].peak;
        }
        cur[i].miss = 0u;
        nextPrev[nextCount++] = cur[i];
        rep.c[k].tip = 1;
        rep.c[k].cid = cur[i].cid;
        rep.c[k].x = cur[i].x;
        rep.c[k].y = cur[i].y;
        k++;
    }

    for (j = 0; j < MAX_CONTACTS && k < MAX_CONTACTS; j++) {
        if (c->prev[j].active && !prevUsed[j]) {
            BOOLEAN nearCur = FALSE;
            for (i = 0; i < count; i++) {
                INT32 dr = cur[i].rowQ4 - c->prev[j].rowQ4;
                INT32 dc = cur[i].colQ4 - c->prev[j].colQ4;
                if (dr < 0) dr = -dr;
                if (dc < 0) dc = -dc;
                if (dr <= 48 && dc <= 48) { nearCur = TRUE; break; }
            }
            if (!nearCur && count > 0u && c->prev[j].miss < NVT_CONTACT_MISS_MAX && nextCount < MAX_CONTACTS) {
                /* Hold dipped finger briefly during multi-touch (never overlap an active contact) */
                NVT_CONTACT held = c->prev[j];
                held.miss++;
                nextPrev[nextCount++] = held;
                rep.c[k].tip = 1;
                rep.c[k].cid = held.cid;
                rep.c[k].x = held.x;
                rep.c[k].y = held.y;
                k++;
            } else {
                rep.c[k].tip = 0;
                rep.c[k].cid = c->prev[j].cid;
                rep.c[k].x = c->prev[j].x;
                rep.c[k].y = c->prev[j].y;
                k++;
            }
        }
    }

    c->touchActive = (nextCount > 0u);
    if (k > 0) {
        c->scan = (USHORT)(c->scan + (count ? 80u : 120u));
        rep.scan = c->scan;
        rep.count = (UCHAR)k;
        SendReport(c, &rep);
    }
    RtlCopyMemory(c->prev, nextPrev, sizeof(nextPrev));
}

/* ---------------- Magnetic Folio Hall Sensor (GPIO 113) ---------------- */

static VOID PollHallLid(PDEV_CTX c, LONGLONG now)
{
    ULONG ioA, ioB;
    BOOLEAN closedNow;
    LONGLONG need100ns;

    if (!c->tlmmHall) return;
    ioA = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x4)) & 1u;
    KeStallExecutionProcessor(10);
    ioB = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x4)) & 1u;
    if (ioA != ioB) return;

    closedNow = (ioA == 0u); /* huawei,hall_0 GPIO 113: active-low when magnetic folio cover is closed */
    if (closedNow == c->hallClosed) {
        c->hallCandStartAt = 0;
        return;
    }
    if (c->hallCandStartAt == 0 || c->hallCandClosed != closedNow) {
        c->hallCandClosed = closedNow;
        c->hallCandStartAt = now;
        return;
    }
    /* 180 ms debounce for lid-close (prevents accidental magnet brush), 120 ms for snappy lid-open wake */
    need100ns = closedNow ? 1800000LL : 1200000LL;
    if ((now - c->hallCandStartAt) < need100ns) return;

    c->hallClosed = closedNow;
    c->hallCandStartAt = 0;
    c->hallLidChanges++;

    if (closedNow) {
        if (!(c->blOff || c->dispOff || c->inD3)) {
            ReleaseAllContacts(c);
            c->kbdStage = 1u;       /* Send Win+L lock immediately */
            c->blOffCountdown = 5u; /* ~120 ms later turn off RT8555 backlight + hold NT36523 in reset */
            c->pwrWakeIgnoreUntil = now + 8000000LL;
            DiagLog("v31 Hall: CLOSED -> Win+L lock + BL OFF");
        } else {
            DiagLog("v31 Hall: CLOSED (screen already off)");
        }
    } else {
        if (c->blOffCountdown > 0u) {
            c->blOffCountdown = 0u;
        }
        c->sysStage = 0u;
        if (c->blOff || c->dispOff || c->inD3) {
            c->pwrWakeIgnoreUntil = now + 8000000LL;
            c->pwrDown = FALSE;
            c->pwrHighCount = 0;
            c->pwrLowCount = 0;
            c->dispOff = FALSE;
            c->kbdStage = 3u; /* Left Shift HID tap to exit Modern Standby immediately */
            c->lastKeyPoll = 0;
            PoSetSystemState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
            (VOID)BlSetPower(c, TRUE);
            if (c->pollThreadObj) KeSetEvent(&c->hrTickEv, IO_NO_INCREMENT, FALSE);
            DiagLog("v31 Hall: OPEN -> Shift HID + PoSetSystemState + BL ON");
        } else {
            DiagLog("v31 Hall: OPEN (screen already on)");
        }
    }
}

static BOOLEAN DbyInjectPnp0c60SlateMode(ULONG laptopMode)
{
    PZZWSTR symList = NULL;
    NTSTATUS st;
    UNICODE_STRING devName;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hDev = NULL;
    LARGE_INTEGER zeroOff;
    UCHAR curState = 0;
    BOOLEAN ok = FALSE;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;

    st = IoGetDeviceInterfaces(&DBY_GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE, NULL, 0, &symList);
    if (!NT_SUCCESS(st) || symList == NULL || symList[0] == L'\0') {
        if (symList) ExFreePool(symList);
        return FALSE;
    }

    RtlInitUnicodeString(&devName, symList);
    InitializeObjectAttributes(&oa, &devName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    RtlZeroMemory(&iosb, sizeof(iosb));
    st = ZwCreateFile(
        &hDev,
        FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        0,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0);
    ExFreePool(symList);
    if (!NT_SUCCESS(st)) {
        CHAR em[96];
        RtlStringCbPrintfA(em, sizeof(em), "v33 PNP0C60 ZwCreateFile failed st=%08X", st);
        DiagLog(em);
        return FALSE;
    }

    zeroOff.QuadPart = 0;
    RtlZeroMemory(&iosb, sizeof(iosb));
    st = ZwReadFile(hDev, NULL, NULL, NULL, &iosb, &curState, 1, &zeroOff, NULL);
    if (NT_SUCCESS(st) && iosb.Information == 1) {
        BOOLEAN curLaptop = (curState != 0u);
        BOOLEAN wantLaptop = (laptopMode != 0u);
        if (curLaptop != wantLaptop) {
            UCHAR toggleByte = 0u;
            CHAR lm[96];
            RtlZeroMemory(&iosb, sizeof(iosb));
            st = ZwWriteFile(hDev, NULL, NULL, NULL, &iosb, &toggleByte, 1, &zeroOff, NULL);
            ok = NT_SUCCESS(st);
            RtlStringCbPrintfA(lm, sizeof(lm), "v33 PNP0C60: toggled %u -> %u (st=%08X)",
                curLaptop ? 1u : 0u, wantLaptop ? 1u : 0u, st);
            DiagLog(lm);
        } else {
            CHAR lm[96];
            ok = TRUE;
            RtlStringCbPrintfA(lm, sizeof(lm), "v33 PNP0C60: already %u (in sync)",
                wantLaptop ? 1u : 0u);
            DiagLog(lm);
        }
    } else {
        CHAR em[96];
        RtlStringCbPrintfA(em, sizeof(em), "v33 PNP0C60 ZwReadFile failed st=%08X info=%Iu", st, iosb.Information);
        DiagLog(em);
    }

    ZwClose(hDev);
    return ok;
}

static BOOLEAN DbySetSlateMode(ULONG laptopMode, BOOLEAN setOptIn)
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    NTSTATUS st;
    ULONG optIn = 1u;
    BOOLEAN injected;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;

    if (setOptIn) {
        RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\PriorityControl");
        InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(ZwOpenKey(&hKey, KEY_SET_VALUE, &oa))) {
            RtlInitUnicodeString(&valName, L"ConvertibilityEnabled");
            (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &optIn, sizeof(optIn));
            RtlInitUnicodeString(&valName, L"CSMIgnoreDisplayConfig");
            (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &optIn, sizeof(optIn));
            (VOID)ZwFlushKey(hKey);
            ZwClose(hKey);
            hKey = NULL;
        }
    }

    /* Primary factory path: inject via ACPI\PNP0C60 (msgpiowin32.sys) for full Shell + WM_SETTINGCHANGE + AutoRotate lock */
    injected = DbyInjectPnp0c60SlateMode(laptopMode);
    if (injected) return TRUE;

    /* Fallback if PNP0C60 is not started yet (boot race) or UEFI lacks CONV */
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\PriorityControl");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenKey(&hKey, KEY_SET_VALUE, &oa);
    if (!NT_SUCCESS(st)) {
        CHAR em[96];
        RtlStringCbPrintfA(em, sizeof(em), "v33 SlateMode fallback ZwOpenKey failed st=%08X", st);
        DiagLog(em);
        return FALSE;
    }
    RtlInitUnicodeString(&valName, L"ConvertibleSlateMode");
    st = ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &laptopMode, sizeof(laptopMode));
    (VOID)ZwFlushKey(hKey);
    ZwClose(hKey);
    if (!NT_SUCCESS(st)) {
        CHAR em[96];
        RtlStringCbPrintfA(em, sizeof(em), "v33 SlateMode fallback ZwSetValueKey(%lu) failed st=%08X", laptopMode, st);
        DiagLog(em);
    }
    return FALSE;
}

static VOID PollHallAccessories(PDEV_CTX c, LONGLONG now)
{
    ULONG ioA, ioB;

    /* 1. huawei,hall_1 (TLMM_NORTH GPIO 121): Official magnetic keyboard dock attach (active-low)
     *    Drives Windows 11 native ACPI\PNP0C60 (msgpiowin32.sys) via GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE. */
    if (c->tlmmHallKb) {
        /* If PNP0C60 had not started yet during DbyPrepare, retry once per second until synced */
        if (!c->hallSlateSynced && (c->hallSlateRetryAt == 0 || (now - c->hallSlateRetryAt) >= 10000000LL)) {
            c->hallSlateRetryAt = now;
            if (DbyInjectPnp0c60SlateMode(c->hallKbAttached ? 1u : 0u)) {
                c->hallSlateSynced = TRUE;
            }
        }
        ioA = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x4)) & 1u;
        KeStallExecutionProcessor(10);
        ioB = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x4)) & 1u;
        if (ioA == ioB) {
            BOOLEAN kbNow = (ioA == 0u);
            if (kbNow == c->hallKbAttached) {
                c->hallKbCandAt = 0;
            } else if (c->hallKbCandAt == 0 || c->hallKbCand != kbNow) {
                c->hallKbCand = kbNow;
                c->hallKbCandAt = now;
            } else if ((now - c->hallKbCandAt) >= 1500000LL) { /* 150 ms debounce */
                c->hallKbAttached = kbNow;
                c->hallKbCandAt = 0;
                c->hallKbChanges++;
                c->hallSlateSynced = DbySetSlateMode(kbNow ? 1u : 0u, FALSE);
                DiagLog(kbNow
                    ? "v33 HallKB(GPIO121): ATTACHED -> DesktopMode (PNP0C60=1)"
                    : "v33 HallKB(GPIO121): DETACHED -> TabletMode (PNP0C60=0)");
            }
        }
    }

    /* 2. huawei,hall_2 (TLMM_NORTH GPIO 23): M-Pencil side magnetic dock (active-low)
     *    Auto-pauses HPP3.0 240Hz RF stylus scan while pen is magnetically docked to save power,
     *    and immediately re-arms HPP3.0 the moment pen is lifted off the magnetic rail. */
    if (c->tlmmHallPen) {
        ioA = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x4)) & 1u;
        KeStallExecutionProcessor(10);
        ioB = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x4)) & 1u;
        if (ioA == ioB) {
            BOOLEAN penNow = (ioA == 0u);
            if (penNow == c->hallPenDocked) {
                c->hallPenCandAt = 0;
            } else if (c->hallPenCandAt == 0 || c->hallPenCand != penNow) {
                c->hallPenCand = penNow;
                c->hallPenCandAt = now;
            } else if ((now - c->hallPenCandAt) >= 1500000LL) { /* 150 ms debounce */
                c->hallPenDocked = penNow;
                c->hallPenCandAt = 0;
                c->hallPenChanges++;
                if (penNow) {
                    if (c->penDesired) {
                        c->penTipDown = FALSE;
                        c->penPalmHoldTicks = 0u;
                        c->fingerSubMask = 0u;
                        if (c->penAcked) c->penCmdPending = TRUE;
                        DiagLog("v31 HallPEN(GPIO23): DOCKED -> pause HPP3.0");
                    } else {
                        DiagLog("v31 HallPEN(GPIO23): DOCKED");
                    }
                } else {
                    if (c->penDesired && !c->penAcked) {
                        c->penCmdPending = TRUE;
                        DiagLog("v31 HallPEN(GPIO23): UNDOCKED -> arm HPP3.0");
                    } else {
                        DiagLog("v31 HallPEN(GPIO23): UNDOCKED");
                    }
                }
            }
        }
    }
}

/* ---------------- Bring-Up & Polling ---------------- */

static VOID BringUp(PDEV_CTX c)
{
    static const PCWSTR fwFiles[] = {
        L"\\SystemRoot\\System32\\drivers\\NT36523_THP1300.bin",
        L"\\SystemRoot\\System32\\drivers\\NT36523_THP.bin"
    };
    UCHAR trim[8] = { 0 };
    NTSTATUS st;
    ULONG i;
    CHAR dm[128];

    c->fwOk = FALSE;
    c->afeReady = FALSE;
    ResetDynamicBaseline(c);
    DiagLog("BringUp v2 start");

    st = GeniInit(c);
    if (!NT_SUCCESS(st)) return;

    SetResetPin(c, FALSE);
    SleepMs(20);
    (VOID)NvtWriteByte(c, NVT_SW_RESET_ADDR, NVT_SW_RESET_IDLE);
    SetResetPin(c, TRUE);
    SleepMs(100);

    st = NvtReadRaw(c, NVT_TRIM_ID_ADDR, trim, sizeof(trim));
    RtlStringCbPrintfA(dm, sizeof(dm), "trim st=%08X id=%02X %02X %02X %02X",
                       st, trim[2], trim[3], trim[4], trim[5]);
    DiagLog(dm);
    if (!NT_SUCCESS(st)) return;

    if (c->fwCache && c->fwCacheLen) {
        st = NvtDownloadFw(c, c->fwCache, c->fwCacheLen);
        if (NT_SUCCESS(st)) c->fwOk = TRUE;
    } else {
        for (i = 0; i < RTL_NUMBER_OF(fwFiles) && !c->fwOk; i++) {
            UCHAR *fw = NULL;
            ULONG len = 0;
            st = LoadFile(fwFiles[i], &fw, &len);
            RtlStringCbPrintfA(dm, sizeof(dm), "load fw[%lu] st=%08X len=%lu", i, st, len);
            DiagLog(dm);
            if (!NT_SUCCESS(st)) continue;
            st = NvtDownloadFw(c, fw, len);
            RtlStringCbPrintfA(dm, sizeof(dm), "dl fw[%lu] st=%08X", i, st);
            DiagLog(dm);
            if (NT_SUCCESS(st)) {
                c->fwOk = TRUE;
                c->fwCache = fw;
                c->fwCacheLen = len;
            } else {
                ExFreePool(fw);
            }
        }
    }
    c->perf.validFrmCnt++;
    c->deadFrames = 0;
    if (c->fwOk && c->penDesired) {
        c->penCmdPending = TRUE;
    }
    ReleaseAllContacts(c);
}

static ULONG DbyPollStep(PDEV_CTX c)
{
    LARGE_INTEGER now, tStep0, t0, t1;
    NTSTATUS st;
    ULONG i, found, retUs = 25000u, retBranch = 0u;
    BOOLEAN freeze = FALSE;
    NVT_CONTACT cur[MAX_CONTACTS];

    if (!c->se) return 20000u;
    tStep0 = KeQueryPerformanceCounter(NULL);
    c->perf.pollCnt++;
    KeQuerySystemTimePrecise(&now);

    /* Poll physical Volume Up / Volume Down / Power Key + all 3 Hall sensors every ~24 ms regardless of timer rate */
    if ((now.QuadPart - c->lastKeyPoll) >= 240000LL) {
        t0 = KeQueryPerformanceCounter(NULL);
        c->lastKeyPoll = now.QuadPart;
        PollVolumeKeys(c, now.QuadPart);
        PollHallLid(c, now.QuadPart);
        PollHallAccessories(c, now.QuadPart);
        t1 = KeQueryPerformanceCounter(NULL);
        c->perf.totalKeyTicks += (t1.QuadPart - t0.QuadPart);
        c->perf.keyPollCnt++;
    }

    /* Suppress touch input & hold NT36523 in reset while screen is off or device is in D3 standby */
    if (c->blOff || c->dispOff || c->inD3) {
        if (!c->nvtInReset) {
            ReleaseAllContacts(c);
            SetResetPin(c, FALSE);
            c->nvtInReset = TRUE;
            c->fwOk = FALSE;
            c->afeReady = FALSE;
            DiagLog("v29 ScreenOff/D3 -> NT36523 held in reset (0 SPI)");
        }
        goto rearm;
    }

    if (c->nvtInReset) {
        c->nvtInReset = FALSE;
        c->lastRecover = 0; /* trigger immediate BringUp on wake */
    }

    if (!c->fwOk) {
        if (now.QuadPart - c->lastRecover > 10000000LL) { /* v1.0.0.7: 1s fast recovery */
            c->lastRecover = now.QuadPart;
            BringUp(c);
        }
        goto rearm;
    }

    if (c->penCmdPending && c->fwOk) {
        BOOLEAN wantPen = (c->penDesired && !c->hallPenDocked);
        c->penCmdPending = FALSE;
        c->lastPenRearmAt = now.QuadPart;
        if (wantPen && c->touchActive) ReleaseAllContacts(c);
        (VOID)NvtSendPenStatus(c, wantPen);
    } else if (c->penFreqPending && c->penDesired && !c->hallPenDocked && c->fwOk) {
        NTSTATUS stF;
        CHAR fm[128];
        c->penFreqPending = FALSE;
        stF = NvtSendLongCmd(c, 0xCAu, 0x00u, c->penFreq1, c->penFreq2, NULL, NULL);
        RtlStringCbPrintfA(fm, sizeof(fm), "v23 FREQ_UPD CA00(%02X,%02X)=%08X",
            (ULONG)c->penFreq1, (ULONG)c->penFreq2, stF);
        DiagLog(fm);
    } else if (c->penPressPending && c->penDesired && !c->hallPenDocked && c->fwOk) {
        USHORT p = c->penPressVal;
        c->penPressPending = FALSE;
        (VOID)NvtSendLongCmd(c, 0xCAu, 0x05u, (UCHAR)(p >> 8), (UCHAR)(p & 0xFFu), NULL, NULL);
    } else if (c->penDesired && !c->hallPenDocked && c->fwOk && !c->touchActive &&
               (now.QuadPart - c->penLastIoctlAt) < 10000000LL &&
               (now.QuadPart - c->lastPenRfAt) > 12000000LL &&
               (now.QuadPart - c->lastPenRearmAt) > 15000000LL) {
        /* v27: Silent hover auto-wake when pen BLE is active (<1s) but NT36523 exited A55A5AA5 (>1.2s).
         * Never runs while finger is touching, never resets log counters, and mutes transient C2 frames. */
        c->lastPenRearmAt = now.QuadPart;
        (VOID)NvtSendPenStatus(c, TRUE);
    }

    if (c->afeReady && !ReadIrqLow(c)) {
        c->perf.irqHighCnt++;
        c->irqHighTicks++;
        if (c->touchActive && c->irqHighTicks == 25u && !c->irqWarned) {
            c->irqWarned = TRUE;
            DiagTouchDrop(c, "irqHi25", c->prev[0].cid, c->prev[0].x, c->prev[0].y, 1u);
        }
        if (c->touchActive && c->irqHighTicks >= 120u) {
            ReleaseAllContactsWhy(c, "irqHi120");
        }
        if (c->irqHighTicks < 600u) {
            goto rearm;
        }
        /* Periodic ~4.8s health probe if IRQ stayed high */
        c->irqHighTicks = 0u;
    } else {
        if (c->afeReady) c->perf.irqLowCnt++;
        c->irqHighTicks = 0u;
        c->irqWarned = FALSE;
    }

    {
        /* v20: Always use stock NVT_FRAME_LEN (0xC83 = 3203 bytes); 3257 broke HPP3.0 A55A5AA5 frames! */
        ULONG frameLen = NVT_FRAME_LEN;
        RtlZeroMemory(c->spiTx, frameLen);
        c->spiTx[0] = NVT_CMD_GET_FRAME;
        t0 = KeQueryPerformanceCounter(NULL);
        st = GeniXfer(c, c->spiTx, c->spiRx, frameLen);
        t1 = KeQueryPerformanceCounter(NULL);
        c->perf.totalXferTicks += (t1.QuadPart - t0.QuadPart);
        c->perf.xferCnt++;
        if (!NT_SUCCESS(st)) c->perf.xferErrCnt++;
        if (NT_SUCCESS(st) && c->penDesired && c->postC2LogCnt < 6u) {
            CHAR pm[160];
            c->postC2LogCnt++;
            RtlStringCbPrintfA(pm, sizeof(pm),
                "v20 POST_C2 #%lu hdr=%02X%02X%02X%02X%02X%02X m=%02X%02X%02X%02X",
                c->postC2LogCnt,
                c->spiRx[0], c->spiRx[1], c->spiRx[2], c->spiRx[3], c->spiRx[4], c->spiRx[5],
                c->spiRx[6], c->spiRx[7], c->spiRx[8], c->spiRx[9]);
            DiagLog(pm);
        }
        if (NT_SUCCESS(st) && NvtPenFrame(c->spiRx)) {
            USHORT sub = RdLe16(c->spiRx + NVT_FRAME_NODE_OFFSET + 4u);
            USHORT rfX = 0, rfY = 0;
            ULONG rfPkA = 0, rfPkB = 0, rfCol = 0, rfRow = 0;
            LONG rfTapA[3] = { 0, 0, 0 }, rfTapB[3] = { 0, 0, 0 };
            BOOLEAN rfGot;
            c->penFrameCount++;
            c->lastPenRfAt = now.QuadPart;
            c->lastPenMagic = RdLe32(c->spiRx + NVT_FRAME_NODE_OFFSET);
            c->deadFrames = 0;
            c->spiFailStreak = 0;

            /* Safety timeout for stale BLE tipDown if companion stops sending */
            if (c->penTipDown && (now.QuadPart - c->penLastIoctlAt) > 5000000LL) {
                c->penTipDown = FALSE;
                c->penPressure = 0u;
            }

            /* v25: 240Hz Hardware RF Stylus Pipeline (Zero-lag adaptive filter + S-curve calibration) */
            rfGot = NvtSolvePenRf(c, &rfX, &rfY, &rfPkA, &rfPkB, &rfCol, &rfRow, rfTapA, rfTapB);
            if (rfGot) {
                UCHAR pflags = 0x10u; /* In Range (Hardware Hover) */
                USHORT pval = 0u;
                if (c->touchActive) ReleaseAllContacts(c);
                c->fingerSubMask = 0u;
                c->penPalmHoldTicks = 90u; /* ~360 ms palm hold after leaving hover */
                if (!c->penRfInRange || !c->penHasPos) {
                    c->penFiltX_Q8 = ((LONG)rfX) << 8;
                    c->penFiltY_Q8 = ((LONG)rfY) << 8;
                    c->penSpeed_Q8 = 0L;
                    c->penLastX = rfX;
                    c->penLastY = rfY;
                } else {
                    LONG tx = ((LONG)rfX) << 8;
                    LONG ty = ((LONG)rfY) << 8;
                    LONG dx = tx - c->penFiltX_Q8;
                    LONG dy = ty - c->penFiltY_Q8;
                    LONG instMove, spd, a1;
                    if (dx < 0) dx = -dx;
                    if (dy < 0) dy = -dy;
                    instMove = dx + dy;
                    c->penSpeed_Q8 += ((instMove - c->penSpeed_Q8) * 128L) / 256L;
                    spd = c->penSpeed_Q8 >> 8;
                    /* v25 Zero-lag adaptive filter: light micro-jitter damping (160/256) -> 100% raw (256/256) */
                    if (spd <= 10L) a1 = 160L;
                    else if (spd < 45L) a1 = 160L + ((spd - 10L) * 96L) / 35L;
                    else a1 = 256L;
                    c->penFiltX_Q8 += ((tx - c->penFiltX_Q8) * a1) / 256L;
                    c->penFiltY_Q8 += ((ty - c->penFiltY_Q8) * a1) / 256L;
                    c->penLastX = (USHORT)((c->penFiltX_Q8 + 128L) >> 8);
                    c->penLastY = (USHORT)((c->penFiltY_Q8 + 128L) >> 8);
                }
                c->penRfInRange = TRUE;
                c->penHasPos = TRUE;
                c->penLostFrames = 0u;
                if (c->penTipDown) {
                    if (c->penButtons & 1u) pflags |= 0x0Cu; /* Invert + Eraser */
                    else pflags |= 0x01u; /* Tip Switch */
                    pval = (USHORT)c->penPressure;
                    c->penWasDown = TRUE;
                } else {
                    if (c->penWasDown && c->rfTraceCnt >= 8u && !c->rfTraceFlushed) {
                        ULONG ti;
                        c->rfTraceFlushed = TRUE;
                        for (ti = 0; ti < c->rfTraceCnt; ti++) {
                            CHAR rm[200];
                            RtlStringCbPrintfA(rm, sizeof(rm),
                                "v22 RF #%lu sub=%u c=%u[%d,%d,%d] r=%u[%d,%d,%d] raw=(%u,%u) out=(%u,%u)",
                                ti + 1u, (ULONG)c->rfTrace[ti].sub,
                                (ULONG)c->rfTrace[ti].col, (int)c->rfTrace[ti].tA[0], (int)c->rfTrace[ti].tA[1], (int)c->rfTrace[ti].tA[2],
                                (ULONG)c->rfTrace[ti].row, (int)c->rfTrace[ti].tB[0], (int)c->rfTrace[ti].tB[1], (int)c->rfTrace[ti].tB[2],
                                (ULONG)c->rfTrace[ti].rfX, (ULONG)c->rfTrace[ti].rfY,
                                (ULONG)c->rfTrace[ti].outX, (ULONG)c->rfTrace[ti].outY);
                            DiagLog(rm);
                        }
                    }
                    c->penWasDown = FALSE;
                }
                (VOID)SendPenReport(c, pflags, c->penLastX, c->penLastY, pval);
                if (c->penTipDown && !c->rfTraceFlushed && c->rfTraceCnt < 64u) {
                    ULONG ti = c->rfTraceCnt++;
                    c->rfTrace[ti].sub  = sub;
                    c->rfTrace[ti].col  = (UCHAR)rfCol;
                    c->rfTrace[ti].row  = (UCHAR)rfRow;
                    c->rfTrace[ti].tA[0] = (SHORT)rfTapA[0];
                    c->rfTrace[ti].tA[1] = (SHORT)rfTapA[1];
                    c->rfTrace[ti].tA[2] = (SHORT)rfTapA[2];
                    c->rfTrace[ti].tB[0] = (SHORT)rfTapB[0];
                    c->rfTrace[ti].tB[1] = (SHORT)rfTapB[1];
                    c->rfTrace[ti].tB[2] = (SHORT)rfTapB[2];
                    c->rfTrace[ti].rfX  = rfX;
                    c->rfTrace[ti].rfY  = rfY;
                    c->rfTrace[ti].outX = c->penLastX;
                    c->rfTrace[ti].outY = c->penLastY;
                }
                goto rearm;
            } else if (c->penRfInRange) {
                /* Hold last RF position briefly during 1-2 frame RF dip while tip is down; never mix capacitive! */
                if (c->penTipDown && ++c->penLostFrames <= 4u) {
                    UCHAR pflags = 0x10u | ((c->penButtons & 1u) ? 0x0Cu : 0x01u);
                    (VOID)SendPenReport(c, pflags, c->penLastX, c->penLastY, (USHORT)c->penPressure);
                    goto rearm;
                }
                (VOID)SendPenReport(c, 0x00u, c->penLastX, c->penLastY, 0u);
                c->penRfInRange = FALSE;
                c->penWasDown = FALSE;
                c->penHasPos = FALSE;
                c->penLostFrames = 0u;
                c->penMedCnt = 0u;
                c->penSpeed_Q8 = 0L;
            }
            if (c->penTipDown) goto rearm; /* Never fall through to capacitive finger-pen solver in HPP3.0 mode */

            if (sub >= 1u && sub <= 4u) {
                ULONG baseIdx = (ULONG)(sub - 1u) * 400u;
                ULONG k;
                for (k = 0; k < 400u && (baseIdx + k) < NVT_NODE_COUNT; k++) {
                    c->fingerSub[baseIdx + k] = RdLe16(c->spiRx + NVT_FRAME_NODE_OFFSET + 6u + k * 2u);
                }
                c->fingerSubMask |= (UCHAR)(1u << (sub - 1u));
                if (sub == 4u && c->fingerSubMask == 0x0Fu) {
                    /* v25: Keep fingerSubMask sticky so a skipped subframe never stalls finger drag */
                    for (k = 0; k < NVT_FRAME_NODES; k++) {
                        USHORT v = c->fingerSub[k];
                        c->spiRx[NVT_FRAME_NODE_OFFSET + k * 2u]      = (UCHAR)(v & 0xFFu);
                        c->spiRx[NVT_FRAME_NODE_OFFSET + k * 2u + 1u] = (UCHAR)(v >> 8);
                    }
                    /* Fall through to normal finger solver with reassembled 50x32 frame */
                } else {
                    goto rearm;
                }
            } else {
                goto rearm;
            }
        } else if (NT_SUCCESS(st) && c->penDesired && NvtFrameValid(c->spiRx)) {
            ULONG ti, nz = 0, extNz = 0, extFirst = 0;
            for (ti = 3222u; ti < 3254u; ti++) {
                if (c->spiRx[ti] != 0u) { nz++; break; }
            }
            for (ti = 3254u; ti < frameLen; ti++) {
                if (c->spiRx[ti] != 0u) {
                    if (extNz == 0u) extFirst = ti;
                    extNz++;
                }
            }
            if (nz) c->penTrailerNonZero++;
            if (c->penDumpRemain > 0u) {
                CHAR tm[192];
                c->penDumpRemain--;
                c->penDumpWritten++;
                DiagDumpPenFrame(c->penDumpWritten, 2u, c->spiRx, frameLen);
                RtlStringCbPrintfA(tm, sizeof(tm),
                    "v8 PEN_LIVE #%lu len=%lu extNz=%lu@%lu tr=%02X%02X%02X%02X %02X%02X%02X%02X",
                    c->penDumpWritten, frameLen, extNz, extFirst,
                    c->spiRx[3222], c->spiRx[3223], c->spiRx[3224], c->spiRx[3225],
                    c->spiRx[3226], c->spiRx[3227], c->spiRx[3228], c->spiRx[3229]);
                DiagLog(tm);
            }
        }
    }
    if (!NT_SUCCESS(st) || NvtPenFrame(c->spiRx) || !NvtFrameValid(c->spiRx)) {
        c->perf.invalidFrmCnt++;
        if (NT_SUCCESS(st) && c->penDesired && !NvtFrameValid(c->spiRx)) {
            static ULONG nonAfeLogCnt = 0;
            if (nonAfeLogCnt < 6u) {
                CHAR nm[192];
                nonAfeLogCnt++;
                RtlStringCbPrintfA(nm, sizeof(nm),
                    "v9 NON_AFE #%lu st=%02X %02X %02X %02X b6..21=%02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X",
                    nonAfeLogCnt,
                    c->spiRx[2], c->spiRx[3], c->spiRx[4], c->spiRx[5],
                    c->spiRx[6], c->spiRx[7], c->spiRx[8], c->spiRx[9],
                    c->spiRx[10], c->spiRx[11], c->spiRx[12], c->spiRx[13],
                    c->spiRx[14], c->spiRx[15], c->spiRx[16], c->spiRx[17],
                    c->spiRx[18], c->spiRx[19], c->spiRx[20], c->spiRx[21]);
                DiagLog(nm);
            }
        }
        if (!NT_SUCCESS(st) ||
            !(NvtStatusValid(c->spiRx) ||
              (c->spiRx[0] == 0xFFu && c->spiRx[1] == 0xFFu &&
               (UCHAR)((c->spiRx[2] & 0xBFu) + c->spiRx[3] + c->spiRx[4] + c->spiRx[5]) == 0u))) {
            if ((c->spiFastClk || c->spiBoostStage >= 1u) && ++c->spiFailStreak >= 3u) {
                if (c->spiBoostStage == 2u && c->spiFastClk) {
                    GeniSetSpiDiv(c, 2u);
                    c->spiBoostStage = 1u;
                    c->spiFailStreak = 0u;
                    c->deadFrames = 0u;
                    DiagLog("v38 SPI fail at DFS div=1 -> step back div=2");
                    goto rearm;
                }
                if (c->chosenDfsIdx != 0u) {
                    WrSe(c, GENI_SER_M_CLK_CFG, (1u << 4));
                    WrSe(c, GENI_SER_S_CLK_CFG, (1u << 4));
                    KeMemoryBarrier();
                    WrSe(c, GENI_CLK_SEL, 0u);
                    KeMemoryBarrier();
                    WrSe(c, GENI_SER_M_CLK_CFG, (1u << 4) | 1u);
                    WrSe(c, GENI_SER_S_CLK_CFG, (1u << 4) | 1u);
                    c->chosenDfsIdx = 0u;
                    c->chosenDfsHz = 0u;
                } else if (c->spiBoostStage >= 1u) {
                    RestoreS0Clock(c);
                }
                GeniSetSpiDiv(c, 1u);
                c->spiBoostStage = 0u;
                c->spiFastFallback = TRUE;
                c->spiFailStreak = 0u;
                c->deadFrames = 0u;
                DiagLog("v38 SPI fail -> reverted to DFS[0] div=1");
                goto rearm;
            }
            if (++c->spiFailStreak >= 6u && c->touchActive) {
                ReleaseAllContactsWhy(c, "spiFail");
            }
            if (++c->deadFrames >= 48u) {
                c->deadFrames = 0;
                c->spiFailStreak = 0;
                c->fwOk = FALSE;
                ReleaseAllContactsWhy(c, "deadFrm");
            }
        } else {
            c->deadFrames = 0;
            c->spiFailStreak = 0;
        }
        goto rearm;
    }

    c->perf.validFrmCnt++;
    c->deadFrames = 0;
    c->spiFailStreak = 0;
    if (!c->afeReady) {
        c->afeReady = TRUE;
        DiagLog("AFE frame ready (v2 baseline warmup)");
        if (!c->spiFastFallback && !c->spiFastClk) {
            GeniSetSpiDiv(c, 1u);
            DiagLog("v28 SPI clock boosted to boot div=1");
        }
    }

    /* Per-node dynamic baseline (patch 0117) */
    if (!c->baseReady) {
        for (i = 0; i < NVT_FRAME_NODES; i++) {
            c->baseSum[i] += RdLe16(c->spiRx + NVT_FRAME_NODE_OFFSET + i * 2u);
        }
        if (++c->baseCount >= NVT_BASE_FRAMES) {
            for (i = 0; i < NVT_FRAME_NODES; i++) {
                c->base[i] = (USHORT)(c->baseSum[i] / c->baseCount);
            }
            c->baseReady = TRUE;
            DiagLog("Dynamic baseline ready");
        }
        goto rearm;
    }

    /* v38: After baseline warmup succeeds cleanly, switch DFS slot (prefer 32MHz HarmonyOS rate) and auto-pick safe div */
    if (!c->spiFastFallback) {
        if (c->spiBoostStage == 0u) {
            ULONG cmd, cfg, m, n, d, dfs;
            ReadS0Rcg(c, &cmd, &cfg, &m, &n, &d, &dfs);
            if (dfs & 1u) {
                ULONG idx = 0u, hz = 0u;
                if (SelectDfsClock(c, 33000000u, &idx, &hz)) {
                    c->spiBoostStage = 1u;
                } else {
                    c->spiFastFallback = TRUE;
                    DiagLog("v38 DFS: no slot in (19.2, 33]MHz");
                }
            } else {
                if (SetS0Clock(c, 8u, 75u, 32000000u)) {
                    GeniSetSpiDiv(c, 2u);
                    c->spiBoostStage = 1u;
                } else {
                    c->spiFastFallback = TRUE;
                }
            }
            goto rearm;
        } else if (c->spiBoostStage == 1u && c->qpcFreq > 0) {
            LONGLONG xferUs = (c->perf.lastXferTicks * 1000000LL) / c->qpcFreq;
            CHAR bm[128];
            /* Never step 32MHz DFS[1] down to div=1 (32MHz exceeds NT36523 16MHz max and failed on v38) */
            if (c->chosenDfsHz <= 20000000u && xferUs >= 2800LL) {
                GeniSetSpiDiv(c, 1u);
                RtlStringCbPrintfA(bm, sizeof(bm), "v39 DFS[%lu]=%luHz div=2 xfer=%lldus -> div=1",
                    c->chosenDfsIdx, c->chosenDfsHz, xferUs);
            } else {
                RtlStringCbPrintfA(bm, sizeof(bm), "v39 DFS[%lu]=%luHz div=2 xfer=%lldus (locked div=2)",
                    c->chosenDfsIdx, c->chosenDfsHz, xferUs);
            }
            c->spiBoostStage = 2u;
            DiagLog(bm);
        }
    }

    {
        INT32 maxD = -32768, minD = 32767;
        for (i = 0; i < NVT_FRAME_NODES; i++) {
            INT32 raw = (INT32)RdLe16(c->spiRx + NVT_FRAME_NODE_OFFSET + i * 2u);
            INT32 d = raw - (INT32)c->base[i];
            if (d > maxD) maxD = d;
            if (d < minD) minD = d;
            if (d >= (c->touchActive ? NVT_THRESHOLD_KEEP : NVT_THRESHOLD)) freeze = TRUE;
            if (d <= -300) {
                c->base[i] = (USHORT)raw;
                d = 0;
            }
            c->delta[i] = (INT16)d;
        }
        c->lastMaxDelta = maxD;
        c->lastMinDelta = minD;
    }
    if (c->penDesired && c->penTipDown) freeze = TRUE;
    if (!freeze) {
        for (i = 0; i < NVT_FRAME_NODES; i++) {
            INT32 raw = (INT32)RdLe16(c->spiRx + NVT_FRAME_NODE_OFFSET + i * 2u);
            if (raw > (INT32)c->base[i] && c->base[i] < 0xFFFFu) c->base[i]++;
            else if (raw < (INT32)c->base[i] && c->base[i] > 0u) c->base[i]--;
        }
    }
    c->delta[NVT_FRAME_NODES] = 0;
    c->delta[NVT_FRAME_NODES + 1u] = 0;

    /* v1.0.0.16: 101Hz+ Q14 3x3 centroid + BFS palm-fringe rejection + crisp single-stage 1-Euro (low distortion) */
    if (c->penTipDown && (now.QuadPart - c->penLastIoctlAt) > 5000000LL) {
        c->penTipDown = FALSE;
        c->penPressure = 0u;
    }
    if (c->penDesired && c->penTipDown) {
        USHORT px = c->penLastX, py = c->penLastY;
        INT32 peak = 0;
        BOOLEAN got = NvtSolvePenTip(c, &px, &py, &peak);
        if (c->touchActive) ReleaseAllContacts(c);
        c->penPalmHoldTicks = 90u; /* ~360 ms at 4ms timer: crisp palm rejection without blocking finger touch */
        if (got) {
            USHORT mx, my;
            c->penLostFrames = 0u;
            if (!c->penHasPos) {
                c->penMedX[0] = c->penMedX[1] = c->penMedX[2] = px;
                c->penMedY[0] = c->penMedY[1] = c->penMedY[2] = py;
                c->penMedIdx = 0u;
                c->penMedCnt = 1u;
                c->penFiltX_Q8 = ((LONG)px) << 8;
                c->penFiltY_Q8 = ((LONG)py) << 8;
                c->penOutX_Q8  = c->penFiltX_Q8;
                c->penOutY_Q8  = c->penFiltY_Q8;
                c->penSpeed_Q8 = 0L;
                c->penLastX = px;
                c->penLastY = py;
            } else {
                LONG tx, ty, dx, dy, instMove, spd, a1;
                c->penMedIdx = (UCHAR)((c->penMedIdx + 1u) % 3u);
                c->penMedX[c->penMedIdx] = px;
                c->penMedY[c->penMedIdx] = py;
                if (c->penMedCnt < 3u) c->penMedCnt++;
                if (c->penMedCnt >= 3u) {
                    mx = NvtMed3U16(c->penMedX[0], c->penMedX[1], c->penMedX[2]);
                    my = NvtMed3U16(c->penMedY[0], c->penMedY[1], c->penMedY[2]);
                } else {
                    mx = px;
                    my = py;
                }
                tx = ((LONG)mx) << 8;
                ty = ((LONG)my) << 8;
                /* Smooth speed first (1-Euro derivative filter) so single-frame noise never spikes alpha */
                dx = tx - c->penFiltX_Q8;
                dy = ty - c->penFiltY_Q8;
                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                instMove = dx + dy;
                c->penSpeed_Q8 += ((instMove - c->penSpeed_Q8) * 64L) / 256L;
                spd = c->penSpeed_Q8 >> 8;
                /* Crisp single-stage 1-Euro EMA: 80/256 slow -> 192/256 normal -> 216/256 fast (no corner cutting) */
                if (spd <= 25L) a1 = 80L;
                else if (spd < 180L) a1 = 80L + ((spd - 25L) * 112L) / 155L;
                else a1 = 216L;
                c->penFiltX_Q8 += ((tx - c->penFiltX_Q8) * a1) / 256L;
                c->penFiltY_Q8 += ((ty - c->penFiltY_Q8) * a1) / 256L;
                c->penLastX = (USHORT)((c->penFiltX_Q8 + 128L) >> 8);
                c->penLastY = (USHORT)((c->penFiltY_Q8 + 128L) >> 8);
            }
            c->penHasPos = TRUE;
            if (c->penHitLogCnt < 12u) {
                CHAR pm[128];
                c->penHitLogCnt++;
                RtlStringCbPrintfA(pm, sizeof(pm), "v16 PEN_HIT #%lu peak=%ld x=%u y=%u p=%lu",
                    c->penHitLogCnt, peak, c->penLastX, c->penLastY, c->penPressure);
                DiagLog(pm);
            }
        } else {
            c->penLostFrames++;
        }
        if (c->penHasPos) {
            UCHAR pflags = 0x10u; /* In Range */
            if (c->penButtons & 1u) pflags |= 0x0Cu; /* Invert + Eraser */
            else pflags |= 0x01u; /* Tip Switch */
            (VOID)SendPenReport(c, pflags, c->penLastX, c->penLastY, (USHORT)c->penPressure);
            c->penWasDown = TRUE;
        }
        goto rearm;
    } else if (c->penWasDown) {
        (VOID)SendPenReport(c, 0x00u, c->penLastX, c->penLastY, 0u);
        c->penWasDown = FALSE;
        c->penHasPos = FALSE;
        c->penLostFrames = 0u;
        c->penMedCnt = 0u;
        c->penSpeed_Q8 = 0L;
    }
    /* v18: Only suppress finger touch briefly after actual pen tip contact (never on idle p=0 BLE packets!) */
    if (c->penPalmHoldTicks > 0u) {
        c->penPalmHoldTicks--;
        if (c->touchActive) ReleaseAllContacts(c);
        goto rearm;
    }

    found = NvtScanContacts(c, cur);
    if (freeze && found == 0u && !c->touchActive) {
        if (++c->freezeNoTouch >= 120u) {
            c->freezeNoTouch = 0u;
            ResetDynamicBaseline(c);
            DiagLog("Baseline unfrozen after stuck sub-contact drift");
        }
    } else {
        c->freezeNoTouch = 0u;
    }
    /* v1.0.0.9: Time-based ghost rapid-tap & 15s stuck single-spot detector (never drops normal long-press/drag) */
    if (found == 1u) {
        INT32 dx = (INT32)cur[0].x - (INT32)c->ghostX;
        INT32 dy = (INT32)cur[0].y - (INT32)c->ghostY;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (!c->ghostLastDown) {
            if (dx <= 8 && dy <= 8 && (now.QuadPart - c->ghostTapWinStart) < 15000000LL) {
                if (++c->ghostTapCount >= 24u) {
                    c->ghostTapCount = 0u;
                    c->ghostHoldStart = 0LL;
                    c->ghostLastDown = FALSE;
                    ReleaseAllContacts(c);
                    ResetDynamicBaseline(c);
                    DiagLog("Ghost rapid-tap cleared; baseline reset");
                    goto rearm;
                }
            } else {
                c->ghostX = cur[0].x;
                c->ghostY = cur[0].y;
                c->ghostTapWinStart = now.QuadPart;
                c->ghostTapCount = 1u;
            }
            c->ghostHoldStart = now.QuadPart;
        } else if (dx <= 6 && dy <= 6) {
            if (c->ghostHoldStart > 0LL && (now.QuadPart - c->ghostHoldStart) >= 150000000LL) {
                c->ghostHoldStart = 0LL;
                c->ghostTapCount = 0u;
                c->ghostLastDown = FALSE;
                ReleaseAllContacts(c);
                ResetDynamicBaseline(c);
                DiagLog("Stuck single-point touch cleared (15s); baseline reset");
                goto rearm;
            }
        } else {
            c->ghostX = cur[0].x;
            c->ghostY = cur[0].y;
            c->ghostHoldStart = now.QuadPart;
        }
        c->ghostLastDown = TRUE;
    } else {
        c->ghostLastDown = FALSE;
        c->ghostHoldStart = 0LL;
        if (found > 1u) c->ghostTapCount = 0u;
    }

    if (c->palmSeen || found > NVT_PALM_MAX_CONTACTS) {
        c->palmLockUntil = now.QuadPart + 1200000LL;
        ReleaseAllContactsWhy(c, "palm");
    } else if (now.QuadPart < c->palmLockUntil) {
        ReleaseAllContactsWhy(c, "palmLock");
    } else if (found == 0 && c->touchActive && c->touchHold < NVT_TOUCH_HOLD_FRAMES) {
        /* Hold last contact briefly across momentary signal dips (patch 0117) */
        c->touchHold++;
    } else {
        c->touchHold = 0;
        ReportSolvedContacts(c, cur, found);
    }

rearm:
    if (c->blOff || c->dispOff || c->inD3) { retUs = 100000u; retBranch = 1u; }
    else if (!c->afeReady) { retUs = 20000u; retBranch = 2u; }
    else if (!c->baseReady) { retUs = 5000u; retBranch = 3u; }
    else if (c->penDesired && !c->hallPenDocked && (c->penTipDown || c->penPalmHoldTicks > 0u)) {
        c->lastActiveAt = now.QuadPart;
        retUs = 1000u; retBranch = 4u;
    }
    else if (c->touchActive) {
        c->lastActiveAt = now.QuadPart;
        retUs = 1500u; retBranch = 5u;
    }
    else if (c->penDesired && !c->hallPenDocked && c->fingerSubMask != 0u && c->fingerSubMask != 0x0Fu) {
        c->lastActiveAt = now.QuadPart;
        retUs = 1000u; retBranch = 6u;
    }
    else if (c->penDesired && !c->hallPenDocked && (now.QuadPart - c->lastPenRfAt) < 20000000LL) {
        c->lastActiveAt = now.QuadPart;
        retUs = 5000u; retBranch = 7u;
    }
    else if (c->lastActiveAt != 0LL) {
        LONGLONG idle100ns = now.QuadPart - c->lastActiveAt;
        if (idle100ns >= 50000000LL) { retUs = 40000u; retBranch = 8u; }
        else if (idle100ns >= 15000000LL) { retUs = 20000u; retBranch = 9u; }
        else { retUs = 8000u; retBranch = 10u; }
    }
    else { retUs = 25000u; retBranch = 11u; }
    t1 = KeQueryPerformanceCounter(NULL);
    c->perf.lastStepTicks = t1.QuadPart - tStep0.QuadPart;
    c->perf.totalStepTicks += c->perf.lastStepTicks;
    c->perf.lastWaitUs = retUs;
    c->perf.lastRetBranch = retBranch;
    return retUs;
}

VOID DbyPoll(WDFTIMER t)
{
    UNREFERENCED_PARAMETER(t);
}

static VOID DbyHrTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
}

static VOID DbyPollThread(PVOID ctx)
{
    PDEV_CTX c = (PDEV_CTX)ctx;
    PVOID waitObjs[2] = { &c->pollStopEv, &c->hrTickEv };
    EXT_SET_PARAMETERS params;
    ExInitializeSetTimerParameters(&params);
    /* Pin touch poll thread to Silver cores (CPU 0..3) so SPI busy-wait never preempts Gold/Prime cores (CPU 4..7) */
    KeSetSystemAffinityThreadEx((KAFFINITY)0x0Fu);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    while (c->polling) {
        ULONG waitUs = DbyPollStep(c);
        if (!c->polling) break;
        if (waitUs < 500u) waitUs = 500u;
        if (c->hrTimer && waitUs < 50000u) {
            KeClearEvent(&c->hrTickEv);
            ExSetTimer(c->hrTimer, -((LONGLONG)waitUs * 10LL), 0, &params);
            if (KeWaitForMultipleObjects(2, waitObjs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_0) {
                break;
            }
        } else {
            LARGE_INTEGER due;
            KeClearEvent(&c->hrTickEv);
            due.QuadPart = -((LONGLONG)waitUs * 10LL);
            if (KeWaitForMultipleObjects(2, waitObjs, WaitAny, Executive, KernelMode, FALSE, &due, NULL) == STATUS_WAIT_0) {
                break;
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID DbyStartPollThread(PDEV_CTX c)
{
    HANDLE hThread = NULL;
    NTSTATUS st;
    if (c->pollThreadObj) return;
    KeClearEvent(&c->pollStopEv);
    KeClearEvent(&c->hrTickEv);
    c->hrTimer = ExAllocateTimer(DbyHrTimerCb, &c->hrTickEv, EX_TIMER_HIGH_RESOLUTION);
    c->polling = TRUE;
    st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, DbyPollThread, c);
    if (NT_SUCCESS(st)) {
        (VOID)ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                        (PVOID *)&c->pollThreadObj, NULL);
        ZwClose(hThread);
    } else {
        c->polling = FALSE;
        if (c->hrTimer) {
            ExDeleteTimer(c->hrTimer, TRUE, TRUE, NULL);
            c->hrTimer = NULL;
        }
    }
}

static VOID DbyStopPollThread(PDEV_CTX c)
{
    c->polling = FALSE;
    if (c->pollThreadObj) {
        KeSetEvent(&c->pollStopEv, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(c->pollThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->pollThreadObj);
        c->pollThreadObj = NULL;
    }
    if (c->hrTimer) {
        ExDeleteTimer(c->hrTimer, TRUE, TRUE, NULL);
        c->hrTimer = NULL;
    }
}

/* ---------------- KMDF / HID Plumbing ---------------- */

VOID DbyIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    PDEV_CTX c = GetCtx(WdfIoQueueGetDevice(q));
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    UNREFERENCED_PARAMETER(outLen);
    UNREFERENCED_PARAMETER(inLen);

    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        st = CopyOut(r, &g_HidDesc, sizeof(g_HidDesc));
        break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        st = CopyOut(r, g_ReportDesc, sizeof(g_ReportDesc));
        break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { sizeof(a), 0x0603, 0x9A09, 0x0002 };
        st = CopyOut(r, &a, sizeof(a));
        break;
    }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(r, c->readQ);
        if (NT_SUCCESS(st)) return;
        break;
    case IOCTL_HID_GET_FEATURE: {
        WDFMEMORY om;
        UCHAR *ob;
        size_t ol;
        st = WdfRequestRetrieveOutputMemory(r, &om);
        if (NT_SUCCESS(st)) {
            ob = (UCHAR *)WdfMemoryGetBuffer(om, &ol);
            if (ol >= 2 && ob[0] == RID_MAXCOUNT) {
                ob[1] = MAX_CONTACTS;
                WdfRequestSetInformation(r, 2);
                st = STATUS_SUCCESS;
            } else {
                st = STATUS_INVALID_PARAMETER;
            }
        }
        break;
    }
    case IOCTL_HID_GET_STRING: {
        static const WCHAR name[] = L"DBY-W09 Touch Screen (NT36523)";
        st = CopyOut(r, name, sizeof(name));
        break;
    }
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS;
        break;
    case IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST:
        st = STATUS_NOT_SUPPORTED;
        break;
    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }
    WdfRequestComplete(r, st);
}

NTSTATUS DbyPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev);
    ULONG i;
    UNREFERENCED_PARAMETER(raw);

    for (i = 0; i < WdfCmResourceListGetCount(xl); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(xl, i);
        if (r->Type != CmResourceTypeMemory) continue;
        if (r->u.Memory.Start.QuadPart == (LONGLONG)DBY_SPI14_PHYS && !c->se) {
            c->seLen = r->u.Memory.Length;
            c->se = (PUCHAR)MmMapIoSpaceEx(r->u.Memory.Start, c->seLen, PAGE_READWRITE | PAGE_NOCACHE);
        } else if (r->u.Memory.Start.QuadPart == (LONGLONG)DBY_TLMM_IRQ_PHYS && !c->tlmmIrq) {
            c->tlmmIrqLen = r->u.Memory.Length;
            c->tlmmIrq = (PUCHAR)MmMapIoSpaceEx(r->u.Memory.Start, c->tlmmIrqLen, PAGE_READWRITE | PAGE_NOCACHE);
        } else if (r->u.Memory.Start.QuadPart == (LONGLONG)DBY_TLMM_RST_PHYS && !c->tlmmRst) {
            c->tlmmRstLen = r->u.Memory.Length;
            c->tlmmRst = (PUCHAR)MmMapIoSpaceEx(r->u.Memory.Start, c->tlmmRstLen, PAGE_READWRITE | PAGE_NOCACHE);
        }
    }
    c->spiTx = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NVT_FW_TX_BLOCK + 64u, 'TXBD');
    c->spiRx = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NVT_FRAME_LEN_PEN + 64u, 'RXBD');
    if (!c->spiTx || !c->spiRx) return STATUS_INSUFFICIENT_RESOURCES;
    {
        LARGE_INTEGER freq;
        ULONG cmd, cfg, m, n, d, dfs;
        CHAR rm[160];
        (VOID)KeQueryPerformanceCounter(&freq);
        c->qpcFreq = freq.QuadPart;
        ReadS0Rcg(c, &cmd, &cfg, &m, &n, &d, &dfs);
        RtlStringCbPrintfA(rm, sizeof(rm), "v37 RCG0(0x11E010) boot: cmd=%08X cfg=%08X m=%08X n=%08X d=%08X dfs=%08X",
            cmd, cfg, m, n, d, dfs);
        DiagLog(rm);
    }

    /* Map SPMI Arbiter v5 read-only Observer for PM8150 Volume Up (GPIO6) & Volume Down (PON RESIN) */
    c->apidPon = -1;
    c->apidVolUp = -1;
    {
        PHYSICAL_ADDRESS paCore, paObs;
        UCHAR pon0 = 0xFF, g60 = 0xFF;
        CHAR km[128];
        paCore.QuadPart = (LONGLONG)DBY_SPMI_CORE_PA;
        paObs.QuadPart  = (LONGLONG)DBY_SPMI_OBS_PA;
        c->spmiCore = (PUCHAR)MmMapIoSpaceEx(paCore, DBY_SPMI_CORE_SZ, PAGE_READWRITE | PAGE_NOCACHE);
        c->spmiObs  = (PUCHAR)MmMapIoSpaceEx(paObs,  DBY_SPMI_OBS_SZ,  PAGE_READWRITE | PAGE_NOCACHE);
        if (c->spmiCore && c->spmiObs) {
            c->apidPon   = SpmiFindReadApid(c->spmiCore, DBY_PM8150_PPID_PON);
            c->apidVolUp = SpmiFindReadApid(c->spmiCore, DBY_PM8150_PPID_GPIO6);
            (VOID)SpmiObsRead(c->spmiObs, c->apidPon,   0x10u, &pon0);
            (VOID)SpmiObsRead(c->spmiObs, c->apidVolUp, 0x10u, &g60);
        }
        RtlStringCbPrintfA(km, sizeof(km), "v5 Keys SPMI: apidPon=%ld(0x%02X) apidVolUp=%ld(0x%02X)",
                           c->apidPon, pon0, c->apidVolUp, g60);
        DiagLog(km);
    }
    /* Map TLMM_SOUTH GPIO 60/61 for Backlight I2C11 and probe IC */
    {
        PHYSICAL_ADDRESS paBl;
        KeInitializeMutex(&c->blLock, 0);
        c->blLockInit = TRUE;
        paBl.QuadPart = (LONGLONG)DBY_BL_TLMM_PA;
        c->blTlmm = (PUCHAR)MmMapIoSpaceEx(paBl, DBY_BL_TLMM_SZ, PAGE_READWRITE | PAGE_NOCACHE);
        if (c->blTlmm) {
            BlProbeInit(c);
        }
        g_blCtx = c;
    }
    /* v1.0.0.32: Map all 3 TLMM_NORTH Hall sensors (GPIO 113 lid, GPIO 121 keyboard dock, GPIO 23 M-Pencil) */
    {
        PHYSICAL_ADDRESS paHall;
        ULONG cfgLid = 0, ioLid0 = 0, cfgKb = 0, ioKb0 = 0, cfgPen = 0, ioPen0 = 0;

        paHall.QuadPart = (LONGLONG)DBY_TLMM_HALL_PHYS;
        c->tlmmHall = (PUCHAR)MmMapIoSpaceEx(paHall, DBY_TLMM_HALL_SZ, PAGE_READWRITE | PAGE_NOCACHE);
        if (c->tlmmHall) {
            cfgLid = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x0));
            ioLid0 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x4));
            WRITE_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x0), 0x00000003u);
        }

        paHall.QuadPart = (LONGLONG)DBY_TLMM_HALL_KB_PHYS;
        c->tlmmHallKb = (PUCHAR)MmMapIoSpaceEx(paHall, DBY_TLMM_HALL_SZ, PAGE_READWRITE | PAGE_NOCACHE);
        if (c->tlmmHallKb) {
            cfgKb = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x0));
            ioKb0 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x4));
            WRITE_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x0), 0x00000003u);
        }

        paHall.QuadPart = (LONGLONG)DBY_TLMM_HALL_PEN_PHYS;
        c->tlmmHallPen = (PUCHAR)MmMapIoSpaceEx(paHall, DBY_TLMM_HALL_SZ, PAGE_READWRITE | PAGE_NOCACHE);
        if (c->tlmmHallPen) {
            cfgPen = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x0));
            ioPen0 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x4));
            WRITE_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x0), 0x00000003u);
        }

        /* Allow internal pull-up RC rise time (~2 ms) before sampling initial Hall states */
        SleepMs(2);

        if (c->tlmmHall) {
            ULONG io1 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHall + 0x4));
            CHAR hm[128];
            c->hallClosed = ((io1 & 1u) == 0u);
            c->hallCandClosed = c->hallClosed;
            c->hallCandStartAt = 0;
            RtlStringCbPrintfA(hm, sizeof(hm),
                "v33 HallLID GPIO113(0x0F971000): cfg0=0x%08X io0=0x%08X io1=0x%08X init=%s",
                cfgLid, ioLid0, io1, c->hallClosed ? "CLOSED" : "OPEN");
            DiagLog(hm);
        } else {
            DiagLog("v33 HallLID GPIO113 map FAILED");
        }

        if (c->tlmmHallKb) {
            ULONG io1 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallKb + 0x4));
            CHAR hm[128];
            c->hallKbAttached = ((io1 & 1u) == 0u);
            c->hallKbCand = c->hallKbAttached;
            c->hallKbCandAt = 0;
            c->hallSlateRetryAt = 0;
            c->hallSlateSynced = DbySetSlateMode(c->hallKbAttached ? 1u : 0u, TRUE);
            RtlStringCbPrintfA(hm, sizeof(hm),
                "v36 HallKB  GPIO121(0x0F979000): cfg0=0x%08X io0=0x%08X io1=0x%08X init=%s (PNP0C60=%s)",
                cfgKb, ioKb0, io1, c->hallKbAttached ? "ATTACHED" : "DETACHED", c->hallSlateSynced ? "SYNCED" : "DEFERRED");
            DiagLog(hm);
        }

        if (c->tlmmHallPen) {
            ULONG io1 = READ_REGISTER_ULONG((volatile ULONG *)(c->tlmmHallPen + 0x4));
            CHAR hm[128];
            c->hallPenDocked = ((io1 & 1u) == 0u);
            c->hallPenCand = c->hallPenDocked;
            c->hallPenCandAt = 0;
            RtlStringCbPrintfA(hm, sizeof(hm),
                "v33 HallPEN GPIO23 (0x0F917000): cfg0=0x%08X io0=0x%08X io1=0x%08X init=%s",
                cfgPen, ioPen0, io1, c->hallPenDocked ? "DOCKED" : "UNDOCKED");
            DiagLog(hm);
        }
    }
    /* v1.0.0.29: Subscribe to Windows Console Display State so auto screen-off/on syncs RT8555 & NT36523 */
    if (!c->dispPwrReg) {
        NTSTATUS pst = PoRegisterPowerSettingCallback(
            WdfDeviceWdmGetDeviceObject(dev),
            &DBY_GUID_CONSOLE_DISPLAY_STATE,
            DbyDispPowerCb,
            c,
            &c->dispPwrReg);
        CHAR pm[96];
        RtlStringCbPrintfA(pm, sizeof(pm), "v29 PoRegisterPowerSettingCallback(DispState) st=%08X", pst);
        DiagLog(pm);
    }
    return STATUS_SUCCESS;
}

NTSTATUS DbyRelease(WDFDEVICE dev, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev);
    UNREFERENCED_PARAMETER(xl);
    if (c->dispPwrReg) {
        PoUnregisterPowerSettingCallback(c->dispPwrReg);
        c->dispPwrReg = NULL;
    }
    if (g_blCtx == c) g_blCtx = NULL;
    DbyStopPollThread(c);
    if (c->poll) WdfTimerStop(c->poll, TRUE);
    if (c->blOff) (VOID)BlSetPower(c, TRUE);
    if (c->fwCache)  { ExFreePool(c->fwCache); c->fwCache = NULL; }
    if (c->spiTx)    { ExFreePool(c->spiTx);   c->spiTx = NULL; }
    if (c->spiRx)    { ExFreePool(c->spiRx);   c->spiRx = NULL; }
    if (c->blTlmm)      { MmUnmapIoSpace(c->blTlmm, DBY_BL_TLMM_SZ); c->blTlmm = NULL; }
    if (c->tlmmHall)    { MmUnmapIoSpace(c->tlmmHall, DBY_TLMM_HALL_SZ); c->tlmmHall = NULL; }
    if (c->tlmmHallKb)  { MmUnmapIoSpace(c->tlmmHallKb, DBY_TLMM_HALL_SZ); c->tlmmHallKb = NULL; }
    if (c->tlmmHallPen) { MmUnmapIoSpace(c->tlmmHallPen, DBY_TLMM_HALL_SZ); c->tlmmHallPen = NULL; }
    if (c->spmiCore)    { MmUnmapIoSpace(c->spmiCore, DBY_SPMI_CORE_SZ); c->spmiCore = NULL; }
    if (c->spmiObs)  { MmUnmapIoSpace(c->spmiObs,  DBY_SPMI_OBS_SZ);  c->spmiObs  = NULL; }
    if (c->se)       { MmUnmapIoSpace(c->se, c->seLen); c->se = NULL; }
    if (c->tlmmIrq)  { MmUnmapIoSpace(c->tlmmIrq, c->tlmmIrqLen); c->tlmmIrq = NULL; }
    if (c->tlmmRst)  { MmUnmapIoSpace(c->tlmmRst, c->tlmmRstLen); c->tlmmRst = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS DbyDispPowerCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
{
    PDEV_CTX c = (PDEV_CTX)Context;
    UNREFERENCED_PARAMETER(SettingGuid);
    if (!c || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
    if (*(PULONG)Value == 0u) {
        c->dispOff = TRUE;
        c->blOffCountdown = 0u;
        ReleaseAllContacts(c);
        if (!c->blOff) (VOID)BlSetPower(c, FALSE);
        DiagLog("v29 DispState=OFF -> BL OFF + NT36523 reset");
    } else {
        c->dispOff = FALSE;
        c->blOffCountdown = 0u;
        if (c->blOff) (VOID)BlSetPower(c, TRUE);
        if (c->pollThreadObj) KeSetEvent(&c->hrTickEv, IO_NO_INCREMENT, FALSE);
        DiagLog("v29 DispState=ON -> BL ON + wake touch");
    }
    return STATUS_SUCCESS;
}

NTSTATUS DbyD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PDEV_CTX c = GetCtx(dev);
    UNREFERENCED_PARAMETER(prev);
    c->inD3 = FALSE;
    c->dispOff = FALSE;
    c->blOffCountdown = 0u;
    if (c->blOff) (VOID)BlSetPower(c, TRUE);
    if (!c->se) return STATUS_SUCCESS;
    c->nvtInReset = FALSE;
    BringUp(c);
    DbyStartPollThread(c);
    if (c->pollThreadObj) KeSetEvent(&c->hrTickEv, IO_NO_INCREMENT, FALSE);
    DiagLog("v29 DbyD0Entry -> BL ON + BringUp");
    return STATUS_SUCCESS;
}

NTSTATUS DbyD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    PDEV_CTX c = GetCtx(dev);
    c->inD3 = TRUE;
    c->blOffCountdown = 0u;
    ReleaseAllContacts(c);
    if (!c->blOff) (VOID)BlSetPower(c, FALSE);
    if (!c->nvtInReset) {
        SetResetPin(c, FALSE);
        c->nvtInReset = TRUE;
        c->fwOk = FALSE;
        c->afeReady = FALSE;
    }
    if (target == WdfPowerDeviceD3Final) {
        DbyStopPollThread(c);
        if (c->poll) WdfTimerStop(c->poll, TRUE);
    }
    DiagLog("v29 DbyD0Exit -> BL OFF + NT36523 reset (100ms PwrKey watcher kept)");
    return STATUS_SUCCESS;
}

VOID DbyCtrlFileClose(WDFFILEOBJECT fileObj)
{
    PDEV_CTX c = g_blCtx;
    if (fileObj && fileObj == g_penOwnerFile) {
        g_penOwnerFile = NULL;
        if (c && c->penDesired) {
            c->penDesired = FALSE;
            c->penTipDown = FALSE;
            c->penPressure = 0u;
            c->penButtons = 0u;
            c->penPalmHoldTicks = 0u;
            c->fingerSubMask = 0u;
            c->penCmdPending = TRUE;
            DiagLog("v25 PEN_OWNER_CLOSED -> auto exit HPP3.0");
        }
    }
}

NTSTATUS DbyDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a, ta;
    WDF_TIMER_CONFIG tc;
    WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE dev;
    WDFQUEUE q;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);

    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = DbyPrepare;
    pnp.EvtDeviceReleaseHardware = DbyRelease;
    pnp.EvtDeviceD0Entry = DbyD0Entry;
    pnp.EvtDeviceD0Exit = DbyD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;

    KeInitializeEvent(&GetCtx(dev)->pollStopEv, NotificationEvent, FALSE);
    KeInitializeEvent(&GetCtx(dev)->hrTickEv, SynchronizationEvent, FALSE);

    WDF_TIMER_CONFIG_INIT(&tc, DbyPoll);
    tc.AutomaticSerialization = FALSE;
    tc.UseHighResolutionTimer = TRUE;
    tc.TolerableDelay = 0;
    WDF_OBJECT_ATTRIBUTES_INIT(&ta);
    ta.ParentObject = dev;
    ta.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &ta, &GetCtx(dev)->poll);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = DbyIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &GetCtx(dev)->readQ);
    if (!NT_SUCCESS(st)) return st;

    /* Create global control device \\.\DbyBacklight for user-mode brightness & power control */
    if (!g_blCtrlDev) {
        PWDFDEVICE_INIT cinit = WdfControlDeviceInitAllocate(drv, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_RW_RES_R);
        if (cinit) {
            DECLARE_CONST_UNICODE_STRING(devName, L"\\Device\\DbyBacklight");
            DECLARE_CONST_UNICODE_STRING(symName, L"\\DosDevices\\DbyBacklight");
            WDF_FILEOBJECT_CONFIG foc;
            WDF_FILEOBJECT_CONFIG_INIT(&foc, WDF_NO_EVENT_CALLBACK, DbyCtrlFileClose, WDF_NO_EVENT_CALLBACK);
            WdfDeviceInitSetFileObjectConfig(cinit, &foc, WDF_NO_OBJECT_ATTRIBUTES);
            if (NT_SUCCESS(WdfDeviceInitAssignName(cinit, &devName))) {
                WDFDEVICE cdev = NULL;
                if (NT_SUCCESS(WdfDeviceCreate(&cinit, WDF_NO_OBJECT_ATTRIBUTES, &cdev))) {
                    if (NT_SUCCESS(WdfDeviceCreateSymbolicLink(cdev, &symName))) {
                        WDF_IO_QUEUE_CONFIG cqc;
                        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&cqc, WdfIoQueueDispatchSequential);
                        cqc.EvtIoDeviceControl = BlCtrlIoctl;
                        if (NT_SUCCESS(WdfIoQueueCreate(cdev, &cqc, WDF_NO_OBJECT_ATTRIBUTES, NULL))) {
                            WdfControlFinishInitializing(cdev);
                            g_blCtrlDev = cdev;
                        }
                    }
                }
            }
            if (!g_blCtrlDev && cinit) WdfDeviceInitFree(cinit);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, DbyDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
