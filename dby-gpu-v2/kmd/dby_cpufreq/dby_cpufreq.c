#include <ntddk.h>
#include <intrin.h>

/* SM8250 (Snapdragon 865 / MatePad 11 DBY-W09) true per-core nominal/max MHz:
 *   CPU0..3 (Silver Kryo 585 / A55): 1804 MHz
 *   CPU4..6 (Gold   Kryo 585 / A77): 2419 MHz
 *   CPU7    (Prime  Kryo 585 / A77): 2841 MHz
 */
static const ULONG g_Sm8250Mhz[8] = {
    1804, 1804, 1804, 1804,
    2419, 2419, 2419,
    2841
};

#define KPCR_PRCB_OFFSET    0x980
#define KPRCB_MHZ_OFFSET    0x774

static VOID DbyCpuFreqUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverUnload = DbyCpuFreqUnload;

    ULONG count = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (count > 8) {
        count = 8;
    }

    for (ULONG i = 0; i < count; i++) {
        GROUP_AFFINITY ga = {0}, oldGa = {0};
        ga.Mask = ((KAFFINITY)1 << i);
        ga.Group = 0;
        KeSetSystemGroupAffinityThread(&ga, &oldGa);

        PUCHAR pcr = (PUCHAR)(ULONG_PTR)__getReg(18);
        PUCHAR prcb = pcr + KPCR_PRCB_OFFSET;
        if (MmIsAddressValid(prcb) &&
            MmIsAddressValid(prcb + KPRCB_MHZ_OFFSET) &&
            *(PULONG)prcb == i) {
            ULONG oldMhz = *(PULONG)(prcb + KPRCB_MHZ_OFFSET);
            if (oldMhz > 100 && oldMhz < 5000) {
                *(PULONG)(prcb + KPRCB_MHZ_OFFSET) = g_Sm8250Mhz[i];
            }
        }

        KeRevertToUserGroupAffinityThread(&oldGa);
    }

    return STATUS_SUCCESS;
}
