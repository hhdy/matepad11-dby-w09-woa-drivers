// dby-pen-agent.cpp - Headless auto-reconnecting Huawei M-Pencil (VID 12D1 / PID 10A5) companion agent
// Runs silently in the interactive user session (zero console window) so WinRT BLE GATT (BluetoothUserService)
// works reliably across login, sleep/resume, and Bluetooth reconnects without manual launching.
//
// Build (ARM64, GUI subsystem = zero console window):
//   cl /nologo /O2 /W3 /std:c++20 /EHsc /MT dby-pen-agent.cpp ...
//      /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup windowsapp.lib hid.lib setupapi.lib user32.lib
//
// Optional flags:
//   --addr XX:XX:XX:XX:XX:XX   Override auto-discovery with a specific BLE MAC
//   --console                  Allocate/attach console for live diagnostics
//   --log                      Enable opt-in log file (%TEMP%\dby_pen_agent.log, capped ~256 KB)
//   --sec N                    Exit automatically after N seconds (for testing)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <shellapi.h>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::Devices::Enumeration;
using namespace Windows::Devices::Bluetooth;
using namespace Windows::Devices::Bluetooth::Advertisement;
using namespace Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace Windows::Storage::Streams;

#define IOCTL_DBYPEN_SET_STATE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DBYPEN_GET_STATS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)

struct DBY_PEN_STATE {
    ULONG connected;
    ULONG tipDown;
    ULONG pressure;
    ULONG buttons;    // bits 0..15: buttons (bit0=eraser), bits 16..23: freq1, bits 24..31: freq2
    ULONG dumpFrames;
};

struct DBY_PEN_STATS {
    ULONG penDesired;
    ULONG penAcked;
    ULONG penFrameCount;
    ULONG penTrailerNonZero;
    ULONG penDumpWritten;
    ULONG lastPenMagic;
    ULONG lastPressure;
    ULONG lastStatus;
};

static const guid HPP_SVC{ 0x0000fe40, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };
static const guid HPP_TX { 0x0000fe41, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };
static const guid HPP_RX { 0x0000fe42, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };

static constexpr uint16_t MPENCIL_VID = 0x12D1;
static constexpr uint16_t MPENCIL_PID = 0x10A5;

static std::atomic<bool> g_exit{ false };
static bool g_optConsole = false;
static bool g_optLog = false;
static std::mutex g_logMtx;
static std::wstring g_logPath;

static void LogMsg(const char* fmt, ...) {
    if (!g_optConsole && !g_optLog) return;
    char body[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    SYSTEMTIME st = {};
    GetLocalTime(&st);
    char line[600];
    int n = snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] %s\r\n",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);
    if (n <= 0) return;

    std::lock_guard<std::mutex> lk(g_logMtx);
    if (g_optConsole) {
        fputs(line, stdout);
        fflush(stdout);
    }
    if (g_optLog && !g_logPath.empty()) {
        HANDLE f = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz = {};
            if (GetFileSizeEx(f, &sz) && sz.QuadPart > 256 * 1024) {
                CloseHandle(f);
                f = CreateFileW(g_logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            }
            if (f != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                WriteFile(f, line, (DWORD)n, &wr, nullptr);
                CloseHandle(f);
            }
        }
    }
}

static void LogHex(const char* prefix, const uint8_t* p, size_t len) {
    if (!g_optConsole && !g_optLog) return;
    char buf[256];
    int pos = snprintf(buf, sizeof(buf), "%s (%zuB):", prefix, len);
    for (size_t i = 0; i < len && i < 24 && pos < (int)sizeof(buf) - 6; i++) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, " %02X", p[i]);
    }
    if (len > 24 && pos < (int)sizeof(buf) - 6) snprintf(buf + pos, sizeof(buf) - pos, " ...");
    LogMsg("%s", buf);
}

static uint64_t ParseMac(const std::wstring& s) {
    uint64_t v = 0;
    for (wchar_t c : s) {
        if (c >= L'0' && c <= L'9') v = (v << 4) | (uint64_t)(c - L'0');
        else if (c >= L'a' && c <= L'f') v = (v << 4) | (uint64_t)(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') v = (v << 4) | (uint64_t)(c - L'A' + 10);
    }
    return v;
}

static bool IsPencilName(std::wstring name) {
    for (auto& ch : name) ch = towlower(ch);
    return name.find(L"m-pencil") != std::wstring::npos ||
           name.find(L"mpencil") != std::wstring::npos ||
           name.find(L"pencil") != std::wstring::npos;
}

static IBuffer MakeBuf(const uint8_t* data, size_t len) {
    DataWriter dw;
    dw.WriteBytes(array_view<const uint8_t>(data, data + len));
    return dw.DetachBuffer();
}

// Mutex-protected driver handle wrapper (reopens cleanly if dby-touch.sys restarts)
class DrvClient {
public:
    ~DrvClient() { Close(); }

    void OpenIfNeeded() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (h_ != INVALID_HANDLE_VALUE) return;
        h_ = CreateFileW(L"\\\\.\\DbyBacklight", GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ != INVALID_HANDLE_VALUE) {
            LogMsg("[drv] opened \\\\.\\DbyBacklight");
        }
    }

    void Close() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (h_ != INVALID_HANDLE_VALUE) {
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
            LogMsg("[drv] closed \\\\.\\DbyBacklight");
        }
    }

    bool SetPenState(ULONG connected, ULONG tipDown, ULONG pressure, ULONG buttons, ULONG dumpFrames = 0) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (h_ == INVALID_HANDLE_VALUE) {
            h_ = CreateFileW(L"\\\\.\\DbyBacklight", GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h_ == INVALID_HANDLE_VALUE) return false;
            LogMsg("[drv] opened \\\\.\\DbyBacklight");
        }
        DBY_PEN_STATE ps = { connected, tipDown, pressure, buttons, dumpFrames };
        DWORD ret = 0;
        if (!DeviceIoControl(h_, IOCTL_DBYPEN_SET_STATE, &ps, sizeof(ps), nullptr, 0, &ret, nullptr)) {
            DWORD err = GetLastError();
            LogMsg("[drv] SET_STATE failed err=%lu -> resetting handle", err);
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
            return false;
        }
        return true;
    }

    bool GetPenStats(DBY_PEN_STATS& st) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (h_ == INVALID_HANDLE_VALUE) return false;
        DWORD ret = 0;
        if (!DeviceIoControl(h_, IOCTL_DBYPEN_GET_STATS, nullptr, 0, &st, sizeof(st), &ret, nullptr)) {
            DWORD err = GetLastError();
            LogMsg("[drv] GET_STATS failed err=%lu -> resetting handle", err);
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
            return false;
        }
        return true;
    }

private:
    std::mutex mtx_;
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

// Thread-safe per-BLE-session pen state (fixes shared static race & 0x58 clobbering tipDown!)
struct PenSharedState {
    std::mutex mtx;
    bool tipDown = false;
    uint16_t pressure = 0;
    uint16_t buttons = 0;   // reserved low 16 bits (bit0 = eraser)
    uint8_t stylusId = 0x05;
    uint8_t f1 = 0x8B;
    uint8_t f2 = 0xC3;
    int zeroCnt = 0;
    ULONGLONG lastTipIoMs = 0;
    std::atomic<uint32_t> hidReports{ 0 };
};

static ULONG PackButtons(const PenSharedState& s) {
    // Keep exact DBY_PEN_STATE ABI compatible with dby-touch.sys v40:
    // bits 0..15 = buttons, bits 16..23 = freq1, bits 24..31 = freq2.
    return ((ULONG)s.f2 << 24) | ((ULONG)s.f1 << 16) | (ULONG)(s.buttons & 0xFFFFu);
}

static bool SendCurrentState(DrvClient& drv, PenSharedState& ps, bool connected) {
    ULONG tip = 0, pres = 0, pack = 0;
    {
        std::lock_guard<std::mutex> lk(ps.mtx);
        if (connected) {
            tip = ps.tipDown ? 1u : 0u;
            pres = ps.tipDown ? (ps.pressure > 0 ? ps.pressure : 15u) : 0u;
            pack = PackButtons(ps);
            if (ps.tipDown) ps.lastTipIoMs = GetTickCount64();
        } else {
            ps.tipDown = false;
            ps.pressure = 0;
            ps.zeroCnt = 0;
        }
    }
    return drv.SetPenState(connected ? 1u : 0u, tip, pres, pack, 0u);
}

static void HidReaderThread(HANDLE h, HANDLE stopEv, uint16_t usagePage, uint16_t usage,
                            uint16_t reportLen, DrvClient* drv, PenSharedState* ps) {
    std::vector<uint8_t> buf(reportLen ? reportLen : 64, 0);
    std::vector<uint8_t> prev;
    HANDLE ovEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    int printCount = 0;

    if (ovEv) {
        while (!g_exit && WaitForSingleObject(stopEv, 0) == WAIT_TIMEOUT) {
            OVERLAPPED ov = {};
            ov.hEvent = ovEv;
            ResetEvent(ovEv);
            DWORD got = 0;
            BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &got, &ov);
            if (!ok) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = { stopEv, ovEv };
                    DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (w != WAIT_OBJECT_0 + 1) {
                        CancelIoEx(h, &ov);
                        GetOverlappedResult(h, &ov, &got, TRUE);
                        break;
                    }
                    if (!GetOverlappedResult(h, &ov, &got, FALSE)) {
                        LogMsg("[hid 0x%04X/0x%04X] overlapped ended err=%lu", usagePage, usage, GetLastError());
                        break;
                    }
                } else {
                    LogMsg("[hid 0x%04X/0x%04X] ReadFile ended err=%lu", usagePage, usage, err);
                    break;
                }
            }
            if (got == 0) continue;
            ps->hidReports++;

            if (g_optConsole || g_optLog) {
                bool changed = (prev.size() != got || memcmp(prev.data(), buf.data(), got) != 0);
                if (changed && (buf[0] != 0x55 || printCount < 12)) {
                    prev.assign(buf.begin(), buf.begin() + got);
                    char tag[64];
                    snprintf(tag, sizeof(tag), "[hid up=0x%04X rid=0x%02X]", usagePage, buf[0]);
                    LogHex(tag, buf.data(), got);
                    if (buf[0] == 0x55) printCount++;
                }
            }

            if (buf[0] == 0x58 && got >= 7) {
                // FIX: Preserve current tipDown/pressure instead of clobbering them to 0 mid-stroke!
                ULONG tip = 0, pres = 0, pack = 0;
                bool freqChanged = false;
                {
                    std::lock_guard<std::mutex> lk(ps->mtx);
                    uint8_t id = buf[4];
                    uint8_t nf1 = buf[5];
                    uint8_t nf2 = buf[6];
                    if (id >= 1 && id <= 5) ps->stylusId = id;
                    if (nf1 > 0 && nf1 < 0xF2 && nf2 > 0 && nf2 < 0xF2 &&
                        (nf1 != ps->f1 || nf2 != ps->f2)) {
                        ps->f1 = nf1;
                        ps->f2 = nf2;
                        freqChanged = true;
                    }
                    tip = ps->tipDown ? 1u : 0u;
                    pres = ps->tipDown ? (ps->pressure > 0 ? ps->pressure : 15u) : 0u;
                    pack = PackButtons(*ps);
                    if (ps->tipDown) ps->lastTipIoMs = GetTickCount64();
                }
                if (freqChanged) {
                    LogMsg("[hid 0x58] updated freq=%02X/%02X (kept tip=%lu pres=%lu)",
                           (unsigned)((pack >> 16) & 0xFF), (unsigned)((pack >> 24) & 0xFF), tip, pres);
                    drv->SetPenState(1u, tip, pres, pack, 0u);
                }
            } else if (buf[0] == 0x55 && got >= 9) {
                ULONG tip = 0, pres = 0, pack = 0;
                uint16_t p1 = (uint16_t)(buf[3] | ((uint16_t)buf[4] << 8));
                uint16_t p2 = (uint16_t)(buf[7] | ((uint16_t)buf[8] << 8));
                uint16_t p = (p2 > 0) ? p2 : p1;
                {
                    std::lock_guard<std::mutex> lk(ps->mtx);
                    if (buf[1] > 0 && buf[1] < 0xF2 && buf[2] > 0 && buf[2] < 0xF2) {
                        ps->f1 = buf[1];
                        ps->f2 = buf[2];
                    }
                    ps->pressure = p;
                    if (p >= 15) {
                        ps->tipDown = true;
                        ps->zeroCnt = 0;
                    } else if (p < 10) {
                        if (++ps->zeroCnt >= 3) ps->tipDown = false;
                    }
                    tip = ps->tipDown ? 1u : 0u;
                    pres = ps->tipDown ? (p > 0 ? p : 15u) : 0u;
                    pack = PackButtons(*ps);
                    if (ps->tipDown) ps->lastTipIoMs = GetTickCount64();
                }
                drv->SetPenState(1u, tip, pres, pack, 0u);
            }
        }
        CloseHandle(ovEv);
    }
    CloseHandle(h);
}

static int OpenPencilHidDevices(HANDLE stopEv, DrvClient& drv, PenSharedState& ps,
                                std::vector<std::thread>& threads) {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO info = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return 0;

    int opened = 0;
    SP_DEVICE_INTERFACE_DATA ifData = {};
    ifData.cbSize = sizeof(ifData);

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(info, nullptr, &hidGuid, idx, &ifData); idx++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(info, &ifData, nullptr, 0, &req, nullptr);
        if (req == 0) continue;
        std::vector<uint8_t> detBuf(req);
        auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detBuf.data());
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(info, &ifData, det, req, nullptr, nullptr)) continue;

        HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(det->DevicePath, GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OVERLAPPED, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr = {};
        attr.Size = sizeof(attr);
        if (!HidD_GetAttributes(h, &attr) || attr.VendorID != MPENCIL_VID || attr.ProductID != MPENCIL_PID) {
            CloseHandle(h);
            continue;
        }

        PHIDP_PREPARSED_DATA ppd = nullptr;
        HIDP_CAPS caps = {};
        if (HidD_GetPreparsedData(h, &ppd)) {
            HidP_GetCaps(ppd, &caps);
            HidD_FreePreparsedData(ppd);
        }
        LogMsg("[hid] opened M-Pencil up=0x%04X u=0x%04X inLen=%u",
               caps.UsagePage, caps.Usage, caps.InputReportByteLength);
        threads.emplace_back(HidReaderThread, h, stopEv, caps.UsagePage, caps.Usage,
                             caps.InputReportByteLength, &drv, &ps);
        opened++;
    }
    SetupDiDestroyDeviceInfoList(info);
    return opened;
}

static bool TryPair(DeviceInformation const& di) {
    if (di.Pairing().IsPaired()) return true;
    auto custom = di.Pairing().Custom();
    auto tok = custom.PairingRequested([](DeviceInformationCustomPairing const&,
                                          DevicePairingRequestedEventArgs const& args) {
        LogMsg("[pair] PairingRequested kind=%d -> Accept()", (int)args.PairingKind());
        args.Accept();
    });
    const DevicePairingProtectionLevel levels[] = {
        DevicePairingProtectionLevel::Default,
        DevicePairingProtectionLevel::Encryption,
        DevicePairingProtectionLevel::None
    };
    const DevicePairingKinds kinds = DevicePairingKinds::ConfirmOnly | DevicePairingKinds::ConfirmPinMatch;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok && !g_exit; attempt++) {
        if (attempt > 0) Sleep(1500);
        try {
            auto pr = custom.PairAsync(kinds, levels[attempt % 3]).get();
            LogMsg("[pair] attempt=%d status=%d", attempt + 1, (int)pr.Status());
            if (pr.Status() == DevicePairingResultStatus::Paired ||
                pr.Status() == DevicePairingResultStatus::AlreadyPaired) {
                ok = true;
            }
        } catch (...) {
            LogMsg("[pair] attempt=%d exception", attempt + 1);
        }
    }
    custom.PairingRequested(tok);
    return ok;
}

static BluetoothLEDevice DiscoverPencil(uint64_t overrideMac, bool* outSawAdv) {
    if (outSawAdv) *outSawAdv = false;
    if (overrideMac != 0) {
        try {
            auto ble = BluetoothLEDevice::FromBluetoothAddressAsync(overrideMac).get();
            if (ble) {
                if (ble.ConnectionStatus() == BluetoothConnectionStatus::Connected) return ble;
                // Keep looking for advertisement below before triggering active connect
            }
        } catch (...) {}
    }

    // 1. Check already-paired BLE devices matching M-Pencil name (never pokes unrelated keyboard/mouse!)
    BluetoothLEDevice pairedFallback{ nullptr };
    uint64_t pairedMac = overrideMac;
    try {
        auto sel = BluetoothLEDevice::GetDeviceSelectorFromPairingState(true);
        auto devs = DeviceInformation::FindAllAsync(sel).get();
        for (auto const& di : devs) {
            if (g_exit) return nullptr;
            if (!IsPencilName(di.Name().c_str())) continue;
            try {
                auto ble = BluetoothLEDevice::FromIdAsync(di.Id()).get();
                if (!ble) continue;
                if (ble.ConnectionStatus() == BluetoothConnectionStatus::Connected) {
                    LogMsg("[ble] found connected paired '%ls' addr=0x%012llX",
                           di.Name().c_str(), (unsigned long long)ble.BluetoothAddress());
                    return ble;
                }
                if (!pairedFallback) {
                    pairedFallback = ble;
                    if (pairedMac == 0) pairedMac = ble.BluetoothAddress();
                }
            } catch (...) {}
        }
    } catch (...) {}

    // 2. Passive advertisement listen (low power, max 4s) for paired MAC, HPP_SVC (FE40), or M-Pencil name.
    //    Also returns immediately if Windows auto-connects pairedFallback (e.g., on undock or wake).
    std::atomic<uint64_t> foundMac{ 0 };
    std::atomic<bool> pairedConnected{ false };
    event_token connTok{};
    if (pairedFallback) {
        try {
            connTok = pairedFallback.ConnectionStatusChanged([&](BluetoothLEDevice const& d, IInspectable const&) {
                if (d.ConnectionStatus() == BluetoothConnectionStatus::Connected) {
                    pairedConnected = true;
                }
            });
        } catch (...) {}
    }

    try {
        // Use low-power Passive listening so we never interfere with Windows Settings Bluetooth discovery
        // when unpaired; once paired, step 1 finds M-Pencil directly from paired devices without scanning.
        BluetoothLEAdvertisementWatcher watcher;
        watcher.ScanningMode(BluetoothLEScanningMode::Passive);
        auto rtok = watcher.Received([&](BluetoothLEAdvertisementWatcher const& w,
                                         BluetoothLEAdvertisementReceivedEventArgs const& args) {
            if (pairedMac != 0 && args.BluetoothAddress() == pairedMac) {
                foundMac = args.BluetoothAddress();
                w.Stop();
                return;
            }
            // IMPORTANT: Do NOT match raw FE40 UUID alone — HUAWEI MatePad Keyboard (PID 10B2) also exposes FE40!
            if (IsPencilName(args.Advertisement().LocalName().c_str())) {
                foundMac = args.BluetoothAddress();
                w.Stop();
                return;
            }
        });
        watcher.Start();
        for (int i = 0; i < 40 && foundMac == 0 && !pairedConnected && !g_exit; i++) Sleep(100);
        watcher.Stop();
        watcher.Received(rtok);
    } catch (...) {}

    if (pairedFallback) {
        try { pairedFallback.ConnectionStatusChanged(connTok); } catch (...) {}
        if (pairedConnected || pairedFallback.ConnectionStatus() == BluetoothConnectionStatus::Connected) {
            LogMsg("[ble] paired M-Pencil auto-connected");
            return pairedFallback;
        }
    }

    if (foundMac != 0) {
        if (outSawAdv) *outSawAdv = true;
        Sleep(300);
        try {
            auto ble = BluetoothLEDevice::FromBluetoothAddressAsync(foundMac.load()).get();
            if (ble) {
                LogMsg("[ble] saw M-Pencil advertisement addr=0x%012llX", (unsigned long long)foundMac.load());
                return ble;
            }
        } catch (...) {}
    }
    return nullptr;
}

static void RunSession(BluetoothLEDevice const& ble, DrvClient& drv, ULONGLONG deadlineMs) {
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEv) return;

    auto di = ble.DeviceInformation();
    std::wstring devName = di.Name().c_str();
    std::wstring devId = di.Id().c_str();
    LogMsg("[ble] session start name='%ls' paired=%d conn=%d",
           devName.c_str(), di.Pairing().IsPaired() ? 1 : 0, (int)ble.ConnectionStatus());

    // Safety guard: never send HPP stylus handshake to HUAWEI MatePad Keyboard (PID 10B2) or unknown FE40 device
    if (devName.find(L"Keyboard") != std::wstring::npos ||
        devName.find(L"keyboard") != std::wstring::npos ||
        devId.find(L"10b2") != std::wstring::npos ||
        devId.find(L"10B2") != std::wstring::npos) {
        LogMsg("[ble] skipping non-pencil device '%ls'", devName.c_str());
        CloseHandle(stopEv);
        return;
    }

    if (!di.Pairing().IsPaired()) {
        // Do NOT open GattSession::MaintainConnection(true) on an unpaired pen!
        // Holding an unpaired BLE peripheral connected stops it from advertising,
        // which hides M-Pencil from Windows Settings -> Add Bluetooth device.
        LogMsg("[ble] M-Pencil is unpaired; releasing link so Windows Settings can discover & pair it");
        CloseHandle(stopEv);
        return;
    }

    GattSession session{ nullptr };
    try {
        session = GattSession::FromDeviceIdAsync(ble.BluetoothDeviceId()).get();
        if (session) session.MaintainConnection(true);
    } catch (...) {
        LogMsg("[gatt] GattSession setup failed");
    }

    auto connTok = ble.ConnectionStatusChanged([&](BluetoothLEDevice const& dev, IInspectable const&) {
        if (dev.ConnectionStatus() == BluetoothConnectionStatus::Disconnected) {
            LogMsg("[ble] disconnected -> tearing down session");
            SetEvent(stopEv);
        }
    });

    GattDeviceService hppSvc{ nullptr };
    GattCharacteristic txChar{ nullptr };
    GattCharacteristic rxChar{ nullptr };
    event_token rxTok{};
    bool rxSubscribed = false;

    try {
        auto svcs = ble.GetGattServicesAsync(BluetoothCacheMode::Uncached).get();
        if (svcs.Status() == GattCommunicationStatus::Success) {
            for (auto const& s : svcs.Services()) {
                if (s.Uuid() == HPP_SVC) {
                    hppSvc = s;
                    auto chs = hppSvc.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
                    if (chs.Status() == GattCommunicationStatus::Success) {
                        for (auto const& ch : chs.Characteristics()) {
                            if (ch.Uuid() == HPP_TX) txChar = ch;
                            else if (ch.Uuid() == HPP_RX) rxChar = ch;
                        }
                    }
                    break;
                }
            }
        }
    } catch (...) {
        LogMsg("[gatt] service discovery failed");
    }

    if (!txChar) {
        LogMsg("[hpp] fe41 not available (pen asleep or disconnected)");
        ble.ConnectionStatusChanged(connTok);
        CloseHandle(stopEv);
        return;
    }

    if (rxChar) {
        try {
            rxTok = rxChar.ValueChanged([](GattCharacteristic const&, GattValueChangedEventArgs const& args) {
                if (!g_optConsole && !g_optLog) return;
                auto dr = DataReader::FromBuffer(args.CharacteristicValue());
                std::vector<uint8_t> v(dr.UnconsumedBufferLength());
                if (!v.empty()) {
                    dr.ReadBytes(v);
                    LogHex("[hpp rx]", v.data(), v.size());
                }
            });
            rxSubscribed = true;
            (void)rxChar.WriteClientCharacteristicConfigurationDescriptorAsync(
                GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
        } catch (...) {}
    }

    static const uint8_t p1[] = { 0x2D,0x06,0x01,0x01,0x01 };
    static const uint8_t p2[] = { 0x53,0x0F,0xFE,0x01,0xFE,0x01,0xF1,0x04,0xEB,0x05,0x58,0x02,0x1A,0x41,0x0A,0x01,0x02 };
    static const uint8_t p3[] = { 0x2D,0x01,0x01,0x01,0x02 };

    try {
        (void)txChar.WriteValueAsync(MakeBuf(p1, sizeof(p1)), GattWriteOption::WriteWithoutResponse).get();
        Sleep(40);
        (void)txChar.WriteValueAsync(MakeBuf(p2, sizeof(p2)), GattWriteOption::WriteWithoutResponse).get();
        Sleep(40);
        (void)txChar.WriteValueAsync(MakeBuf(p3, sizeof(p3)), GattWriteOption::WriteWithoutResponse).get();
        LogMsg("[hpp] handshake sent");
    } catch (...) {
        LogMsg("[hpp] handshake write failed");
    }

    PenSharedState ps;
    drv.SetPenState(1u, 0u, 0u, PackButtons(ps), 0u);

    std::vector<std::thread> hidThreads;
    int hidCount = OpenPencilHidDevices(stopEv, drv, ps, hidThreads);

    // Heartbeat thread: ONLY sends keepalive while tipDown==true so holding still at constant pressure
    // never trips dby-touch.sys's 500ms penTipDown timeout, while NEVER spamming idle v27 re-arm!
    std::thread hbThread([&]() {
        while (!g_exit && WaitForSingleObject(stopEv, 200) == WAIT_TIMEOUT) {
            bool needBeat = false;
            ULONG pres = 0, pack = 0;
            {
                std::lock_guard<std::mutex> lk(ps.mtx);
                if (ps.tipDown && (GetTickCount64() - ps.lastTipIoMs >= 180)) {
                    needBeat = true;
                    pres = (ps.pressure > 0) ? ps.pressure : 15u;
                    pack = PackButtons(ps);
                    ps.lastTipIoMs = GetTickCount64();
                }
            }
            if (needBeat) drv.SetPenState(1u, 1u, pres, pack, 0u);
        }
    });

    ULONG prevPenFrames = 0;
    ULONGLONG lastKeepaliveMs = GetTickCount64();
    ULONGLONG lastHidRetryMs = GetTickCount64();

    while (!g_exit && WaitForSingleObject(stopEv, 500) == WAIT_TIMEOUT) {
        ULONGLONG nowMs = GetTickCount64();
        if (deadlineMs && nowMs >= deadlineMs) {
            g_exit = true;
            break;
        }
        if (ble.ConnectionStatus() != BluetoothConnectionStatus::Connected) {
            LogMsg("[ble] connection lost");
            break;
        }
        if (hidCount == 0 && (nowMs - lastHidRetryMs >= 2000)) {
            lastHidRetryMs = nowMs;
            hidCount = OpenPencilHidDevices(stopEv, drv, ps, hidThreads);
        }
        if (nowMs - lastKeepaliveMs >= 3000) {
            lastKeepaliveMs = nowMs;
            DBY_PEN_STATS st = {};
            bool gotSt = drv.GetPenStats(st);
            try {
                if (gotSt && st.penFrameCount == prevPenFrames) {
                    (void)txChar.WriteValueAsync(MakeBuf(p2, sizeof(p2)), GattWriteOption::WriteWithoutResponse).get();
                    Sleep(30);
                }
                if (gotSt) prevPenFrames = st.penFrameCount;
                (void)txChar.WriteValueAsync(MakeBuf(p3, sizeof(p3)), GattWriteOption::WriteWithoutResponse).get();
            } catch (...) {
                LogMsg("[hpp] keepalive write failed -> reconnecting");
                break;
            }
        }
    }

    // Clean teardown: exit HPP3.0 immediately so normal finger touch resumes with zero delay
    SetEvent(stopEv);
    if (hbThread.joinable()) hbThread.join();
    for (auto& t : hidThreads) {
        if (t.joinable()) t.join();
    }
    (void)SendCurrentState(drv, ps, false);
    drv.Close();

    if (rxChar && rxSubscribed) {
        try { rxChar.ValueChanged(rxTok); } catch (...) {}
    }
    ble.ConnectionStatusChanged(connTok);
    CloseHandle(stopEv);
    LogMsg("[ble] session ended");
}

static BOOL WINAPI ConsoleCtrl(DWORD) {
    g_exit = true;
    return TRUE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    uint64_t overrideMac = 0;
    int runSeconds = 0;

    if (argv) {
        for (int i = 1; i < argc; i++) {
            if (wcscmp(argv[i], L"--addr") == 0 && i + 1 < argc) overrideMac = ParseMac(argv[++i]);
            else if (wcscmp(argv[i], L"--sec") == 0 && i + 1 < argc) runSeconds = _wtoi(argv[++i]);
            else if (wcscmp(argv[i], L"--console") == 0) g_optConsole = true;
            else if (wcscmp(argv[i], L"--log") == 0) g_optLog = true;
        }
        LocalFree(argv);
    }

    HANDLE singleMtx = CreateMutexW(nullptr, TRUE, L"Local\\DBY_M_PENCIL_AGENT_MUTEX");
    if (singleMtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleMtx);
        return 0;
    }

    if (g_optConsole) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        FILE* dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
        SetConsoleCtrlHandler(ConsoleCtrl, TRUE);
    }
    if (g_optLog) {
        wchar_t tmp[MAX_PATH] = {};
        DWORD len = GetTempPathW(MAX_PATH, tmp);
        if (len > 0 && len < MAX_PATH - 32) {
            g_logPath = std::wstring(tmp) + L"dby_pen_agent.log";
        }
    }

    init_apartment(apartment_type::multi_threaded);
    LogMsg("[init] dby-pen-agent started (overrideMac=0x%012llX sec=%d)",
           (unsigned long long)overrideMac, runSeconds);

    ULONGLONG deadlineMs = (runSeconds > 0) ? (GetTickCount64() + (ULONGLONG)runSeconds * 1000ULL) : 0;
    DrvClient drv;
    DWORD backoffMs = 2000;

    while (!g_exit) {
        if (deadlineMs && GetTickCount64() >= deadlineMs) break;
        bool sawAdv = false;
        BluetoothLEDevice ble = DiscoverPencil(overrideMac, &sawAdv);
        if (ble && ble.ConnectionStatus() == BluetoothConnectionStatus::Connected) {
            backoffMs = 2000;
            RunSession(ble, drv, deadlineMs);
        } else if (ble && sawAdv && ble.DeviceInformation().Pairing().IsPaired()) {
            backoffMs = 2000;
            RunSession(ble, drv, deadlineMs);
        } else if (ble && !ble.DeviceInformation().Pairing().IsPaired()) {
            // Unpaired M-Pencil seen: stay hands-off (never hold BLE link) and check less often
            // so Windows Settings -> Add Bluetooth device can see & pair it freely.
            LogMsg("[ble] waiting for user to pair M-Pencil in Windows Settings");
            backoffMs = 5000;
        }
        if (g_exit || (deadlineMs && GetTickCount64() >= deadlineMs)) break;
        for (DWORD slept = 0; slept < backoffMs && !g_exit; slept += 200) Sleep(200);
        if (backoffMs < 5000) backoffMs += 1000;
    }

    drv.Close();
    if (singleMtx) {
        ReleaseMutex(singleMtx);
        CloseHandle(singleMtx);
    }
    LogMsg("[exit] clean shutdown");
    return 0;
}
