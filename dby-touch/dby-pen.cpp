// dby-pen.cpp - Huawei M-Pencil (2nd gen, VID 12D1 / PID 10A5) BLE Pair, HPP Handshake & HID Pressure Bridge
// Build (ARM64): cl /nologo /O2 /std:c++20 /EHsc /MT dby-pen.cpp /link windowsapp.lib hid.lib setupapi.lib /out:dby-pen.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>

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
    ULONG buttons;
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

static std::atomic<bool> g_stop{ false };
static std::atomic<uint32_t> g_hidReports{ 0 };
static std::atomic<uint32_t> g_lastPressure{ 0 };
static HANDLE g_drv = INVALID_HANDLE_VALUE;

static uint64_t ParseMac(const std::wstring& s) {
    uint64_t v = 0;
    for (wchar_t c : s) {
        if (c >= L'0' && c <= L'9') v = (v << 4) | (uint64_t)(c - L'0');
        else if (c >= L'a' && c <= L'f') v = (v << 4) | (uint64_t)(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') v = (v << 4) | (uint64_t)(c - L'A' + 10);
    }
    return v;
}

static bool DrvSetPenState(ULONG connected, ULONG tipDown, ULONG pressure, ULONG buttons, ULONG dumpFrames) {
    if (g_drv == INVALID_HANDLE_VALUE) return false;
    DBY_PEN_STATE ps = { connected, tipDown, pressure, buttons, dumpFrames };
    DWORD ret = 0;
    return DeviceIoControl(g_drv, IOCTL_DBYPEN_SET_STATE, &ps, sizeof(ps), nullptr, 0, &ret, nullptr) != 0;
}

static BOOL WINAPI CtrlHandler(DWORD ctrlType) {
    g_stop = true;
    DrvSetPenState(0, 0, 0, 0, 0);
    if (ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_LOGOFF_EVENT || ctrlType == CTRL_SHUTDOWN_EVENT) {
        Sleep(80);
    }
    return TRUE;
}

static bool DrvGetPenStats(DBY_PEN_STATS& st) {
    if (g_drv == INVALID_HANDLE_VALUE) return false;
    DWORD ret = 0;
    return DeviceIoControl(g_drv, IOCTL_DBYPEN_GET_STATS, nullptr, 0, &st, sizeof(st), &ret, nullptr) != 0;
}

static IBuffer MakeBuf(const uint8_t* data, size_t len) {
    DataWriter dw;
    dw.WriteBytes(array_view<const uint8_t>(data, data + len));
    return dw.DetachBuffer();
}

static void PrintHex(const char* prefix, const uint8_t* p, size_t n) {
    printf("%s (%zuB):", prefix, n);
    for (size_t i = 0; i < n && i < 32; i++) printf(" %02X", p[i]);
    if (n > 32) printf(" ...");
    printf("\n");
    fflush(stdout);
}

static std::atomic<bool> g_dumpTriggered{ false };

static void HidReaderThread(HANDLE h, uint16_t usagePage, uint16_t usage, uint16_t reportLen) {
    std::vector<uint8_t> buf(reportLen ? reportLen : 64, 0);
    std::vector<uint8_t> prev;
    int printCount = 0;
    while (!g_stop) {
        DWORD got = 0;
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            DWORD err = GetLastError();
            if (!g_stop) printf("[hid up=0x%04X u=0x%04X] ReadFile ended err=%lu\n", usagePage, usage, err);
            break;
        }
        if (got == 0) continue;
        g_hidReports++;
        bool changed = (prev.size() != got || memcmp(prev.data(), buf.data(), got) != 0);
        if (changed) {
            prev.assign(buf.begin(), buf.begin() + got);
            if (buf[0] != 0x55 || printCount < 15) {
                char tag[64];
                snprintf(tag, sizeof(tag), "[hid up=0x%04X u=0x%04X rid=0x%02X]", usagePage, usage, buf[0]);
                PrintHex(tag, buf.data(), got);
                if (buf[0] == 0x55) printCount++;
            }
        }
        if (buf[0] == 0x58 && got >= 7) {
            ULONG fpack = ((ULONG)buf[6] << 24) | ((ULONG)buf[5] << 16);
            DrvSetPenState(1, 0, 0, fpack, 0);
        }
        if (buf[0] == 0x55 && got >= 9) {
            static bool s_tipDown = false;
            static int s_zeroCnt = 0;
            uint16_t p1 = (uint16_t)(buf[3] | ((uint16_t)buf[4] << 8));
            uint16_t p2 = (uint16_t)(buf[7] | ((uint16_t)buf[8] << 8));
            uint16_t p = (p2 > 0) ? p2 : p1;
            ULONG fpack = ((ULONG)buf[2] << 24) | ((ULONG)buf[1] << 16);
            g_lastPressure = p;
            if (p >= 15) {
                s_tipDown = true;
                s_zeroCnt = 0;
            } else if (p < 10) {
                if (++s_zeroCnt >= 3) s_tipDown = false;
            }
            DrvSetPenState(1, s_tipDown ? 1 : 0, s_tipDown ? (p > 0 ? p : 15) : 0, fpack, 0);
        }
    }
    CloseHandle(h);
}

static int OpenPencilHidDevices(std::vector<std::thread>& threads) {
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
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(det->DevicePath, GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attr = {};
        attr.Size = sizeof(attr);
        if (!HidD_GetAttributes(h, &attr) || attr.VendorID != 0x12D1 || attr.ProductID != 0x10A5) {
            CloseHandle(h);
            continue;
        }

        PHIDP_PREPARSED_DATA ppd = nullptr;
        HIDP_CAPS caps = {};
        if (HidD_GetPreparsedData(h, &ppd)) {
            HidP_GetCaps(ppd, &caps);
            HidD_FreePreparsedData(ppd);
        }
        printf("[hid] Opened M-Pencil VID=0x%04X PID=0x%04X UsagePage=0x%04X Usage=0x%04X InLen=%u\n",
               attr.VendorID, attr.ProductID, caps.UsagePage, caps.Usage, caps.InputReportByteLength);
        fflush(stdout);
        threads.emplace_back(HidReaderThread, h, caps.UsagePage, caps.Usage, caps.InputReportByteLength);
        opened++;
    }
    SetupDiDestroyDeviceInfoList(info);
    return opened;
}

static bool TryPair(DeviceInformation const& di) {
    if (di.Pairing().IsPaired()) {
        printf("[pair] Already paired!\n");
        return true;
    }
    auto custom = di.Pairing().Custom();
    auto tok = custom.PairingRequested([](DeviceInformationCustomPairing const&, DevicePairingRequestedEventArgs const& args) {
        printf("[pair] PairingRequested kind=%d -> Accept()\n", (int)args.PairingKind());
        fflush(stdout);
        args.Accept();
    });

    const DevicePairingProtectionLevel levels[] = {
        DevicePairingProtectionLevel::Default,
        DevicePairingProtectionLevel::Encryption,
        DevicePairingProtectionLevel::None
    };
    const DevicePairingKinds kinds = DevicePairingKinds::ConfirmOnly | DevicePairingKinds::ConfirmPinMatch;

    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        if (attempt > 0) {
            printf("[pair] Retry %d after 2000ms...\n", attempt + 1);
            fflush(stdout);
            Sleep(2000);
        }
        auto pr = custom.PairAsync(kinds, levels[attempt % 3]).get();
        printf("[pair] Attempt %d (lvl=%d): status=%d\n", attempt + 1, (int)levels[attempt % 3], (int)pr.Status());
        fflush(stdout);
        if (pr.Status() == DevicePairingResultStatus::Paired || pr.Status() == DevicePairingResultStatus::AlreadyPaired) {
            ok = true;
            break;
        }
    }
    custom.PairingRequested(tok);
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    init_apartment(apartment_type::multi_threaded);
    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    std::wstring targetAddr = L"70:61:ee:3a:d6:60";
    int runSeconds = 0;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--addr") == 0 && i + 1 < argc) targetAddr = argv[++i];
        else if (wcscmp(argv[i], L"--sec") == 0 && i + 1 < argc) runSeconds = _wtoi(argv[++i]);
    }

    g_drv = CreateFileW(L"\\\\.\\DbyBacklight", GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    printf("[drv] \\\\.\\DbyBacklight handle=%p err=%lu\n", g_drv, g_drv == INVALID_HANDLE_VALUE ? GetLastError() : 0);

    // 1. Try direct open; if BLE cache is cold, run a quick AdvertisementWatcher to warm it
    uint64_t mac = ParseMac(targetAddr);
    printf("[ble] Opening 0x%012llX...\n", (unsigned long long)mac);
    fflush(stdout);

    BluetoothLEDevice ble = BluetoothLEDevice::FromBluetoothAddressAsync(mac).get();
    if (!ble) {
        printf("[ble] Scanning for M-Pencil advertisement (wake on magnet if needed)...\n");
        fflush(stdout);
        std::atomic<bool> seen{ false };
        BluetoothLEAdvertisementWatcher watcher;
        watcher.ScanningMode(BluetoothLEScanningMode::Active);
        auto rtok = watcher.Received([&](BluetoothLEAdvertisementWatcher const& w, BluetoothLEAdvertisementReceivedEventArgs const& args) {
            if (args.BluetoothAddress() == mac) {
                seen = true;
                w.Stop();
            }
        });
        watcher.Start();
        for (int i = 0; i < 100 && !seen && !g_stop; i++) Sleep(100);
        watcher.Stop();
        watcher.Received(rtok);
        if (seen) {
            printf("[ble] Advertisement seen, settling 1500ms...\n");
            fflush(stdout);
            Sleep(1500);
            ble = BluetoothLEDevice::FromBluetoothAddressAsync(mac).get();
        }
    }
    if (!ble) {
        printf("[ble] Failed to open M-Pencil by address\n");
        return 1;
    }

    auto di = ble.DeviceInformation();
    printf("[ble] Opened: Name='%ls' Id='%ls' Paired=%d CanPair=%d Conn=%d\n",
           di.Name().c_str(), di.Id().c_str(),
           di.Pairing().IsPaired() ? 1 : 0, di.Pairing().CanPair() ? 1 : 0, (int)ble.ConnectionStatus());
    fflush(stdout);

    // 2. Pair BEFORE opening GattSession
    if (!di.Pairing().IsPaired()) {
        TryPair(di);
    }

    // 3. Keep GATT session alive so Windows does not drop the link (reason=0x16)
    auto session = GattSession::FromDeviceIdAsync(ble.BluetoothDeviceId()).get();
    if (session) {
        session.MaintainConnection(true);
        printf("[gatt] GattSession MaintainConnection=true status=%d\n", (int)session.SessionStatus());
    }

    if (false) {
        Sleep(1500);
        TryPair(di);
    }

    // 4. Discover GATT services & keep HPP service object alive!
    auto svcs = ble.GetGattServicesAsync(BluetoothCacheMode::Uncached).get();
    printf("[gatt] Services status=%d count=%u Conn=%d\n", (int)svcs.Status(), svcs.Services().Size(), (int)ble.ConnectionStatus());

    static const guid HPP_SVC{ 0x0000fe40, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };
    static const guid HPP_TX { 0x0000fe41, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };
    static const guid HPP_RX { 0x0000fe42, 0xcc7a, 0x482a, { 0x98,0x4a,0x7f,0x2e,0xd5,0xb3,0xe5,0x12 } };

    GattDeviceService hppSvc{ nullptr };
    GattCharacteristic txChar{ nullptr };
    GattCharacteristic rxChar{ nullptr };
    for (auto const& s : svcs.Services()) {
        if (s.Uuid() == HPP_SVC) {
            hppSvc = s;
            auto chs = hppSvc.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
            for (auto const& ch : chs.Characteristics()) {
                if (ch.Uuid() == HPP_TX) txChar = ch;
                else if (ch.Uuid() == HPP_RX) rxChar = ch;
            }
        }
    }

    if (rxChar) {
        rxChar.ValueChanged([](GattCharacteristic const&, GattValueChangedEventArgs const& args) {
            auto dr = DataReader::FromBuffer(args.CharacteristicValue());
            std::vector<uint8_t> v(dr.UnconsumedBufferLength());
            if (!v.empty()) {
                dr.ReadBytes(v);
                PrintHex("[hpp rx]", v.data(), v.size());
            }
        });
        auto cccd = rxChar.WriteClientCharacteristicConfigurationDescriptorAsync(
            GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
        printf("[hpp] Subscribe fe42 status=%d\n", (int)cccd);
    }

    const uint8_t p1[] = { 0x2D,0x06,0x01,0x01,0x01 };
    const uint8_t p2[] = { 0x53,0x0F,0xFE,0x01,0xFE,0x01,0xF1,0x04,0xEB,0x05,0x58,0x02,0x1A,0x41,0x0A,0x01,0x02 };
    const uint8_t p3[] = { 0x2D,0x01,0x01,0x01,0x02 };

    if (txChar) {
        auto s1 = txChar.WriteValueAsync(MakeBuf(p1, sizeof(p1)), GattWriteOption::WriteWithoutResponse).get();
        Sleep(40);
        auto s2 = txChar.WriteValueAsync(MakeBuf(p2, sizeof(p2)), GattWriteOption::WriteWithoutResponse).get();
        Sleep(40);
        auto s3 = txChar.WriteValueAsync(MakeBuf(p3, sizeof(p3)), GattWriteOption::WriteWithoutResponse).get();
        printf("[hpp] Writes: MBB_sup=%d tpParam=%d MBB_match2=%d\n", (int)s1, (int)s2, (int)s3);
    } else {
        printf("[hpp] WARNING: fe41 not found\n");
    }

    // 5. Enable NT36523 0xC2 pen mode (dump will trigger automatically when tip pressure >= 150)
    if (g_drv != INVALID_HANDLE_VALUE) {
        bool ok = DrvSetPenState(1, 0, 0, 0, 0);
        printf("[drv] IOCTL_DBYPEN_SET_STATE(connected=1, dump=0) -> %s\n", ok ? "OK" : "FAIL");
    }

    // 6. Open M-Pencil HID interfaces
    Sleep(1500);
    std::vector<std::thread> threads;
    int hidCount = OpenPencilHidDevices(threads);
    printf("[hid] Total M-Pencil HID interfaces opened: %d\n", hidCount);
    if (runSeconds == 0) printf("[run] Hover & draw on screen with M-Pencil (Ctrl+C to stop)...\n");
    else printf("[run] Hover & draw on screen with M-Pencil for %ds...\n", runSeconds);
    fflush(stdout);

    ULONG prevPenFrames = 0;
    for (int sec = 0; (runSeconds == 0 || sec < runSeconds) && !g_stop; sec++) {
        Sleep(1000);
        if (hidCount == 0 && (sec % 3 == 2)) {
            hidCount = OpenPencilHidDevices(threads);
            if (hidCount > 0) printf("[hid] Late-opened %d HID interfaces\n", hidCount);
        }
        DBY_PEN_STATS st = {};
        bool gotSt = DrvGetPenStats(st);
        if (txChar && (sec % 3 == 2)) {
            if (gotSt && st.penFrameCount == prevPenFrames) {
                (void)txChar.WriteValueAsync(MakeBuf(p2, sizeof(p2)), GattWriteOption::WriteWithoutResponse).get();
                Sleep(30);
            }
            if (gotSt) prevPenFrames = st.penFrameCount;
            (void)txChar.WriteValueAsync(MakeBuf(p3, sizeof(p3)), GattWriteOption::WriteWithoutResponse).get();
        }
        if (gotSt && (sec % 2 == 0)) {
            printf("[stat t=%ds] conn=%d acked=%lu penFrames=%lu trailerNZ=%lu dumped=%lu magic=0x%08lX hidRpts=%u pres=%u\n",
                   sec + 1, (int)ble.ConnectionStatus(), st.penAcked, st.penFrameCount, st.penTrailerNonZero,
                   st.penDumpWritten, st.lastPenMagic, g_hidReports.load(), g_lastPressure.load());
            fflush(stdout);
        }
    }

    g_stop = true;
    if (g_drv != INVALID_HANDLE_VALUE) {
        DrvSetPenState(0, 0, 0, 0, 0);
        CloseHandle(g_drv);
    }
    for (auto& t : threads) {
        if (t.joinable()) t.detach();
    }
    printf("[done]\n");
    return 0;
}
