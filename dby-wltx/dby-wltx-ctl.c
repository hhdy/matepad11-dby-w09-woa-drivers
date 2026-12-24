#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "dby-wltx-ioctl.h"

static const char* ModeStr(ULONG m) {
    switch (m) {
    case WLTX_MODE_OFF:  return "off";
    case WLTX_MODE_AUTO: return "auto";
    case WLTX_MODE_PEN:  return "pen";
    case WLTX_MODE_KB:   return "kb";
    default:             return "?";
    }
}

static const char* CoilStr(ULONG c) {
    switch (c) {
    case WLTX_COIL_PEN: return "pen";
    case WLTX_COIL_KB:  return "kb";
    default:            return "none";
    }
}

static void PrintGpios(const char* label, const ULONG cfg[WLTX_G_COUNT], const ULONG io[WLTX_G_COUNT]) {
    static const char* names[WLTX_G_COUNT] = {
        "HallPEN(23N)", "Boost(50S)", "IcEn(92N)", "PenEn(117N)",
        "SDA(119N)", "SCL(120N)", "HallKB(121N)", "INT(129S)", "KbEn(155W)"
    };
    printf("%s:\n", label);
    for (int i = 0; i < (int)WLTX_G_COUNT; ++i) {
        printf("  %-12s cfg=0x%04X io=0x%X (in=%u out=%u oe=%u)\n",
            names[i], cfg[i], io[i],
            io[i] & 1u, (io[i] >> 1) & 1u, (cfg[i] >> 9) & 1u);
    }
}

int main(int argc, char** argv) {
    HANDLE h = CreateFileW(DBY_WLTX_WIN32, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Cannot open %ls (err=%lu). Is dby-wltx running?\n", DBY_WLTX_WIN32, GetLastError());
        return 1;
    }

    DWORD ret = 0;
    if (argc >= 3 && _stricmp(argv[1], "mode") == 0) {
        ULONG m = 0xFFFFFFFFu;
        if (_stricmp(argv[2], "off") == 0) m = WLTX_MODE_OFF;
        else if (_stricmp(argv[2], "auto") == 0) m = WLTX_MODE_AUTO;
        else if (_stricmp(argv[2], "pen") == 0) m = WLTX_MODE_PEN;
        else if (_stricmp(argv[2], "kb") == 0) m = WLTX_MODE_KB;
        if (m == 0xFFFFFFFFu) {
            fprintf(stderr, "Usage: dby-wltx-ctl mode off|auto|pen|kb\n");
            CloseHandle(h);
            return 2;
        }
        if (!DeviceIoControl(h, IOCTL_DBY_WLTX_SET_MODE, &m, sizeof(m), NULL, 0, &ret, NULL)) {
            fprintf(stderr, "SET_MODE failed err=%lu\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("Set mode -> %s\n", ModeStr(m));
        Sleep(400);
    } else if (argc >= 2 && _stricmp(argv[1], "reprobe") == 0) {
        if (!DeviceIoControl(h, IOCTL_DBY_WLTX_REPROBE, NULL, 0, NULL, 0, &ret, NULL)) {
            fprintf(stderr, "REPROBE failed err=%lu\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("Triggered reprobe\n");
        Sleep(600);
    } else if (argc >= 3 && _stricmp(argv[1], "step") == 0) {
        ULONG step = (ULONG)atoi(argv[2]);
        if (!DeviceIoControl(h, IOCTL_DBY_WLTX_STEP, &step, sizeof(step), NULL, 0, &ret, NULL)) {
            fprintf(stderr, "STEP %u failed err=%lu\n", step, GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("Executed step %u\n", step);
    }

    DBY_WLTX_STATUS st;
    ZeroMemory(&st, sizeof(st));
    if (!DeviceIoControl(h, IOCTL_DBY_WLTX_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL)) {
        fprintf(stderr, "GET_STATUS failed err=%lu ret=%lu\n", GetLastError(), ret);
        CloseHandle(h);
        return 1;
    }

    printf("=== dby-wltx status (ver=0x%08X) ===\n", st.version);
    printf("chip_present=%u addr=0x%02X alt_found=0x%X pre_powered=%u en_active_low=%u\n",
        st.chipPresent, st.icAddr, st.altFound, st.prePowered, st.enActiveLow);
    printf("hw_id=0x%04X chip_id=0x%04X fw=%u.%u\n",
        st.hwId, st.chipId, st.fwMajor, st.fwMinor);
    printf("mode=%s coil=%s powered=%u tx_on=%u\n",
        ModeStr(st.mode), CoilStr(st.coil), st.powered, st.txOn);
    printf("hall_pen=%u hall_kb=%u pen_done=%u kb_done=%u pen_norsp=%u kb_norsp=%u\n",
        st.hallPenDocked, st.hallKbDocked, st.penDone, st.kbDone, st.penNoRsp, st.kbNoRsp);
    printf("rx_present=%u handshake=%u op_mode=0x%02X\n",
        st.rxPresent, st.handshakeDone, st.opMode);
    printf("vin=%u mV  iin=%u mA  vrect=%u mV  fop=%u kHz\n",
        st.vinMv, st.iinMa, st.vrectMv, st.fopKhz);
    printf("last_irq=0x%08X ept=0x%08X ask=%u fsk=%u faults=%u switches=%u\n",
        st.lastIrq, st.ept, st.askCount, st.fskCount, st.faultCount, st.switches);
    printf("i2c_busy_skips=%u i2c_errors=%u\n", st.i2cBusySkips, st.i2cErrors);
    if (st.lastAskLen) {
        printf("last_ask: %02X %02X %02X %02X %02X %02X\n",
            st.lastAsk[0], st.lastAsk[1], st.lastAsk[2],
            st.lastAsk[3], st.lastAsk[4], st.lastAsk[5]);
    }
    if (argc >= 2 && _stricmp(argv[1], "gpios") == 0) {
        PrintGpios("init_gpios", st.initGpioCfg, st.initGpioIo);
        PrintGpios("cur_gpios",  st.curGpioCfg,  st.curGpioIo);
    }

    CloseHandle(h);
    return 0;
}
