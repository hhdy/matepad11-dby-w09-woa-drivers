/*
 * dbygpu_irq.c - Minimal WDM PnP System driver for ACPI\DBYG0332.
 * Connects SM8250 Adreno 650 KGSL hardware interrupt (GIC_SPI 300 / GSIV 332),
 * acknowledges RBBM_INT_0_STATUS BIT(20) (CP_CACHE_FLUSH_TS) at DIRQL,
 * and signals dbygpu.sys via \Callback\DbyGpuIrqNotify at DISPATCH_LEVEL.
 */
#include <ntddk.h>

#if defined(_M_ARM64)
#define GirqDsbSy() __dsb(0xF)
#else
#define GirqDsbSy() KeMemoryBarrier()
#endif

#define DBY_GPU_PA                    0x03D00000ull
#define DBY_GPU_MMIO_LEN              0x10000u
#define DBY_RBBM_INT_CLEAR_CMD        0x0037u
#define DBY_RBBM_INT_0_MASK           0x0038u
#define DBY_RBBM_INT_0_STATUS         0x0201u
#define DBY_RBBM_INT_CP_SW            0x00000100u
#define DBY_RBBM_INT_CP_CACHE_FLUSH   0x00100000u
#define DBY_RBBM_INT_ANY_MASK         (DBY_RBBM_INT_CP_CACHE_FLUSH | DBY_RBBM_INT_CP_SW)

typedef struct _GIRQ_DEV {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    PKINTERRUPT InterruptObj;
    PUCHAR GpuMmio;
    KDPC Dpc;
    PCALLBACK_OBJECT NotifyCb;
    PCALLBACK_OBJECT CtrlCb;
    PVOID CtrlReg;
    volatile LONG GpuArmed;
    volatile LONG IrqCount;
} GIRQ_DEV;

static VOID GirqCtrlCallback(PVOID Context, PVOID Arg1, PVOID Arg2)
{
    GIRQ_DEV *dev = (GIRQ_DEV *)Context;
    ULONG_PTR cmd = (ULONG_PTR)Arg1;
    UNREFERENCED_PARAMETER(Arg2);
    if (dev == NULL) {
        return;
    }
    if (cmd == 1u) {
        InterlockedExchange(&dev->GpuArmed, 1);
    } else if (cmd == 0u) {
        InterlockedExchange(&dev->GpuArmed, 0);
    } else if (cmd == 3u) {
        if (dev->InterruptObj != NULL && dev->CtrlCb != NULL) {
            ExNotifyCallback(dev->CtrlCb, (PVOID)(ULONG_PTR)2u, NULL);
        }
    }
}

static VOID GirqDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SysArg1, PVOID SysArg2)
{
    GIRQ_DEV *dev = (GIRQ_DEV *)DeferredContext;
    LONG cnt;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SysArg1);
    UNREFERENCED_PARAMETER(SysArg2);
    if (dev == NULL) {
        return;
    }
    cnt = InterlockedIncrement(&dev->IrqCount);
    if (dev->NotifyCb != NULL) {
        ExNotifyCallback(dev->NotifyCb, (PVOID)(ULONG_PTR)cnt, NULL);
    }
}

static BOOLEAN GirqIsr(PKINTERRUPT Interrupt, PVOID ServiceContext)
{
    GIRQ_DEV *dev = (GIRQ_DEV *)ServiceContext;
    ULONG status, pass;
    BOOLEAN hit = FALSE;
    UNREFERENCED_PARAMETER(Interrupt);

    if (dev == NULL || dev->GpuMmio == NULL) {
        return FALSE;
    }
    /* One-shot mask-before-clear + drain loop + DSB barrier.
     * On an Exclusive level-triggered GIC_SPI 300, returning FALSE causes Windows ARM64 HAL
     * to permanently disable SPI 300 in GICD_ICENABLER (mirrors Adreno740-KMD hw.c:3966-4025). */
    for (pass = 0u; pass < 8u; pass++) {
        status = READ_REGISTER_ULONG((volatile ULONG *)(dev->GpuMmio + DBY_RBBM_INT_0_STATUS * 4u));
        if ((status & DBY_RBBM_INT_ANY_MASK) == 0u) {
            break;
        }
        /* Mask before clearing level-triggered source so no re-entry storm occurs. */
        WRITE_REGISTER_ULONG((volatile ULONG *)(dev->GpuMmio + DBY_RBBM_INT_0_MASK * 4u), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dev->GpuMmio + DBY_RBBM_INT_CLEAR_CMD * 4u),
                             status & DBY_RBBM_INT_ANY_MASK);
        GirqDsbSy();
        hit = TRUE;
    }
    if (hit) {
        KeInsertQueueDpc(&dev->Dpc, NULL, NULL);
        return TRUE;
    }
    /* Still claim the interrupt if armed/exclusive to prevent HAL storm-disable of SPI 300. */
    if (InterlockedCompareExchange(&dev->GpuArmed, 0, 0) != 0) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(dev->GpuMmio + DBY_RBBM_INT_0_MASK * 4u), 0u);
        WRITE_REGISTER_ULONG((volatile ULONG *)(dev->GpuMmio + DBY_RBBM_INT_CLEAR_CMD * 4u),
                             DBY_RBBM_INT_ANY_MASK);
        GirqDsbSy();
        return TRUE;
    }
    return TRUE;
}

static NTSTATUS GirqSyncComp(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(DevObj);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS GirqSendDownSync(PDEVICE_OBJECT Lower, PIRP Irp)
{
    KEVENT ev;
    NTSTATUS st;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, GirqSyncComp, &ev, TRUE, TRUE, TRUE);
    st = IoCallDriver(Lower, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    return st;
}

static VOID GirqCleanupResources(GIRQ_DEV *dev)
{
    InterlockedExchange(&dev->GpuArmed, 0);
    if (dev->CtrlReg != NULL) {
        ExUnregisterCallback(dev->CtrlReg);
        dev->CtrlReg = NULL;
    }
    if (dev->InterruptObj != NULL) {
        IO_DISCONNECT_INTERRUPT_PARAMETERS dp;
        RtlZeroMemory(&dp, sizeof(dp));
        dp.Version = CONNECT_FULLY_SPECIFIED;
        dp.ConnectionContext.InterruptObject = dev->InterruptObj;
        IoDisconnectInterruptEx(&dp);
        dev->InterruptObj = NULL;
    }
    if (dev->GpuMmio != NULL) {
        MmUnmapIoSpace(dev->GpuMmio, DBY_GPU_MMIO_LEN);
        dev->GpuMmio = NULL;
    }
    if (dev->NotifyCb != NULL) {
        ObDereferenceObject(dev->NotifyCb);
        dev->NotifyCb = NULL;
    }
    if (dev->CtrlCb != NULL) {
        ObDereferenceObject(dev->CtrlCb);
        dev->CtrlCb = NULL;
    }
}

static NTSTATUS GirqStartDevice(GIRQ_DEV *dev, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST tr = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR irqDesc = NULL;
    PHYSICAL_ADDRESS pa;
    IO_CONNECT_INTERRUPT_PARAMETERS cp;
    UNICODE_STRING uNotify, uCtrl;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS st;

    st = GirqSendDownSync(dev->Lower, Irp);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    if (tr != NULL && tr->Count > 0u) {
        PCM_PARTIAL_RESOURCE_LIST prl = &tr->List[0].PartialResourceList;
        ULONG i;
        for (i = 0; i < prl->Count; i++) {
            if (prl->PartialDescriptors[i].Type == CmResourceTypeInterrupt) {
                irqDesc = &prl->PartialDescriptors[i];
                break;
            }
        }
    }
    if (irqDesc == NULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    pa.QuadPart = (LONGLONG)DBY_GPU_PA;
    dev->GpuMmio = (PUCHAR)MmMapIoSpaceEx(pa, DBY_GPU_MMIO_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (dev->GpuMmio == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlInitUnicodeString(&uNotify, L"\\Callback\\DbyGpuIrqNotify");
    InitializeObjectAttributes(&oa, &uNotify, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    st = ExCreateCallback(&dev->NotifyCb, &oa, TRUE, TRUE);
    if (!NT_SUCCESS(st)) {
        GirqCleanupResources(dev);
        return st;
    }

    RtlInitUnicodeString(&uCtrl, L"\\Callback\\DbyGpuIrqCtrl");
    InitializeObjectAttributes(&oa, &uCtrl, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    st = ExCreateCallback(&dev->CtrlCb, &oa, TRUE, TRUE);
    if (!NT_SUCCESS(st)) {
        GirqCleanupResources(dev);
        return st;
    }
    dev->CtrlReg = ExRegisterCallback(dev->CtrlCb, GirqCtrlCallback, dev);

    RtlZeroMemory(&cp, sizeof(cp));
    cp.Version = CONNECT_FULLY_SPECIFIED;
    cp.FullySpecified.PhysicalDeviceObject = dev->Lower;
    cp.FullySpecified.InterruptObject = &dev->InterruptObj;
    cp.FullySpecified.ServiceRoutine = GirqIsr;
    cp.FullySpecified.ServiceContext = dev;
    cp.FullySpecified.SpinLock = NULL;
    cp.FullySpecified.SynchronizeIrql = (KIRQL)irqDesc->u.Interrupt.Level;
    cp.FullySpecified.FloatingSave = FALSE;
    cp.FullySpecified.ShareVector = (BOOLEAN)(irqDesc->ShareDisposition == CmResourceShareShared);
    cp.FullySpecified.Vector = irqDesc->u.Interrupt.Vector;
    cp.FullySpecified.Irql = (KIRQL)irqDesc->u.Interrupt.Level;
    cp.FullySpecified.InterruptMode = (irqDesc->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
    cp.FullySpecified.ProcessorEnableMask = irqDesc->u.Interrupt.Affinity;

    st = IoConnectInterruptEx(&cp);
    if (!NT_SUCCESS(st)) {
        GirqCleanupResources(dev);
        return st;
    }

    ExNotifyCallback(dev->CtrlCb, (PVOID)(ULONG_PTR)2u, NULL);
    return STATUS_SUCCESS;
}

static NTSTATUS GirqPnp(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    GIRQ_DEV *dev = (GIRQ_DEV *)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        st = GirqStartDevice(dev, Irp);
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        GirqCleanupResources(dev);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(dev->Lower, Irp);
    case IRP_MN_REMOVE_DEVICE:
        GirqCleanupResources(dev);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(dev->Lower, Irp);
        IoDetachDevice(dev->Lower);
        IoDeleteDevice(DevObj);
        return st;
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(dev->Lower, Irp);
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(dev->Lower, Irp);
    }
}

static NTSTATUS GirqPower(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    GIRQ_DEV *dev = (GIRQ_DEV *)DevObj->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(dev->Lower, Irp);
}

static NTSTATUS GirqDefault(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DevObj);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS GirqAddDevice(PDRIVER_OBJECT Driver, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT fdo = NULL;
    GIRQ_DEV *dev;
    NTSTATUS st;

    st = IoCreateDevice(Driver, sizeof(GIRQ_DEV), NULL, FILE_DEVICE_UNKNOWN,
                        FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    dev = (GIRQ_DEV *)fdo->DeviceExtension;
    RtlZeroMemory(dev, sizeof(*dev));
    dev->Self = fdo;
    KeInitializeDpc(&dev->Dpc, GirqDpc, dev);
    dev->Lower = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (dev->Lower == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    fdo->Flags |= DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID GirqUnload(PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegPath)
{
    ULONG i;
    UNREFERENCED_PARAMETER(RegPath);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) {
        Driver->MajorFunction[i] = GirqDefault;
    }
    Driver->MajorFunction[IRP_MJ_PNP] = GirqPnp;
    Driver->MajorFunction[IRP_MJ_POWER] = GirqPower;
    Driver->DriverExtension->AddDevice = GirqAddDevice;
    Driver->DriverUnload = GirqUnload;
    return STATUS_SUCCESS;
}
