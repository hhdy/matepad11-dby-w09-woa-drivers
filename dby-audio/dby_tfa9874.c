/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Huawei MatePad 11 (DBY-W09) Quad NXP TFA9874 SmartPA Speaker Driver (Windows ARM64)
 *
 * Hardware topology (verified against DBY-W09 live_12gb.dts & pinctrl-kona.c):
 *   - I2C bus 3 (QUP0 SE3 @ 0x0098C000): GPIO 119 (SDA), GPIO 120 (SCL) on TLMM_NORTH (0x0F900000)
 *   - Shared reset GPIO: GPIO 109 on TLMM_NORTH (active-high pulse: high -> low)
 *   - 4x NXP TFA9874 @ 0x34, 0x35, 0x36, 0x37 (8-bit register, 16-bit big-endian value)
 *   - Stock register tables embedded from /odm/etc/audio/nxp/tfa9874_{0..3}_configs.xml
 *   - KEY1 unlock (type 4): reg 0xA0 = read16(0xFB) ^ 0x005A, followed by reg 0xA1 = 0x005A
 *   - TDM slot map (reg 0x26): amp i plays slot i (0..3), DCDC sink slot = (slot == 3 ? 2 : 3)
 */
#include "dby_hw.h"
#include "dby_tfa9874_tables.h"

#define TLMM_NORTH_PHYS     0x0F900000ULL
#define TLMM_TILE_SIZE      0x00100000u
#define GPIO_CFG(pin)       ((pin) * 0x1000u)
#define GPIO_IO(pin)        ((pin) * 0x1000u + 4u)
#define CFG_OUTPUT          (1u << 9)

#define PIN_I2C3_SDA        119u
#define PIN_I2C3_SCL        120u
#define PIN_TFA_RESET       109u

#define TFA_ADDR_BASE       0x34u
#define TFA_NUM_AMPS        4u
#define TFA_REG_SYS_CTRL    0x00u
#define TFA_REG_REV         0x03u
#define TFA_REG_TDM_SLOTS   0x26u
#define TFA_REG_KEY1        0xA0u
#define TFA_REG_KEY2        0xA1u
#define TFA_REG_KEY1_SRC    0xFBu
#define TFA_KEY1_XOR        0x005Au
#define TFA_KEY2_VAL        0x005Au
#define TFA_AMPE_MASK       0x0008u

static volatile u8 *g_tlmm_north;
static u32 g_saved_sda_cfg, g_saved_sda_io;
static u32 g_saved_scl_cfg, g_saved_scl_io;
static BOOLEAN g_ready;
static BOOLEAN g_powered;
static u32 g_amps_present_mask;
static u32 g_tfa_gain_step = 9u; /* TDMSPKG 6..15 (0x61[9:6]); 9 = stock POWER_ON_L (0x027C) */

static u32 pin_rd_cfg(u32 pin) { return elish_rd32(g_tlmm_north, GPIO_CFG(pin)); }
static u32 pin_rd_io(u32 pin)  { return elish_rd32(g_tlmm_north, GPIO_IO(pin)); }
static void pin_wr_cfg(u32 pin, u32 v) { elish_wr32(g_tlmm_north, GPIO_CFG(pin), v); }
static void pin_wr_io(u32 pin, u32 v)  { elish_wr32(g_tlmm_north, GPIO_IO(pin), v); }

/* ---------------- Open-Drain GPIO Bit-Bang I2C on GPIO 119 / 120 ---------------- */

static void i2c_line(u32 pin, BOOLEAN release)
{
    pin_wr_io(pin, 0u);
    /* Release = input (external pull-up pulls line high); drive low = output 0 */
    pin_wr_cfg(pin, release ? 0u : CFG_OUTPUT);
}

static BOOLEAN i2c_level(u32 pin)
{
    return (pin_rd_io(pin) & 1u) != 0u;
}

static BOOLEAN i2c_take(void)
{
    if (!g_tlmm_north) return FALSE;
    g_saved_sda_cfg = pin_rd_cfg(PIN_I2C3_SDA);
    g_saved_sda_io  = pin_rd_io(PIN_I2C3_SDA);
    g_saved_scl_cfg = pin_rd_cfg(PIN_I2C3_SCL);
    g_saved_scl_io  = pin_rd_io(PIN_I2C3_SCL);

    i2c_line(PIN_I2C3_SDA, TRUE);
    i2c_line(PIN_I2C3_SCL, TRUE);
    elish_spin_us(15);
    if (!i2c_level(PIN_I2C3_SDA) || !i2c_level(PIN_I2C3_SCL)) {
        /* Clock out up to 9 pulses in case a slave held SDA low */
        for (u32 k = 0; k < 9 && !i2c_level(PIN_I2C3_SDA); k++) {
            i2c_line(PIN_I2C3_SCL, FALSE); elish_spin_us(5);
            i2c_line(PIN_I2C3_SCL, TRUE);  elish_spin_us(5);
        }
        if (!i2c_level(PIN_I2C3_SDA) || !i2c_level(PIN_I2C3_SCL)) {
            pin_wr_io(PIN_I2C3_SDA, g_saved_sda_io & 2u);
            pin_wr_cfg(PIN_I2C3_SDA, g_saved_sda_cfg);
            pin_wr_io(PIN_I2C3_SCL, g_saved_scl_io & 2u);
            pin_wr_cfg(PIN_I2C3_SCL, g_saved_scl_cfg);
            return FALSE;
        }
    }
    return TRUE;
}

static void i2c_give(void)
{
    if (!g_tlmm_north) return;
    pin_wr_io(PIN_I2C3_SDA, g_saved_sda_io & 2u);
    pin_wr_cfg(PIN_I2C3_SDA, g_saved_sda_cfg);
    pin_wr_io(PIN_I2C3_SCL, g_saved_scl_io & 2u);
    pin_wr_cfg(PIN_I2C3_SCL, g_saved_scl_cfg);
}

static void i2c_scl_high(void)
{
    i2c_line(PIN_I2C3_SCL, TRUE);
    for (u32 w = 0; w < 200 && !i2c_level(PIN_I2C3_SCL); w++) elish_spin_us(1);
    elish_spin_us(2);
}

static void i2c_start(void)
{
    i2c_line(PIN_I2C3_SDA, TRUE);
    i2c_scl_high();
    i2c_line(PIN_I2C3_SDA, FALSE);
    elish_spin_us(2);
    i2c_line(PIN_I2C3_SCL, FALSE);
    elish_spin_us(2);
}

static void i2c_stop(void)
{
    i2c_line(PIN_I2C3_SDA, FALSE);
    elish_spin_us(2);
    i2c_scl_high();
    i2c_line(PIN_I2C3_SDA, TRUE);
    elish_spin_us(3);
}

static BOOLEAN i2c_write_byte(u8 b)
{
    for (int bit = 7; bit >= 0; bit--) {
        i2c_line(PIN_I2C3_SDA, ((b >> bit) & 1u) != 0u);
        elish_spin_us(1);
        i2c_scl_high();
        i2c_line(PIN_I2C3_SCL, FALSE);
        elish_spin_us(1);
    }
    i2c_line(PIN_I2C3_SDA, TRUE);
    elish_spin_us(1);
    i2c_scl_high();
    BOOLEAN ack = !i2c_level(PIN_I2C3_SDA);
    i2c_line(PIN_I2C3_SCL, FALSE);
    elish_spin_us(1);
    return ack;
}

static u8 i2c_read_byte(BOOLEAN send_ack)
{
    u8 b = 0;
    i2c_line(PIN_I2C3_SDA, TRUE);
    for (int bit = 7; bit >= 0; bit--) {
        elish_spin_us(1);
        i2c_scl_high();
        if (i2c_level(PIN_I2C3_SDA)) b |= (u8)(1u << bit);
        i2c_line(PIN_I2C3_SCL, FALSE);
        elish_spin_us(1);
    }
    i2c_line(PIN_I2C3_SDA, !send_ack);
    elish_spin_us(1);
    i2c_scl_high();
    i2c_line(PIN_I2C3_SCL, FALSE);
    i2c_line(PIN_I2C3_SDA, TRUE);
    elish_spin_us(1);
    return b;
}

static BOOLEAN tfa_read16(u8 addr, u8 reg, u16 *out)
{
    BOOLEAN ok = FALSE;
    i2c_start();
    if (i2c_write_byte((u8)(addr << 1)) && i2c_write_byte(reg)) {
        i2c_start();
        if (i2c_write_byte((u8)((addr << 1) | 1u))) {
            u8 hi = i2c_read_byte(TRUE);
            u8 lo = i2c_read_byte(FALSE);
            if (out) *out = (u16)(((u16)hi << 8) | lo);
            ok = TRUE;
        }
    }
    i2c_stop();
    return ok;
}

static BOOLEAN tfa_write16(u8 addr, u8 reg, u16 val)
{
    BOOLEAN ok = FALSE;
    i2c_start();
    if (i2c_write_byte((u8)(addr << 1)) &&
        i2c_write_byte(reg) &&
        i2c_write_byte((u8)(val >> 8)) &&
        i2c_write_byte((u8)(val & 0xFFu))) {
        ok = TRUE;
    }
    i2c_stop();
    return ok;
}

static BOOLEAN tfa_rmw16(u8 addr, u8 reg, u16 mask, u16 val)
{
    if (mask == 0xFFFFu) return tfa_write16(addr, reg, val);
    u16 cur = 0;
    if (!tfa_read16(addr, reg, &cur)) return FALSE;
    return tfa_write16(addr, reg, (u16)((cur & ~mask) | (val & mask)));
}

/* Staged anti-pop power-on for all active TFA9874 amps simultaneously:
 * 1) Pre-set Reg 0x61 to minimum analog gain (step 0 = 0x003C) with AMPE=0, DCA=0 (follower).
 * 2) Wake PLL + VREF (PWDN=0, MANCOLD/MANSCONF) while AMPE=0 and DCA=0,
 *    then wait 20 ms for TDM PLL and internal bias to settle at VBAT.
 * 3) Enable Class-D H-bridge (AMPE=1) at minimum gain in follower mode (DCA=0) to minimize
 *    common-mode voltage step, settle 8 ms, apply 0x44/0x48, settle 4 ms, then enable boost
 *    (DCA=1) and settle 4 ms.
 * 4) Smoothly ramp Reg 0x61 analog gain from step 1 up to g_tfa_gain_step (2 ms/step).
 * Total duration ~54 ms, staying strictly inside the 60 ms ADSP zero-silence warmup window. */
static BOOLEAN tfa_soft_power_on(u32 active_mask)
{
    BOOLEAN ok = TRUE;
    if (!active_mask) return TRUE;

    /* Stage 1: Minimum analog gain + TDM config, keep AMPE=0 and DCA=0 (follower mode) */
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        if (!tfa_write16(addr, 0x61u, 0x003Cu)) ok = FALSE;
        if (!tfa_rmw16(addr, 0x22u, 0x0600u, 0x0400u)) ok = FALSE;
        if (!tfa_rmw16(addr, 0x00u, 0x0018u, 0x0000u)) ok = FALSE; /* AMPE=0, DCA=0 */
    }

    /* Stage 2: Wake PLL & VREF in follower mode while H-bridge is off (AMPE=0) */
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        if (!tfa_rmw16(addr, 0x00u, 0x0001u, 0x0000u)) ok = FALSE; /* PWDN=0 */
        if (!tfa_rmw16(addr, 0x01u, 0x0014u, 0x0014u)) ok = FALSE; /* MANCOLD/MANSCONF */
    }
    elish_sleep_ms(20);

    /* Stage 3: Enable Class-D H-bridge at minimum gain & VBAT follower voltage (DCA=0) */
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        if (!tfa_rmw16(addr, 0x00u, 0x0008u, 0x0008u)) ok = FALSE; /* AMPE=1 */
    }
    elish_sleep_ms(8);

    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        u16 dummy = 0;
        (void)tfa_read16(addr, 0x00u, &dummy);
        if (!tfa_rmw16(addr, 0x44u, 0x0040u, 0x0040u)) ok = FALSE;
        if (!tfa_write16(addr, 0x48u, 0x0000u)) ok = FALSE;
    }
    elish_sleep_ms(4);

    /* Enable DC-DC boost smoothly after H-bridge common-mode has settled */
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        if (!tfa_rmw16(addr, 0x00u, 0x0010u, 0x0010u)) ok = FALSE; /* DCA=1 */
    }
    elish_sleep_ms(4);

    /* Stage 4: Smooth analog gain ramp from step 1 up to g_tfa_gain_step */
    for (u32 s = 1u; s <= g_tfa_gain_step; s++) {
        u16 gval = (u16)(((s & 0xFu) << 6) | 0x003Cu);
        for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
            if (!(active_mask & (1u << i))) continue;
            (void)tfa_write16((u8)(TFA_ADDR_BASE + i), 0x61u, gval);
        }
        elish_sleep_ms(2);
    }

    return ok;
}

/* ---------------- TFA9874 Scene Execution ---------------- */

static BOOLEAN tfa_apply_scene(u32 idx, const TFA_REG_OP *ops, u32 count)
{
    u8 addr = (u8)(TFA_ADDR_BASE + idx);
    for (u32 i = 0; i < count; i++) {
        u8 reg = ops[i].reg;
        u16 mask = ops[i].mask;
        u16 val = ops[i].val;
        u8 ty = ops[i].type;

        if (ty == 3u) {
            /* skip */
        } else if (ty == 2u || mask == 0u) {
            /* delay only */
        } else if (ty == 1u || ty == 5u) {
            u16 dummy = 0;
            (void)tfa_read16(addr, reg, &dummy);
        } else if (ty == 4u || reg == TFA_REG_KEY1) {
            /* Dynamic KEY1 = read(0xFB) ^ 0x005A, then KEY2 = 0x005A */
            u16 src = 0;
            if (!tfa_read16(addr, TFA_REG_KEY1_SRC, &src)) return FALSE;
            if (!tfa_write16(addr, TFA_REG_KEY1, (u16)(src ^ TFA_KEY1_XOR))) return FALSE;
            if (!tfa_write16(addr, TFA_REG_KEY2, TFA_KEY2_VAL)) return FALSE;
        } else {
            u16 next = val;
            if (reg == 0x61u && mask == 0xFFFFu && val == 0x027Cu) {
                next = (u16)(((g_tfa_gain_step & 0xFu) << 6) | 0x003Cu);
            }
            if (mask != 0xFFFFu) {
                u16 cur = 0;
                if (!tfa_read16(addr, reg, &cur)) return FALSE;
                next = (u16)((cur & ~mask) | (val & mask));
            }
            if (!tfa_write16(addr, reg, next)) return FALSE;
        }
        if (ops[i].delay_ms) elish_sleep_ms(ops[i].delay_ms);
    }
    return TRUE;
}

static u32 read_reg_dword(PCWSTR val_name, u32 def_val);

static void tfa_set_slots(void)
{
    /* Assign unique TDM speaker slots 0..3, non-colliding DCDC sink slot,
     * and enable only TDMSPKE (0x23=0x0001) to disable unused DCDC ch1 & TDM TX (DATA1). */
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(g_amps_present_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        (void)tfa_write16(addr, 0x23u, 0x0001u);
        u16 cur = 0;
        if (!tfa_read16(addr, TFA_REG_TDM_SLOTS, &cur)) continue;
        u8 spk_slot = (u8)i;
        u8 dcdc_slot = (spk_slot == 3u) ? 2u : 3u;
        u16 next = (u16)((cur & ~0x0077u) | ((u16)(dcdc_slot & 7u) << 4) | (spk_slot & 7u));
        (void)tfa_write16(addr, TFA_REG_TDM_SLOTS, next);
    }
}

/* ---------------- Public Speaker API (called by dby_sound.c) ---------------- */

BOOLEAN elish_speaker_prepare(void)
{
    if (g_ready) return TRUE;
    if (!g_tlmm_north) {
        g_tlmm_north = (volatile u8 *)elish_map_io(TLMM_NORTH_PHYS, TLMM_TILE_SIZE, FALSE);
        if (!g_tlmm_north) {
            elish_log("tfa9874: map TLMM_NORTH failed\n");
            return FALSE;
        }
    }

    /* Hardware reset pulse on GPIO 109 (live_12gb.dts ctl_sequence = <1 1 0 1>) */
    pin_wr_io(PIN_TFA_RESET, 2u);
    pin_wr_cfg(PIN_TFA_RESET, CFG_OUTPUT | (1u << 6)); /* 4 mA output high */
    elish_sleep_ms(5);
    pin_wr_io(PIN_TFA_RESET, 0u);
    elish_sleep_ms(10);

    if (!i2c_take()) {
        elish_log("tfa9874: i2c3 (GPIO 119/120) busy/stuck low\n");
        return FALSE;
    }

    g_amps_present_mask = 0;
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        u16 rev = 0;
        if (tfa_read16(addr, TFA_REG_REV, &rev)) {
            g_amps_present_mask |= (1u << i);
            BOOLEAN ok = tfa_apply_scene(i, g_tfa_init_chip[i].ops, g_tfa_init_chip[i].count);
            (void)tfa_write16(addr, 0x61u, 0x003Cu); /* Keep minimum analog gain while powered down */
            elish_log("tfa9874: amp%u @0x%02x rev=0x%04x INIT_CHIP=%u\n", i, addr, rev, ok);
        } else {
            elish_log("tfa9874: amp%u @0x%02x NACK\n", i, addr);
        }
    }
    tfa_set_slots();
    i2c_give();

    elish_log("tfa9874: prepare done present_mask=0x%x\n", g_amps_present_mask);
    g_ready = (g_amps_present_mask != 0u);
    return g_ready;
}

static u32 read_reg_dword(PCWSTR val_name, u32 def_val)
{
    UNICODE_STRING key_path, vname;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    RtlInitUnicodeString(&key_path, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\dby-audio\\Parameters");
    InitializeObjectAttributes(&oa, &key_path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hk, KEY_READ, &oa))) return def_val;
    RtlInitUnicodeString(&vname, val_name);
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16];
    ULONG res_len = 0;
    u32 out = def_val;
    if (NT_SUCCESS(ZwQueryValueKey(hk, &vname, KeyValuePartialInformation, buf, sizeof(buf), &res_len))) {
        KEY_VALUE_PARTIAL_INFORMATION *kv = (KEY_VALUE_PARTIAL_INFORMATION *)buf;
        if (kv->Type == REG_DWORD && kv->DataLength >= sizeof(u32)) {
            out = *(const u32 *)kv->Data;
        }
    }
    ZwClose(hk);
    return out;
}

BOOLEAN elish_speaker_start(void)
{
    if (g_powered && g_ready) return TRUE;
    if (!g_ready && !elish_speaker_prepare()) return FALSE;
    u32 amp_mask = read_reg_dword(L"AmpMask", 0xFu);
    u32 step = read_reg_dword(L"TfaGainStep", 9u);
    if (step < 6u) step = 6u;
    if (step > 15u) step = 15u;
    g_tfa_gain_step = step;
    if (!i2c_take()) return FALSE;
    tfa_set_slots();
    u32 active_mask = g_amps_present_mask & amp_mask;
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(g_amps_present_mask & (1u << i))) continue;
        if (!(amp_mask & (1u << i))) {
            (void)tfa_apply_scene(i, g_tfa_power_off_l[i].ops, g_tfa_power_off_l[i].count);
            elish_log("tfa9874: amp%u MUTED by AmpMask=0x%x\n", i, amp_mask);
        }
    }
    BOOLEAN ok = tfa_soft_power_on(active_mask);
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(active_mask & (1u << i))) continue;
        u8 addr = (u8)(TFA_ADDR_BASE + i);
        u16 st0 = 0, st10 = 0, st11 = 0, r23 = 0, r26 = 0, r61 = 0;
        (void)tfa_read16(addr, 0x00u, &st0);
        (void)tfa_read16(addr, 0x10u, &st10);
        (void)tfa_read16(addr, 0x11u, &st11);
        (void)tfa_read16(addr, 0x23u, &r23);
        (void)tfa_read16(addr, 0x26u, &r26);
        (void)tfa_read16(addr, 0x61u, &r61);
        elish_log("tfa9874: amp%u SOFT_POWER_ON=%u r00=0x%04x r10=0x%04x r11=0x%04x r23=0x%04x r26=0x%04x r61=0x%04x\n",
                  i, ok, st0, st10, st11, r23, r26, r61);
    }
    i2c_give();
    g_powered = TRUE;
    return TRUE;
}

void elish_speaker_diag_dump(void)
{
    if (!g_powered || !g_amps_present_mask) return;
    if (!i2c_take()) return;
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(g_amps_present_mask & (1u << i))) continue;
        u8 a = (u8)(TFA_ADDR_BASE + i);
        u16 r00=0, r10=0, r11=0, r12=0, r13=0, r23=0, r26=0, r27=0;
        (void)tfa_read16(a, 0x00u, &r00);
        (void)tfa_read16(a, 0x10u, &r10);
        (void)tfa_read16(a, 0x11u, &r11);
        (void)tfa_read16(a, 0x12u, &r12);
        (void)tfa_read16(a, 0x13u, &r13);
        (void)tfa_read16(a, 0x23u, &r23);
        (void)tfa_read16(a, 0x26u, &r26);
        (void)tfa_read16(a, 0x27u, &r27);
        elish_log("tfa9874: mid amp%u r00=0x%04x r10=0x%04x r11=0x%04x r12=0x%04x r13=0x%04x r23=0x%04x r26=0x%04x r27=0x%04x\n",
                  i, r00, r10, r11, r12, r13, r23, r26, r27);
    }
    i2c_give();
}

BOOLEAN elish_speaker_volume(u32 attenuation_eighths_db, u32 step_ms)
{
    /* Volume is applied smoothly in software inside dby_sound.c before 4-ch TDM packing */
    UNREFERENCED_PARAMETER(attenuation_eighths_db);
    UNREFERENCED_PARAMETER(step_ms);
    return TRUE;
}

BOOLEAN elish_speaker_healthy(void)
{
    if (!g_powered || !g_amps_present_mask) return TRUE;
    if (!i2c_take()) return TRUE;
    BOOLEAN lost = FALSE;
    for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
        if (!(g_amps_present_mask & (1u << i))) continue;
        u16 r0 = 0;
        if (tfa_read16((u8)(TFA_ADDR_BASE + i), TFA_REG_SYS_CTRL, &r0) && !(r0 & TFA_AMPE_MASK)) {
            lost = TRUE;
        }
    }
    if (lost) {
        elish_log("tfa9874: AMPE lost, re-applying soft power-on\n");
        tfa_set_slots();
        (void)tfa_soft_power_on(g_amps_present_mask);
    }
    i2c_give();
    return TRUE;
}

void elish_speaker_stop(void)
{
    if (!g_powered || !g_tlmm_north) return;
    if (i2c_take()) {
        /* Ramp analog gain down smoothly before disabling H-bridge to prevent power-off pop */
        for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
            if (!(g_amps_present_mask & (1u << i))) continue;
            (void)tfa_write16((u8)(TFA_ADDR_BASE + i), 0x61u, 0x003Cu);
        }
        elish_sleep_ms(3);
        for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
            if (!(g_amps_present_mask & (1u << i))) continue;
            (void)tfa_rmw16((u8)(TFA_ADDR_BASE + i), 0x00u, 0x0008u, 0x0000u);
        }
        elish_sleep_ms(5);
        for (u32 i = 0; i < TFA_NUM_AMPS; i++) {
            if (!(g_amps_present_mask & (1u << i))) continue;
            (void)tfa_apply_scene(i, g_tfa_power_off_l[i].ops, g_tfa_power_off_l[i].count);
        }
        i2c_give();
    }
    g_powered = FALSE;
}

void elish_speaker_quiesce(void)
{
    elish_speaker_stop();
}

void elish_speaker_shutdown(void)
{
    elish_speaker_stop();
    g_ready = FALSE;
    g_amps_present_mask = 0;
    if (g_tlmm_north) {
        elish_unmap_io((void *)g_tlmm_north, TLMM_TILE_SIZE);
        g_tlmm_north = NULL;
    }
}
