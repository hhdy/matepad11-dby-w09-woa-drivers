/*
 * dby-wifibus.c - Huawei MatePad 11 (DBY-W09, SM8250) KMDF Virtual PCIe Bus Driver.
 *
 * Binds to ACPI\DBYPCIE (which owns bus0/bus1 ECAM 0x60000000..0x601FFFFF) and
 * enumerates the preboot-trained Qualcomm QCA6391 Wi-Fi endpoint on Bus 1 Dev 0 Fun 0
 * as a native PCIBus child PDO (PCI\VEN_17CB&DEV_1101&SUBSYS_010817CB&REV_00) so the
 * inbox/DriverStore qcwlan6800sc8180.inf binds directly without pci.sys root-port code 12.
 *
 * Key responsibilities:
 *   - Maps Bus 0 DBI (0x60000000) & Bus 1 ECAM (0x60100000) from ACPI _CRS.
 *   - Verifies QCA6391 (VEN=17CB DEV=1101), reads BAR0/MSI Cap/Subsys/Rev.
 *   - Provides child PDO resource requirements:
 *       Alt 0 (preferred): BAR0 0x60500000 (1 MB) + 16-vector GICv3 MSI (0x17A10040)
 *       Alt 1            : BAR0 0x60500000 (1 MB) + 1-vector GICv3 MSI
 *       Alt 2 (fallback) : BAR0 0x60500000 (1 MB) + Line-Based INTx (GSI 0xB5 = INTA#)
 *   - Intercepts child IRP_MN_START_DEVICE to program QCA6391 BAR0, CMD, and MSI Capability
 *     (MessageAddress = 0x17A10040 GICD_SETSPI_NSR, MessageData = Raw.Vector, MME, MSI_EN).
 *   - Exposes GUID_BUS_INTERFACE_STANDARD (GetBusData/SetBusData/GetDmaAdapter/TranslateBusAddress)
 *     and GUID_PCI_BUS_INTERFACE_STANDARD (ReadConfig/WriteConfig) directly backed by Bus 1 ECAM.
 *   - Logs full bring-up trace to C:\Windows\Temp\dby_wifibus_diag.txt.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>
#include <ntstrsafe.h>

#define DBY_ECAM_PHYS           0x60000000ULL
#define DBY_ECAM_LEN            0x00200000u   /* Bus 0 (0x60000000) + Bus 1 (0x60100000) */
#define DBY_BUS1_OFFSET         0x00100000u
#define DBY_WLAN_BAR0_PHYS      0x60500000ULL
#define DBY_WLAN_BAR0_LEN       0x00100000u   /* 1 MB verified by UEFI BAR0 mask 0xFFF00004 */
#define DBY_GICD_SETSPI_NSR     0x17A10040ULL /* SM8250 qcom,pcie0_msi@17a10040 */
#define DBY_MSI_SPI_BASE        0x0320u       /* MADT GIC MSI Frame SPIBase (SPI 0x300 + 32) */
#define DBY_PCIE0_INTA_GSI      0x000000B5u   /* live_12gb.dts int_a SPI 0x95 + 32 = 0xB5 */

typedef struct _FDO_CTX {
    WDFDEVICE dev;
    PUCHAR    ecam;          /* mapped 0x60000000 (2 MB) */
    ULONG     ecamLen;
    PUCHAR    epCfg;         /* ecam + 0x100000 (Bus 1 Dev 0 Fun 0 config space, 4 KB) */
    USHORT    vendorId;
    USHORT    deviceId;
    USHORT    subsysVendor;
    USHORT    subsysId;
    UCHAR     revId;
    UCHAR     msiCapOff;     /* PCI Cap ID 0x05 offset (0 if not found) */
    UCHAR     pmCapOff;      /* PCI Cap ID 0x01 (PM) offset */
    UCHAR     epPcieCapOff;  /* PCI Cap ID 0x10 (PCIe) offset on Bus 1 EP */
    UCHAR     rcPcieCapOff;  /* PCI Cap ID 0x10 (PCIe) offset on Bus 0 RC */
    BOOLEAN   msi64Bit;
    BOOLEAN   hwProgrammed;
    ULONGLONG savedBar0;
    BOOLEAN   savedUseMsi;
    USHORT    savedMsiCount;
    ULONG     savedMsiVec;
    USHORT    savedEpDevCtl;
    USHORT    savedEpLnkCtl;
    USHORT    savedRcLnkCtl;
    USHORT    savedCacheLine;
    BOOLEAN   pmStateSaved;
    BOOLEAN   noSoftReset;
    BOOLEAN   childAdded;
    BOOLEAN   enumScheduled;
    KEVENT    stopEvent;
    PVOID     enumThread;
    ULONG     cfgReadCnt;
    ULONG     cfgWriteCnt;
    ULONG     pmLogCnt;
    ULONG     dmaQueryCnt;
} FDO_CTX, *PFDO_CTX;

typedef struct _PDO_CTX {
    WDFDEVICE parent;
    PFDO_CTX  fdo;
} PDO_CTX, *PPDO_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FDO_CTX, FdoCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PDO_CTX, PdoCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD WbDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE WbPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE WbRelease;
EVT_WDF_DEVICE_D0_ENTRY WbD0Entry;
EVT_WDF_DEVICE_D0_EXIT WbD0Exit;
EVT_WDF_DEVICE_D0_ENTRY PdoD0Entry;
EVT_WDF_DEVICE_D0_EXIT PdoD0Exit;
EVT_WDF_DEVICE_RESOURCES_QUERY PdoResourcesQuery;
EVT_WDF_DEVICE_RESOURCE_REQUIREMENTS_QUERY PdoResourceReqsQuery;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS PdoPnpPreprocess;

/* ---------------- Diagnostic file logger (PASSIVE_LEVEL safe) ---------------- */

static VOID WbLog(PCSTR fmt, ...)
{
    CHAR buf[256];
    va_list ap;

    va_start(ap, fmt);
    if (!NT_SUCCESS(RtlStringCbVPrintfA(buf, sizeof(buf) - 3, fmt, ap))) {
        va_end(ap);
        return;
    }
    va_end(ap);

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "dby-wifibus: %s\n", buf);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        UNICODE_STRING us;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK io;
        HANDLE h;
        SIZE_T n = 0;

        while (buf[n] && n < sizeof(buf) - 3) n++;
        buf[n++] = '\r';
        buf[n++] = '\n';
        RtlInitUnicodeString(&us, L"\\SystemRoot\\Temp\\dby_wifibus_diag.txt");
        InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL,
                                    FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    FILE_OPEN_IF,
                                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                                    NULL, 0))) {
            ZwWriteFile(h, NULL, NULL, NULL, &io, buf, (ULONG)n, NULL, NULL);
            ZwClose(h);
        }
    }
}

/* ---------------- Safe PCI ECAM Config Space Read / Write ---------------- */

static ULONG CfgRead(PFDO_CTX f, PVOID buffer, ULONG offset, ULONG length)
{
    UCHAR *dst = (UCHAR *)buffer;
    ULONG done = 0;

    if (!f || !f->epCfg || !buffer || offset >= 4096u) return 0;
    if (offset + length > 4096u) length = 4096u - offset;

    while (done < length) {
        ULONG pos = offset + done;
        ULONG rem = length - done;
        if (((pos & 3u) == 0u) && rem >= 4u) {
            ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(f->epCfg + pos));
            RtlCopyMemory(dst + done, &v, 4);
            done += 4u;
        } else if (((pos & 1u) == 0u) && rem >= 2u) {
            USHORT v = READ_REGISTER_USHORT((volatile USHORT *)(f->epCfg + pos));
            RtlCopyMemory(dst + done, &v, 2);
            done += 2u;
        } else {
            dst[done] = READ_REGISTER_UCHAR((volatile UCHAR *)(f->epCfg + pos));
            done += 1u;
        }
    }
    f->cfgReadCnt++;
    return done;
}

static ULONG CfgWrite(PFDO_CTX f, PVOID buffer, ULONG offset, ULONG length)
{
    const UCHAR *src = (const UCHAR *)buffer;
    ULONG done = 0;

    if (!f || !f->epCfg || !buffer || offset >= 4096u) return 0;
    if (offset + length > 4096u) length = 4096u - offset;

    /* Protect BAR0 (0x10..0x17) from accidental all-ones probe corruption by preserving if needed,
       but allow standard writes (e.g. PCI_COMMAND, MSI Cap, PCIe Cap, PMCSR). */
    while (done < length) {
        ULONG pos = offset + done;
        ULONG rem = length - done;
        if (((pos & 3u) == 0u) && rem >= 4u) {
            ULONG v;
            RtlCopyMemory(&v, src + done, 4);
            WRITE_REGISTER_ULONG((volatile ULONG *)(f->epCfg + pos), v);
            done += 4u;
        } else if (((pos & 1u) == 0u) && rem >= 2u) {
            USHORT v;
            RtlCopyMemory(&v, src + done, 2);
            WRITE_REGISTER_USHORT((volatile USHORT *)(f->epCfg + pos), v);
            done += 2u;
        } else {
            WRITE_REGISTER_UCHAR((volatile UCHAR *)(f->epCfg + pos), src[done]);
            done += 1u;
        }
    }
    f->cfgWriteCnt++;
    return done;
}

static UCHAR FindPciCap(PFDO_CTX f, UCHAR targetId)
{
    UCHAR ptr = 0;
    ULONG guard = 0;

    if (CfgRead(f, &ptr, 0x34u, 1u) != 1u) return 0;
    ptr &= 0xFCu;
    while (ptr >= 0x40u && guard++ < 48u) {
        UCHAR hdr[2] = { 0, 0 };
        if (CfgRead(f, hdr, ptr, 2u) != 2u) break;
        if (hdr[0] == targetId) return ptr;
        ptr = (UCHAR)(hdr[1] & 0xFCu);
    }
    return 0;
}

static ULONG RcCfgRead(PFDO_CTX f, PVOID buffer, ULONG offset, ULONG length)
{
    UCHAR *dst = (UCHAR *)buffer;
    ULONG done = 0;

    if (!f || !f->ecam || !buffer || offset >= 4096u) return 0;
    if (offset + length > 4096u) length = 4096u - offset;

    while (done < length) {
        ULONG pos = offset + done;
        ULONG rem = length - done;
        if (((pos & 3u) == 0u) && rem >= 4u) {
            ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(f->ecam + pos));
            RtlCopyMemory(dst + done, &v, 4);
            done += 4u;
        } else if (((pos & 1u) == 0u) && rem >= 2u) {
            USHORT v = READ_REGISTER_USHORT((volatile USHORT *)(f->ecam + pos));
            RtlCopyMemory(dst + done, &v, 2);
            done += 2u;
        } else {
            dst[done] = READ_REGISTER_UCHAR((volatile UCHAR *)(f->ecam + pos));
            done += 1u;
        }
    }
    return done;
}

static ULONG RcCfgWrite(PFDO_CTX f, PVOID buffer, ULONG offset, ULONG length)
{
    const UCHAR *src = (const UCHAR *)buffer;
    ULONG done = 0;

    if (!f || !f->ecam || !buffer || offset >= 4096u) return 0;
    if (offset + length > 4096u) length = 4096u - offset;

    while (done < length) {
        ULONG pos = offset + done;
        ULONG rem = length - done;
        if (((pos & 3u) == 0u) && rem >= 4u) {
            ULONG v;
            RtlCopyMemory(&v, src + done, 4);
            WRITE_REGISTER_ULONG((volatile ULONG *)(f->ecam + pos), v);
            done += 4u;
        } else if (((pos & 1u) == 0u) && rem >= 2u) {
            USHORT v;
            RtlCopyMemory(&v, src + done, 2);
            WRITE_REGISTER_USHORT((volatile USHORT *)(f->ecam + pos), v);
            done += 2u;
        } else {
            WRITE_REGISTER_UCHAR((volatile UCHAR *)(f->ecam + pos), src[done]);
            done += 1u;
        }
    }
    return done;
}

static UCHAR FindRcPciCap(PFDO_CTX f, UCHAR targetId)
{
    UCHAR ptr = 0;
    ULONG guard = 0;

    if (RcCfgRead(f, &ptr, 0x34u, 1u) != 1u) return 0;
    ptr &= 0xFCu;
    while (ptr >= 0x40u && guard++ < 48u) {
        UCHAR hdr[2] = { 0, 0 };
        if (RcCfgRead(f, hdr, ptr, 2u) != 2u) break;
        if (hdr[0] == targetId) return ptr;
        ptr = (UCHAR)(hdr[1] & 0xFCu);
    }
    return 0;
}

static VOID EnableAspmL1(PFDO_CTX f)
{
    ULONG rcCap = 0, epCap = 0;
    USHORT rcCtl = 0, epCtl = 0, rcNew = 0, epNew = 0;

    if (!f || !f->rcPcieCapOff || !f->epPcieCapOff) return;
    RcCfgRead(f, &rcCap, (ULONG)f->rcPcieCapOff + 0x0Cu, 4u);
    CfgRead(f, &epCap, (ULONG)f->epPcieCapOff + 0x0Cu, 4u);
    RcCfgRead(f, &rcCtl, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
    CfgRead(f, &epCtl, (ULONG)f->epPcieCapOff + 0x10u, 2u);

    if ((rcCap & 0x0800u) && (epCap & 0x0800u)) {
        rcNew = (USHORT)((rcCtl & ~0x0003u) | 0x0002u); /* ASPM L1 on RC first */
        epNew = (USHORT)((epCtl & ~0x0003u) | 0x0002u); /* ASPM L1 on EP */
        if (epCap & (1u << 18)) epNew |= 0x0100u;       /* Clock PM if supported */
        if (rcNew != rcCtl) RcCfgWrite(f, &rcNew, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
        if (epNew != epCtl) CfgWrite(f, &epNew, (ULONG)f->epPcieCapOff + 0x10u, 2u);
        RcCfgRead(f, &rcNew, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
        CfgRead(f, &epNew, (ULONG)f->epPcieCapOff + 0x10u, 2u);
        WbLog("ASPM L1 enabled: RC cap=%08X ctl %04X->%04X | EP cap=%08X ctl %04X->%04X",
              rcCap, rcCtl, rcNew, epCap, epCtl, epNew);
    } else {
        WbLog("ASPM L1 skipped: RC cap=%08X EP cap=%08X", rcCap, epCap);
    }
}

static VOID ProgramEndpointHardware(PFDO_CTX f, ULONGLONG bar0Addr, BOOLEAN useMsi,
                                    USHORT msiCount, ULONG msiVector)
{
    ULONG barLo = (ULONG)(bar0Addr & 0xFFFFFFF0ULL);
    ULONG barHi = (ULONG)(bar0Addr >> 32);
    USHORT cmd = 0;

    f->savedBar0     = bar0Addr;
    f->savedUseMsi   = useMsi;
    f->savedMsiCount = msiCount;
    f->savedMsiVec   = msiVector;
    f->hwProgrammed  = TRUE;

    /* Ensure BAR0 and Memory+BusMaster are enabled */
    CfgWrite(f, &barLo, 0x10u, 4u);
    CfgWrite(f, &barHi, 0x14u, 4u);

    CfgRead(f, &cmd, 0x04u, 2u);
    cmd |= 0x0006u; /* Memory Space + Bus Master */

    if (useMsi && f->msiCapOff != 0u) {
        USHORT msgCtl = 0;
        USHORT mmc = 0, mme = 0, tmp = msiCount;
        ULONG addrLo = (ULONG)(DBY_GICD_SETSPI_NSR & 0xFFFFFFFFULL);
        ULONG addrHi = (ULONG)(DBY_GICD_SETSPI_NSR >> 32);
        /* Raw.Vector is CM_RESOURCE_INTERRUPT_MESSAGE_TOKEN (0xFFFFFFFE), NOT the GIC INTID!
         * Program the real MADT GIC MSI Frame SPIBase (0x0320..0x032F) for GICD_SETSPI_NSR. */
        USHORT msgData = (msiVector >= 0x320u && msiVector <= 0x33Fu)
                         ? (USHORT)msiVector : (USHORT)DBY_MSI_SPI_BASE;
        ULONG zeroMask = 0u;

        CfgRead(f, &msgCtl, (ULONG)f->msiCapOff + 2u, 2u);
        mmc = (USHORT)((msgCtl >> 1) & 7u);
        while (tmp > 1u && mme < mmc) {
            tmp >>= 1;
            mme++;
        }

        CfgWrite(f, &addrLo, (ULONG)f->msiCapOff + 4u, 4u);
        if (f->msi64Bit) {
            CfgWrite(f, &addrHi, (ULONG)f->msiCapOff + 8u, 4u);
            CfgWrite(f, &msgData, (ULONG)f->msiCapOff + 12u, 2u);
            if (msgCtl & 0x0100u) CfgWrite(f, &zeroMask, (ULONG)f->msiCapOff + 16u, 4u);
        } else {
            CfgWrite(f, &msgData, (ULONG)f->msiCapOff + 8u, 2u);
            if (msgCtl & 0x0100u) CfgWrite(f, &zeroMask, (ULONG)f->msiCapOff + 12u, 4u);
        }

        msgCtl = (USHORT)((msgCtl & ~(7u << 4)) | (mme << 4) | 0x0001u); /* MME + MSI_EN */
        CfgWrite(f, &msgCtl, (ULONG)f->msiCapOff + 2u, 2u);

        cmd |= 0x0400u; /* Disable legacy INTx while MSI is active */
        CfgWrite(f, &cmd, 0x04u, 2u);

        /* Verify readback */
        {
            USHORT rbCtl = 0, rbData = 0;
            ULONG rbLo = 0, rbHi = 0, rbMask = 0;
            CfgRead(f, &rbCtl, (ULONG)f->msiCapOff + 2u, 2u);
            CfgRead(f, &rbLo, (ULONG)f->msiCapOff + 4u, 4u);
            if (f->msi64Bit) {
                CfgRead(f, &rbHi, (ULONG)f->msiCapOff + 8u, 4u);
                CfgRead(f, &rbData, (ULONG)f->msiCapOff + 12u, 2u);
                if (rbCtl & 0x0100u) CfgRead(f, &rbMask, (ULONG)f->msiCapOff + 16u, 4u);
            } else {
                CfgRead(f, &rbData, (ULONG)f->msiCapOff + 8u, 2u);
                if (rbCtl & 0x0100u) CfgRead(f, &rbMask, (ULONG)f->msiCapOff + 12u, 4u);
            }
            WbLog("ProgramEndpoint MSI: cap=0x%02X ctl=0x%04X addr=%08X:%08X data=0x%04X mask=0x%08X count=%u cmd=0x%04X",
                  f->msiCapOff, rbCtl, rbHi, rbLo, rbData, rbMask, msiCount, cmd);
        }
    } else {
        if (f->msiCapOff != 0u) {
            USHORT msgCtl = 0;
            CfgRead(f, &msgCtl, (ULONG)f->msiCapOff + 2u, 2u);
            msgCtl &= ~0x0001u;
            CfgWrite(f, &msgCtl, (ULONG)f->msiCapOff + 2u, 2u);
        }
        cmd &= ~0x0400u; /* Enable legacy INTx */
        CfgWrite(f, &cmd, 0x04u, 2u);
        WbLog("ProgramEndpoint INTx: bar0=0x%llX cmd=0x%04X", bar0Addr, cmd);
    }
}

/* ---------------- Standard Bus & PCI Bus Interfaces for Child PDO ---------------- */

static VOID IfRef(PVOID ctx)   { UNREFERENCED_PARAMETER(ctx); }
static VOID IfDeref(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); }

static BOOLEAN BusTranslateAddress(PVOID ctx, PHYSICAL_ADDRESS busAddr, ULONG length,
                                   PULONG addrSpace, PPHYSICAL_ADDRESS translatedAddr)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(length);
    if (addrSpace) *addrSpace = 0; /* Memory space */
    if (translatedAddr) *translatedAddr = busAddr;
    return TRUE;
}

static PDMA_ADAPTER BusGetDmaAdapter(PVOID ctx, PDEVICE_DESCRIPTION devDesc, PULONG numMapRegs)
{
    PFDO_CTX f = (PFDO_CTX)ctx;
    PDEVICE_OBJECT parentPdo;
    DEVICE_DESCRIPTION localDesc;
    PDMA_ADAPTER adapter = NULL;

    if (!f || !devDesc || !numMapRegs) return NULL;
    parentPdo = WdfDeviceWdmGetPhysicalDevice(f->dev);
    if (!parentPdo) return NULL;

    /* Try caller's descriptor first; if HAL rejects PCIBus on an ACPI PDO, retry as Internal/ACPI */
    adapter = IoGetDmaAdapter(parentPdo, devDesc, numMapRegs);
    if (!adapter) {
        RtlCopyMemory(&localDesc, devDesc, sizeof(DEVICE_DESCRIPTION));
        localDesc.InterfaceType = Internal;
        adapter = IoGetDmaAdapter(parentPdo, &localDesc, numMapRegs);
    }
    f->dmaQueryCnt++;
    WbLog("GetDmaAdapter(#%lu): ver=%lu iface=%d master=%u sg=%u 64bit=%u -> %p mapRegs=%lu",
          f->dmaQueryCnt, devDesc->Version, (int)devDesc->InterfaceType,
          devDesc->Master, devDesc->ScatterGather, devDesc->Dma64BitAddresses,
          adapter, *numMapRegs);
    return adapter;
}

static ULONG BusGetData(PVOID ctx, ULONG dataType, PVOID buffer, ULONG offset, ULONG length)
{
    PFDO_CTX f = (PFDO_CTX)ctx;
    ULONG ret;
    if (dataType != PCI_WHICHSPACE_CONFIG) return 0;
    ret = CfgRead(f, buffer, offset, length);
    if (f && (f->cfgReadCnt <= 24u || (offset >= 0x50u && offset < 0x64u))) {
        ULONG v0 = 0;
        if (ret >= 4u) RtlCopyMemory(&v0, buffer, 4u);
        else if (ret >= 2u) RtlCopyMemory(&v0, buffer, 2u);
        else if (ret >= 1u) RtlCopyMemory(&v0, buffer, 1u);
        WbLog("BusGetData(#%lu): off=0x%lX len=%lu -> ret=%lu v0=0x%08lX", f->cfgReadCnt, offset, length, ret, v0);
    }
    return ret;
}

static ULONG BusSetData(PVOID ctx, ULONG dataType, PVOID buffer, ULONG offset, ULONG length)
{
    PFDO_CTX f = (PFDO_CTX)ctx;
    ULONG ret, v0 = 0;
    if (dataType != PCI_WHICHSPACE_CONFIG) return 0;
    if (length >= 4u) RtlCopyMemory(&v0, buffer, 4u);
    else if (length >= 2u) RtlCopyMemory(&v0, buffer, 2u);
    else if (length >= 1u) RtlCopyMemory(&v0, buffer, 1u);
    ret = CfgWrite(f, buffer, offset, length);
    if (f && (f->cfgWriteCnt <= 32u ||
              (f->pmLogCnt < 64u &&
               ((f->pmCapOff && offset >= (ULONG)f->pmCapOff && offset < (ULONG)f->pmCapOff + 8u) ||
                (f->epPcieCapOff && offset >= (ULONG)f->epPcieCapOff + 0x08u && offset <= (ULONG)f->epPcieCapOff + 0x12u))))) {
        if (f->cfgWriteCnt > 32u) f->pmLogCnt++;
        WbLog("BusSetData(#%lu): off=0x%lX len=%lu v0=0x%08lX -> ret=%lu", f->cfgWriteCnt, offset, length, v0, ret);
    }
    return ret;
}

static ULONG PciReadConfig(PVOID ctx, ULONG busOffset, ULONG slot, PVOID buffer, ULONG offset, ULONG length)
{
    UNREFERENCED_PARAMETER(busOffset);
    UNREFERENCED_PARAMETER(slot);
    return CfgRead((PFDO_CTX)ctx, buffer, offset, length);
}

static ULONG PciWriteConfig(PVOID ctx, ULONG busOffset, ULONG slot, PVOID buffer, ULONG offset, ULONG length)
{
    UNREFERENCED_PARAMETER(busOffset);
    UNREFERENCED_PARAMETER(slot);
    return CfgWrite((PFDO_CTX)ctx, buffer, offset, length);
}

static VOID PciPinToLine(PVOID ctx, PPCI_COMMON_CONFIG pciData)
{
    UNREFERENCED_PARAMETER(ctx);
    if (pciData) pciData->u.type0.InterruptLine = (UCHAR)DBY_PCIE0_INTA_GSI;
}

static VOID PciLineToPin(PVOID ctx, PPCI_COMMON_CONFIG pciNewData, PPCI_COMMON_CONFIG pciOldData)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(pciOldData);
    if (pciNewData) pciNewData->u.type0.InterruptPin = 1u;
}

static VOID PciRootBusCap(PVOID ctx, PVOID cap)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(cap);
}

static NTSTATUS PciExpressWakeCtrl(PVOID ctx, BOOLEAN enable)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(enable);
    return STATUS_SUCCESS;
}

/* ---------------- Child PDO Resource & Start Callbacks ---------------- */

static NTSTATUS AppendAltList(WDFIORESREQLIST reqList, BOOLEAN useMsi, ULONG msiCount)
{
    WDFIORESLIST resList;
    IO_RESOURCE_DESCRIPTOR desc;
    NTSTATUS st;

    st = WdfIoResourceListCreate(reqList, WDF_NO_OBJECT_ATTRIBUTES, &resList);
    if (!NT_SUCCESS(st)) return st;

    /* BAR0: 1 MB fixed MMIO at 0x60500000 */
    RtlZeroMemory(&desc, sizeof(desc));
    desc.Option = 0;
    desc.Type = CmResourceTypeMemory;
    desc.ShareDisposition = CmResourceShareDeviceExclusive;
    desc.Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    desc.u.Memory.Length = DBY_WLAN_BAR0_LEN;
    desc.u.Memory.Alignment = DBY_WLAN_BAR0_LEN;
    desc.u.Memory.MinimumAddress.QuadPart = (LONGLONG)DBY_WLAN_BAR0_PHYS;
    desc.u.Memory.MaximumAddress.QuadPart = (LONGLONG)(DBY_WLAN_BAR0_PHYS + DBY_WLAN_BAR0_LEN - 1ULL);
    st = WdfIoResourceListAppendDescriptor(resList, &desc);
    if (!NT_SUCCESS(st)) return st;

    /* Interrupt: either MSI (CM_RESOURCE_INTERRUPT_MESSAGE) or Line-Based INTx (GSI 0xB5) */
    RtlZeroMemory(&desc, sizeof(desc));
    desc.Option = 0;
    desc.Type = CmResourceTypeInterrupt;
    if (useMsi) {
        desc.ShareDisposition = CmResourceShareDeviceExclusive;
        desc.Flags = CM_RESOURCE_INTERRUPT_MESSAGE | CM_RESOURCE_INTERRUPT_LATCHED;
        desc.u.Interrupt.MaximumVector = CM_RESOURCE_INTERRUPT_MESSAGE_TOKEN;
        desc.u.Interrupt.MinimumVector = CM_RESOURCE_INTERRUPT_MESSAGE_TOKEN - (msiCount - 1u);
    } else {
        desc.ShareDisposition = CmResourceShareShared;
        desc.Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
        desc.u.Interrupt.MinimumVector = DBY_PCIE0_INTA_GSI;
        desc.u.Interrupt.MaximumVector = DBY_PCIE0_INTA_GSI;
    }
    st = WdfIoResourceListAppendDescriptor(resList, &desc);
    if (!NT_SUCCESS(st)) return st;

    return WdfIoResourceRequirementsListAppendIoResList(reqList, resList);
}

NTSTATUS PdoResourceReqsQuery(WDFDEVICE dev, WDFIORESREQLIST reqList)
{
    NTSTATUS st;
    UNREFERENCED_PARAMETER(dev);

    WdfIoResourceRequirementsListSetInterfaceType(reqList, PCIBus);
    WdfIoResourceRequirementsListSetSlotNumber(reqList, 0);

    /* Alt 0: 16-vector native GICv3 MSI (preferred by qcwlan6800sc8180.inf) */
    st = AppendAltList(reqList, TRUE, 16u);
    /* Alt 1: 1-vector MSI */
    if (NT_SUCCESS(st)) st = AppendAltList(reqList, TRUE, 1u);
    /* Alt 2: Legacy INTx (GSI 0xB5) fallback so PDO never fails with Code 12 */
    if (NT_SUCCESS(st)) st = AppendAltList(reqList, FALSE, 0u);

    WbLog("PdoResourceReqsQuery: appended 3 alt lists (MSI16/MSI1/INTx) st=%08X", st);
    return st;
}

NTSTATUS PdoResourcesQuery(WDFDEVICE dev, WDFCMRESLIST resList)
{
    CM_PARTIAL_RESOURCE_DESCRIPTOR desc;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(dev);

    RtlZeroMemory(&desc, sizeof(desc));
    desc.Type = CmResourceTypeMemory;
    desc.ShareDisposition = CmResourceShareDeviceExclusive;
    desc.Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    desc.u.Memory.Start.QuadPart = (LONGLONG)DBY_WLAN_BAR0_PHYS;
    desc.u.Memory.Length = DBY_WLAN_BAR0_LEN;
    st = WdfCmResourceListAppendDescriptor(resList, &desc);
    return st;
}

NTSTATUS PdoPnpPreprocess(WDFDEVICE dev, PIRP irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    PPDO_CTX pc = PdoCtx(dev);

    if (sp->MinorFunction == IRP_MN_START_DEVICE && pc && pc->fdo) {
        PCM_RESOURCE_LIST rawList = sp->Parameters.StartDevice.AllocatedResources;
        PCM_RESOURCE_LIST xlList  = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
        ULONGLONG bar0 = DBY_WLAN_BAR0_PHYS;
        BOOLEAN gotMsi = FALSE;
        USHORT msiCount = 0;
        ULONG msiVec = 0;

        WbLog("Child PDO IRP_MN_START_DEVICE raw=%p xl=%p", rawList, xlList);
        if (rawList && rawList->Count > 0) {
            PCM_PARTIAL_RESOURCE_LIST pl = &rawList->List[0].PartialResourceList;
            ULONG i;
            for (i = 0; i < pl->Count; i++) {
                PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &pl->PartialDescriptors[i];
                if (d->Type == CmResourceTypeMemory) {
                    bar0 = (ULONGLONG)d->u.Memory.Start.QuadPart;
                    WbLog("  RAW MEM[%lu]: start=0x%llX len=0x%lX", i, bar0, d->u.Memory.Length);
                } else if (d->Type == CmResourceTypeInterrupt) {
                    if (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) {
                        gotMsi = TRUE;
                        msiCount = d->u.MessageInterrupt.Raw.MessageCount;
                        msiVec = d->u.MessageInterrupt.Raw.Vector;
                        WbLog("  RAW MSI[%lu]: count=%u vec=0x%lX flags=0x%X",
                              i, msiCount, msiVec, d->Flags);
                    } else {
                        WbLog("  RAW INT[%lu]: lvl=%lu vec=0x%lX flags=0x%X",
                              i, d->u.Interrupt.Level, d->u.Interrupt.Vector, d->Flags);
                    }
                }
            }
        }
        if (xlList && xlList->Count > 0) {
            PCM_PARTIAL_RESOURCE_LIST pl = &xlList->List[0].PartialResourceList;
            ULONG i;
            for (i = 0; i < pl->Count; i++) {
                PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &pl->PartialDescriptors[i];
                if (d->Type == CmResourceTypeInterrupt) {
                    if (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) {
                        WbLog("  XL  MSI[%lu]: lvl=%u vec=0x%lX aff=0x%llX",
                              i, d->u.MessageInterrupt.Translated.Level,
                              d->u.MessageInterrupt.Translated.Vector,
                              (ULONGLONG)d->u.MessageInterrupt.Translated.Affinity);
                    } else {
                        WbLog("  XL  INT[%lu]: lvl=%lu vec=0x%lX aff=0x%llX",
                              i, d->u.Interrupt.Level, d->u.Interrupt.Vector,
                              (ULONGLONG)d->u.Interrupt.Affinity);
                    }
                }
            }
        }
        /* If restarting after a previous D3hot (e.g. Device Manager Disable->Enable), wake to D0 first */
        if (pc->fdo->pmCapOff != 0u) {
            USHORT pmcsr = 0;
            CfgRead(pc->fdo, &pmcsr, (ULONG)pc->fdo->pmCapOff + 4u, 2u);
            if ((pmcsr & 0x0003u) != 0u) {
                USHORT vid = 0;
                ULONG polls;
                LARGE_INTEGER delay;
                pmcsr = (USHORT)((pmcsr & ~0x0003u) | 0x8000u);
                CfgWrite(pc->fdo, &pmcsr, (ULONG)pc->fdo->pmCapOff + 4u, 2u);
                delay.QuadPart = -150000LL; /* 15 ms */
                KeDelayExecutionThread(KernelMode, FALSE, &delay);
                for (polls = 0; polls < 20u; polls++) {
                    CfgRead(pc->fdo, &vid, 0x00u, 2u);
                    if (vid == 0x17CBu) break;
                    delay.QuadPart = -50000LL;
                    KeDelayExecutionThread(KernelMode, FALSE, &delay);
                }
                if (pc->fdo->pmStateSaved && vid == 0x17CBu) {
                    if (pc->fdo->epPcieCapOff) CfgWrite(pc->fdo, &pc->fdo->savedEpLnkCtl, (ULONG)pc->fdo->epPcieCapOff + 0x10u, 2u);
                    if (pc->fdo->rcPcieCapOff) RcCfgWrite(pc->fdo, &pc->fdo->savedRcLnkCtl, (ULONG)pc->fdo->rcPcieCapOff + 0x10u, 2u);
                    CfgWrite(pc->fdo, &pc->fdo->savedCacheLine, 0x0Cu, 2u);
                    if (pc->fdo->epPcieCapOff) CfgWrite(pc->fdo, &pc->fdo->savedEpDevCtl, (ULONG)pc->fdo->epPcieCapOff + 0x08u, 2u);
                }
                CfgRead(pc->fdo, &pmcsr, (ULONG)pc->fdo->pmCapOff + 4u, 2u);
                WbLog("START_DEVICE woke EP from D3hot: pmcsr=0x%04X vid=0x%04X polls=%lu", pmcsr, vid, polls);
            }
        }
        ProgramEndpointHardware(pc->fdo, bar0, gotMsi, msiCount, msiVec);
    }

    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
}

NTSTATUS PdoD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PPDO_CTX pc = PdoCtx(dev);
    PFDO_CTX f = pc ? pc->fdo : NULL;

    if (!f || !f->epCfg) return STATUS_SUCCESS;

    if (prev == WdfPowerDeviceD3Final) {
        USHORT pmcsr = 0;
        if (f->pmCapOff != 0u) CfgRead(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
        if ((pmcsr & 0x0003u) == 0u) {
            WbLog("PdoD0Entry(cold boot): pmcsr=0x%04X (leaving ASPM/PMCSR untouched for FW init)", pmcsr);
            return STATUS_SUCCESS;
        }
        WbLog("PdoD0Entry(restart from D3Final): EP still in D3hot (pmcsr=0x%04X), waking to D0", pmcsr);
    }

    {
        USHORT pmcsr = 0, vid = 0, curCmd = 0, curMsiCtl = 0;
        ULONG curBar0 = 0, polls = 0;
        BOOLEAN needRestore = FALSE;

        if (f->pmCapOff != 0u) {
            CfgRead(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
            if ((pmcsr & 0x0003u) != 0u) {
                LARGE_INTEGER delay;
                pmcsr = (USHORT)((pmcsr & ~0x0003u) | 0x8000u); /* D0 + W1C PME_Status */
                CfgWrite(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
                delay.QuadPart = -150000LL; /* 15 ms (> 10 ms PCI D3hot->D0 recovery) */
                KeDelayExecutionThread(KernelMode, FALSE, &delay);
                CfgRead(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
            }
        }

        /* Poll VID up to 100 ms (20 x 5 ms) to handle CRS (0xFFFF) cleanly */
        for (polls = 0; polls < 20u; polls++) {
            CfgRead(f, &vid, 0x00u, 2u);
            if (vid == 0x17CBu) break;
            {
                LARGE_INTEGER d;
                d.QuadPart = -50000LL; /* 5 ms */
                KeDelayExecutionThread(KernelMode, FALSE, &d);
            }
        }

        /* Restore pre-standby RC/EP LNKCTL (disables standby ASPM L1 before qcwlan MHI resume) */
        if (f->pmStateSaved && vid == 0x17CBu) {
            if (f->epPcieCapOff) CfgWrite(f, &f->savedEpLnkCtl, (ULONG)f->epPcieCapOff + 0x10u, 2u);
            if (f->rcPcieCapOff) RcCfgWrite(f, &f->savedRcLnkCtl, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
        }

        if (vid == 0x17CBu && f->hwProgrammed) {
            CfgRead(f, &curBar0, 0x10u, 4u);
            CfgRead(f, &curCmd, 0x04u, 2u);
            if (f->msiCapOff) CfgRead(f, &curMsiCtl, (ULONG)f->msiCapOff + 2u, 2u);

            if (!f->noSoftReset ||
                (curBar0 & 0xFFFFFFF0u) != (ULONG)(f->savedBar0 & 0xFFFFFFF0ULL) ||
                (curCmd & 0x0006u) != 0x0006u ||
                (f->savedUseMsi && f->msiCapOff && (curMsiCtl & 0x0001u) == 0u)) {
                needRestore = TRUE;
                if (f->pmStateSaved) {
                    CfgWrite(f, &f->savedCacheLine, 0x0Cu, 2u);
                    if (f->epPcieCapOff) CfgWrite(f, &f->savedEpDevCtl, (ULONG)f->epPcieCapOff + 0x08u, 2u);
                }
                ProgramEndpointHardware(f, f->savedBar0, f->savedUseMsi, f->savedMsiCount, f->savedMsiVec);
            }
        }

        WbLog("PdoD0Entry(from D%d): pmcsr=0x%04X vid=0x%04X polls=%lu bar0=0x%08X cmd=0x%04X noSoftRst=%u restored=%u",
              (int)prev - 1, pmcsr, vid, polls, curBar0, curCmd,
              f->noSoftReset ? 1u : 0u, needRestore ? 1u : 0u);
    }
    return STATUS_SUCCESS;
}

NTSTATUS PdoD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    PPDO_CTX pc = PdoCtx(dev);
    PFDO_CTX f = pc ? pc->fdo : NULL;

    if (!f || !f->epCfg) return STATUS_SUCCESS;

    if (target == WdfPowerDeviceD3 || target == WdfPowerDeviceD3Final) {
        USHORT pmcsrBefore = 0, pmcsrAfter = 0;

        if (f->pmCapOff != 0u) {
            CfgRead(f, &pmcsrBefore, (ULONG)f->pmCapOff + 4u, 2u);
            if ((pmcsrBefore & 0x0003u) != 0u) {
                WbLog("PdoD0Exit(to D%d): already in D3hot (PMCSR=%04X), skipping duplicate save",
                      (int)target - 1, pmcsrBefore);
                return STATUS_SUCCESS;
            }
        }

        /* Save pre-standby PCI/PCIe config state before entering D3hot */
        CfgRead(f, &f->savedCacheLine, 0x0Cu, 2u);
        if (f->epPcieCapOff) {
            CfgRead(f, &f->savedEpDevCtl, (ULONG)f->epPcieCapOff + 0x08u, 2u);
            CfgRead(f, &f->savedEpLnkCtl, (ULONG)f->epPcieCapOff + 0x10u, 2u);
        }
        if (f->rcPcieCapOff) {
            RcCfgRead(f, &f->savedRcLnkCtl, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
        }
        f->pmStateSaved = TRUE;

        /* On final shutdown/reboot, quiesce MSI and BusMaster before D3hot */
        if (target == WdfPowerDeviceD3Final) {
            USHORT cmd = 0;
            if (f->msiCapOff) {
                USHORT mctl = 0;
                CfgRead(f, &mctl, (ULONG)f->msiCapOff + 2u, 2u);
                mctl &= ~0x0001u;
                CfgWrite(f, &mctl, (ULONG)f->msiCapOff + 2u, 2u);
            }
            CfgRead(f, &cmd, 0x04u, 2u);
            cmd &= ~0x0004u;
            CfgWrite(f, &cmd, 0x04u, 2u);
        }

        /* Enable ASPM L1 + Clock PM for standby link power savings (safe after qcwlan MHI M3 suspend) */
        EnableAspmL1(f);

        if (f->pmCapOff != 0u) {
            USHORT pmcsr = 0;
            CfgRead(f, &pmcsrBefore, (ULONG)f->pmCapOff + 4u, 2u);
            f->noSoftReset = ((pmcsrBefore & 0x0008u) != 0u);
            pmcsr = (USHORT)((pmcsrBefore & ~0x0103u) | 0x8003u); /* D3hot, PME_En=0, W1C PME_Status */
            CfgWrite(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
            CfgRead(f, &pmcsrAfter, (ULONG)f->pmCapOff + 4u, 2u);
            WbLog("PdoD0Exit(to D%d): PMCSR %04X->%04X (D3hot, NoSoftRst=%u) devCtl=%04X",
                  (int)target - 1, pmcsrBefore, pmcsrAfter, f->noSoftReset ? 1u : 0u, f->savedEpDevCtl);
        } else {
            WbLog("PdoD0Exit(to D%d): pmCap=NONE", (int)target - 1);
        }
    } else {
        WbLog("PdoD0Exit(to D%d): non-D3 target", (int)target - 1);
    }
    return STATUS_SUCCESS;
}

/* ---------------- Create Child PDO for QCA6391 ---------------- */

static NTSTATUS CreateWlanChildPdo(PFDO_CTX f)
{
    PWDFDEVICE_INIT init;
    WDFDEVICE child;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_PDO_EVENT_CALLBACKS pdoCb;
    WDF_PNPPOWER_EVENT_CALLBACKS pdoPnp;
    WDF_DEVICE_PNP_CAPABILITIES pnpCaps;
    WDF_DEVICE_POWER_CAPABILITIES powCaps;
    PNP_BUS_INFORMATION busInfo;
    WDF_QUERY_INTERFACE_CONFIG qiCfg;
    BUS_INTERFACE_STANDARD busIf;
    PCI_BUS_INTERFACE_STANDARD pciIf;
    WCHAR hwidReal[96], hwidCanon[96], hwidNoSub[64], hwidShort[48];
    UNICODE_STRING uDevId, uHwid, uInst, uDesc, uLoc;
    static const UCHAR pnpMinors[] = { IRP_MN_START_DEVICE };
    NTSTATUS st;

    init = WdfPdoInitAllocate(f->dev);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;

    RtlStringCchPrintfW(hwidReal, RTL_NUMBER_OF(hwidReal),
                        L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%04X%04X&REV_%02X",
                        f->vendorId, f->deviceId, f->subsysId, f->subsysVendor, f->revId);
    RtlStringCchPrintfW(hwidCanon, RTL_NUMBER_OF(hwidCanon),
                        L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_010817CB&REV_00",
                        f->vendorId, f->deviceId);
    RtlStringCchPrintfW(hwidNoSub, RTL_NUMBER_OF(hwidNoSub),
                        L"PCI\\VEN_%04X&DEV_%04X&REV_%02X",
                        f->vendorId, f->deviceId, f->revId);
    RtlStringCchPrintfW(hwidShort, RTL_NUMBER_OF(hwidShort),
                        L"PCI\\VEN_%04X&DEV_%04X",
                        f->vendorId, f->deviceId);

    /* Prefer canonical SUBSYS_010817CB if hardware subsys reads 0 */
    RtlInitUnicodeString(&uDevId, (f->subsysVendor == 0 && f->subsysId == 0) ? hwidCanon : hwidReal);
    st = WdfPdoInitAssignDeviceID(init, &uDevId);
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uHwid, hwidReal);  st = WdfPdoInitAddHardwareID(init, &uHwid); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uHwid, hwidCanon); st = WdfPdoInitAddHardwareID(init, &uHwid); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uHwid, hwidNoSub); st = WdfPdoInitAddHardwareID(init, &uHwid); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uHwid, hwidShort); st = WdfPdoInitAddHardwareID(init, &uHwid); }
    if (NT_SUCCESS(st)) {
        DECLARE_CONST_UNICODE_STRING(cid1, L"PCI\\VEN_17CB&CC_028000");
        DECLARE_CONST_UNICODE_STRING(cid2, L"PCI\\CC_028000");
        st = WdfPdoInitAddCompatibleID(init, &cid1);
        if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(init, &cid2);
    }
    RtlInitUnicodeString(&uInst, L"00");
    RtlInitUnicodeString(&uDesc, L"Qualcomm QCA6391 Wireless Network Adapter (DBY-W09)");
    RtlInitUnicodeString(&uLoc,  L"PCI bus 1, device 0, function 0");
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(init, &uInst);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(init, &uDesc, &uLoc, 0x0409);
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(init);
        return st;
    }
    WdfPdoInitSetDefaultLocale(init, 0x0409);

    WDF_PDO_EVENT_CALLBACKS_INIT(&pdoCb);
    pdoCb.EvtDeviceResourcesQuery = PdoResourcesQuery;
    pdoCb.EvtDeviceResourceRequirementsQuery = PdoResourceReqsQuery;
    WdfPdoInitSetEventCallbacks(init, &pdoCb);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pdoPnp);
    pdoPnp.EvtDeviceD0Entry = PdoD0Entry;
    pdoPnp.EvtDeviceD0Exit  = PdoD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pdoPnp);

    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, PdoPnpPreprocess,
                                                    IRP_MJ_PNP, (PUCHAR)pnpMinors,
                                                    RTL_NUMBER_OF(pnpMinors));
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(init);
        return st;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PDO_CTX);
    st = WdfDeviceCreate(&init, &a, &child);
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(init);
        return st;
    }

    PdoCtx(child)->parent = f->dev;
    PdoCtx(child)->fdo = f;

    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnpCaps);
    pnpCaps.Removable = WdfFalse;
    pnpCaps.SurpriseRemovalOK = WdfFalse;
    pnpCaps.UniqueID = WdfTrue;
    pnpCaps.Address = 0;   /* Device 0, Function 0 */
    pnpCaps.UINumber = 1;
    WdfDeviceSetPnpCapabilities(child, &pnpCaps);

    WDF_DEVICE_POWER_CAPABILITIES_INIT(&powCaps);
    powCaps.DeviceD1 = WdfFalse;
    powCaps.DeviceD2 = WdfFalse;
    powCaps.WakeFromD0 = WdfFalse;
    powCaps.WakeFromD1 = WdfFalse;
    powCaps.WakeFromD2 = WdfFalse;
    powCaps.WakeFromD3 = WdfFalse;
    powCaps.DeviceState[PowerSystemWorking]   = PowerDeviceD0;
    powCaps.DeviceState[PowerSystemSleeping1] = PowerDeviceD3;
    powCaps.DeviceState[PowerSystemSleeping2] = PowerDeviceD3;
    powCaps.DeviceState[PowerSystemSleeping3] = PowerDeviceD3;
    powCaps.DeviceState[PowerSystemHibernate] = PowerDeviceD3;
    powCaps.DeviceState[PowerSystemShutdown]  = PowerDeviceD3;
    powCaps.SystemWake = PowerSystemUnspecified;
    powCaps.DeviceWake = PowerDeviceUnspecified;
    powCaps.D3Latency  = 100; /* 10 ms in 100-us units (PCI D3hot->D0 spec) */
    WdfDeviceSetPowerCapabilities(child, &powCaps);

    RtlZeroMemory(&busInfo, sizeof(busInfo));
    busInfo.BusTypeGuid = GUID_BUS_TYPE_PCI;
    busInfo.LegacyBusType = PCIBus;
    busInfo.BusNumber = 1;
    WdfDeviceSetBusInformationForChildren(f->dev, &busInfo);

    /* Expose GUID_BUS_INTERFACE_STANDARD (used by NDIS GetBusData/SetBusData/GetDmaAdapter) */
    RtlZeroMemory(&busIf, sizeof(busIf));
    busIf.Size = sizeof(busIf);
    busIf.Version = 1;
    busIf.Context = f;
    busIf.InterfaceReference = IfRef;
    busIf.InterfaceDereference = IfDeref;
    busIf.TranslateBusAddress = BusTranslateAddress;
    busIf.GetDmaAdapter = BusGetDmaAdapter;
    busIf.SetBusData = BusSetData;
    busIf.GetBusData = BusGetData;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg, (PINTERFACE)&busIf, &GUID_BUS_INTERFACE_STANDARD, NULL);
    st = WdfDeviceAddQueryInterface(child, &qiCfg);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(child); return st; }

    /* Expose GUID_PCI_BUS_INTERFACE_STANDARD */
    RtlZeroMemory(&pciIf, sizeof(pciIf));
    pciIf.Size = sizeof(pciIf);
    pciIf.Version = PCI_BUS_INTERFACE_STANDARD_VERSION;
    pciIf.Context = f;
    pciIf.InterfaceReference = IfRef;
    pciIf.InterfaceDereference = IfDeref;
    pciIf.ReadConfig = PciReadConfig;
    pciIf.WriteConfig = PciWriteConfig;
    pciIf.PinToLine = PciPinToLine;
    pciIf.LineToPin = PciLineToPin;
    pciIf.RootBusCapability = PciRootBusCap;
    pciIf.ExpressWakeControl = PciExpressWakeCtrl;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg, (PINTERFACE)&pciIf, &GUID_PCI_BUS_INTERFACE_STANDARD, NULL);
    st = WdfDeviceAddQueryInterface(child, &qiCfg);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(child); return st; }

    WdfFdoLockStaticChildListForIteration(f->dev);
    st = WdfFdoAddStaticChild(f->dev, child);
    WdfFdoUnlockStaticChildListFromIteration(f->dev);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }

    WbLog("Created WLAN child PDO: %ws (canon=%ws) st=%08X", hwidReal, hwidCanon, st);
    return STATUS_SUCCESS;
}

/* ---------------- Parent FDO PnP / Power Callbacks ---------------- */

NTSTATUS WbPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    PFDO_CTX f = FdoCtx(dev);
    ULONG i;
    UNREFERENCED_PARAMETER(raw);

    WbLog("dby-wifibus v1.0.0.4 (D3hot PMCSR + ASPM L1 + MSI 0x0320) PrepareHardware count=%lu", WdfCmResourceListGetCount(xl));
    for (i = 0; i < WdfCmResourceListGetCount(xl); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(xl, i);
        if (r->Type == CmResourceTypeMemory && !f->ecam && r->u.Memory.Length >= DBY_ECAM_LEN) {
            f->ecamLen = r->u.Memory.Length;
            f->ecam = (PUCHAR)MmMapIoSpaceEx(r->u.Memory.Start, f->ecamLen, PAGE_READWRITE | PAGE_NOCACHE);
            WbLog("Mapped ECAM phys=0x%llX len=0x%lX -> %p",
                  r->u.Memory.Start.QuadPart, f->ecamLen, f->ecam);
        }
    }
    if (!f->ecam) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)DBY_ECAM_PHYS;
        f->ecamLen = DBY_ECAM_LEN;
        f->ecam = (PUCHAR)MmMapIoSpaceEx(pa, f->ecamLen, PAGE_READWRITE | PAGE_NOCACHE);
        WbLog("Fallback mapped ECAM 0x%llX -> %p", pa.QuadPart, f->ecam);
    }
    if (!f->ecam) return STATUS_INSUFFICIENT_RESOURCES;
    f->epCfg = f->ecam + DBY_BUS1_OFFSET;
    return STATUS_SUCCESS;
}

static KSTART_ROUTINE DelayedEnumThread;
static VOID DelayedEnumThread(PVOID ctx)
{
    PFDO_CTX f = (PFDO_CTX)ctx;
    LARGE_INTEGER delay;
    NTSTATUS st;

    /* Wait 6 seconds so dby-bt finishes its 1.4s QCA6391 BT firmware download
     * before qcwlan touches the shared combo chip over PCIe. */
    delay.QuadPart = -60000000LL;
    WbLog("DelayedEnumThread: waiting 6s for BT settle before enumerating QCA6391...");
    if (KeWaitForSingleObject(&f->stopEvent, Executive, KernelMode, FALSE, &delay) == STATUS_SUCCESS) {
        WbLog("DelayedEnumThread: cancelled by stopEvent");
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }
    if (!f->childAdded && f->epCfg && f->vendorId == 0x17CBu && f->deviceId != 0xFFFFu) {
        st = CreateWlanChildPdo(f);
        if (NT_SUCCESS(st)) {
            f->childAdded = TRUE;
        } else {
            WbLog("CreateWlanChildPdo FAILED st=%08X", st);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS WbD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PFDO_CTX f = FdoCtx(dev);
    ULONG id = 0, classRev = 0, subsys = 0, bar0 = 0;
    USHORT cmd = 0;
    UNREFERENCED_PARAMETER(prev);

    if (!f->epCfg) return STATUS_SUCCESS;

    CfgRead(f, &id, 0x00u, 4u);
    CfgRead(f, &cmd, 0x04u, 2u);
    CfgRead(f, &classRev, 0x08u, 4u);
    CfgRead(f, &bar0, 0x10u, 4u);
    CfgRead(f, &subsys, 0x2Cu, 4u);

    f->vendorId     = (USHORT)(id & 0xFFFFu);
    f->deviceId     = (USHORT)(id >> 16);
    f->revId        = (UCHAR)(classRev & 0xFFu);
    f->subsysVendor = (USHORT)(subsys & 0xFFFFu);
    f->subsysId     = (USHORT)(subsys >> 16);
    f->msiCapOff    = FindPciCap(f, 0x05u);
    f->pmCapOff     = FindPciCap(f, 0x01u);
    f->epPcieCapOff = FindPciCap(f, 0x10u);
    f->rcPcieCapOff = FindRcPciCap(f, 0x10u);
    if (f->msiCapOff) {
        USHORT mctl = 0;
        CfgRead(f, &mctl, (ULONG)f->msiCapOff + 2u, 2u);
        f->msi64Bit = ((mctl & (1u << 7)) != 0);
        WbLog("Bus1 EP: id=%04X:%04X subsys=%04X:%04X rev=%02X bar0=%08X cmd=%04X msiCap=0x%02X pmCap=0x%02X pcieCap=%02X/%02X",
              f->vendorId, f->deviceId, f->subsysVendor, f->subsysId, f->revId,
              bar0, cmd, f->msiCapOff, f->pmCapOff, f->rcPcieCapOff, f->epPcieCapOff);
    } else {
        WbLog("Bus1 EP: id=%04X:%04X subsys=%04X:%04X rev=%02X bar0=%08X cmd=%04X msiCap=NONE pmCap=0x%02X",
              f->vendorId, f->deviceId, f->subsysVendor, f->subsysId, f->revId, bar0, cmd, f->pmCapOff);
    }
    /* Log initial PMCSR/ASPM read-only; DO NOT enable ASPM L1 before qcwlan finishes FW/AMSS init */
    {
        USHORT pmcsr = 0, rcCtl = 0, epCtl = 0;
        if (f->pmCapOff) CfgRead(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
        if (f->rcPcieCapOff) RcCfgRead(f, &rcCtl, (ULONG)f->rcPcieCapOff + 0x10u, 2u);
        if (f->epPcieCapOff) CfgRead(f, &epCtl, (ULONG)f->epPcieCapOff + 0x10u, 2u);
        WbLog("Boot PM state: PMCSR=%04X (NoSoftRst=%u) rcLnkCtl=%04X epLnkCtl=%04X",
              pmcsr, (pmcsr & 0x0008u) ? 1u : 0u, rcCtl, epCtl);
    }

    if (!f->childAdded && !f->enumScheduled && f->vendorId == 0x17CBu && f->deviceId != 0xFFFFu) {
        HANDLE th = NULL;
        NTSTATUS st;
        KeClearEvent(&f->stopEvent);
        st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, DelayedEnumThread, f);
        if (NT_SUCCESS(st)) {
            f->enumScheduled = TRUE;
            ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &f->enumThread, NULL);
            ZwClose(th);
        } else {
            WbLog("PsCreateSystemThread failed st=%08X, falling back to direct enum", st);
            if (NT_SUCCESS(CreateWlanChildPdo(f))) f->childAdded = TRUE;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WbD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    PFDO_CTX f = FdoCtx(dev);
    UNREFERENCED_PARAMETER(target);

    KeSetEvent(&f->stopEvent, IO_NO_INCREMENT, FALSE);
    if (f->enumThread) {
        KeWaitForSingleObject(f->enumThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(f->enumThread);
        f->enumThread = NULL;
    }
    /* Quiesce QCA6391 BusMaster DMA and MSI only on final shutdown/reboot if still in D0 */
    if (f->epCfg && target == WdfPowerDeviceD3Final) {
        USHORT pmcsr = 0;
        if (f->pmCapOff) CfgRead(f, &pmcsr, (ULONG)f->pmCapOff + 4u, 2u);
        if ((pmcsr & 0x0003u) == 0u) {
            USHORT cmd = 0;
            if (f->msiCapOff) {
                USHORT mctl = 0;
                CfgRead(f, &mctl, (ULONG)f->msiCapOff + 2u, 2u);
                mctl &= ~0x0001u;
                CfgWrite(f, &mctl, (ULONG)f->msiCapOff + 2u, 2u);
            }
            CfgRead(f, &cmd, 0x04u, 2u);
            cmd &= ~0x0004u; /* clear Bus Master to halt DMA */
            CfgWrite(f, &cmd, 0x04u, 2u);
            WbLog("WbD0Exit(D%d): quiesced QCA6391 MSI_EN=0 cmd=0x%04X", (int)target - 1, cmd);
        } else {
            WbLog("WbD0Exit(D%d): child already in D3hot (PMCSR=%04X)", (int)target - 1, pmcsr);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WbRelease(WDFDEVICE dev, WDFCMRESLIST xl)
{
    PFDO_CTX f = FdoCtx(dev);
    UNREFERENCED_PARAMETER(xl);
    KeSetEvent(&f->stopEvent, IO_NO_INCREMENT, FALSE);
    if (f->enumThread) {
        KeWaitForSingleObject(f->enumThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(f->enumThread);
        f->enumThread = NULL;
    }
    if (f->ecam) {
        MmUnmapIoSpace(f->ecam, f->ecamLen);
        f->ecam = NULL;
        f->epCfg = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS WbDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);

    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_BUS_EXTENDER);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = WbPrepare;
    pnp.EvtDeviceReleaseHardware = WbRelease;
    pnp.EvtDeviceD0Entry = WbD0Entry;
    pnp.EvtDeviceD0Exit = WbD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, FDO_CTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    FdoCtx(dev)->dev = dev;
    KeInitializeEvent(&FdoCtx(dev)->stopEvent, NotificationEvent, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, WbDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
