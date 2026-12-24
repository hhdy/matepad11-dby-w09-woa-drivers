/* DBY-W09: ACPI DBYG0332 owns GSIV 332. The display devnode is ROOT\ELISHGPU.
 * The bridge masks and acknowledges CP_SW / CACHE_FLUSH_TS in its own ISR.
 * A notification is a wakeup only, never proof that a fence has completed. */
#pragma once
typedef struct _KONA_IRQ {
    PCALLBACK_OBJECT Notify, Ctrl;
    PVOID NotifyReg, CtrlReg;
    volatile LONG Online;
    BOOLEAN Armed;
} KONA_IRQ;

static VOID KonaBridgeCtrl(PVOID context, PVOID cmd, PVOID unused)
{
    KONA_IRQ *irq = (KONA_IRQ *)context;
    UNREFERENCED_PARAMETER(unused);
    if ((ULONG_PTR)cmd == 2u) InterlockedExchange(&irq->Online, 1);
}

static VOID KonaBridgeRelease(KONA_IRQ *irq)
{
    if (irq->NotifyReg) ExUnregisterCallback(irq->NotifyReg);
    if (irq->CtrlReg) ExUnregisterCallback(irq->CtrlReg);
    if (irq->Armed) ExNotifyCallback(irq->Ctrl, NULL, NULL);
    if (irq->Ctrl) ObDereferenceObject(irq->Ctrl);
    if (irq->Notify) ObDereferenceObject(irq->Notify);
    RtlZeroMemory(irq, sizeof(*irq));
}

static BOOLEAN KonaBridgeConnect(KONA_IRQ *irq, PCALLBACK_FUNCTION onIrq)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    RtlInitUnicodeString(&name, L"\\Callback\\DbyGpuIrqNotify");
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ExCreateCallback(&irq->Notify, &oa, FALSE, TRUE))) goto fail;
    RtlInitUnicodeString(&name, L"\\Callback\\DbyGpuIrqCtrl");
    if (!NT_SUCCESS(ExCreateCallback(&irq->Ctrl, &oa, FALSE, TRUE))) goto fail;
    irq->NotifyReg = ExRegisterCallback(irq->Notify, onIrq, irq);
    if (!irq->NotifyReg) goto fail;
    irq->CtrlReg = ExRegisterCallback(irq->Ctrl, KonaBridgeCtrl, irq);
    if (!irq->CtrlReg) goto fail;
    ExNotifyCallback(irq->Ctrl, (PVOID)(ULONG_PTR)3u, NULL);
    if (!InterlockedCompareExchange(&irq->Online, 0, 0)) goto fail;
    ExNotifyCallback(irq->Ctrl, (PVOID)(ULONG_PTR)1u, NULL);
    irq->Armed = TRUE;
    return TRUE;
fail:
    KonaBridgeRelease(irq);
    return FALSE;
}
