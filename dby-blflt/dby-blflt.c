/*
 * dby-blflt.c - Monitor Class Lower Filter for Windows 11 Native Brightness Slider (v2).
 *
 * Intercepts:
 *   1. IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS / QUERY_DISPLAY_BRIGHTNESS / SET_DISPLAY_BRIGHTNESS
 *   2. IRP_MN_QUERY_INTERFACE(GUID_DEVINTERFACE_BRIGHTNESS v1 & v2)
 *   3. Logs first 20 QUERY_INTERFACE GUIDs & IOCTLs to C:\Windows\Temp\dby_blflt_diag.txt
 */
#include <ntddk.h>
#include <initguid.h>
#include <ntstrsafe.h>

DEFINE_GUID(GUID_DEVINTERFACE_BRIGHTNESS,
    0xFDE5BBA4, 0xB3F9, 0x46FB, 0xBD, 0xAA, 0x07, 0x28, 0xCE, 0x31, 0x00, 0xB4);
DEFINE_GUID(GUID_DEVINTERFACE_BRIGHTNESS_2,
    0x148A3C98, 0x0ECD, 0x465A, 0xB6, 0x34, 0xB0, 0x5F, 0x19, 0x5F, 0x77, 0x39);

#define IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS CTL_CODE(FILE_DEVICE_VIDEO, 0x125, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS   CTL_CODE(FILE_DEVICE_VIDEO, 0x126, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS     CTL_CODE(FILE_DEVICE_VIDEO, 0x127, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _DISPLAY_BRIGHTNESS {
    UCHAR ucDisplayPolicy;
    UCHAR ucACBrightness;
    UCHAR ucDCBrightness;
} DISPLAY_BRIGHTNESS, *PDISPLAY_BRIGHTNESS;

#define DXGK_BRIGHTNESS_INTERFACE_VERSION_1 0x01
#define DXGK_BRIGHTNESS_INTERFACE_VERSION_2 0x02

typedef NTSTATUS (*DXGK_BRIGHTNESS_GET_POSSIBLE)(PVOID, ULONG, PUCHAR, PUCHAR);
typedef NTSTATUS (*DXGK_BRIGHTNESS_SET)(PVOID, UCHAR);
typedef NTSTATUS (*DXGK_BRIGHTNESS_GET)(PVOID, PUCHAR);
typedef NTSTATUS (*DXGK_BRIGHTNESS_GET_CAPS)(PVOID, PULONG);
typedef NTSTATUS (*DXGK_BRIGHTNESS_SET_STATE)(PVOID, PULONG);
typedef NTSTATUS (*DXGK_BRIGHTNESS_SET_OPT)(PVOID, ULONG);
typedef NTSTATUS (*DXGK_BRIGHTNESS_GET_RED)(PVOID, PVOID);

typedef struct _DXGK_BRIGHTNESS_INTERFACE {
    USHORT Size; USHORT Version; PVOID Context;
    PINTERFACE_REFERENCE InterfaceReference; PINTERFACE_DEREFERENCE InterfaceDereference;
    DXGK_BRIGHTNESS_GET_POSSIBLE GetPossibleBrightness;
    DXGK_BRIGHTNESS_SET SetBrightness;
    DXGK_BRIGHTNESS_GET GetBrightness;
} DXGK_BRIGHTNESS_INTERFACE, *PDXGK_BRIGHTNESS_INTERFACE;

typedef struct _DXGK_BRIGHTNESS_INTERFACE_2 {
    USHORT Size; USHORT Version; PVOID Context;
    PINTERFACE_REFERENCE InterfaceReference; PINTERFACE_DEREFERENCE InterfaceDereference;
    DXGK_BRIGHTNESS_GET_POSSIBLE GetPossibleBrightness;
    DXGK_BRIGHTNESS_SET SetBrightness;
    DXGK_BRIGHTNESS_GET GetBrightness;
    DXGK_BRIGHTNESS_GET_CAPS GetBrightnessCaps;
    DXGK_BRIGHTNESS_SET_STATE SetBrightnessState;
    DXGK_BRIGHTNESS_SET_OPT SetBacklightOptimization;
    DXGK_BRIGHTNESS_GET_RED GetBacklightReduction;
} DXGK_BRIGHTNESS_INTERFACE_2, *PDXGK_BRIGHTNESS_INTERFACE_2;

#define IOCTL_DBYBL_GET_INFO     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYBL_SET_PERCENT  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _DBY_BL_INFO {
    ULONG chipAddr, chipType, maxLevel, minLevel, curLevel, percent, blOff, rawCtrl;
} DBY_BL_INFO;

typedef struct _FLT_EXT {
    PDEVICE_OBJECT LowerDev;
    UCHAR          CachedBrightness;
    ULONG          LogCount;
} FLT_EXT, *PFLT_EXT;

static VOID BlFltLog(const char *msg)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    CHAR line[192];
    size_t len = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    if (!NT_SUCCESS(RtlStringCbPrintfA(line, sizeof(line), "%s\r\n", msg))) return;
    if (!NT_SUCCESS(RtlStringCbLengthA(line, sizeof(line), &len)) || len == 0) return;

    RtlInitUnicodeString(&path, L"\\SystemRoot\\Temp\\dby_blflt_diag.txt");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH,
                                NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &iosb, line, (ULONG)len, NULL, NULL);
        ZwClose(h);
    }
}

static NTSTATUS CallDbyBacklight(ULONG ioctl, PVOID inBuf, ULONG inLen, PVOID outBuf, ULONG outLen)
{
    UNICODE_STRING devName;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    RtlInitUnicodeString(&devName, L"\\DosDevices\\DbyBacklight");
    InitializeObjectAttributes(&oa, &devName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return st;

    st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &iosb, ioctl, inBuf, inLen, outBuf, outLen);
    ZwClose(h);
    return st;
}

static VOID BlRef(PVOID c) { UNREFERENCED_PARAMETER(c); }
static VOID BlDeref(PVOID c) { UNREFERENCED_PARAMETER(c); }

static NTSTATUS BlGetPossible(PVOID c, ULONG sz, PUCHAR cnt, PUCHAR lvls)
{
    ULONG i;
    UNREFERENCED_PARAMETER(c);
    if (!cnt || !lvls) return STATUS_INVALID_PARAMETER;
    if (sz < 101u) { *cnt = 101u; return STATUS_BUFFER_TOO_SMALL; }
    for (i = 0; i <= 100u; i++) lvls[i] = (UCHAR)i;
    *cnt = 101u;
    BlFltLog("BlGetPossible -> 101 levels");
    return STATUS_SUCCESS;
}

static NTSTATUS BlSet(PVOID ctx, UCHAR b)
{
    PFLT_EXT ext = (PFLT_EXT)ctx;
    ULONG pct = (b < 1u) ? 1u : (b > 100u ? 100u : (ULONG)b);
    if (ext) ext->CachedBrightness = b;
    (VOID)CallDbyBacklight(IOCTL_DBYBL_SET_PERCENT, &pct, sizeof(pct), NULL, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS BlGet(PVOID ctx, PUCHAR b)
{
    PFLT_EXT ext = (PFLT_EXT)ctx;
    DBY_BL_INFO info;
    if (!b) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&info, sizeof(info));
    if (NT_SUCCESS(CallDbyBacklight(IOCTL_DBYBL_GET_INFO, NULL, 0, &info, sizeof(info))) && info.percent <= 100u) {
        *b = (UCHAR)info.percent;
        if (ext) ext->CachedBrightness = *b;
        return STATUS_SUCCESS;
    }
    *b = ext ? ext->CachedBrightness : 65u;
    return STATUS_SUCCESS;
}

static NTSTATUS BlGetCaps(PVOID c, PULONG caps) { UNREFERENCED_PARAMETER(c); if (caps) *caps = 1u; return STATUS_SUCCESS; }
static NTSTATUS BlSetState(PVOID c, PULONG st) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(st); return STATUS_SUCCESS; }
static NTSTATUS BlSetOpt(PVOID c, ULONG opt) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(opt); return STATUS_SUCCESS; }
static NTSTATUS BlGetRed(PVOID c, PVOID info) { UNREFERENCED_PARAMETER(c); if (info) RtlZeroMemory(info, 8); return STATUS_SUCCESS; }

static NTSTATUS FltPassThrough(PDEVICE_OBJECT dev, PIRP irp)
{
    PFLT_EXT ext = (PFLT_EXT)dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(ext->LowerDev, irp);
}

static NTSTATUS FltIoctl(PDEVICE_OBJECT dev, PIRP irp)
{
    PFLT_EXT ext = (PFLT_EXT)dev->DeviceExtension;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sl->Parameters.DeviceIoControl.IoControlCode;
    ULONG outLen = sl->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG inLen  = sl->Parameters.DeviceIoControl.InputBufferLength;

    if (ext->LogCount < 25u) {
        CHAR m[96];
        ext->LogCount++;
        RtlStringCbPrintfA(m, sizeof(m), "IOCTL mj=%u code=0x%08X in=%lu out=%lu", sl->MajorFunction, code, inLen, outLen);
        BlFltLog(m);
    }

    if (code == IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS) {
        if (outLen < 101u || !irp->AssociatedIrp.SystemBuffer) {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            irp->IoStatus.Information = 101u;
        } else {
            PUCHAR p = (PUCHAR)irp->AssociatedIrp.SystemBuffer;
            ULONG i;
            for (i = 0; i <= 100u; i++) p[i] = (UCHAR)i;
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = 101u;
            BlFltLog("Handled IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS");
        }
        {
            NTSTATUS st = irp->IoStatus.Status;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
    }
    if (code == IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS) {
        if (outLen < sizeof(DISPLAY_BRIGHTNESS) || !irp->AssociatedIrp.SystemBuffer) {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            irp->IoStatus.Information = sizeof(DISPLAY_BRIGHTNESS);
        } else {
            PDISPLAY_BRIGHTNESS db = (PDISPLAY_BRIGHTNESS)irp->AssociatedIrp.SystemBuffer;
            UCHAR cur = 65u;
            (VOID)BlGet(ext, &cur);
            db->ucDisplayPolicy = 3u; /* AC | DC */
            db->ucACBrightness  = cur;
            db->ucDCBrightness  = cur;
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = sizeof(DISPLAY_BRIGHTNESS);
            BlFltLog("Handled IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS");
        }
        {
            NTSTATUS st = irp->IoStatus.Status;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
    }
    if (code == IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS) {
        if (inLen < sizeof(DISPLAY_BRIGHTNESS) || !irp->AssociatedIrp.SystemBuffer) {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            irp->IoStatus.Information = 0;
        } else {
            PDISPLAY_BRIGHTNESS db = (PDISPLAY_BRIGHTNESS)irp->AssociatedIrp.SystemBuffer;
            UCHAR target = (db->ucDisplayPolicy & 1u) ? db->ucACBrightness : db->ucDCBrightness;
            (VOID)BlSet(ext, target);
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = 0;
            BlFltLog("Handled IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS");
        }
        {
            NTSTATUS st = irp->IoStatus.Status;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
    }

    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(ext->LowerDev, irp);
}

static NTSTATUS FltPnp(PDEVICE_OBJECT dev, PIRP irp)
{
    PFLT_EXT ext = (PFLT_EXT)dev->DeviceExtension;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);

    if (sl->MinorFunction == IRP_MN_QUERY_INTERFACE && sl->Parameters.QueryInterface.InterfaceType) {
        const GUID *g = sl->Parameters.QueryInterface.InterfaceType;
        if (ext->LogCount < 25u) {
            CHAR m[128];
            ext->LogCount++;
            RtlStringCbPrintfA(m, sizeof(m), "QI {%08X-%04X-%04X-%02X%02X} v=%u sz=%u",
                               g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1],
                               sl->Parameters.QueryInterface.Version, sl->Parameters.QueryInterface.Size);
            BlFltLog(m);
        }
        if (IsEqualGUID(g, &GUID_DEVINTERFACE_BRIGHTNESS) &&
            sl->Parameters.QueryInterface.Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE) &&
            sl->Parameters.QueryInterface.Interface) {
            PDXGK_BRIGHTNESS_INTERFACE bi = (PDXGK_BRIGHTNESS_INTERFACE)sl->Parameters.QueryInterface.Interface;
            bi->Size = sizeof(DXGK_BRIGHTNESS_INTERFACE);
            bi->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
            bi->Context = ext;
            bi->InterfaceReference = BlRef;
            bi->InterfaceDereference = BlDeref;
            bi->GetPossibleBrightness = BlGetPossible;
            bi->SetBrightness = BlSet;
            bi->GetBrightness = BlGet;
            BlFltLog("Provided DXGK_BRIGHTNESS_INTERFACE v1!");
            irp->IoStatus.Status = STATUS_SUCCESS;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_SUCCESS;
        }
        if (IsEqualGUID(g, &GUID_DEVINTERFACE_BRIGHTNESS_2) &&
            sl->Parameters.QueryInterface.Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE_2) &&
            sl->Parameters.QueryInterface.Interface) {
            PDXGK_BRIGHTNESS_INTERFACE_2 bi2 = (PDXGK_BRIGHTNESS_INTERFACE_2)sl->Parameters.QueryInterface.Interface;
            bi2->Size = sizeof(DXGK_BRIGHTNESS_INTERFACE_2);
            bi2->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
            bi2->Context = ext;
            bi2->InterfaceReference = BlRef;
            bi2->InterfaceDereference = BlDeref;
            bi2->GetPossibleBrightness = BlGetPossible;
            bi2->SetBrightness = BlSet;
            bi2->GetBrightness = BlGet;
            bi2->GetBrightnessCaps = BlGetCaps;
            bi2->SetBrightnessState = BlSetState;
            bi2->SetBacklightOptimization = BlSetOpt;
            bi2->GetBacklightReduction = BlGetRed;
            BlFltLog("Provided DXGK_BRIGHTNESS_INTERFACE_2 v2!");
            irp->IoStatus.Status = STATUS_SUCCESS;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_SUCCESS;
        }
    }

    if (sl->MinorFunction == IRP_MN_REMOVE_DEVICE) {
        NTSTATUS st;
        IoSkipCurrentIrpStackLocation(irp);
        st = IoCallDriver(ext->LowerDev, irp);
        IoDetachDevice(ext->LowerDev);
        IoDeleteDevice(dev);
        return st;
    }

    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(ext->LowerDev, irp);
}

static NTSTATUS FltPower(PDEVICE_OBJECT dev, PIRP irp)
{
    PFLT_EXT ext = (PFLT_EXT)dev->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(ext->LowerDev, irp);
}

static NTSTATUS FltAddDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT fdo = NULL;
    PFLT_EXT ext;
    NTSTATUS st;

    st = IoCreateDevice(drv, sizeof(FLT_EXT), NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(st)) return st;

    ext = (PFLT_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(*ext));
    ext->CachedBrightness = 65u;
    ext->LowerDev = IoAttachDeviceToDeviceStack(fdo, pdo);
    if (!ext->LowerDev) { IoDeleteDevice(fdo); return STATUS_NO_SUCH_DEVICE; }

    fdo->DeviceType = ext->LowerDev->DeviceType;
    fdo->Characteristics = ext->LowerDev->Characteristics;
    fdo->Flags |= (ext->LowerDev->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE));
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    BlFltLog("v2 AddDevice attached below monitor.sys");
    return STATUS_SUCCESS;
}

static VOID FltUnload(PDRIVER_OBJECT drv) { UNREFERENCED_PARAMETER(drv); }

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING regPath)
{
    ULONG i;
    UNREFERENCED_PARAMETER(regPath);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) drv->MajorFunction[i] = FltPassThrough;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL]          = FltIoctl;
    drv->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = FltIoctl;
    drv->MajorFunction[IRP_MJ_PNP]                     = FltPnp;
    drv->MajorFunction[IRP_MJ_POWER]                   = FltPower;
    drv->DriverExtension->AddDevice                    = FltAddDevice;
    drv->DriverUnload                                  = FltUnload;
    return STATUS_SUCCESS;
}
