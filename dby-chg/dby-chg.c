/*
 * dby-chg.c - Huawei MatePad 11 (DBY-W09, SM8250) PM8150B SMB5 + USB-PD Sink Fast-Charge Driver.
 *
 * Verified against Huawei Kona official kernel (Code_Opensource/kernel):
 *   - drivers/power/supply/qcom/smb5-reg.h
 *   - drivers/power/supply/qcom/smb5-lib.c
 *   - drivers/usb/pd/qpnp-pdphy.c
 *   - DBY-W09 live_12gb.dts & mainline fit_fdt.bin
 *
 * v1.0.0.6:
 *   - Support 22.5W USB-PD (9V / 2.5A, FCC up to 4500 mA) with tighter thermal derating
 *     (38C/41C/44C/50C) and log received Source PDO list in dby_chg_diag.txt.
 * v1.0.0.5:
 *   - Fix TYPE_C_MISC_STATUS (0x150B) Source-mode bit check: bit1 (0x02) is CC_ORIENTATION
 *     (0=CC1, 1=CC2), NOT SOURCE_MODE! Source mode is bit6 (0x40, SNK_SRC_MODE_BIT).
 *     Checking bit1 caused dby-chg to completely ignore chargers inserted in CC2 orientation
 *     (blocking both USB-PD negotiation and EnsureChargingEnabled).
 * v1.0.0.4:
 *   - Pet/clear PM8150B SMB5 Bark/Bite watchdog (0x1643/0x1651/0x1653) and explicitly
 *     enable charging (0x1043=0, 0x1042=0->1) when plugged in at safe temp and stuck in
 *     DISABLE_CHARGE (ChgrSts1=0x47), plus log full CHGR/MISC fault status on disable.
 * v1.0.0.3:
 *   - Fix PM8150B PDPHY QPNPINT latching (0x1711=0x7F, 0x1712=0x7F, 0x1713=0x00, 0x1715=0x7F)
 *     and qpnp-pdphy.c init order + Get_Source_Cap/Hard_Reset kick (verified 9V/2A 18W PD!).
 */
#include <ntddk.h>
#include <ntstrsafe.h>

#define DEV_NAME    L"\\Device\\DbyChg"
#define SYM_NAME    L"\\DosDevices\\DbyChg"

#define IOCTL_DBY_CHG_STATUS  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBY_CHG_RENEG   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* SPMI PMIC Arbiter v5 (SM8250) */
#define SPMI_CORE_PA     0x0C440000ULL
#define SPMI_CORE_SZ     0x00001200u
#define SPMI_CFG_PA      0x0C40A000ULL
#define SPMI_CFG_SZ      0x00001000u
#define SPMI_CHNLS_PA    0x0C600000ULL
#define SPMI_CHNLS_SZ    0x02000000u
#define SPMI_OBS_PA      0x0E600000ULL
#define SPMI_OBS_SZ      0x00020000u
#define SPMI_MAX_APIDS   512u

#define PM8150B_SID      2u

/* PM8150B CHGR (0x1000) */
#define REG_CHGR_STS1         0x1006u
#define REG_CHGR_STS2         0x1007u
#define REG_CHGR_STS5         0x100Bu
#define REG_CHGR_STS7         0x100Du
#define REG_CHGR_EN_CMD       0x1042u  /* bit0 = CHARGING_ENABLE_CMD_BIT */
#define REG_CHGR_PAUSE_CMD    0x1043u  /* bit0 = CHARGING_PAUSE_CMD_BIT */
#define REG_CHGR_CFG2         0x1051u
#define REG_CHGR_FCC_CFG      0x1061u  /* 50 mA / LSB */
#define REG_CHGR_FV_CFG       0x1070u  /* read-only for diag, never modify */

/* PM8150B DCDC (0x1100) */
#define REG_DCDC_ICL_STS      0x1107u
#define REG_DCDC_AICL_ICL_STS 0x1108u
#define REG_DCDC_CMD_OTG      0x1140u

/* PM8150B USBIN (0x1300) */
#define REG_APSD_STS          0x1307u
#define REG_APSD_RESULT       0x1308u
#define REG_USBIN_RT_STS      0x1310u  /* bit4 = USBIN_PLUGIN, bit0 = USBIN_COLLAPSE */
#define REG_USBIN_CMD_IL      0x1340u  /* bit0 = USBIN_SUSPEND */
#define REG_CMD_ICL_OVERRIDE  0x1342u  /* bit0 = ICL_OVERRIDE_BIT */
#define REG_USBIN_ADAPTER_CFG 0x1360u  /* 0x00=5V, 0x03=5V_OR_9V, 0x08=5V_TO_9V */
#define REG_USBIN_OPT1_CFG    0x1362u  /* bit6=HVDCP_AUTH, bit5=HVDCP_AUTO, bit2=HVDCP_EN */
#define REG_USBIN_LOAD_CFG    0x1365u  /* bit4=ICL_OVERRIDE_AFTER_APSD_BIT */
#define REG_USBIN_ICL_OPT     0x1366u  /* bit0=USBIN_MODE_CHG (HC), bit1=USB51_MODE */
#define REG_USBIN_ICL_CFG     0x1370u  /* 50 mA / LSB */

/* PM8150B TYPEC (0x1500) */
#define REG_TYPEC_SNK_STS     0x1506u  /* bit1=500mA, bit2=1500mA, bit3=3000mA */
#define REG_TYPEC_SM_STS      0x150Au
#define REG_TYPEC_MISC_STS    0x150Bu  /* bit0=CC_ATTACHED, bit1=CC_ORIENTATION, bit3=TCCDEBOUNCE_DONE, bit4=VBUS_ERR, bit6=SNK_SRC_MODE(1=SRC) */

/* PM8150B MISC (0x1600) */
#define REG_MISC_TEMP_STS     0x1606u
#define REG_MISC_WDOG_PET     0x1643u  /* bit0 = BARK_BITE_WDOG_PET_BIT */
#define REG_MISC_WD_CFG       0x1651u  /* bit1 = WDOG_TIMER_EN_ON_PLUGIN_BIT */
#define REG_MISC_SNARL_WD_CFG 0x1653u  /* bit7 = BITE_WDOG_DISABLE_CHARGING_CFG_BIT */

/* PM8150B PDPHY (0x1700) - Huawei Kona qpnp-pdphy.c + spmi-pmic-arb.c verified */
#define REG_PD_INT_RT_STS     0x1710u
#define REG_PD_INT_SET_TYPE   0x1711u  /* 1 = edge */
#define REG_PD_INT_POL_HIGH   0x1712u  /* 1 = rising */
#define REG_PD_INT_POL_LOW    0x1713u  /* 0 = not falling */
#define REG_PD_INT_LAT_CLR    0x1714u
#define REG_PD_INT_EN_SET     0x1715u  /* MUST be set for INT_LAT_STS (0x1718) to latch */
#define REG_PD_INT_EN_CLR     0x1716u
#define REG_PD_INT_LAT_STS    0x1718u  /* bit0=sig-tx, bit1=sig-rx, bit2=msg-tx, bit3=msg-rx, bit4=tx-fail, bit5=tx-disc, bit6=rx-disc */
#define REG_PD_MSG_CFG        0x1740u  /* bit3=DATA_ROLE, bit2=PWR_ROLE, [1:0]=SPEC_REV (1=PD2.0) */
#define REG_PD_TX_SIZE        0x1742u  /* total_len - 1 */
#define REG_PD_TX_CTRL        0x1744u  /* [6:5]=retry(3), [4:2]=frame(0=SOP), bit0=send */
#define REG_PD_EN_CTRL        0x1746u  /* bit0=CONTROL_ENABLE */
#define REG_PD_RX_SIZE        0x1748u  /* 1..31 -> bytes = val + 1 */
#define REG_PD_RX_STS         0x174Au  /* [2:0]=frame type (0=SOP) */
#define REG_PD_RX_ACK         0x174Bu  /* write 0x00 to release RX buffer */
#define REG_PD_FRAME_FILTER   0x174Cu  /* bit0=SOP, bit5=HARD_RESET */
#define REG_PD_BIST_MODE      0x174Eu  /* 0x00 = normal */
#define REG_PD_TX_HDR         0x1760u  /* 2B LE */
#define REG_PD_TX_DATA        0x1762u  /* up to 28B */
#define REG_PD_RX_BUF         0x1780u  /* 2B hdr + up to 28B data */

/* PM8150B Fuel Gauge (0x4000-0x4200) */
#define REG_FG_SOC            0x4009u
#define REG_FG_VBAT           0x41A0u
#define REG_FG_IBAT           0x41A2u
#define REG_FG_TEMP           0x4288u

/* Safety caps for DBY-W09 (7150 mAh battery, 4.39V) */
#define MAX_PD_9V_MA          2500u   /* 22.5 W max at 9V */
#define MAX_PD_5V_MA          3000u   /* 15 W max at 5V */
#define MAX_FCC_PD_9V_MA      4500u
#define MAX_FCC_5V_MA         3000u
#define MAX_DCP_ICL_MA        2000u   /* 10 W on Huawei A-to-C / DCP */

typedef struct _DBY_CHG_STATUS {
    UCHAR  usbin_sts;
    UCHAR  typec_snk_sts;
    UCHAR  typec_misc_sts;
    UCHAR  apsd_sts;
    UCHAR  apsd_result;
    UCHAR  chgr_sts1;
    UCHAR  adapter_allow;
    UCHAR  icl_opt;
    UCHAR  icl_cfg_raw;      /* *50 mA */
    UCHAR  fcc_cfg_raw;      /* *50 mA */
    UCHAR  icl_sts_raw;      /* *50 mA */
    UCHAR  fv_cfg_raw;       /* 3600 + raw*10 mV */
    UCHAR  pd_writable;      /* 1 if 0x0217 Apps EE owner==0 */
    UCHAR  chgr_writable;    /* 1 if 0x0210 & 0x0213 Apps EE owner==0 */
    UCHAR  pd_state;         /* 0=idle, 1=listening, 2=requested, 3=contracted, 4=no_pd */
    UCHAR  pd_pdo_count;
    ULONG  pd_contract_mv;
    ULONG  pd_contract_ma;
    ULONG  vbat_mv;
    LONG   ibat_ma;          /* + = discharge, - = charge */
    LONG   temp_c;
    ULONG  soc_pct;
} DBY_CHG_STATUS;

static PUCHAR g_core = NULL;
static PUCHAR g_cfg  = NULL;
static PUCHAR g_obs  = NULL;
static PUCHAR g_chn  = NULL;
static KSPIN_LOCK g_spmiLock;
static KSPIN_LOCK g_statusLock;
static KEVENT g_stopEvent;
static KEVENT g_renegEvent;
static KEVENT g_dispWakeEvent;
static PVOID g_threadObj = NULL;
static PVOID g_dispPwrReg = NULL;
static volatile LONG g_displayOn = 1;
static DBY_CHG_STATUS g_lastStatus;
static UCHAR g_pdMsgId = 0;

static const GUID DBY_CHG_GUID_CONSOLE_DISPLAY_STATE = {
    0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 }
};

static NTSTATUS ChgDispPowerCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
{
    UNREFERENCED_PARAMETER(SettingGuid);
    UNREFERENCED_PARAMETER(Context);
    if (Value && ValueLength >= sizeof(ULONG)) {
        LONG on = (*(PULONG)Value != 0u) ? 1 : 0;
        InterlockedExchange(&g_displayOn, on);
        if (on) KeSetEvent(&g_dispWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

static __forceinline ULONG Rd32(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static __forceinline VOID  Wr32(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static VOID DiagLog(PCSTR line)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR buf[320];
    SIZE_T len = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    while (line[len] && len < sizeof(buf) - 3) { buf[len] = line[len]; len++; }
    buf[len++] = '\r'; buf[len++] = '\n';
    RtlInitUnicodeString(&us, L"\\SystemRoot\\Temp\\dby_chg_diag.txt");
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

static LONG SpmiFindApid(USHORT ppid, BOOLEAN needWriteOwner, ULONG *outOwner)
{
    ULONG count, n;
    LONG firstMatch = -1;
    ULONG firstOwner = 0xFFu;

    if (outOwner) *outOwner = 0xFFu;
    if (!g_core || !g_cfg) return -1;
    count = Rd32(g_core, 0x04u) & 0x7FFu;
    if (count == 0 || count > SPMI_MAX_APIDS) count = SPMI_MAX_APIDS;

    for (n = 0; n < count && (0x900u + 4u * n) < SPMI_CORE_SZ; n++) {
        ULONG map = Rd32(g_core, 0x900u + 4u * n);
        ULONG owner = 0xFFu;
        if (!map || (((map >> 8) & 0xFFFu) != ppid)) continue;
        if ((0x700u + 4u * n) < SPMI_CFG_SZ) {
            owner = Rd32(g_cfg, 0x700u + 4u * n) & 0x7u;
        }
        if (firstMatch < 0) { firstMatch = (LONG)n; firstOwner = owner; }
        if (owner == 0u) {
            if (outOwner) *outOwner = 0u;
            return (LONG)n;
        }
    }
    if (outOwner) *outOwner = firstOwner;
    return needWriteOwner ? -1 : firstMatch;
}

static NTSTATUS SpmiReadByteLocked(USHORT addr, UCHAR *val)
{
    LONG apid = SpmiFindApid((USHORT)((PM8150B_SID << 8) | (addr >> 8)), FALSE, NULL);
    ULONG off, st = 0, t;

    if (apid < 0 || !g_obs) return STATUS_NOT_FOUND;
    off = 0x80u * (ULONG)apid;
    if (off + 0x20u > SPMI_OBS_SZ) return STATUS_BUFFER_OVERFLOW;
    Wr32(g_obs, off + 0x00u, (1u << 27) | ((addr & 0xFFu) << 4));
    KeMemoryBarrier();
    KeStallExecutionProcessor(2);
    for (t = 0; t < 1000u; t++) {
        st = Rd32(g_obs, off + 0x08u);
        if (st & 1u) break;
        KeStallExecutionProcessor(1);
    }
    if ((st & 0x0Fu) != 0x01u) return STATUS_IO_DEVICE_ERROR;
    KeMemoryBarrier();
    *val = (UCHAR)(Rd32(g_obs, off + 0x18u) & 0xFFu);
    return STATUS_SUCCESS;
}

static NTSTATUS SpmiReadBytesLocked(USHORT addr, UCHAR *buf, ULONG len)
{
    ULONG i;
    for (i = 0; i < len; i++) {
        NTSTATUS st = SpmiReadByteLocked((USHORT)(addr + i), &buf[i]);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS SpmiWriteByteLocked(USHORT addr, UCHAR val)
{
    LONG apid = SpmiFindApid((USHORT)((PM8150B_SID << 8) | (addr >> 8)), TRUE, NULL);
    ULONG off, st = 0, t;

    if (apid < 0 || !g_chn) return STATUS_NOT_FOUND;
    off = 0x10000u * (ULONG)apid;
    if (off + 0x20u > SPMI_CHNLS_SZ) return STATUS_BUFFER_OVERFLOW;
    Wr32(g_chn, off + 0x10u, (ULONG)val);
    KeMemoryBarrier();
    Wr32(g_chn, off + 0x00u, (0u << 27) | ((addr & 0xFFu) << 4));
    KeMemoryBarrier();
    KeStallExecutionProcessor(2);
    for (t = 0; t < 1000u; t++) {
        st = Rd32(g_chn, off + 0x08u);
        if (st & 1u) break;
        KeStallExecutionProcessor(1);
    }
    if ((st & 0x0Fu) != 0x01u) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS SpmiReadByte(USHORT addr, UCHAR *val)
{
    KIRQL oldIrql;
    NTSTATUS st;
    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    st = SpmiReadByteLocked(addr, val);
    KeReleaseSpinLock(&g_spmiLock, oldIrql);
    return st;
}

static NTSTATUS SpmiWriteByte(USHORT addr, UCHAR val)
{
    KIRQL oldIrql;
    NTSTATUS st;
    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    st = SpmiWriteByteLocked(addr, val);
    KeReleaseSpinLock(&g_spmiLock, oldIrql);
    return st;
}

static NTSTATUS SpmiMaskedWrite(USHORT addr, UCHAR mask, UCHAR val)
{
    KIRQL oldIrql;
    UCHAR cur = 0, nxt;
    NTSTATUS st;
    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    st = SpmiReadByteLocked(addr, &cur);
    if (NT_SUCCESS(st)) {
        nxt = (UCHAR)((cur & (UCHAR)(~mask)) | (val & mask));
        if (nxt != cur) {
            st = SpmiWriteByteLocked(addr, nxt);
        }
    }
    KeReleaseSpinLock(&g_spmiLock, oldIrql);
    return st;
}

static VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER due;
    due.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &due);
}

static VOID SampleTelemetry(DBY_CHG_STATUS *s)
{
    KIRQL oldIrql;
    UCHAR b[2] = { 0, 0 };

    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    (VOID)SpmiReadByteLocked(REG_USBIN_RT_STS,      &s->usbin_sts);
    (VOID)SpmiReadByteLocked(REG_TYPEC_SNK_STS,     &s->typec_snk_sts);
    (VOID)SpmiReadByteLocked(REG_TYPEC_MISC_STS,    &s->typec_misc_sts);
    (VOID)SpmiReadByteLocked(REG_APSD_STS,          &s->apsd_sts);
    (VOID)SpmiReadByteLocked(REG_APSD_RESULT,       &s->apsd_result);
    (VOID)SpmiReadByteLocked(REG_CHGR_STS1,         &s->chgr_sts1);
    (VOID)SpmiReadByteLocked(REG_USBIN_ADAPTER_CFG, &s->adapter_allow);
    (VOID)SpmiReadByteLocked(REG_USBIN_ICL_OPT,     &s->icl_opt);
    (VOID)SpmiReadByteLocked(REG_USBIN_ICL_CFG,     &s->icl_cfg_raw);
    (VOID)SpmiReadByteLocked(REG_CHGR_FCC_CFG,      &s->fcc_cfg_raw);
    (VOID)SpmiReadByteLocked(REG_DCDC_AICL_ICL_STS, &s->icl_sts_raw);
    (VOID)SpmiReadByteLocked(REG_CHGR_FV_CFG,       &s->fv_cfg_raw);

    if (NT_SUCCESS(SpmiReadBytesLocked(REG_FG_SOC, b, 2))) {
        ULONG raw = (b[0] < b[1]) ? b[0] : b[1];
        ULONG pm = (raw <= 1u) ? 0u : ((raw - 1u) * 1000u + 126u) / 253u;
        if (pm > 1000u) pm = 1000u;
        s->soc_pct = pm / 10u;
    }
    if (NT_SUCCESS(SpmiReadBytesLocked(REG_FG_VBAT, b, 2))) {
        ULONG raw = (ULONG)b[0] | ((ULONG)b[1] << 8);
        s->vbat_mv = (ULONG)(((ULONGLONG)raw * 122070ULL) / 1000000ULL);
    }
    if (NT_SUCCESS(SpmiReadBytesLocked(REG_FG_IBAT, b, 2))) {
        SHORT raw = (SHORT)((USHORT)b[0] | ((USHORT)b[1] << 8));
        s->ibat_ma = (LONG)(((LONGLONG)raw * 488281LL) / 1000000LL);
    }
    if (NT_SUCCESS(SpmiReadBytesLocked(REG_FG_TEMP, b, 2))) {
        SHORT raw = (SHORT)((USHORT)b[0] | ((USHORT)b[1] << 8));
        s->temp_c = (LONG)raw;
    }
    KeReleaseSpinLock(&g_spmiLock, oldIrql);
}

static ULONG ComputeSafeFccMa(ULONG targetFccMa, LONG tempC)
{
    if (tempC < 0 || tempC >= 50) return 500u;
    if (tempC >= 44) return (targetFccMa > 1500u) ? 1500u : targetFccMa;
    if (tempC >= 41) return (targetFccMa > 2200u) ? 2200u : targetFccMa;
    if (tempC >= 38) return (targetFccMa > 3200u) ? 3200u : targetFccMa;
    if (tempC < 10)  return (targetFccMa > 1500u) ? 1500u : targetFccMa;
    return targetFccMa;
}

static VOID RecoverFromCollapse(VOID)
{
    if (!g_lastStatus.chgr_writable) return;
    DiagLog("recover: USBIN_COLLAPSE detected -> disable HVDCP & toggle USBIN_SUSPEND");
    (VOID)SpmiMaskedWrite(REG_USBIN_OPT1_CFG, 0x64u, 0x00u);
    (VOID)SpmiMaskedWrite(REG_USBIN_ADAPTER_CFG, 0x0Fu, 0x00u);
    (VOID)SpmiMaskedWrite(REG_USBIN_CMD_IL, 0x01u, 0x01u);
    SleepMs(80);
    (VOID)SpmiMaskedWrite(REG_USBIN_CMD_IL, 0x01u, 0x00u);
    SleepMs(120);
}

static VOID ApplySmb5Limits(const DBY_CHG_STATUS *cur, ULONG iclMa, ULONG fccMa, BOOLEAN allow9v, LONG tempC)
{
    UCHAR iclSteps, fccSteps, wantAllow;
    ULONG safeFcc;

    if (!g_lastStatus.chgr_writable) return;

    if (iclMa > 3000u) iclMa = 3000u;
    if (iclMa < 500u)  iclMa = 500u;
    safeFcc = ComputeSafeFccMa(fccMa, tempC);
    if (safeFcc > 4500u) safeFcc = 4500u;
    if (safeFcc < 500u)  safeFcc = 500u;

    iclSteps = (UCHAR)(iclMa / 50u);
    fccSteps = (UCHAR)(safeFcc / 50u);
    wantAllow = allow9v ? 0x08u : 0x00u;

    if ((cur->adapter_allow & 0x0Fu) != wantAllow) {
        (VOID)SpmiMaskedWrite(REG_USBIN_ADAPTER_CFG, 0x0Fu, wantAllow);
    }

    /* Configure HC mode only when needed (never spam CMD_ICL_OVERRIDE every 2s) */
    if ((cur->icl_opt & 0x03u) != 0x01u || cur->icl_cfg_raw != iclSteps) {
        (VOID)SpmiMaskedWrite(REG_USBIN_LOAD_CFG, 0x10u, 0x10u); /* ICL_OVERRIDE_AFTER_APSD_BIT */
        (VOID)SpmiMaskedWrite(REG_USBIN_ICL_OPT, 0x03u, 0x01u);  /* USBIN_MODE_CHG=1, USB51=0 */
        (VOID)SpmiWriteByte(REG_USBIN_ICL_CFG, iclSteps);
        (VOID)SpmiWriteByte(REG_CMD_ICL_OVERRIDE, 0x01u);
    }

    if (cur->fcc_cfg_raw != fccSteps) {
        (VOID)SpmiWriteByte(REG_CHGR_FCC_CFG, fccSteps);
    }
}

static VOID PdPhyDisable(VOID)
{
    if (!g_lastStatus.pd_writable) return;
    (VOID)SpmiWriteByte(REG_PD_BIST_MODE, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_TX_CTRL, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_FRAME_FILTER, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_EN_CTRL, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_INT_EN_CLR, 0xFFu);
    (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0xFFu);
}

static BOOLEAN PdPhyEnableSink(VOID)
{
    if (!g_lastStatus.pd_writable) return FALSE;
    (VOID)SpmiWriteByte(REG_PD_BIST_MODE, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_TX_CTRL, 0x00u);

    /* Configure QPNPINT rising-edge latching so INT_LAT_STS (0x1718) captures PD events */
    (VOID)SpmiWriteByte(REG_PD_INT_EN_CLR, 0xFFu);
    (VOID)SpmiWriteByte(REG_PD_INT_SET_TYPE, 0x7Fu);
    (VOID)SpmiWriteByte(REG_PD_INT_POL_HIGH, 0x7Fu);
    (VOID)SpmiWriteByte(REG_PD_INT_POL_LOW, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0xFFu);
    (VOID)SpmiWriteByte(REG_PD_INT_EN_SET, 0x7Fu);

    /* PD 2.0 (0x01), Sink (bit2=0), UFP (bit3=0) */
    if (!NT_SUCCESS(SpmiWriteByte(REG_PD_MSG_CFG, 0x01u))) return FALSE;
    /* Exact qpnp-pdphy.c order: EN_CTRL=0 -> EN_CTRL=1 -> FRAME_FILTER -> RX_ACK=0 */
    (VOID)SpmiWriteByte(REG_PD_EN_CTRL, 0x00u);
    SleepMs(2);
    if (!NT_SUCCESS(SpmiWriteByte(REG_PD_EN_CTRL, 0x01u))) return FALSE;
    if (!NT_SUCCESS(SpmiWriteByte(REG_PD_FRAME_FILTER, 0x21u))) return FALSE;
    (VOID)SpmiWriteByte(REG_PD_RX_ACK, 0x00u);
    (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0xFFu);
    g_pdMsgId = 0;
    return TRUE;
}

static BOOLEAN PdSendHardReset(VOID)
{
    UCHAR i, lat = 0;
    (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x31u);
    if (!NT_SUCCESS(SpmiWriteByte(REG_PD_TX_CTRL, 0x00u))) return FALSE;
    KeStallExecutionProcessor(5);
    if (!NT_SUCCESS(SpmiWriteByte(REG_PD_TX_CTRL, 0x02u))) return FALSE; /* TX_CONTROL_SEND_SIGNAL */
    for (i = 0; i < 20u; i++) {
        SleepMs(2);
        if (NT_SUCCESS(SpmiReadByte(REG_PD_INT_LAT_STS, &lat))) {
            if (lat & 0x01u) { /* sig-tx */
                (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x01u);
                g_pdMsgId = 0;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOLEAN PdSendMessage(UCHAR msgType, UCHAR numObjs, const ULONG *objs)
{
    USHORT hdr;
    UCHAR totalBytes = (UCHAR)(2u + 4u * numObjs);
    UCHAR i, lat = 0;
    KIRQL oldIrql;
    NTSTATUS st;

    hdr = (USHORT)(((USHORT)(numObjs & 0x07u) << 12) |
                   ((USHORT)(g_pdMsgId & 0x07u) << 9) |
                   (0u << 8) |       /* Sink */
                   (1u << 6) |       /* PD 2.0 */
                   (0u << 5) |       /* UFP */
                   (USHORT)(msgType & 0x0Fu));
    g_pdMsgId = (UCHAR)((g_pdMsgId + 1u) & 0x07u);

    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    (VOID)SpmiWriteByteLocked(REG_PD_INT_LAT_CLR, 0x34u);
    st = SpmiWriteByteLocked(REG_PD_TX_HDR, (UCHAR)(hdr & 0xFFu));
    if (NT_SUCCESS(st)) st = SpmiWriteByteLocked((USHORT)(REG_PD_TX_HDR + 1u), (UCHAR)(hdr >> 8));
    for (i = 0; NT_SUCCESS(st) && i < numObjs; i++) {
        ULONG v = objs[i];
        USHORT base = (USHORT)(REG_PD_TX_DATA + 4u * i);
        st = SpmiWriteByteLocked((USHORT)(base + 0u), (UCHAR)(v & 0xFFu));
        if (NT_SUCCESS(st)) st = SpmiWriteByteLocked((USHORT)(base + 1u), (UCHAR)((v >> 8) & 0xFFu));
        if (NT_SUCCESS(st)) st = SpmiWriteByteLocked((USHORT)(base + 2u), (UCHAR)((v >> 16) & 0xFFu));
        if (NT_SUCCESS(st)) st = SpmiWriteByteLocked((USHORT)(base + 3u), (UCHAR)((v >> 24) & 0xFFu));
    }
    if (NT_SUCCESS(st)) st = SpmiWriteByteLocked(REG_PD_TX_SIZE, (UCHAR)(totalBytes - 1u));
    if (NT_SUCCESS(st)) st = SpmiWriteByteLocked(REG_PD_TX_CTRL, 0x00u);
    if (NT_SUCCESS(st)) st = SpmiWriteByteLocked(REG_PD_TX_CTRL, 0x61u);
    KeReleaseSpinLock(&g_spmiLock, oldIrql);
    if (!NT_SUCCESS(st)) return FALSE;

    for (i = 0; i < 30u; i++) {
        SleepMs(2);
        if (NT_SUCCESS(SpmiReadByte(REG_PD_INT_LAT_STS, &lat))) {
            if (lat & 0x04u) {
                (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x04u);
                return TRUE;
            }
            if (lat & 0x30u) {
                (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x30u);
                return FALSE;
            }
        }
    }
    return FALSE;
}

static BOOLEAN PdReadRxMessage(USHORT *outHdr, ULONG *outObjs, UCHAR *outNumObjs)
{
    UCHAR rxSizeReg = 0, rxSts = 0, raw[32];
    ULONG bytes, i;
    KIRQL oldIrql;
    NTSTATUS st;

    RtlZeroMemory(raw, sizeof(raw));
    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    st = SpmiReadByteLocked(REG_PD_RX_SIZE, &rxSizeReg);
    if (NT_SUCCESS(st)) st = SpmiReadByteLocked(REG_PD_RX_STS, &rxSts);
    if (NT_SUCCESS(st) && rxSizeReg >= 1u && rxSizeReg <= 31u) {
        bytes = (ULONG)rxSizeReg + 1u;
        st = SpmiReadBytesLocked(REG_PD_RX_BUF, raw, bytes);
    } else {
        bytes = 0u;
        st = STATUS_DATA_ERROR;
    }
    (VOID)SpmiWriteByteLocked(REG_PD_RX_ACK, 0x00u);
    (VOID)SpmiWriteByteLocked(REG_PD_INT_LAT_CLR, 0x48u);
    KeReleaseSpinLock(&g_spmiLock, oldIrql);

    if (!NT_SUCCESS(st) || bytes < 2u || (rxSts & 0x07u) != 0u) return FALSE;

    *outHdr = (USHORT)raw[0] | ((USHORT)raw[1] << 8);
    *outNumObjs = (UCHAR)((*outHdr >> 12) & 0x07u);
    if (*outNumObjs > 7u) *outNumObjs = 7u;
    if ((ULONG)(2u + 4u * (*outNumObjs)) > bytes) {
        *outNumObjs = (UCHAR)((bytes - 2u) / 4u);
    }
    for (i = 0; i < *outNumObjs; i++) {
        ULONG off = 2u + 4u * i;
        outObjs[i] = (ULONG)raw[off] | ((ULONG)raw[off + 1u] << 8) |
                     ((ULONG)raw[off + 2u] << 16) | ((ULONG)raw[off + 3u] << 24);
    }
    return TRUE;
}

static BOOLEAN RunPdSinkNegotiation(ULONG *outMv, ULONG *outMa, UCHAR *outPdoCount)
{
    ULONG tick;
    BOOLEAN requested = FALSE;
    BOOLEAN accepted = FALSE;
    BOOLEAN getCapSent = FALSE;
    BOOLEAN hardResetSent = FALSE;
    ULONG hardResetTick = 0;
    ULONG selMv = 0, selMa = 0;
    UCHAR pdoCount = 0;
    UCHAR latSeen = 0;
    CHAR msg[256];

    *outMv = 0; *outMa = 0; *outPdoCount = 0;
    if (!PdPhyEnableSink()) return FALSE;

    g_lastStatus.pd_state = 1u;

    /* Poll up to ~3.6 seconds (2ms steps): passive 400ms -> Get_Source_Cap -> Hard_Reset */
    for (tick = 0; tick < 1800u; tick++) {
        UCHAR lat = 0, usbin = 0;
        if ((tick & 0x1Fu) == 0u) {
            if (!NT_SUCCESS(SpmiReadByte(REG_USBIN_RT_STS, &usbin))) break;
            /* During PD Hard_Reset, Source drops VBUS for ~200-800ms (tSrcRecover); tolerate it */
            if (!(usbin & 0x10u)) {
                if (!hardResetSent || (tick - hardResetTick) > 650u) break;
            }
        }
        if (tick == 200u && pdoCount == 0u && !requested && !getCapSent) {
            BOOLEAN ok = PdSendMessage(0x07u, 0u, NULL); /* Get_Source_Cap */
            getCapSent = TRUE;
            RtlStringCbPrintfA(msg, sizeof(msg), "PD: kick Get_Source_Cap -> tx=%u", ok ? 1u : 0u);
            DiagLog(msg);
        } else if (tick == 450u && pdoCount == 0u && !requested && !hardResetSent) {
            BOOLEAN ok = PdSendHardReset();
            hardResetSent = TRUE;
            hardResetTick = tick;
            RtlStringCbPrintfA(msg, sizeof(msg), "PD: kick Hard_Reset -> sig_tx=%u", ok ? 1u : 0u);
            DiagLog(msg);
        }
        if (NT_SUCCESS(SpmiReadByte(REG_PD_INT_LAT_STS, &lat))) {
            latSeen |= lat;
            if (lat & 0x02u) {
                (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x02u);
                g_pdMsgId = 0;
                requested = FALSE;
                accepted = FALSE;
            }
            if (lat & 0x08u) {
                USHORT hdr = 0;
                ULONG objs[7] = { 0 };
                UCHAR nObj = 0;
                if (PdReadRxMessage(&hdr, objs, &nObj)) {
                    UCHAR mtype = (UCHAR)(hdr & 0x0Fu);
                    if (nObj > 0 && mtype == 0x01u) {
                        UCHAR i;
                        ULONG bestPos = 0, bestMv = 0, bestMa = 0;
                        CHAR pdoBuf[220];
                        SIZE_T pOff = 0;
                        pdoCount = nObj;
                        RtlStringCbPrintfA(pdoBuf, sizeof(pdoBuf), "PD: src PDOs(%u):", nObj);
                        while (pdoBuf[pOff]) pOff++;
                        for (i = 0; i < nObj; i++) {
                            ULONG pdo = objs[i];
                            ULONG ptype = (pdo >> 30) & 0x3u;
                            if (ptype == 0u) {
                                ULONG mv = ((pdo >> 10) & 0x3FFu) * 50u;
                                ULONG ma = (pdo & 0x3FFu) * 10u;
                                if (pOff < sizeof(pdoBuf) - 24) {
                                    RtlStringCbPrintfA(pdoBuf + pOff, sizeof(pdoBuf) - pOff, " [%u:%luV/%lumA]", (ULONG)(i + 1u), mv / 1000u, ma);
                                    while (pdoBuf[pOff]) pOff++;
                                }
                                if (mv == 9000u) {
                                    ULONG cap = (ma > MAX_PD_9V_MA) ? MAX_PD_9V_MA : ma;
                                    if (bestMv < 9000u || cap > bestMa) {
                                        bestPos = (ULONG)(i + 1u);
                                        bestMv = mv;
                                        bestMa = cap;
                                    }
                                } else if (mv == 5000u && bestMv < 9000u) {
                                    ULONG cap = (ma > MAX_PD_5V_MA) ? MAX_PD_5V_MA : ma;
                                    if (cap > bestMa) {
                                        bestPos = (ULONG)(i + 1u);
                                        bestMv = mv;
                                        bestMa = cap;
                                    }
                                }
                            } else if (pOff < sizeof(pdoBuf) - 16) {
                                RtlStringCbPrintfA(pdoBuf + pOff, sizeof(pdoBuf) - pOff, " [%u:t%lu]", (ULONG)(i + 1u), ptype);
                                while (pdoBuf[pOff]) pOff++;
                            }
                        }
                        DiagLog(pdoBuf);
                        if (bestPos > 0) {
                            ULONG op10 = bestMa / 10u;
                            ULONG rdo = (bestPos << 28) | (1u << 24) |
                                        ((op10 & 0x3FFu) << 10) | (op10 & 0x3FFu);
                            selMv = bestMv;
                            selMa = bestMa;
                            if (selMv > 5000u && g_lastStatus.chgr_writable) {
                                (VOID)SpmiMaskedWrite(REG_USBIN_ADAPTER_CFG, 0x0Fu, 0x08u);
                            }
                            if (PdSendMessage(0x02u, 1u, &rdo)) {
                                requested = TRUE;
                                g_lastStatus.pd_state = 2u;
                                RtlStringCbPrintfA(msg, sizeof(msg),
                                    "PD: rx %u PDOs -> Request pos=%lu (%lu mV / %lu mA)",
                                    pdoCount, bestPos, selMv, selMa);
                                DiagLog(msg);
                            }
                        }
                    } else if (nObj == 0 && mtype == 0x03u && requested) {
                        accepted = TRUE;
                    } else if (nObj == 0 && mtype == 0x06u && accepted) {
                        *outMv = selMv;
                        *outMa = selMa;
                        *outPdoCount = pdoCount;
                        g_lastStatus.pd_state = 3u;
                        RtlStringCbPrintfA(msg, sizeof(msg),
                            "PD: PS_RDY -> contracted %lu mV / %lu mA (%lu.%lu W)",
                            selMv, selMa, (selMv * selMa) / 1000000u,
                            ((selMv * selMa) / 100000u) % 10u);
                        DiagLog(msg);
                        return TRUE;
                    } else if (nObj == 0 && mtype == 0x07u) {
                        ULONG sinkCaps[2];
                        sinkCaps[0] = (0u << 30) | (1u << 26) | ((5000u / 50u) << 10) | (2000u / 10u);
                        sinkCaps[1] = (0u << 30) | ((9000u / 50u) << 10) | (MAX_PD_9V_MA / 10u);
                        (VOID)PdSendMessage(0x04u, 2u, sinkCaps);
                    }
                }
            }
        }
        SleepMs(2);
    }

    {
        UCHAR rt = 0, en = 0, rxsz = 0;
        (VOID)SpmiReadByte(REG_PD_INT_RT_STS, &rt);
        (VOID)SpmiReadByte(REG_PD_EN_CTRL, &en);
        (VOID)SpmiReadByte(REG_PD_RX_SIZE, &rxsz);
        RtlStringCbPrintfA(msg, sizeof(msg),
            "PD: no_pd (lat_seen=0x%02X rt=0x%02X en=0x%02X rxsz=0x%02X pdos=%u req=%u acc=%u)",
            latSeen, rt, en, rxsz, pdoCount, requested ? 1u : 0u, accepted ? 1u : 0u);
        DiagLog(msg);
    }

    PdPhyDisable();
    g_lastStatus.pd_state = 4u;
    return FALSE;
}

static ULONG ComputeNonPdIclMa(const DBY_CHG_STATUS *s, BOOLEAN collapsedBefore)
{
    ULONG icl;
    if (s->typec_snk_sts & 0x08u) icl = 2500u;
    else if (s->apsd_result & 0x68u) icl = MAX_DCP_ICL_MA;
    else if ((s->typec_snk_sts & 0x04u) || (s->apsd_result & 0x14u)) icl = 1500u;
    else icl = 500u;
    if (collapsedBefore && icl > 1500u) icl = 1500u;
    return icl;
}

static VOID EnsureChargingEnabled(const DBY_CHG_STATUS *cur, BOOLEAN miscWritable, BOOLEAN *loggedDisable)
{
    UCHAR st1 = (UCHAR)(cur->chgr_sts1 & 0x07u);
    if (!g_lastStatus.chgr_writable) return;
    if (cur->temp_c < 0 || cur->temp_c >= 52) return;

    if (miscWritable) {
        (VOID)SpmiWriteByte(REG_MISC_WDOG_PET, 0x01u);
    }

    if (st1 == 0x07u || st1 == 0x06u) { /* DISABLE_CHARGE or PAUSE_CHARGE */
        if (!(*loggedDisable)) {
            UCHAR s2 = 0, s5 = 0, s7 = 0, en = 0, pa = 0, ts = 0, wc = 0, sw = 0;
            CHAR msg[256];
            (VOID)SpmiReadByte(REG_CHGR_STS2, &s2);
            (VOID)SpmiReadByte(REG_CHGR_STS5, &s5);
            (VOID)SpmiReadByte(REG_CHGR_STS7, &s7);
            (VOID)SpmiReadByte(REG_CHGR_EN_CMD, &en);
            (VOID)SpmiReadByte(REG_CHGR_PAUSE_CMD, &pa);
            (VOID)SpmiReadByte(REG_MISC_TEMP_STS, &ts);
            (VOID)SpmiReadByte(REG_MISC_WD_CFG, &wc);
            (VOID)SpmiReadByte(REG_MISC_SNARL_WD_CFG, &sw);
            RtlStringCbPrintfA(msg, sizeof(msg),
                "chgr_enable: sts1=0x%02X sts2=0x%02X sts5=0x%02X sts7=0x%02X en=0x%02X pause=0x%02X temp_sts=0x%02X wd=0x%02X/0x%02X",
                cur->chgr_sts1, s2, s5, s7, en, pa, ts, wc, sw);
            DiagLog(msg);
            *loggedDisable = TRUE;
        }
        if (miscWritable) {
            (VOID)SpmiMaskedWrite(REG_MISC_SNARL_WD_CFG, 0x80u, 0x00u); /* BITE_WDOG_DISABLE_CHARGING=0 */
            (VOID)SpmiMaskedWrite(REG_MISC_WD_CFG, 0x02u, 0x00u);       /* WDOG_TIMER_EN_ON_PLUGIN=0 */
            (VOID)SpmiWriteByte(REG_MISC_WDOG_PET, 0x01u);
        }
        (VOID)SpmiMaskedWrite(REG_CHGR_PAUSE_CMD, 0x01u, 0x00u);
        (VOID)SpmiMaskedWrite(REG_CHGR_EN_CMD, 0x01u, 0x00u);
        SleepMs(10);
        (VOID)SpmiMaskedWrite(REG_CHGR_EN_CMD, 0x01u, 0x01u);
    } else {
        *loggedDisable = FALSE;
    }
}

static VOID ChgMonitorThread(PVOID ctx)
{
    LARGE_INTEGER interval;
    BOOLEAN wasPlugged = FALSE;
    BOOLEAN pdAttempted = FALSE;
    BOOLEAN collapsedBefore = FALSE;
    BOOLEAN loggedDisable = FALSE;
    BOOLEAN miscWritable = FALSE;
    ULONG pdMv = 0, pdMa = 0;
    UCHAR pdPdos = 0;
    ULONG owner10 = 0xFFu, owner13 = 0xFFu, owner16 = 0xFFu, owner17 = 0xFFu;
    LONG apid10, apid13, apid16, apid17;
    CHAR msg[280];
    UNREFERENCED_PARAMETER(ctx);

    apid10 = SpmiFindApid(0x0210u, FALSE, &owner10);
    apid13 = SpmiFindApid(0x0213u, FALSE, &owner13);
    apid16 = SpmiFindApid(0x0216u, FALSE, &owner16);
    apid17 = SpmiFindApid(0x0217u, FALSE, &owner17);
    g_lastStatus.chgr_writable = (apid10 >= 0 && owner10 == 0u && apid13 >= 0 && owner13 == 0u) ? 1u : 0u;
    g_lastStatus.pd_writable   = (apid17 >= 0 && owner17 == 0u) ? 1u : 0u;
    miscWritable               = (apid16 >= 0 && owner16 == 0u) ? TRUE : FALSE;

    RtlStringCbPrintfA(msg, sizeof(msg),
        "init v1.0.0.6: CHGR=%ld/%lu USBIN=%ld/%lu MISC=%ld/%lu PDPHY=%ld/%lu | rw=%u/%u/%u",
        apid10, owner10, apid13, owner13, apid16, owner16, apid17, owner17,
        g_lastStatus.chgr_writable, miscWritable ? 1u : 0u, g_lastStatus.pd_writable);
    DiagLog(msg);

    /* Explicitly keep HVDCP disabled so Huawei 22.5W A-to-C FCP bricks never collapse */
    if (g_lastStatus.chgr_writable) {
        (VOID)SpmiMaskedWrite(REG_USBIN_OPT1_CFG, 0x64u, 0x00u);
    }

    interval.QuadPart = -20000000LL; /* 2 seconds */

    for (;;) {
        DBY_CHG_STATUS s;
        UCHAR otg = 0;
        BOOLEAN plugged;
        PVOID waitObjs[3] = { &g_stopEvent, &g_renegEvent, &g_dispWakeEvent };
        NTSTATUS wst;
        KIRQL stIrql;

        KeAcquireSpinLock(&g_statusLock, &stIrql);
        RtlCopyMemory(&s, &g_lastStatus, sizeof(s));
        KeReleaseSpinLock(&g_statusLock, stIrql);
        SampleTelemetry(&s);
        (VOID)SpmiReadByte(REG_DCDC_CMD_OTG, &otg);

        plugged = ((s.usbin_sts & 0x10u) != 0u) &&
                  ((s.typec_misc_sts & 0x40u) == 0u) &&
                  ((otg & 0x01u) == 0u);

        if (plugged) {
            if (!wasPlugged) {
                wasPlugged = TRUE;
                pdAttempted = FALSE;
                collapsedBefore = FALSE;
                pdMv = 0; pdMa = 0; pdPdos = 0;
                s.pd_state = 0u;
                s.pd_contract_mv = 0u;
                s.pd_contract_ma = 0u;
                s.pd_pdo_count = 0u;
                RtlStringCbPrintfA(msg, sizeof(msg),
                    "plug-in: USBIN=0x%02X SNK=0x%02X MISC=0x%02X APSD=0x%02X/0x%02X V=%lu mV I=%ld mA T=%ld C",
                    s.usbin_sts, s.typec_snk_sts, s.typec_misc_sts, s.apsd_sts, s.apsd_result,
                    s.vbat_mv, s.ibat_ma, s.temp_c);
                DiagLog(msg);
            }

            /* Auto-recover if USBIN_COLLAPSE (bit 0) is active */
            if (s.usbin_sts & 0x01u) {
                RecoverFromCollapse();
                collapsedBefore = TRUE;
                SampleTelemetry(&s);
            }

            /* Try USB-PD negotiation once per plug-in when CC is attached */
            if (!pdAttempted && (s.typec_misc_sts & 0x01u) && s.pd_writable) {
                pdAttempted = TRUE;
                if (RunPdSinkNegotiation(&pdMv, &pdMa, &pdPdos)) {
                    s.pd_state = 3u;
                    s.pd_contract_mv = pdMv;
                    s.pd_contract_ma = pdMa;
                    s.pd_pdo_count = pdPdos;
                } else {
                    s.pd_state = 4u;
                }
            } else if (s.pd_state == 3u && s.pd_writable) {
                UCHAR lat = 0;
                if (NT_SUCCESS(SpmiReadByte(REG_PD_INT_LAT_STS, &lat))) {
                    if (lat & 0x02u) {
                        (VOID)SpmiWriteByte(REG_PD_INT_LAT_CLR, 0x02u);
                        pdAttempted = FALSE;
                    } else if (lat & 0x08u) {
                        USHORT hdr = 0; ULONG objs[7] = { 0 }; UCHAR nObj = 0;
                        if (PdReadRxMessage(&hdr, objs, &nObj) && nObj == 0 && (hdr & 0x0Fu) == 0x07u) {
                            ULONG sinkCaps[2];
                            sinkCaps[0] = (0u << 30) | (1u << 26) | ((5000u / 50u) << 10) | (2000u / 10u);
                            sinkCaps[1] = (0u << 30) | ((9000u / 50u) << 10) | (MAX_PD_9V_MA / 10u);
                            (VOID)PdSendMessage(0x04u, 2u, sinkCaps);
                        }
                    }
                }
            }

            if (pdMv >= 9000u && pdMa > 0u) {
                ApplySmb5Limits(&s, pdMa, MAX_FCC_PD_9V_MA, TRUE, s.temp_c);
            } else if (pdMv >= 5000u && pdMa > 0u) {
                ApplySmb5Limits(&s, pdMa, MAX_FCC_5V_MA, FALSE, s.temp_c);
            } else {
                ULONG icl = ComputeNonPdIclMa(&s, collapsedBefore);
                ApplySmb5Limits(&s, icl, (icl >= 2000u) ? MAX_FCC_5V_MA : 2000u, FALSE, s.temp_c);
            }
            EnsureChargingEnabled(&s, miscWritable, &loggedDisable);
            SampleTelemetry(&s);
            s.pd_contract_mv = pdMv;
            s.pd_contract_ma = pdMa;
            s.pd_pdo_count = pdPdos;
        } else {
            if (wasPlugged) {
                wasPlugged = FALSE;
                pdAttempted = FALSE;
                collapsedBefore = FALSE;
                pdMv = 0; pdMa = 0; pdPdos = 0;
                PdPhyDisable();
                DiagLog("unplugged: PDPHY disabled");
            }
            s.pd_state = 0u;
            s.pd_contract_mv = 0u;
            s.pd_contract_ma = 0u;
            s.pd_pdo_count = 0u;
        }

        KeAcquireSpinLock(&g_statusLock, &stIrql);
        RtlCopyMemory(&g_lastStatus, &s, sizeof(s));
        KeReleaseSpinLock(&g_statusLock, stIrql);

        interval.QuadPart = (InterlockedCompareExchange(&g_displayOn, 0, 0) != 0) ? -20000000LL : -300000000LL;
        wst = KeWaitForMultipleObjects(3, waitObjs, WaitAny, Executive, KernelMode, FALSE, &interval, NULL);
        if (wst == STATUS_WAIT_0) {
            break;
        } else if (wst == STATUS_WAIT_1) {
            KeClearEvent(&g_renegEvent);
            pdAttempted = FALSE;
        } else if (wst == STATUS_WAIT_2) {
            KeClearEvent(&g_dispWakeEvent);
        }
    }

    PdPhyDisable();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS ChgCreateClose(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS ChgDeviceControl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG info = 0;
    UNREFERENCED_PARAMETER(Dev);

    if (code == IOCTL_DBY_CHG_STATUS) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(DBY_CHG_STATUS)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            DBY_CHG_STATUS *out = (DBY_CHG_STATUS *)Irp->AssociatedIrp.SystemBuffer;
            KIRQL stIrql;
            KeAcquireSpinLock(&g_statusLock, &stIrql);
            RtlCopyMemory(out, &g_lastStatus, sizeof(DBY_CHG_STATUS));
            KeReleaseSpinLock(&g_statusLock, stIrql);
            SampleTelemetry(out);
            info = sizeof(DBY_CHG_STATUS);
            st = STATUS_SUCCESS;
        }
    } else if (code == IOCTL_DBY_CHG_RENEG) {
        KeSetEvent(&g_renegEvent, IO_NO_INCREMENT, FALSE);
        st = STATUS_SUCCESS;
    }

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static VOID ChgUnload(PDRIVER_OBJECT Drv)
{
    UNICODE_STRING sym = RTL_CONSTANT_STRING(SYM_NAME);
    if (g_dispPwrReg) {
        PoUnregisterPowerSettingCallback(g_dispPwrReg);
        g_dispPwrReg = NULL;
    }
    KeSetEvent(&g_stopEvent, IO_NO_INCREMENT, FALSE);
    if (g_threadObj) {
        KeWaitForSingleObject(g_threadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_threadObj);
        g_threadObj = NULL;
    }
    IoDeleteSymbolicLink(&sym);
    if (Drv->DeviceObject) IoDeleteDevice(Drv->DeviceObject);
    if (g_chn)  { MmUnmapIoSpace(g_chn,  SPMI_CHNLS_SZ); g_chn = NULL; }
    if (g_obs)  { MmUnmapIoSpace(g_obs,  SPMI_OBS_SZ);   g_obs = NULL; }
    if (g_cfg)  { MmUnmapIoSpace(g_cfg,  SPMI_CFG_SZ);   g_cfg = NULL; }
    if (g_core) { MmUnmapIoSpace(g_core, SPMI_CORE_SZ);  g_core = NULL; }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING RegPath)
{
    UNICODE_STRING devName = RTL_CONSTANT_STRING(DEV_NAME);
    UNICODE_STRING symName = RTL_CONSTANT_STRING(SYM_NAME);
    PDEVICE_OBJECT devObj = NULL;
    PHYSICAL_ADDRESS pa;
    HANDLE th = NULL;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(RegPath);

    RtlZeroMemory(&g_lastStatus, sizeof(g_lastStatus));
    KeInitializeSpinLock(&g_spmiLock);
    KeInitializeSpinLock(&g_statusLock);
    KeInitializeEvent(&g_stopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_renegEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_dispWakeEvent, NotificationEvent, FALSE);
    g_displayOn = 1;

    pa.QuadPart = (LONGLONG)SPMI_CORE_PA;  g_core = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CORE_SZ,  PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_CFG_PA;   g_cfg  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CFG_SZ,   PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_OBS_PA;   g_obs  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_OBS_SZ,   PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_CHNLS_PA; g_chn  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CHNLS_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_core || !g_cfg || !g_obs || !g_chn) {
        ChgUnload(Drv);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    st = IoCreateDevice(Drv, 0, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &devObj);
    if (!NT_SUCCESS(st)) { ChgUnload(Drv); return st; }
    st = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(st)) { ChgUnload(Drv); return st; }

    Drv->MajorFunction[IRP_MJ_CREATE] = ChgCreateClose;
    Drv->MajorFunction[IRP_MJ_CLOSE] = ChgCreateClose;
    Drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ChgDeviceControl;
    Drv->DriverUnload = ChgUnload;

    (VOID)PoRegisterPowerSettingCallback(devObj, &DBY_CHG_GUID_CONSOLE_DISPLAY_STATE, ChgDispPowerCb, NULL, &g_dispPwrReg);

    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, ChgMonitorThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_threadObj, NULL);
        ZwClose(th);
    }
    return STATUS_SUCCESS;
}
