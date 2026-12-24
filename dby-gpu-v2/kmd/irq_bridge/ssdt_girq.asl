/*
 * ssdt_girq.asl - Minimal ACPI SSDT exposing SM8250 Adreno 650 KGSL GPU IRQ
 * (GIC_SPI 300 = GSIV 332) as a non-display System device (ACPI\DBYG0332).
 * Loaded via C:\Windows\System32\ACPITABL.DAT (testsigning=Yes).
 * Zero conflict with ROOT\DISPLAY\0000; instant rollback by deleting ACPITABL.DAT.
 */
DefinitionBlock ("", "SSDT", 2, "DBYGPU", "GIRQ332 ", 0x00000001)
{
    External (\_SB_, DeviceObj)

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
}
