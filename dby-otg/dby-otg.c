/*
 * dby-otg.c - Huawei MatePad 11 (DBY-W09, SM8250) PM8150B Type-C DRP & OTG Hot-Plug Driver.
 *
 * Keeps PM8150B Type-C port in DRP/Try.Snk (0x10) after Windows boots so passive USB
 * peripherals (mouse, keyboard, flash drives, docks) hot-plug cleanly even after an
 * empty-port boot or unplug/replug, while strictly preserving charger anti-backfeed
 * interlocks (USBIN_RT_STS 0x1310 bit 4 and TYPEC_MISC_STATUS 0x150B VBUS_ERROR bit 4).
 *
 * Register map verified directly against DBY-W09 UEFI probes (r14-r46) & Huawei Kona kernel:
 *   - SPMI Arbiter v5: Core 0x0C440000, Config 0x0C40A000, Channels 0x0C600000, Observer 0x0E600000
 *   - PM8150B (SID 2):
 *       0x1140 VBUS_CMD_OTG      (bit0 = OTG_EN)
 *       0x1310 USBIN_RT_STS      (bit4 = external charger / USBIN detected)
 *       0x150A TYPEC_SM_STATUS   (bit5 = vSafe5V, bit6 = vSafe0V)
 *       0x150B TYPEC_MISC_STATUS (bit0 = CC_ATTACHED, bit1 = SOURCE_MODE, bit3 = VBUS_DETECT, bit4 = VBUS_ERROR)
 *       0x1544 TYPEC_MODE_CFG    (0x01 = DISABLE, 0x02 = SINK_ONLY, 0x10 = DRP/TRY_SINK)
 */
#include <ntddk.h>
#include <ntstrsafe.h>

#define DEV_NAME    L"\\Device\\DbyOtg"
#define SYM_NAME    L"\\DosDevices\\DbyOtg"

#define IOCTL_DBY_OTG_STATUS  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBY_OTG_DRP     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBY_OTG_ON      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBY_OTG_OFF     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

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
#define REG_CMD_OTG      0x1140u
#define REG_OTG_ILIM     0x1152u
#define REG_USBIN_STS    0x1310u
#define REG_TYPEC_SM     0x150Au
#define REG_TYPEC_MISC   0x150Bu
#define REG_TYPEC_MODE   0x1544u

#define TYPEC_ROLE_MASK  0x1Fu
#define TYPEC_DISABLE    0x01u
#define TYPEC_SINK_ONLY  0x02u
#define TYPEC_TRY_SINK   0x10u

#define SM_VSAFE5V       (1u << 5)
#define MISC_CC_ATTACHED (1u << 0)
#define MISC_SOURCE_MODE (1u << 1)
#define MISC_VBUS_DETECT (1u << 3)
#define MISC_VBUS_ERROR  (1u << 4)
#define USBIN_PLUGIN     (1u << 4)

typedef struct _DBY_OTG_STATUS {
    UCHAR mode_cfg;
    UCHAR sm_sts;
    UCHAR misc_sts;
    UCHAR usbin_sts;
    UCHAR cmd_otg;
    UCHAR apid_ok;
    UCHAR reserved[2];
} DBY_OTG_STATUS;

static PUCHAR g_core = NULL;
static PUCHAR g_cfg  = NULL;
static PUCHAR g_obs  = NULL;
static PUCHAR g_chn  = NULL;
static KSPIN_LOCK g_spmiLock;
static BOOLEAN g_weEnabledOtg = FALSE;
static KEVENT g_stopEvent;
static KEVENT g_dispWakeEvent;
static PVOID g_threadObj = NULL;
static PVOID g_dispPwrReg = NULL;
static volatile LONG g_displayOn = 1;

static const GUID DBY_OTG_GUID_CONSOLE_DISPLAY_STATE = {
    0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 }
};

static NTSTATUS OtgDispPowerCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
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
    CHAR buf[256];
    SIZE_T len = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    while (line[len] && len < sizeof(buf) - 3) { buf[len] = line[len]; len++; }
    buf[len++] = '\r'; buf[len++] = '\n';
    RtlInitUnicodeString(&us, L"\\SystemRoot\\Temp\\dby_otg_diag.txt");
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

static LONG SpmiFindApid(USHORT ppid, BOOLEAN needWriteOwner)
{
    ULONG count, n;
    LONG firstMatch = -1;

    if (!g_core || !g_cfg) return -1;
    count = Rd32(g_core, 0x04) & 0x7FFu;
    if (count == 0 || count > SPMI_MAX_APIDS) count = SPMI_MAX_APIDS;

    for (n = 0; n < count && (0x900u + 4u * n) < SPMI_CORE_SZ; n++) {
        ULONG map = Rd32(g_core, 0x900u + 4u * n);
        if (!map || (((map >> 8) & 0xFFFu) != ppid)) continue;
        if (firstMatch < 0) firstMatch = (LONG)n;
        if ((0x700u + 4u * n) < SPMI_CFG_SZ) {
            ULONG owner = Rd32(g_cfg, 0x700u + 4u * n) & 0x7u;
            if (owner == 0u) return (LONG)n;  /* Apps EE owner */
        }
    }
    return needWriteOwner ? -1 : firstMatch;
}

static NTSTATUS SpmiReadByte(USHORT addr, UCHAR *val)
{
    LONG apid = SpmiFindApid((USHORT)((PM8150B_SID << 8) | (addr >> 8)), FALSE);
    ULONG off, st = 0, t;

    if (apid < 0 || !g_obs) return STATUS_NOT_FOUND;
    off = 0x80u * (ULONG)apid;
    if (off + 0x20u > SPMI_OBS_SZ) return STATUS_BUFFER_OVERFLOW;
    Wr32(g_obs, off + 0x00u, (1u << 27) | ((addr & 0xFFu) << 4));  /* EXT_READL = 1 */
    for (t = 0; t < 1000u; t++) {
        st = Rd32(g_obs, off + 0x08u);
        if (st & 1u) break;
        KeStallExecutionProcessor(1);
    }
    if (!(st & 1u) || (st & 0xEu)) return STATUS_IO_DEVICE_ERROR;
    *val = (UCHAR)(Rd32(g_obs, off + 0x18u) & 0xFFu);
    return STATUS_SUCCESS;
}

static NTSTATUS SpmiWriteByte(USHORT addr, UCHAR val)
{
    LONG apid = SpmiFindApid((USHORT)((PM8150B_SID << 8) | (addr >> 8)), TRUE);
    ULONG off, st = 0, t;

    if (apid < 0 || !g_chn) return STATUS_NOT_FOUND;
    off = 0x10000u * (ULONG)apid;
    if (off + 0x20u > SPMI_CHNLS_SZ) return STATUS_BUFFER_OVERFLOW;
    Wr32(g_chn, off + 0x10u, (ULONG)val);
    Wr32(g_chn, off + 0x00u, (0u << 27) | ((addr & 0xFFu) << 4));  /* EXT_WRITEL = 0 */
    for (t = 0; t < 1000u; t++) {
        st = Rd32(g_chn, off + 0x08u);
        if (st & 1u) break;
        KeStallExecutionProcessor(1);
    }
    if (!(st & 1u) || (st & 0xEu)) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

static BOOLEAN SampleStatus(DBY_OTG_STATUS *out)
{
    NTSTATUS s1, s2, s3, s4, s5;
    RtlZeroMemory(out, sizeof(*out));
    s1 = SpmiReadByte(REG_TYPEC_MODE, &out->mode_cfg);
    s2 = SpmiReadByte(REG_TYPEC_SM,   &out->sm_sts);
    s3 = SpmiReadByte(REG_TYPEC_MISC, &out->misc_sts);
    s4 = SpmiReadByte(REG_USBIN_STS,  &out->usbin_sts);
    s5 = SpmiReadByte(REG_CMD_OTG,    &out->cmd_otg);
    out->apid_ok = (NT_SUCCESS(s1) && NT_SUCCESS(s2) && NT_SUCCESS(s3) &&
                    NT_SUCCESS(s4) && NT_SUCCESS(s5)) ? 1u : 0u;
    return out->apid_ok != 0;
}

static NTSTATUS EnsureDrpLocked(BOOLEAN logChange, CHAR *logBuf, SIZE_T logSz)
{
    DBY_OTG_STATUS s;
    NTSTATUS st;
    UCHAR role, base;

    if (!SampleStatus(&s)) return STATUS_IO_DEVICE_ERROR;

    /* Never touch role or OTG when external charger or VBUS error is present */
    if ((s.usbin_sts & USBIN_PLUGIN) || (s.misc_sts & (MISC_VBUS_DETECT | MISC_VBUS_ERROR))) {
        if (g_weEnabledOtg) {
            (VOID)SpmiWriteByte(REG_CMD_OTG, 0x00u);
            g_weEnabledOtg = FALSE;
        }
        return STATUS_SUCCESS;
    }

    role = s.mode_cfg & TYPEC_ROLE_MASK;
    base = s.mode_cfg & (UCHAR)(~TYPEC_ROLE_MASK);

    /* If detached and hardware reverted to SinkOnly/Disabled, re-arm DRP/Try.Snk */
    if (!(s.misc_sts & MISC_CC_ATTACHED)) {
        if (g_weEnabledOtg) {
            (VOID)SpmiWriteByte(REG_CMD_OTG, 0x00u);
            g_weEnabledOtg = FALSE;
        }
        if (role != TYPEC_TRY_SINK) {
            st = SpmiWriteByte(REG_TYPEC_MODE, (UCHAR)(base | TYPEC_DISABLE));
            if (!NT_SUCCESS(st)) return st;
            KeStallExecutionProcessor(5000);
            st = SpmiWriteByte(REG_TYPEC_MODE, (UCHAR)(base | TYPEC_TRY_SINK));
            if (!NT_SUCCESS(st)) return st;
            if (logChange && logBuf) {
                UCHAR after = 0;
                (VOID)SpmiReadByte(REG_TYPEC_MODE, &after);
                RtlStringCbPrintfA(logBuf, logSz,
                    "re-armed DRP: MODE 0x%02X->0x%02X SM=0x%02X MISC=0x%02X USBIN=0x%02X OTG=0x%02X",
                    s.mode_cfg, after, s.sm_sts, s.misc_sts, s.usbin_sts, s.cmd_otg);
            }
        }
        return STATUS_SUCCESS;
    }

    /* Attached as Source without vSafe5V: safely assert OTG_EN */
    if ((s.misc_sts & MISC_SOURCE_MODE) && !(s.sm_sts & SM_VSAFE5V) && !(s.cmd_otg & 1u)) {
        st = SpmiWriteByte(REG_CMD_OTG, 0x01u);
        if (NT_SUCCESS(st)) {
            g_weEnabledOtg = TRUE;
            if (logChange && logBuf) {
                RtlStringCbPrintfA(logBuf, logSz,
                    "attached SRC without 5V -> OTG_EN=1 (SM=0x%02X MISC=0x%02X)",
                    s.sm_sts, s.misc_sts);
            }
        }
        return st;
    }

    return STATUS_SUCCESS;
}

static VOID OtgMonitorThread(PVOID ctx)
{
    LARGE_INTEGER interval;
    BOOLEAN first = TRUE;
    UNREFERENCED_PARAMETER(ctx);

    interval.QuadPart = -20000000LL; /* 2 seconds */
    for (;;) {
        CHAR msg[160] = { 0 };
        KIRQL oldIrql;

        if (first) {
            DBY_OTG_STATUS s;
            KeAcquireSpinLock(&g_spmiLock, &oldIrql);
            if (first) {
                UCHAR ilim = 0;
                if (NT_SUCCESS(SpmiReadByte(REG_OTG_ILIM, &ilim))) {
                    /* Set OTG current limit >= 1.5 A (bits [2:0] = 3) for wired keyboards/hubs */
                    if ((ilim & 0x07u) < 3u) {
                        (VOID)SpmiWriteByte(REG_OTG_ILIM, (UCHAR)((ilim & 0xF8u) | 3u));
                    }
                }
            }
            SampleStatus(&s);
            KeReleaseSpinLock(&g_spmiLock, oldIrql);
            RtlStringCbPrintfA(msg, sizeof(msg),
                "boot: apid_ok=%u MODE=0x%02X SM=0x%02X MISC=0x%02X USBIN=0x%02X OTG=0x%02X",
                s.apid_ok, s.mode_cfg, s.sm_sts, s.misc_sts, s.usbin_sts, s.cmd_otg);
            DiagLog(msg);
            msg[0] = 0;
            first = FALSE;
        }

        KeAcquireSpinLock(&g_spmiLock, &oldIrql);
        (VOID)EnsureDrpLocked(TRUE, msg, sizeof(msg));
        KeReleaseSpinLock(&g_spmiLock, oldIrql);
        if (msg[0]) DiagLog(msg);

        {
            PVOID waitObjs[2] = { &g_stopEvent, &g_dispWakeEvent };
            NTSTATUS wst;
            interval.QuadPart = (InterlockedCompareExchange(&g_displayOn, 0, 0) != 0) ? -20000000LL : -300000000LL;
            wst = KeWaitForMultipleObjects(2, waitObjs, WaitAny, Executive, KernelMode, FALSE, &interval, NULL);
            if (wst == STATUS_WAIT_0) {
                break;
            } else if (wst == STATUS_WAIT_1) {
                KeClearEvent(&g_dispWakeEvent);
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS OtgCreateClose(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS OtgDeviceControl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG info = 0;
    KIRQL oldIrql;
    UNREFERENCED_PARAMETER(Dev);

    KeAcquireSpinLock(&g_spmiLock, &oldIrql);
    if (code == IOCTL_DBY_OTG_STATUS) {
        if (sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(DBY_OTG_STATUS)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            DBY_OTG_STATUS *out = (DBY_OTG_STATUS *)Irp->AssociatedIrp.SystemBuffer;
            st = SampleStatus(out) ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
            info = sizeof(*out);
        }
    } else if (code == IOCTL_DBY_OTG_DRP) {
        st = EnsureDrpLocked(FALSE, NULL, 0);
    } else if (code == IOCTL_DBY_OTG_ON) {
        DBY_OTG_STATUS s;
        if (!SampleStatus(&s)) {
            st = STATUS_IO_DEVICE_ERROR;
        } else if ((s.usbin_sts & USBIN_PLUGIN) || (s.misc_sts & (MISC_VBUS_DETECT | MISC_VBUS_ERROR))) {
            st = STATUS_DEVICE_BUSY;
        } else {
            st = SpmiWriteByte(REG_CMD_OTG, 0x01u);
            if (NT_SUCCESS(st)) g_weEnabledOtg = TRUE;
        }
    } else if (code == IOCTL_DBY_OTG_OFF) {
        st = SpmiWriteByte(REG_CMD_OTG, 0x00u);
        if (NT_SUCCESS(st)) g_weEnabledOtg = FALSE;
    }
    KeReleaseSpinLock(&g_spmiLock, oldIrql);

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static VOID OtgUnload(PDRIVER_OBJECT Drv)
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

    KeInitializeSpinLock(&g_spmiLock);
    KeInitializeEvent(&g_stopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_dispWakeEvent, NotificationEvent, FALSE);
    g_displayOn = 1;

    pa.QuadPart = (LONGLONG)SPMI_CORE_PA;  g_core = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CORE_SZ,  PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_CFG_PA;   g_cfg  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CFG_SZ,   PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_OBS_PA;   g_obs  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_OBS_SZ,   PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)SPMI_CHNLS_PA; g_chn  = (PUCHAR)MmMapIoSpaceEx(pa, SPMI_CHNLS_SZ, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_core || !g_cfg || !g_obs || !g_chn) {
        OtgUnload(Drv);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    st = IoCreateDevice(Drv, 0, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &devObj);
    if (!NT_SUCCESS(st)) { OtgUnload(Drv); return st; }
    st = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(st)) { OtgUnload(Drv); return st; }

    Drv->MajorFunction[IRP_MJ_CREATE] = OtgCreateClose;
    Drv->MajorFunction[IRP_MJ_CLOSE] = OtgCreateClose;
    Drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = OtgDeviceControl;
    Drv->DriverUnload = OtgUnload;

    (VOID)PoRegisterPowerSettingCallback(devObj, &DBY_OTG_GUID_CONSOLE_DISPLAY_STATE, OtgDispPowerCb, NULL, &g_dispPwrReg);

    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, OtgMonitorThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_threadObj, NULL);
        ZwClose(th);
    }
    return STATUS_SUCCESS;
}
