#include <ntddk.h>
#include <ntstrsafe.h>
#include <intrin.h>

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    CHAR buf[4096];
    SIZE_T pos = 0;
    buf[0] = '\0';

    for (ULONG i = 0; i < 8; i++) {
        GROUP_AFFINITY ga = {0}, oldGa = {0};
        ga.Mask = ((KAFFINITY)1 << i);
        ga.Group = 0;
        KeSetSystemGroupAffinityThread(&ga, &oldGa);

        PUCHAR pcr = (PUCHAR)(ULONG_PTR)__getReg(18);
        PUCHAR prcb = pcr + 0x980;
        ULONG num0 = 0, mhz = 0, dom1c0 = 0, dom1d0 = 0, dom210 = 0, st50 = 0, st54 = 0;
        PUCHAR dom = NULL, st = NULL;

        if (MmIsAddressValid(prcb)) num0 = *(PULONG)(prcb);
        if (MmIsAddressValid(prcb + 0x774)) mhz = *(PULONG)(prcb + 0x774);
        if (MmIsAddressValid(prcb + 0x1550)) dom = *(PUCHAR*)(prcb + 0x1550);
        if (MmIsAddressValid(prcb + 0x1558)) st = *(PUCHAR*)(prcb + 0x1558);

        if (dom && MmIsAddressValid(dom + 0x1c0)) dom1c0 = *(PULONG)(dom + 0x1c0);
        if (dom && MmIsAddressValid(dom + 0x1d0)) dom1d0 = *(PULONG)(dom + 0x1d0);
        if (dom && MmIsAddressValid(dom + 0x210)) dom210 = *(PULONG)(dom + 0x210);
        if (st && MmIsAddressValid(st + 0x50)) st50 = *(PULONG)(st + 0x50);
        if (st && MmIsAddressValid(st + 0x54)) st54 = *(PULONG)(st + 0x54);

        KeRevertToUserGroupAffinityThread(&oldGa);

        CHAR line[256];
        if (NT_SUCCESS(RtlStringCbPrintfA(line, sizeof(line),
            "CPU%u (num0=%u): prcb=%p MHz(774)=%u dom=%p st=%p | dom1c0=%u dom1d0=%u dom210=%u | st50=%u st54=%u\r\n",
            i, num0, prcb, mhz, dom, st, dom1c0, dom1d0, dom210, st50, st54))) {
            SIZE_T len = strlen(line);
            if (pos + len < sizeof(buf) - 1) {
                RtlCopyMemory(buf + pos, line, len);
                pos += len;
                buf[pos] = '\0';
            }
        }
    }

    UNICODE_STRING path;
    RtlInitUnicodeString(&path, L"\\??\\C:\\Users\\god\\kprcb_dump.txt");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb = {0};
    NTSTATUS status = ZwCreateFile(&hFile, FILE_GENERIC_WRITE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, 0, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (NT_SUCCESS(status)) {
        ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, buf, (ULONG)pos, NULL, NULL);
        ZwClose(hFile);
    }

    return STATUS_UNSUCCESSFUL;
}
