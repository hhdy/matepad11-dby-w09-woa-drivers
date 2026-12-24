/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Huawei MatePad 11 (DBY-W09 / SM8250) Wireless TX Charging Driver
 * Supports BOTH hardware variants from live_12gb.dts:
 *   - STMicro STWLC33 @ 0x61 (verified present on this DBY-W09!)
 *   - MediaTek MT5727 @ 0x2B (second-source fallback)
 *
 * Dual-coil magnetic wireless charging & wake-up for:
 *   - HUAWEI M-Pencil (2nd gen): coil GPIO 117 (NORTH) + HallPEN GPIO 23 (NORTH)
 *   - HUAWEI MatePad Keyboard:   coil GPIO 155 (WEST)  + HallKB  GPIO 121 (NORTH)
 *
 * ALL GPIO tiles verified directly against Huawei official pinctrl-kona.c:
 *   - TLMM_WEST  (0x0F100000): GPIO 155 (gpio_tx_kb_en, active-high)
 *   - TLMM_SOUTH (0x0F500000): GPIO 50  (gpio_tx_sppwr_en 5V boost, active-high)
 *                              GPIO 129 (gpio_int, active-low open-drain)
 *   - TLMM_NORTH (0x0F900000): GPIO 23  (HallPEN, active-low = docked)
 *                              GPIO 92  (gpio_en, active-low per gpio_en_valid_val=0)
 *                              GPIO 117 (gpio_tx_pen_en, active-high)
 *                              GPIO 119 (I2C3 SDA, shared w/ dby-audio TFA9874)
 *                              GPIO 120 (I2C3 SCL, shared w/ dby-audio TFA9874)
 *                              GPIO 121 (HallKB, active-low = docked)
 */

#include <ntddk.h>
#include <stdarg.h>
#include <stdio.h>
#include "dby-wltx-ioctl.h"

#define WLTX_VERSION             0x00010007u

/* SM8250 / Kona TLMM physical tile bases (from pinctrl-kona.c) */
#define TLMM_WEST_PA             0x0F100000ULL
#define TLMM_SOUTH_PA            0x0F500000ULL
#define TLMM_NORTH_PA            0x0F900000ULL
#define TLMM_TILE_SZ             0x00100000u

#define GPIO_CFG(pin)            ((pin) * 0x1000u)
#define GPIO_IO(pin)             ((pin) * 0x1000u + 4u)
#define CFG_OE_BIT               (1u << 9)
#define CFG_PULL_DOWN            1u
#define CFG_PULL_UP              3u
#define IO_IN_BIT                (1u << 0)
#define IO_OUT_BIT               (1u << 1)

/* GPIO pin numbers (verified in pinctrl-kona.c) */
#define PIN_HALL_PEN             23u   /* NORTH */
#define PIN_BOOST_EN             50u   /* SOUTH */
#define PIN_IC_EN                92u   /* NORTH */
#define PIN_PEN_EN               117u  /* NORTH */
#define PIN_I2C3_SDA             119u  /* NORTH */
#define PIN_I2C3_SCL             120u  /* NORTH */
#define PIN_HALL_KB              121u  /* NORTH */
#define PIN_INT                  129u  /* SOUTH */
#define PIN_KB_EN                155u  /* WEST  */

/* I2C slave addresses (7-bit) */
#define STWLC33_ADDR             0x61u
#define MT5727_ADDR              0x2Bu
#define CPS4029_ADDR             0x70u

#define IC_NONE                  0u
#define IC_STWLC33               1u
#define IC_MT5727                2u

/* ---------- STWLC33 registers (from official stwlc33_chip.h / stwlc33_tx.c) ---------- */
#define ST_CHIP_ID_ADDR          0x0000u
#define ST_CHIP_ID               0x0021u
#define ST_OTP_FW_VER_ADDR       0x0008u
#define ST_RAM_VER_ADDR          0x000Eu
#define ST_TX_INT_STATUS         0x0034u
#define ST_IRQ_EPT               (1u << 0)
#define ST_IRQ_START_DPING       (1u << 1)
#define ST_IRQ_GET_SS            (1u << 2)
#define ST_IRQ_GET_ID            (1u << 3)
#define ST_IRQ_GET_CFG           (1u << 4)
#define ST_IRQ_GET_PPP           (1u << 5)
#define ST_SYS_MODE              0x004Du
#define ST_MODE_TX_WPC           0x04u
#define ST_RX_TO_TX_HDR          0x0050u
#define ST_TX_INT_CLEAR          0x0056u
#define ST_TX_TO_RX_HDR          0x0058u
#define ST_TX_TO_RX_CMD          0x0059u
#define ST_TX_TO_RX_DATA         0x005Au
#define ST_TX_FOP                0x0062u
#define ST_TX_PING_FREQ          0x0068u
#define ST_TX_OCP                0x006Au
#define ST_TX_OVP                0x006Cu
#define ST_TX_IIN                0x006Eu
#define ST_TX_VIN                0x0070u
#define ST_TX_VRECT              0x0072u
#define ST_TX_EPT_TYPE           0x0074u
#define ST_EPT_CEP_TIMEOUT       (1u << 8)
#define ST_EPT_OCP               (1u << 10)
#define ST_EPT_OVP               (1u << 11)
#define ST_EPT_LVP               (1u << 12)
#define ST_EPT_FOD               (1u << 13)
#define ST_EPT_OTP               (1u << 14)
#define ST_EPT_LCP               (1u << 15)
#define ST_CMD3                  0x0076u
#define ST_CMD3_TX_EN            (1u << 0)
#define ST_CMD3_TX_CLRINT        (1u << 1)
#define ST_CMD3_TX_DIS           (1u << 2)
#define ST_CMD3_TX_SEND_FSK      (1u << 3)
#define ST_CMD3_TX_FOD_EN        (1u << 5)
#define ST_TX_PING_INTV          0x0079u
#define ST_TX_PING_FREQ_DYM      0x0084u
#define ST_TX_MAX_FREQ           0x0085u
#define ST_TX_MIN_FREQ           0x0086u
#define ST_TX_GPIO_B2            0x0087u
#define ST_TX_FOD_THD0           0x00B2u
#define ST_CHIP_RST              0x0188u
#define ST_TX_PING_EN            (1u << 0)
#define ST_TX_FOD_PL             0x01A7u

/* DBY-W09 live_12gb.dts values for stwlc33_aux@61 */
#define ST_DTS_FOD_TH_5V         1500u
#define ST_DTS_PING_FREQ         135u
#define ST_DTS_PING_FREQ_DYM     135u
#define ST_DTS_PING_INTV_MS      50u
#define ST_DTS_FOD_PL            25u
#define ST_DTS_OCP_MA            2000u
#define ST_DTS_OVP_MV            7500u
#define ST_DTS_MAX_FREQ          142u
#define ST_DTS_MIN_FREQ          130u

/* ---------- MT5727 registers (second-source fallback) ---------- */
#define MT_HW_CHIP_ID_VAL        0x5728u
#define MT_CHIP_ID_VAL           0x5727u
#define MT_REG_CHIP_INFO         0x0000u
#define MT_REG_OP_MODE           0x0005u
#define MT_OP_MODE_TX            (1u << 2)
#define MT_REG_HW_CHIP_ID        0x5A50u
#define MT_REG_TX_CMD            0x0008u
#define MT_CMD_RST_SYS           (1u << 4)
#define MT_CMD_SEND_MSG          (1u << 6)
#define MT_CMD_OVP               (1u << 7)
#define MT_CMD_OCP               (1u << 8)
#define MT_CMD_START_TX          (1u << 12)
#define MT_CMD_STOP_TX           (1u << 13)
#define MT_REG_TX_IRQ_EN         0x0010u
#define MT_REG_TX_IRQ            0x0014u
#define MT_REG_TX_IRQ_CLR        0x0018u
#define MT_REG_TX_IRQ_CLR_CT     0x0070u
#define MT_REG_RX_PKT            0x0020u
#define MT_REG_TX_MSG_HDR        0x0036u
#define MT_REG_TX_MSG_CMD        0x0037u
#define MT_REG_TX_MSG_DATA       0x0038u
#define MT_REG_TX_MAX_FOP        0x004Cu
#define MT_REG_TX_MIN_FOP        0x004Eu
#define MT_REG_TX_PING_FREQ      0x0050u
#define MT_REG_TX_PING_OCP       0x0052u
#define MT_REG_TX_OCP            0x0054u
#define MT_REG_TX_OVP            0x0058u
#define MT_REG_TX_PLOSS_CNT      0x006Cu
#define MT_REG_TX_OP_FREQ        0x006Eu
#define MT_REG_TX_VRECT          0x008Au
#define MT_REG_TX_IIN            0x008Eu
#define MT_REG_TX_VIN            0x0090u
#define MT_REG_TX_PLOSS_TH0      0x0094u
#define MT_REG_TX_PING_INTV      0x00A6u
#define MT_REG_TX_FSK_DEPTH      0x00A9u
#define MT_REG_TX_EPT_SRC        0x00B0u
#define MT_OSCF2P(f)             ((USHORT)(80000u / (f) - 2u))
#define MT_OSCP2F(p)             ((USHORT)((p) ? (80000u / (p) + 2u) : 0u))

/* Huawei proprietary Qi ASK/FSK messages (shared by STWLC33 & MT5727) */
#define QI_ASK_HDR_1BYTE         0x18u
#define QI_ASK_HDR_2BYTE         0x28u
#define QI_ASK_HDR_3BYTE         0x38u
#define QI_ASK_HDR_5BYTE         0x58u
#define QI_CMD_ACK               0xFFu
#define QI_CMD_ACK_HDR           0x1Eu
#define QI_CMD_GET_TX_VER        0x05u
#define QI_CMD_SET_TX_VIN        0x0Au
#define QI_CMD_RX_EVT            0x1Au
#define QI_CMD_GET_TX_ID         0x3Bu
#define QI_CMD_GET_TX_CAP        0x41u
#define QI_CMD_CHRG_STATE        0x43u
#define QI_CMD_BT_MAC1           0x52u
#define QI_CMD_BT_MAC2           0x53u
#define QI_CMD_BT_MODEL          0x54u
#define QI_CMD_RX_PMAX           0x55u
#define QI_HANDSHAKE_ID          0x8866u
#define QI_CHRG_STATE_DONE       (1u << 1)

/* Timings */
#define MS_TO_T(ms)              ((LONGLONG)(ms) * 10000LL)
#define PING_TIMEOUT_MS          30000LL
#define PING_RETRY_MS            8000LL
#define DUAL_SLICE_MS            90000LL
#define NORSP_COOLDOWN_MS        300000LL
#define DONE_REFRESH_MS          1800000LL
#define HALL_DEBOUNCE_MS         150LL
#define MONITOR_MS               2000LL

#define DIAG_PATH                L"\\??\\C:\\Windows\\Temp\\dby_wltx_diag.txt"

typedef struct _GPIO_DESC {
    UCHAR tile; /* 0=WEST, 1=SOUTH, 2=NORTH */
    USHORT pin;
} GPIO_DESC;

static const GPIO_DESC g_pins[WLTX_G_COUNT] = {
    { 2, PIN_HALL_PEN }, /* 23  NORTH */
    { 1, PIN_BOOST_EN }, /* 50  SOUTH */
    { 2, PIN_IC_EN    }, /* 92  NORTH */
    { 2, PIN_PEN_EN   }, /* 117 NORTH */
    { 2, PIN_I2C3_SDA }, /* 119 NORTH */
    { 2, PIN_I2C3_SCL }, /* 120 NORTH */
    { 2, PIN_HALL_KB  }, /* 121 NORTH */
    { 1, PIN_INT      }, /* 129 SOUTH */
    { 0, PIN_KB_EN    }, /* 155 WEST  */
};

/* Global driver state */
static PUCHAR g_tlmm[3]; /* 0=WEST, 1=SOUTH, 2=NORTH */
static KMUTEX g_logMutex;
static KEVENT g_stopEvent;
static KEVENT g_wakeEvent;
static PETHREAD g_threadObj;

static volatile LONG g_reqMode = WLTX_MODE_AUTO;
static volatile LONG g_reqReprobe = 0;

static ULONG g_icKind = IC_NONE;
static UCHAR g_i2cAddr = 0u;
static ULONG g_savedSdaCfg, g_savedSdaIo;
static ULONG g_savedSclCfg, g_savedSclIo;

static DBY_WLTX_STATUS g_st;
static BOOLEAN g_origCoilSaved;
static ULONG g_origBoostCfg, g_origBoostIo;
static ULONG g_origEnCfg, g_origEnIo;
static ULONG g_origPenCfg, g_origPenIo;
static ULONG g_origKbCfg, g_origKbIo;
static ULONG g_origIntCfg;

static LONGLONG g_txStartMs;
static LONGLONG g_lastMonitorMs;
static LONGLONG g_sliceStartMs;
static LONGLONG g_penNoRspUntilMs;
static LONGLONG g_kbNoRspUntilMs;
static LONGLONG g_penDoneAtMs;
static LONGLONG g_kbDoneAtMs;
static BOOLEAN g_retried;
static ULONG g_modeErrors;
static BOOLEAN g_vinLogged;
static BOOLEAN g_penDocked, g_kbDocked;
static BOOLEAN g_penCand, g_kbCand;
static LONGLONG g_penCandMs, g_kbCandMs;
static ULONG g_diagWrites;

static __inline LONGLONG NowMs(VOID)
{
    LARGE_INTEGER t;
    KeQueryTickCount(&t);
    return (t.QuadPart * (LONGLONG)KeQueryTimeIncrement()) / 10000LL;
}

static __inline VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER iv;
    iv.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &iv);
}

static __inline ULONG Rd32(UCHAR tile, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(g_tlmm[tile] + off));
}

static __inline VOID Wr32(UCHAR tile, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_tlmm[tile] + off), val);
}

static __inline ULONG PinRdCfg(UCHAR tile, USHORT pin) { return Rd32(tile, GPIO_CFG(pin)); }
static __inline ULONG PinRdIo(UCHAR tile, USHORT pin)  { return Rd32(tile, GPIO_IO(pin)); }
static __inline VOID  PinWrCfg(UCHAR tile, USHORT pin, ULONG v) { Wr32(tile, GPIO_CFG(pin), v); }
static __inline VOID  PinWrIo(UCHAR tile, USHORT pin, ULONG v)  { Wr32(tile, GPIO_IO(pin), v); }

static VOID PinSetOut(UCHAR tile, USHORT pin, BOOLEAN high, ULONG pull)
{
    PinWrIo(tile, pin, high ? IO_OUT_BIT : 0u);
    PinWrCfg(tile, pin, CFG_OE_BIT | (pull & 3u));
}

static VOID PinSetIn(UCHAR tile, USHORT pin, ULONG pull)
{
    PinWrCfg(tile, pin, (pull & 3u));
}

static VOID DiagLog(const char *fmt, ...)
{
    char line[320];
    va_list ap;
    int n;
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h = NULL;
    ULONG flags;

    if (KeGetCurrentIrql() > PASSIVE_LEVEL) return;
    if (g_diagWrites > 400u) return;

    va_start(ap, fmt);
    n = _vsnprintf_s(line, sizeof(line) - 3, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)strlen(line);
    line[n++] = '\r';
    line[n++] = '\n';
    line[n] = '\0';

    KeWaitForSingleObject(&g_logMutex, Executive, KernelMode, FALSE, NULL);
    RtlInitUnicodeString(&path, DIAG_PATH);
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    flags = (g_diagWrites == 0u) ? FILE_OVERWRITE_IF : FILE_OPEN_IF;
    if (NT_SUCCESS(ZwCreateFile(&h,
            (g_diagWrites == 0u) ? (GENERIC_WRITE | SYNCHRONIZE) : (FILE_APPEND_DATA | SYNCHRONIZE),
            &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, flags,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0))) {
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
        ZwClose(h);
        g_diagWrites++;
    }
    KeReleaseMutex(&g_logMutex, FALSE);
}

static VOID SnapshotGpios(ULONG cfgOut[WLTX_G_COUNT], ULONG ioOut[WLTX_G_COUNT])
{
    ULONG i;
    for (i = 0; i < WLTX_G_COUNT; i++) {
        cfgOut[i] = PinRdCfg(g_pins[i].tile, g_pins[i].pin);
        ioOut[i]  = PinRdIo(g_pins[i].tile, g_pins[i].pin);
    }
}

static VOID DumpGpios(const char *tag, const ULONG cfg[WLTX_G_COUNT], const ULONG io[WLTX_G_COUNT])
{
    DiagLog("%s: HP23=%03X/%X B50=%03X/%X E92=%03X/%X PEN117=%03X/%X SDA119=%03X/%X SCL120=%03X/%X HK121=%03X/%X INT129=%03X/%X KB155=%03X/%X",
        tag,
        cfg[0], io[0], cfg[1], io[1], cfg[2], io[2],
        cfg[3], io[3], cfg[4], io[4], cfg[5], io[5],
        cfg[6], io[6], cfg[7], io[7], cfg[8], io[8]);
}

/* ---------------- Open-Drain Bit-Bang I2C on GPIO 119/120 (coexists w/ dby-audio) ---------------- */

static __inline VOID I2cLine(USHORT pin, BOOLEAN release)
{
    PinWrIo(2, pin, 0u);
    PinWrCfg(2, pin, release ? 0u : CFG_OE_BIT);
}

static __inline BOOLEAN I2cLevel(USHORT pin)
{
    return (PinRdIo(2, pin) & IO_IN_BIT) != 0u;
}

static BOOLEAN I2cWaitIdle(ULONG maxUs)
{
    ULONG waited = 0, streak = 0;
    while (waited < maxUs) {
        if (I2cLevel(PIN_I2C3_SDA) && I2cLevel(PIN_I2C3_SCL)) {
            streak += 5u;
            if (streak >= 60u) return TRUE;
        } else {
            streak = 0u;
        }
        KeStallExecutionProcessor(5u);
        waited += 5u;
    }
    return FALSE;
}

static BOOLEAN I2cTake(VOID)
{
    if (!I2cWaitIdle(2000u)) {
        g_st.i2cBusySkips++;
        return FALSE;
    }
    g_savedSdaCfg = PinRdCfg(2, PIN_I2C3_SDA);
    g_savedSdaIo  = PinRdIo(2, PIN_I2C3_SDA);
    g_savedSclCfg = PinRdCfg(2, PIN_I2C3_SCL);
    g_savedSclIo  = PinRdIo(2, PIN_I2C3_SCL);

    I2cLine(PIN_I2C3_SDA, TRUE);
    I2cLine(PIN_I2C3_SCL, TRUE);
    KeStallExecutionProcessor(10u);
    if (!I2cLevel(PIN_I2C3_SDA) || !I2cLevel(PIN_I2C3_SCL)) {
        PinWrIo(2, PIN_I2C3_SDA, g_savedSdaIo & IO_OUT_BIT);
        PinWrCfg(2, PIN_I2C3_SDA, g_savedSdaCfg);
        PinWrIo(2, PIN_I2C3_SCL, g_savedSclIo & IO_OUT_BIT);
        PinWrCfg(2, PIN_I2C3_SCL, g_savedSclCfg);
        g_st.i2cBusySkips++;
        return FALSE;
    }
    return TRUE;
}

static VOID I2cGive(VOID)
{
    PinWrIo(2, PIN_I2C3_SDA, g_savedSdaIo & IO_OUT_BIT);
    PinWrCfg(2, PIN_I2C3_SDA, g_savedSdaCfg);
    PinWrIo(2, PIN_I2C3_SCL, g_savedSclIo & IO_OUT_BIT);
    PinWrCfg(2, PIN_I2C3_SCL, g_savedSclCfg);
}

static VOID I2cSclHigh(VOID)
{
    ULONG w;
    I2cLine(PIN_I2C3_SCL, TRUE);
    for (w = 0; w < 200u && !I2cLevel(PIN_I2C3_SCL); w++) KeStallExecutionProcessor(1u);
    KeStallExecutionProcessor(3u);
}

static VOID I2cStart(VOID)
{
    I2cLine(PIN_I2C3_SDA, TRUE);
    I2cSclHigh();
    I2cLine(PIN_I2C3_SDA, FALSE);
    KeStallExecutionProcessor(3u);
    I2cLine(PIN_I2C3_SCL, FALSE);
    KeStallExecutionProcessor(3u);
}

static VOID I2cStop(VOID)
{
    I2cLine(PIN_I2C3_SDA, FALSE);
    KeStallExecutionProcessor(3u);
    I2cSclHigh();
    I2cLine(PIN_I2C3_SDA, TRUE);
    KeStallExecutionProcessor(4u);
}

static BOOLEAN I2cWriteByte(UCHAR b)
{
    int bit;
    BOOLEAN ack;
    for (bit = 7; bit >= 0; bit--) {
        I2cLine(PIN_I2C3_SDA, ((b >> bit) & 1u) != 0u);
        KeStallExecutionProcessor(2u);
        I2cSclHigh();
        I2cLine(PIN_I2C3_SCL, FALSE);
        KeStallExecutionProcessor(2u);
    }
    I2cLine(PIN_I2C3_SDA, TRUE);
    KeStallExecutionProcessor(2u);
    I2cSclHigh();
    ack = !I2cLevel(PIN_I2C3_SDA);
    I2cLine(PIN_I2C3_SCL, FALSE);
    KeStallExecutionProcessor(2u);
    return ack;
}

static UCHAR I2cReadByte(BOOLEAN sendAck)
{
    UCHAR b = 0;
    int bit;
    I2cLine(PIN_I2C3_SDA, TRUE);
    for (bit = 7; bit >= 0; bit--) {
        KeStallExecutionProcessor(2u);
        I2cSclHigh();
        if (I2cLevel(PIN_I2C3_SDA)) b |= (UCHAR)(1u << bit);
        I2cLine(PIN_I2C3_SCL, FALSE);
        KeStallExecutionProcessor(2u);
    }
    I2cLine(PIN_I2C3_SDA, !sendAck);
    KeStallExecutionProcessor(2u);
    I2cSclHigh();
    I2cLine(PIN_I2C3_SCL, FALSE);
    I2cLine(PIN_I2C3_SDA, TRUE);
    KeStallExecutionProcessor(2u);
    return b;
}

static BOOLEAN I2cProbeAck(UCHAR addr)
{
    BOOLEAN ok;
    if (!I2cTake()) return FALSE;
    I2cStart();
    ok = I2cWriteByte((UCHAR)(addr << 1));
    I2cStop();
    I2cGive();
    return ok;
}

static BOOLEAN DevReadBlock(UCHAR addr, USHORT reg, UCHAR *buf, ULONG len)
{
    ULONG retry, i;
    for (retry = 0; retry < 3u; retry++) {
        BOOLEAN ok = FALSE;
        if (!I2cTake()) { SleepMs(5); continue; }
        I2cStart();
        if (I2cWriteByte((UCHAR)(addr << 1)) &&
            I2cWriteByte((UCHAR)(reg >> 8)) &&
            I2cWriteByte((UCHAR)(reg & 0xFFu))) {
            I2cStart();
            if (I2cWriteByte((UCHAR)((addr << 1) | 1u))) {
                for (i = 0; i < len; i++) buf[i] = I2cReadByte((i + 1u) < len);
                ok = TRUE;
            }
        }
        I2cStop();
        I2cGive();
        if (ok) return TRUE;
        SleepMs(8);
    }
    g_st.i2cErrors++;
    return FALSE;
}

static BOOLEAN DevWriteBlock(UCHAR addr, USHORT reg, const UCHAR *data, ULONG len)
{
    ULONG retry, i;
    for (retry = 0; retry < 3u; retry++) {
        BOOLEAN ok = FALSE;
        if (!I2cTake()) { SleepMs(5); continue; }
        I2cStart();
        if (I2cWriteByte((UCHAR)(addr << 1)) &&
            I2cWriteByte((UCHAR)(reg >> 8)) &&
            I2cWriteByte((UCHAR)(reg & 0xFFu))) {
            ok = TRUE;
            for (i = 0; i < len; i++) {
                if (!I2cWriteByte(data[i])) { ok = FALSE; break; }
            }
        }
        I2cStop();
        I2cGive();
        if (ok) return TRUE;
        SleepMs(8);
    }
    g_st.i2cErrors++;
    return FALSE;
}

static BOOLEAN RegReadByte(USHORT reg, UCHAR *v)  { return DevReadBlock(g_i2cAddr, reg, v, 1u); }
static BOOLEAN RegWriteByte(USHORT reg, UCHAR v)  { return DevWriteBlock(g_i2cAddr, reg, &v, 1u); }
static BOOLEAN RegReadWord(USHORT reg, USHORT *v)
{
    UCHAR b[2];
    if (!DevReadBlock(g_i2cAddr, reg, b, 2u)) return FALSE;
    *v = (USHORT)(b[0] | ((USHORT)b[1] << 8));
    return TRUE;
}
static BOOLEAN RegWriteWord(USHORT reg, USHORT v)
{
    UCHAR b[2] = { (UCHAR)(v & 0xFFu), (UCHAR)(v >> 8) };
    return DevWriteBlock(g_i2cAddr, reg, b, 2u);
}
static BOOLEAN RegWriteWordMask(USHORT reg, USHORT mask, USHORT shift, USHORT val)
{
    USHORT old = 0;
    if (!RegReadWord(reg, &old)) return FALSE;
    old = (USHORT)((old & ~mask) | (((val << shift) & mask)));
    return RegWriteWord(reg, old);
}
static BOOLEAN RegReadDword(USHORT reg, ULONG *v)
{
    UCHAR b[4];
    if (!DevReadBlock(g_i2cAddr, reg, b, 4u)) return FALSE;
    *v = (ULONG)b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | ((ULONG)b[3] << 24);
    return TRUE;
}
static BOOLEAN RegWriteDword(USHORT reg, ULONG v)
{
    UCHAR b[4] = { (UCHAR)(v & 0xFFu), (UCHAR)(v >> 8), (UCHAR)(v >> 16), (UCHAR)(v >> 24) };
    return DevWriteBlock(g_i2cAddr, reg, b, 4u);
}
static BOOLEAN RegWriteDwordMask(USHORT reg, ULONG mask, ULONG shift, ULONG val)
{
    ULONG old = 0;
    if (!RegReadDword(reg, &old)) return FALSE;
    old = (old & ~mask) | ((val << shift) & mask);
    return RegWriteDword(reg, old);
}

/* ---------------- Power & Dual-Coil GPIO Control ---------------- */

static VOID SaveOrigControlGpios(VOID)
{
    if (g_origCoilSaved) return;
    g_origBoostCfg = PinRdCfg(1, PIN_BOOST_EN);
    g_origBoostIo  = PinRdIo(1, PIN_BOOST_EN);
    g_origEnCfg    = PinRdCfg(2, PIN_IC_EN);
    g_origEnIo     = PinRdIo(2, PIN_IC_EN);
    g_origPenCfg   = PinRdCfg(2, PIN_PEN_EN);
    g_origPenIo    = PinRdIo(2, PIN_PEN_EN);
    g_origKbCfg    = PinRdCfg(0, PIN_KB_EN);
    g_origKbIo     = PinRdIo(0, PIN_KB_EN);
    g_origIntCfg   = PinRdCfg(1, PIN_INT);
    g_origCoilSaved = TRUE;
}

static VOID RestoreOrigControlGpios(VOID)
{
    if (!g_origCoilSaved) return;
    PinWrIo(2, PIN_PEN_EN, g_origPenIo & IO_OUT_BIT);
    PinWrCfg(2, PIN_PEN_EN, g_origPenCfg);
    PinWrIo(0, PIN_KB_EN, g_origKbIo & IO_OUT_BIT);
    PinWrCfg(0, PIN_KB_EN, g_origKbCfg);
    PinWrIo(2, PIN_IC_EN, g_origEnIo & IO_OUT_BIT);
    PinWrCfg(2, PIN_IC_EN, g_origEnCfg);
    PinWrIo(1, PIN_BOOST_EN, g_origBoostIo & IO_OUT_BIT);
    PinWrCfg(1, PIN_BOOST_EN, g_origBoostCfg);
    PinWrCfg(1, PIN_INT, g_origIntCfg);
}

static VOID TxPowerOn(VOID)
{
    if (g_st.powered) return;
    PinSetIn(1, PIN_INT, CFG_PULL_UP);
    PinSetOut(1, PIN_BOOST_EN, TRUE, CFG_PULL_UP);
    SleepMs(30);
    /* Active-LOW EN (GPIO 92 NORTH) per live_12gb.dts gpio_en_valid_val=0 */
    PinSetOut(2, PIN_IC_EN, FALSE, CFG_PULL_UP);
    SleepMs(50);
    g_st.powered = 1u;
}

static VOID TxPowerOff(VOID)
{
    if (!g_st.powered) return;
    PinSetOut(2, PIN_IC_EN, TRUE, CFG_PULL_UP); /* Disable active-low EN */
    SleepMs(10);
    PinSetOut(1, PIN_BOOST_EN, FALSE, CFG_PULL_DOWN);
    PinSetOut(2, PIN_PEN_EN, FALSE, CFG_PULL_DOWN);
    PinSetOut(0, PIN_KB_EN, FALSE, CFG_PULL_DOWN);
    g_st.powered = 0u;
    g_st.coil = WLTX_COIL_NONE;
}

static VOID TxSelectCoil(ULONG coil)
{
    if (coil == WLTX_COIL_PEN) {
        PinSetOut(0, PIN_KB_EN, FALSE, CFG_PULL_DOWN);
        PinSetOut(2, PIN_PEN_EN, TRUE, CFG_PULL_UP);
    } else if (coil == WLTX_COIL_KB) {
        PinSetOut(2, PIN_PEN_EN, FALSE, CFG_PULL_DOWN);
        PinSetOut(0, PIN_KB_EN, TRUE, CFG_PULL_UP);
    } else {
        PinSetOut(2, PIN_PEN_EN, FALSE, CFG_PULL_DOWN);
        PinSetOut(0, PIN_KB_EN, FALSE, CFG_PULL_DOWN);
    }
    SleepMs(2);
    g_st.coil = coil;
}

/* ---------------- Auto-Detect STWLC33 @ 0x61 or MT5727 @ 0x2B ---------------- */

static BOOLEAN ProbeChip(VOID)
{
    ULONG cfg[WLTX_G_COUNT], io[WLTX_G_COUNT];
    USHORT id = 0, fw0 = 0, fw1 = 0;

    g_icKind = IC_NONE;
    g_i2cAddr = 0u;
    g_st.chipPresent = 0u;
    g_st.icAddr = 0u;
    g_st.altFound = 0u;
    g_st.prePowered = 0u;

    SnapshotGpios(cfg, io);
    DumpGpios("probe-pre", cfg, io);

    /* Power on with verified DTS polarity (B50=1, E92=0) */
    TxPowerOn();

    /* 1) Primary on this DBY-W09: STWLC33 @ 0x61 */
    if (I2cProbeAck(STWLC33_ADDR)) {
        g_i2cAddr = STWLC33_ADDR;
        if (RegReadWord(ST_CHIP_ID_ADDR, &id) && id == ST_CHIP_ID) {
            (VOID)RegReadWord(ST_OTP_FW_VER_ADDR, &fw0);
            (VOID)RegReadWord(ST_RAM_VER_ADDR, &fw1);
            g_icKind = IC_STWLC33;
            g_st.chipPresent = 1u;
            g_st.icAddr = STWLC33_ADDR;
            g_st.hwId = id;
            g_st.chipId = id;
            g_st.fwMajor = fw0;
            g_st.fwMinor = fw1;
            g_st.enActiveLow = 1u;
            DiagLog("probe: FOUND STWLC33 @ 0x61! chip_id=0x%04X otp_ver=0x%04X ram_ver=0x%04X int=%u",
                id, fw0, fw1, PinRdIo(1, PIN_INT) & 1u);
            TxPowerOff();
            return TRUE;
        }
        DiagLog("probe: 0x61 ACKed but chip_id=0x%04X (expected 0x0021)", id);
        g_st.altFound |= 1u;
    }

    /* 2) Second-source fallback: MT5727 @ 0x2B */
    if (I2cProbeAck(MT5727_ADDR)) {
        g_i2cAddr = MT5727_ADDR;
        if (RegReadWord(MT_REG_HW_CHIP_ID, &id) && (id == MT_HW_CHIP_ID_VAL || id == MT_CHIP_ID_VAL)) {
            UCHAR info[14];
            if (DevReadBlock(MT5727_ADDR, MT_REG_CHIP_INFO, info, sizeof(info))) {
                g_icKind = IC_MT5727;
                g_st.chipPresent = 1u;
                g_st.icAddr = MT5727_ADDR;
                g_st.hwId = id;
                g_st.chipId = (USHORT)(info[0] | ((USHORT)info[1] << 8));
                g_st.fwMinor = (USHORT)(info[4] | ((USHORT)info[5] << 8));
                g_st.fwMajor = (USHORT)(info[6] | ((USHORT)info[7] << 8));
                g_st.enActiveLow = 1u;
                DiagLog("probe: FOUND MT5727 @ 0x2B! hw=0x%04X chip=0x%04X fw=%u.%u",
                    g_st.hwId, g_st.chipId, g_st.fwMajor, g_st.fwMinor);
                TxPowerOff();
                return TRUE;
            }
        }
    }

    if (I2cProbeAck(CPS4029_ADDR)) g_st.altFound |= 2u;
    DiagLog("probe: no supported TX IC (altFound=0x%X err=%u)", g_st.altFound, g_st.i2cErrors);
    TxPowerOff();
    RestoreOrigControlGpios();
    return FALSE;
}

/* ---------------- STWLC33 / MT5727 Unified Ops ---------------- */

static BOOLEAN IcChipInit(VOID)
{
    if (g_icKind == IC_STWLC33) {
        /* Exact sequence from Huawei stwlc33_tx_chip_init() + live_12gb.dts */
        if (!RegWriteWord(ST_TX_OCP, ST_DTS_OCP_MA)) return FALSE;
        if (!RegWriteWord(ST_TX_OVP, ST_DTS_OVP_MV)) return FALSE;
        if (!RegWriteWordMask(ST_CMD3, ST_CMD3_TX_FOD_EN, 5u, 1u)) return FALSE;
        if (!RegWriteWord(ST_TX_FOD_THD0, ST_DTS_FOD_TH_5V)) return FALSE;
        if (!RegWriteWord(ST_TX_PING_FREQ, (USHORT)(60000u / ST_DTS_PING_FREQ))) return FALSE;
        if (!RegWriteWord(ST_TX_PING_FREQ_DYM, ST_DTS_PING_FREQ_DYM)) return FALSE;
        if (!RegWriteByte(ST_TX_PING_INTV, (UCHAR)(ST_DTS_PING_INTV_MS / 10u))) return FALSE;
        if (!RegWriteByte(ST_TX_FOD_PL, ST_DTS_FOD_PL)) return FALSE;
        if (!RegWriteByte(ST_TX_MAX_FREQ, ST_DTS_MAX_FREQ)) return FALSE;
        if (!RegWriteByte(ST_TX_MIN_FREQ, ST_DTS_MIN_FREQ)) return FALSE;
        if (!RegWriteByte(ST_TX_GPIO_B2, 1u)) return FALSE; /* PU -> 5.8V */
        (VOID)RegWriteWordMask(ST_CHIP_RST, ST_TX_PING_EN, 0u, 1u);
        return TRUE;
    }
    if (g_icKind == IC_MT5727) {
        if (!RegWriteWord(MT_REG_TX_OVP, 20000u)) return FALSE;
        if (!RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_OVP, 7u, 1u)) return FALSE;
        if (!RegWriteWord(MT_REG_TX_OCP, 2000u)) return FALSE;
        if (!RegWriteWord(MT_REG_TX_PING_OCP, 900u)) return FALSE;
        if (!RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_OCP, 8u, 1u)) return FALSE;
        if (!RegWriteWord(MT_REG_TX_PLOSS_TH0, 2700u)) return FALSE;
        if (!RegWriteWord(MT_REG_TX_PLOSS_CNT, 3u)) return FALSE;
        if (!RegWriteWord(MT_REG_TX_PING_FREQ, MT_OSCF2P(130u))) return FALSE;
        if (!RegWriteWord(MT_REG_TX_MIN_FOP, MT_OSCF2P(120u))) return FALSE;
        if (!RegWriteWord(MT_REG_TX_MAX_FOP, MT_OSCF2P(145u))) return FALSE;
        if (!RegWriteWord(MT_REG_TX_PING_INTV, 120u)) return FALSE;
        return RegWriteDword(MT_REG_TX_IRQ_EN, 0x00CEEFFFU);
    }
    return FALSE;
}

static BOOLEAN IcChipReset(VOID)
{
    if (g_icKind == IC_STWLC33) {
        if (!RegWriteByte(ST_CHIP_RST, 0x02u)) return FALSE;
        SleepMs(150);
        return TRUE;
    }
    if (g_icKind == IC_MT5727) {
        if (!RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_RST_SYS, 4u, 1u)) return FALSE;
        SleepMs(150);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN IcSetTxEnable(BOOLEAN enable)
{
    if (g_icKind == IC_STWLC33) {
        if (enable) return RegWriteWordMask(ST_CMD3, ST_CMD3_TX_EN, 0u, 1u);
        return RegWriteWordMask(ST_CMD3, ST_CMD3_TX_DIS, 2u, 1u);
    }
    if (g_icKind == IC_MT5727) {
        if (enable) {
            if (!RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_START_TX, 12u, 1u)) return FALSE;
            return RegWriteWord(MT_REG_TX_FSK_DEPTH, 130u);
        }
        return RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_STOP_TX, 13u, 1u);
    }
    return FALSE;
}

static BOOLEAN IcClearIrq(ULONG intr)
{
    if (g_icKind == IC_STWLC33) {
        if (!RegWriteWord(ST_TX_INT_CLEAR, (USHORT)(intr & 0xFFFFu))) return FALSE;
        return RegWriteWordMask(ST_CMD3, ST_CMD3_TX_CLRINT, 1u, 1u);
    }
    if (g_icKind == IC_MT5727) {
        if (!RegWriteDword(MT_REG_TX_IRQ_CLR, intr)) return FALSE;
        return RegWriteByte(MT_REG_TX_IRQ_CLR_CT, 1u);
    }
    return FALSE;
}

static BOOLEAN IcSendFsk(UCHAR cmd, const UCHAR *data, ULONG len)
{
    UCHAR hdr;
    if (len > 4u) return FALSE;
    hdr = (cmd == QI_CMD_ACK) ? QI_CMD_ACK_HDR : (UCHAR)(0x0Fu | ((len + 1u) << 4));
    if (g_icKind == IC_STWLC33) {
        if (!RegWriteByte(ST_TX_TO_RX_HDR, hdr)) return FALSE;
        if (!RegWriteByte(ST_TX_TO_RX_CMD, cmd)) return FALSE;
        if (len > 0u && !DevWriteBlock(g_i2cAddr, ST_TX_TO_RX_DATA, data, len)) return FALSE;
        if (!RegWriteWordMask(ST_CMD3, ST_CMD3_TX_SEND_FSK, 3u, 1u)) return FALSE;
        g_st.fskCount++;
        return TRUE;
    }
    if (g_icKind == IC_MT5727) {
        if (!RegWriteByte(MT_REG_TX_MSG_HDR, hdr)) return FALSE;
        if (!RegWriteByte(MT_REG_TX_MSG_CMD, cmd)) return FALSE;
        if (len > 0u && !DevWriteBlock(g_i2cAddr, MT_REG_TX_MSG_DATA, data, len)) return FALSE;
        if (!RegWriteDwordMask(MT_REG_TX_CMD, MT_CMD_SEND_MSG, 6u, 1u)) return FALSE;
        g_st.fskCount++;
        return TRUE;
    }
    return FALSE;
}

static VOID TxStop(const char *reason)
{
    if (g_st.txOn) {
        (VOID)IcSetTxEnable(FALSE);
        g_st.txOn = 0u;
        g_st.rxPresent = 0u;
        g_st.handshakeDone = 0u;
        DiagLog("tx: STOP (%s)", reason);
    }
    TxPowerOff();
}

static BOOLEAN TxStart(ULONG coil)
{
    if (coil != WLTX_COIL_PEN && coil != WLTX_COIL_KB) return FALSE;
    if (g_st.txOn) TxStop("switch");

    TxSelectCoil(coil);
    TxPowerOn();
    if (!IcChipInit() || !IcSetTxEnable(TRUE)) {
        DiagLog("tx: START failed on %s coil", (coil == WLTX_COIL_PEN) ? "pen" : "kb");
        TxPowerOff();
        return FALSE;
    }

    g_st.txOn = 1u;
    g_st.rxPresent = 0u;
    g_st.handshakeDone = 0u;
    g_st.vinMv = 0u;
    g_st.iinMa = 0u;
    g_st.vrectMv = 0u;
    g_st.fopKhz = 0u;
    g_st.switches++;
    g_txStartMs = NowMs();
    g_sliceStartMs = g_txStartMs;
    g_lastMonitorMs = g_txStartMs - MONITOR_MS + 600LL;
    g_retried = FALSE;
    g_modeErrors = 0u;
    g_vinLogged = FALSE;

    DiagLog("tx: START %s coil (ic=0x%02X sw=%u)",
        (coil == WLTX_COIL_PEN) ? "pen" : "kb", g_i2cAddr, g_st.switches);
    return TRUE;
}

static VOID HandleAskPacket(VOID)
{
    UCHAR pkt[6];
    UCHAR fw[4];
    USHORT rxReg = (g_icKind == IC_STWLC33) ? ST_RX_TO_TX_HDR : MT_REG_RX_PKT;
    if (!DevReadBlock(g_i2cAddr, rxReg, pkt, sizeof(pkt))) return;

    g_st.rxPresent = 1u;
    g_st.askCount++;
    g_st.lastAskLen = 6u;
    RtlCopyMemory(g_st.lastAsk, pkt, sizeof(pkt));

    switch (pkt[0]) {
    case QI_ASK_HDR_1BYTE:
        if (pkt[1] == QI_CMD_GET_TX_VER) {
            fw[0] = (UCHAR)(g_st.fwMajor & 0xFFu);
            fw[1] = (UCHAR)(g_st.fwMajor >> 8);
            fw[2] = (UCHAR)(g_st.fwMinor & 0xFFu);
            fw[3] = (UCHAR)(g_st.fwMinor >> 8);
            (VOID)IcSendFsk(pkt[1], fw, 4u);
            DiagLog("ask: %s GET_TX_VER -> %02X %02X %02X %02X",
                (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb", fw[0], fw[1], fw[2], fw[3]);
        } else if (pkt[1] == QI_CMD_GET_TX_CAP) {
            UCHAR cap[3] = { 0x09u, 0x32u, 0x0Au }; /* OTG 5V/0.5A */
            (VOID)IcSendFsk(pkt[1], cap, 3u);
        }
        break;

    case QI_ASK_HDR_2BYTE:
        if (pkt[1] == QI_CMD_RX_EVT || pkt[1] == QI_CMD_RX_PMAX) {
            (VOID)IcSendFsk(QI_CMD_ACK, NULL, 0u);
        } else if (pkt[1] == QI_CMD_CHRG_STATE) {
            (VOID)IcSendFsk(QI_CMD_ACK, NULL, 0u);
            DiagLog("ask: %s CHRG_STATE=0x%02X", (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb", pkt[2]);
            if (pkt[2] & QI_CHRG_STATE_DONE) {
                ULONG c = g_st.coil;
                LONGLONG now = NowMs();
                if (c == WLTX_COIL_PEN) { g_st.penDone = 1u; g_penDoneAtMs = now; }
                if (c == WLTX_COIL_KB)  { g_st.kbDone  = 1u; g_kbDoneAtMs  = now; }
                TxStop("charge_done");
            }
        }
        break;

    case QI_ASK_HDR_3BYTE:
        if (pkt[1] == QI_CMD_GET_TX_ID) {
            USHORT txId = (USHORT)(((USHORT)pkt[2] << 8) | pkt[3]);
            if (txId == QI_HANDSHAKE_ID && IcSendFsk(pkt[1], &pkt[2], 2u)) {
                g_st.handshakeDone = 1u;
                DiagLog("ask: %s HANDSHAKE 0x8866 OK!", (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb");
            }
        } else if (pkt[1] == QI_CMD_SET_TX_VIN) {
            (VOID)IcSendFsk(QI_CMD_ACK, NULL, 0u);
        }
        break;

    case QI_ASK_HDR_5BYTE:
        if (pkt[1] == QI_CMD_BT_MAC1 || pkt[1] == QI_CMD_BT_MAC2 || pkt[1] == QI_CMD_BT_MODEL) {
            (VOID)IcSendFsk(QI_CMD_ACK, NULL, 0u);
            DiagLog("ask: %s BT cmd=0x%02X %02X %02X %02X %02X",
                (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb",
                pkt[1], pkt[2], pkt[3], pkt[4], pkt[5]);
        }
        break;

    default:
        DiagLog("ask: %s raw=%02X %02X %02X %02X %02X %02X",
            (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb",
            pkt[0], pkt[1], pkt[2], pkt[3], pkt[4], pkt[5]);
        break;
    }
}

static VOID ServiceIrq(VOID)
{
    if (g_icKind == IC_STWLC33) {
        USHORT intr = 0, ept = 0;
        if (!RegReadWord(ST_TX_INT_STATUS, &intr)) {
            (VOID)IcClearIrq(0xFFFFu);
            return;
        }
        if (!intr) return;
        g_st.lastIrq = intr;
        if (intr & (ST_IRQ_GET_SS | ST_IRQ_GET_ID | ST_IRQ_GET_CFG | ST_IRQ_GET_PPP)) {
            g_st.rxPresent = 1u;
            HandleAskPacket();
        }
        (VOID)IcClearIrq(intr);
        if (!g_st.txOn) return;
        if (intr & ST_IRQ_START_DPING) {
            /* keep quiet unless needed */
        }
        if (intr & ST_IRQ_EPT) {
            if (RegReadWord(ST_TX_EPT_TYPE, &ept)) {
                g_st.ept = ept;
                (VOID)RegWriteWord(ST_TX_EPT_TYPE, 0u);
                if (ept & ST_EPT_CEP_TIMEOUT) g_st.rxPresent = 0u;
                if (ept & (ST_EPT_OCP | ST_EPT_OVP | ST_EPT_LVP | ST_EPT_OTP | ST_EPT_LCP)) {
                    g_st.faultCount++;
                    DiagLog("ept: STWLC33 FAULT 0x%04X -> stop", ept);
                    TxStop("ept_fault");
                } else if (ept) {
                    DiagLog("ept: STWLC33 0x%04X (%s)", ept, (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb");
                }
            }
        }
    } else if (g_icKind == IC_MT5727) {
        ULONG intr = 0, ept = 0;
        if (!RegReadDword(MT_REG_TX_IRQ, &intr) || !intr) return;
        g_st.lastIrq = intr;
        (VOID)IcClearIrq(intr);
        if (intr & 0x0807u) HandleAskPacket();
        if (!g_st.txOn) return;
        if (intr & 0x0108u) g_st.rxPresent = 1u;
        if (intr & (1u << 15)) {
            if (RegReadDword(MT_REG_TX_EPT_SRC, &ept)) {
                g_st.ept = ept;
                (VOID)RegWriteDword(MT_REG_TX_EPT_SRC, 0u);
                if (ept & (1u << 8)) g_st.rxPresent = 0u;
                if (ept & 0x0002D000u) { g_st.faultCount++; TxStop("ept_fault"); }
            }
        }
        if (intr & 0x00000410u) { g_st.faultCount++; TxStop("ocp_ovp"); }
    }
}

static VOID PollHalls(LONGLONG nowMs)
{
    BOOLEAN penRaw = (PinRdIo(2, PIN_HALL_PEN) & IO_IN_BIT) == 0u;
    BOOLEAN kbRaw  = (PinRdIo(2, PIN_HALL_KB)  & IO_IN_BIT) == 0u;

    if (penRaw == g_penDocked) { g_penCandMs = 0; }
    else if (g_penCandMs == 0 || g_penCand != penRaw) { g_penCand = penRaw; g_penCandMs = nowMs; }
    else if ((nowMs - g_penCandMs) >= HALL_DEBOUNCE_MS) {
        g_penDocked = penRaw; g_penCandMs = 0;
        g_st.hallPenDocked = penRaw ? 1u : 0u;
        g_st.penDone = 0u; g_st.penNoRsp = 0u; g_penNoRspUntilMs = 0;
        DiagLog("hall: PEN %s", penRaw ? "DOCKED" : "UNDOCKED");
    }

    if (kbRaw == g_kbDocked) { g_kbCandMs = 0; }
    else if (g_kbCandMs == 0 || g_kbCand != kbRaw) { g_kbCand = kbRaw; g_kbCandMs = nowMs; }
    else if ((nowMs - g_kbCandMs) >= HALL_DEBOUNCE_MS) {
        g_kbDocked = kbRaw; g_kbCandMs = 0;
        g_st.hallKbDocked = kbRaw ? 1u : 0u;
        g_st.kbDone = 0u; g_st.kbNoRsp = 0u; g_kbNoRspUntilMs = 0;
        DiagLog("hall: KB %s", kbRaw ? "DOCKED" : "UNDOCKED");
    }
}

static ULONG ChooseAutoCoil(LONGLONG nowMs)
{
    BOOLEAN penNeed, kbNeed;
    if (g_st.penDone && (nowMs - g_penDoneAtMs) >= DONE_REFRESH_MS) g_st.penDone = 0u;
    if (g_st.kbDone  && (nowMs - g_kbDoneAtMs)  >= DONE_REFRESH_MS) g_st.kbDone  = 0u;
    if (g_st.penNoRsp && nowMs >= g_penNoRspUntilMs) g_st.penNoRsp = 0u;
    if (g_st.kbNoRsp  && nowMs >= g_kbNoRspUntilMs)  g_st.kbNoRsp  = 0u;

    penNeed = g_penDocked && !g_st.penDone && !g_st.penNoRsp;
    kbNeed  = g_kbDocked  && !g_st.kbDone  && !g_st.kbNoRsp;
    if (penNeed && !kbNeed) return WLTX_COIL_PEN;
    if (kbNeed  && !penNeed) return WLTX_COIL_KB;
    if (!penNeed && !kbNeed) return WLTX_COIL_NONE;
    if (!g_st.txOn) return WLTX_COIL_PEN;
    if ((nowMs - g_sliceStartMs) >= DUAL_SLICE_MS) {
        return (g_st.coil == WLTX_COIL_PEN) ? WLTX_COIL_KB : WLTX_COIL_PEN;
    }
    return g_st.coil;
}

static VOID ServiceTx(LONGLONG nowMs)
{
    USHORT fop = 0, modeW = 0;
    UCHAR modeB = 0;
    LONGLONG timeout;

    if (!g_st.txOn) return;

    if ((PinRdIo(1, PIN_INT) & IO_IN_BIT) == 0u) {
        ServiceIrq();
        if (g_st.txOn && (PinRdIo(1, PIN_INT) & IO_IN_BIT) == 0u) {
            (VOID)IcClearIrq(0xFFFFFFFFu);
        }
    }
    if (!g_st.txOn) return;
    if ((nowMs - g_lastMonitorMs) < MONITOR_MS) return;
    g_lastMonitorMs = nowMs;

    ServiceIrq();
    if (!g_st.txOn) return;

    if (g_icKind == IC_STWLC33) {
        if (RegReadByte(ST_SYS_MODE, &modeB)) {
            g_st.opMode = modeB;
            if (!(modeB & ST_MODE_TX_WPC)) {
                if (++g_modeErrors >= 3u) {
                    DiagLog("mon: STWLC33 left TX mode (0x%02X), reinit", modeB);
                    if (IcChipInit()) (VOID)IcSetTxEnable(TRUE);
                    g_modeErrors = 0u;
                }
            } else g_modeErrors = 0u;
        }
        (VOID)RegReadWord(ST_TX_IIN, &g_st.iinMa);
        (VOID)RegReadWord(ST_TX_VIN, &g_st.vinMv);
        (VOID)RegReadWord(ST_TX_VRECT, &g_st.vrectMv);
        if (RegReadWord(ST_TX_FOP, &fop) && fop) g_st.fopKhz = (USHORT)(60000u / fop);
    } else if (g_icKind == IC_MT5727) {
        if (RegReadWord(MT_REG_OP_MODE, &modeW)) {
            g_st.opMode = (UCHAR)(modeW & 0xFFu);
            if (!(modeW & MT_OP_MODE_TX)) {
                if (++g_modeErrors >= 3u) {
                    if (IcChipInit()) (VOID)IcSetTxEnable(TRUE);
                    g_modeErrors = 0u;
                }
            } else g_modeErrors = 0u;
        }
        (VOID)RegReadWord(MT_REG_TX_IIN, &g_st.iinMa);
        (VOID)RegReadWord(MT_REG_TX_VIN, &g_st.vinMv);
        (VOID)RegReadWord(MT_REG_TX_VRECT, &g_st.vrectMv);
        if (RegReadWord(MT_REG_TX_OP_FREQ, &fop)) g_st.fopKhz = MT_OSCP2F(fop);
    }

    if (!g_vinLogged && g_st.vinMv > 0u) {
        DiagLog("mon: %s VIN=%umV IIN=%umA VRECT=%umV FOP=%ukHz mode=0x%02X rx=%u hs=%u",
            (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb",
            g_st.vinMv, g_st.iinMa, g_st.vrectMv, g_st.fopKhz,
            g_st.opMode, g_st.rxPresent, g_st.handshakeDone);
        g_vinLogged = TRUE;
    }

    timeout = g_retried ? PING_RETRY_MS : PING_TIMEOUT_MS;
    if (!g_st.rxPresent && (nowMs - g_txStartMs) >= timeout) {
        if (!g_retried) {
            DiagLog("mon: no rx on %s coil, reset & retry",
                (g_st.coil == WLTX_COIL_PEN) ? "pen" : "kb");
            if (IcChipReset() && IcChipInit()) (VOID)IcSetTxEnable(TRUE);
            g_retried = TRUE;
            g_txStartMs = nowMs;
        } else {
            ULONG c = g_st.coil;
            DiagLog("mon: no rx after retry on %s coil -> stop",
                (c == WLTX_COIL_PEN) ? "pen" : "kb");
            if (g_st.mode == WLTX_MODE_AUTO) {
                if (c == WLTX_COIL_PEN) { g_st.penNoRsp = 1u; g_penNoRspUntilMs = nowMs + NORSP_COOLDOWN_MS; }
                if (c == WLTX_COIL_KB)  { g_st.kbNoRsp  = 1u; g_kbNoRspUntilMs  = nowMs + NORSP_COOLDOWN_MS; }
            }
            TxStop("no_rx_timeout");
        }
    }
}

static VOID WorkerThread(PVOID ctx)
{
    PVOID waits[2] = { &g_stopEvent, &g_wakeEvent };
    LONGLONG nowMs;
    ULONG mode, wantCoil;
    LARGE_INTEGER to;
    NTSTATUS ws;
    UNREFERENCED_PARAMETER(ctx);

    SnapshotGpios(g_st.initGpioCfg, g_st.initGpioIo);
    SaveOrigControlGpios();
    g_penDocked = (g_st.initGpioIo[WLTX_G_HALL_PEN] & IO_IN_BIT) == 0u;
    g_kbDocked  = (g_st.initGpioIo[WLTX_G_HALL_KB]  & IO_IN_BIT) == 0u;
    g_st.hallPenDocked = g_penDocked ? 1u : 0u;
    g_st.hallKbDocked  = g_kbDocked  ? 1u : 0u;
    DiagLog("init v1.0.0.7 (STWLC33+MT5727): HallPEN=%u HallKB=%u", g_st.hallPenDocked, g_st.hallKbDocked);

    (VOID)ProbeChip();
    SnapshotGpios(g_st.curGpioCfg, g_st.curGpioIo);

    for (;;) {
        if (KeReadStateEvent(&g_stopEvent)) break;
        if (InterlockedExchange(&g_reqReprobe, 0)) {
            TxStop("reprobe");
            (VOID)ProbeChip();
        }
        nowMs = NowMs();
        PollHalls(nowMs);
        mode = (ULONG)InterlockedCompareExchange(&g_reqMode, 0, 0);
        g_st.mode = mode;

        if (g_st.chipPresent) {
            if (mode == WLTX_MODE_OFF) wantCoil = WLTX_COIL_NONE;
            else if (mode == WLTX_MODE_PEN) wantCoil = WLTX_COIL_PEN;
            else if (mode == WLTX_MODE_KB)  wantCoil = WLTX_COIL_KB;
            else wantCoil = ChooseAutoCoil(nowMs);

            if (wantCoil == WLTX_COIL_NONE) {
                if (g_st.txOn) TxStop("policy_off");
            } else if (!g_st.txOn || g_st.coil != wantCoil) {
                (VOID)TxStart(wantCoil);
            } else {
                ServiceTx(nowMs);
            }
        }
        SnapshotGpios(g_st.curGpioCfg, g_st.curGpioIo);

        to.QuadPart = -MS_TO_T(g_st.txOn ? 150LL : 500LL);
        ws = KeWaitForMultipleObjects(2u, waits, WaitAny, Executive, KernelMode, FALSE, &to, NULL);
        if (ws == STATUS_WAIT_0) break;
        if (ws == STATUS_WAIT_1) KeClearEvent(&g_wakeEvent);
    }

    if (g_st.chipPresent) TxStop("unload");
    RestoreOrigControlGpios();
    DiagLog("unload complete");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------- WDM Dispatch ---------------- */

static NTSTATUS WltxCreateClose(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS WltxDeviceControl(PDEVICE_OBJECT dev, PIRP irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;
    UNREFERENCED_PARAMETER(dev);

    switch (code) {
    case IOCTL_DBY_WLTX_GET_STATUS:
        if (outLen >= sizeof(DBY_WLTX_STATUS) && buf) {
            DBY_WLTX_STATUS snap;
            RtlCopyMemory(&snap, &g_st, sizeof(snap));
            snap.version = WLTX_VERSION;
            RtlCopyMemory(buf, &snap, sizeof(snap));
            info = sizeof(snap);
            st = STATUS_SUCCESS;
        } else st = STATUS_BUFFER_TOO_SMALL;
        break;

    case IOCTL_DBY_WLTX_SET_MODE:
        if (inLen >= sizeof(ULONG) && buf) {
            ULONG m = *(const ULONG *)buf;
            if (m <= WLTX_MODE_KB) {
                InterlockedExchange(&g_reqMode, (LONG)m);
                g_st.penDone = 0u; g_st.kbDone = 0u;
                g_st.penNoRsp = 0u; g_st.kbNoRsp = 0u;
                g_penNoRspUntilMs = 0; g_kbNoRspUntilMs = 0;
                KeSetEvent(&g_wakeEvent, IO_NO_INCREMENT, FALSE);
                DiagLog("ioctl: SET_MODE=%u", m);
                st = STATUS_SUCCESS;
            } else st = STATUS_INVALID_PARAMETER;
        } else st = STATUS_BUFFER_TOO_SMALL;
        break;

    case IOCTL_DBY_WLTX_REPROBE:
        InterlockedExchange(&g_reqReprobe, 1);
        KeSetEvent(&g_wakeEvent, IO_NO_INCREMENT, FALSE);
        st = STATUS_SUCCESS;
        break;

    default:
        break;
    }

    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static VOID WltxUnload(PDRIVER_OBJECT drv)
{
    UNICODE_STRING sym = RTL_CONSTANT_STRING(DBY_WLTX_SYM_NAME);
    ULONG i;
    KeSetEvent(&g_stopEvent, IO_NO_INCREMENT, FALSE);
    if (g_threadObj) {
        KeWaitForSingleObject(g_threadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_threadObj);
        g_threadObj = NULL;
    }
    IoDeleteSymbolicLink(&sym);
    if (drv->DeviceObject) IoDeleteDevice(drv->DeviceObject);
    for (i = 0; i < 3u; i++) {
        if (g_tlmm[i]) { MmUnmapIoSpace(g_tlmm[i], TLMM_TILE_SZ); g_tlmm[i] = NULL; }
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING regPath)
{
    UNICODE_STRING devName = RTL_CONSTANT_STRING(DBY_WLTX_DEV_NAME);
    UNICODE_STRING symName = RTL_CONSTANT_STRING(DBY_WLTX_SYM_NAME);
    PDEVICE_OBJECT devObj = NULL;
    PHYSICAL_ADDRESS pa;
    HANDLE th = NULL;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(regPath);

    RtlZeroMemory(&g_st, sizeof(g_st));
    g_st.version = WLTX_VERSION;
    g_st.mode = WLTX_MODE_AUTO;
    g_st.enActiveLow = 1u;

    KeInitializeMutex(&g_logMutex, 0);
    KeInitializeEvent(&g_stopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_wakeEvent, NotificationEvent, FALSE);

    pa.QuadPart = (LONGLONG)TLMM_WEST_PA;
    g_tlmm[0] = (PUCHAR)MmMapIoSpaceEx(pa, TLMM_TILE_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)TLMM_SOUTH_PA;
    g_tlmm[1] = (PUCHAR)MmMapIoSpaceEx(pa, TLMM_TILE_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)TLMM_NORTH_PA;
    g_tlmm[2] = (PUCHAR)MmMapIoSpaceEx(pa, TLMM_TILE_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_tlmm[0] || !g_tlmm[1] || !g_tlmm[2]) { WltxUnload(drv); return STATUS_INSUFFICIENT_RESOURCES; }

    st = IoCreateDevice(drv, 0, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &devObj);
    if (!NT_SUCCESS(st)) { WltxUnload(drv); return st; }
    st = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(st)) { WltxUnload(drv); return st; }

    drv->MajorFunction[IRP_MJ_CREATE] = WltxCreateClose;
    drv->MajorFunction[IRP_MJ_CLOSE]  = WltxCreateClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = WltxDeviceControl;
    drv->DriverUnload = WltxUnload;

    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThread, NULL);
    if (!NT_SUCCESS(st)) { WltxUnload(drv); return st; }
    ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_threadObj, NULL);
    ZwClose(th);
    return STATUS_SUCCESS;
}
