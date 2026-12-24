#pragma once

#define DBY_WLTX_DEV_NAME L"\\Device\\DbyWltx"
#define DBY_WLTX_SYM_NAME L"\\DosDevices\\DbyWltx"
#define DBY_WLTX_WIN32    L"\\\\.\\DbyWltx"

#define IOCTL_DBY_WLTX_GET_STATUS  0x00222080u
#define IOCTL_DBY_WLTX_SET_MODE    0x00222084u
#define IOCTL_DBY_WLTX_REPROBE     0x00222088u
#define IOCTL_DBY_WLTX_STEP        0x0022208Cu

/* Operating modes */
#define WLTX_MODE_OFF   0u
#define WLTX_MODE_AUTO  1u
#define WLTX_MODE_PEN   2u
#define WLTX_MODE_KB    3u

/* Active coil */
#define WLTX_COIL_NONE  0u
#define WLTX_COIL_PEN   1u
#define WLTX_COIL_KB    2u

/* Raw GPIO indices in gpioCfg/gpioIo arrays (verified from pinctrl-kona.c) */
#define WLTX_G_HALL_PEN  0u  /* GPIO 23  NORTH */
#define WLTX_G_BOOST_EN  1u  /* GPIO 50  SOUTH */
#define WLTX_G_IC_EN     2u  /* GPIO 92  NORTH */
#define WLTX_G_PEN_EN    3u  /* GPIO 117 NORTH */
#define WLTX_G_SDA       4u  /* GPIO 119 NORTH */
#define WLTX_G_SCL       5u  /* GPIO 120 NORTH */
#define WLTX_G_HALL_KB   6u  /* GPIO 121 NORTH */
#define WLTX_G_INT       7u  /* GPIO 129 SOUTH */
#define WLTX_G_KB_EN     8u  /* GPIO 155 WEST  */
#define WLTX_G_COUNT     9u

#pragma pack(push, 1)
typedef struct _DBY_WLTX_STATUS {
    ULONG  version;
    ULONG  mode;            /* WLTX_MODE_* */
    ULONG  coil;            /* WLTX_COIL_* */
    ULONG  chipPresent;     /* 1 if MT5727 responded */
    ULONG  enActiveLow;     /* 1 if GPIO 92 active-low, 0 if active-high */
    ULONG  powered;
    ULONG  txOn;
    ULONG  hallPenDocked;
    ULONG  hallKbDocked;
    ULONG  rxPresent;
    ULONG  handshakeDone;
    ULONG  penDone;
    ULONG  kbDone;
    ULONG  penNoRsp;
    ULONG  kbNoRsp;
    ULONG  prePowered;      /* 1 if 0x2B answered BEFORE touching GPIOs */
    USHORT hwId;
    USHORT chipId;
    USHORT fwMajor;
    USHORT fwMinor;
    USHORT vinMv;
    USHORT iinMa;
    USHORT vrectMv;
    USHORT fopKhz;
    UCHAR  opMode;
    UCHAR  icAddr;          /* 0x2B if MT5727, else 0 */
    UCHAR  altFound;        /* bit0=0x61(stwlc33), bit1=0x70(cps4029) */
    UCHAR  lastAskLen;
    ULONG  lastIrq;
    ULONG  ept;
    ULONG  i2cBusySkips;
    ULONG  i2cErrors;
    ULONG  askCount;
    ULONG  fskCount;
    ULONG  faultCount;
    ULONG  switches;
    UCHAR  lastAsk[6];
    UCHAR  reserved[2];
    ULONG  initGpioCfg[WLTX_G_COUNT];
    ULONG  initGpioIo[WLTX_G_COUNT];
    ULONG  curGpioCfg[WLTX_G_COUNT];
    ULONG  curGpioIo[WLTX_G_COUNT];
} DBY_WLTX_STATUS;
#pragma pack(pop)
