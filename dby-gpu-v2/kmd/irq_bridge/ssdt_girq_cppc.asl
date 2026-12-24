/*
 * ssdt_girq_cppc.asl - Combined ACPI SSDT for Huawei MatePad 11 (DBY-W09 / SM8250):
 *   1. Device (GIRQ) / ACPI\DBYG0332: Adreno 650 KGSL GPU IRQ (GSIV 332).
 *   2. Scope (\_SB_.SYSM.CLUS.CPU0..CPU7): ACPI 6.3 CPPC v3 (_CPC) with valid
 *      non-zero SM8250 OPP ranges (Lowest < LowestNonlinear < Nominal == Highest):
 *        - Silver CPU0..3: 300 .. 1036 .. 1804 MHz
 *        - Gold   CPU4..6: 710 .. 1363 .. 2419 MHz
 *        - Prime  CPU7   : 844 .. 1612 .. 2841 MHz
 *      Counters: GTDT CNTBase0 CNTPCT_LO (0x17C21000) & CNTVCT_LO (0x17C21008) 19.2 MHz.
 *      Desired/PerfLimited: CNTBase0 RES0 (0x17C21100 / 0x17C21104).
 *      v4 fix: CounterWraparoundTime (entry 12) MUST be a Generic Register Buffer
 *      (not an Integer) per fxppm.sys 0x1400207d4 parser rule (0x1400240f0 only).
 */
DefinitionBlock ("", "SSDT", 2, "DBYGPU", "GIRQCPC ", 0x00000004)
{
    External (\_SB_, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU0, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU1, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU2, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU3, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU4, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU5, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU6, DeviceObj)
    External (\_SB_.SYSM.CLUS.CPU7, DeviceObj)

    Scope (\_SB_)
    {
        Device (GIRQ)
        {
            Name (_HID, "DBYG0332")
            Name (_UID, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    332,
                }
            })
        }
    }

    /* Silver cluster (Cortex-A55, 300..1804 MHz) */
    Scope (\_SB_.SYSM.CLUS.CPU0)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 1804, 1804, 1036, 300,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            1804, 300, 1804
        })
    }

    Scope (\_SB_.SYSM.CLUS.CPU1)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 1804, 1804, 1036, 300,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            1804, 300, 1804
        })
    }

    Scope (\_SB_.SYSM.CLUS.CPU2)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 1804, 1804, 1036, 300,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            1804, 300, 1804
        })
    }

    Scope (\_SB_.SYSM.CLUS.CPU3)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 1804, 1804, 1036, 300,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            1804, 300, 1804
        })
    }

    /* Gold cluster (Cortex-A77, 710..2419 MHz) */
    Scope (\_SB_.SYSM.CLUS.CPU4)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 2419, 2419, 1363, 710,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            2419, 710, 2419
        })
    }

    Scope (\_SB_.SYSM.CLUS.CPU5)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 2419, 2419, 1363, 710,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            2419, 710, 2419
        })
    }

    Scope (\_SB_.SYSM.CLUS.CPU6)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 2419, 2419, 1363, 710,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            2419, 710, 2419
        })
    }

    /* Prime core (Cortex-A77, 844..2841 MHz) */
    Scope (\_SB_.SYSM.CLUS.CPU7)
    {
        Name (_CPC, Package (0x17)
        {
            0x17, 0x03, 2841, 2841, 1612, 844,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21100, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21000, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21008, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x20, 0x00, 0x0000000017C21104, 0x03,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            Zero,
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            ResourceTemplate () { Register (SystemMemory, 0x00, 0x00, 0x0000000000000000, ,) },
            2841, 844, 2841
        })
    }
}
