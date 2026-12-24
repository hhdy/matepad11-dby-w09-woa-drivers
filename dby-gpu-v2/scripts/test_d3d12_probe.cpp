#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <GL/gl.h>
#include <stdio.h>

static void test_d3d12() {
    printf("=== D3D12 Probe ===\n");
    IDXGIFactory4 *fac = nullptr;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&fac));
    if (FAILED(hr)) { printf("CreateDXGIFactory1 failed: 0x%08lx\n", (unsigned long)hr); return; }

    IDXGIAdapter1 *ad = nullptr;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        ad->GetDesc1(&desc);
        printf("Adapter %u: %ls (Vendor=0x%04x Device=0x%04x Flags=0x%x)\n",
               i, desc.Description, desc.VendorId, desc.DeviceId, desc.Flags);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { ad->Release(); continue; }

        ID3D12Device *dev = nullptr;
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
        for (auto fl : levels) {
            hr = D3D12CreateDevice(ad, fl, IID_PPV_ARGS(&dev));
            if (SUCCEEDED(hr) && dev) { got = fl; break; }
        }
        if (!dev) {
            printf("  D3D12CreateDevice FAILED: 0x%08lx\n", (unsigned long)hr);
            ad->Release();
            continue;
        }
        printf("  D3D12CreateDevice OK! FeatureLevel=0x%x\n", (unsigned)got);

        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ID3D12CommandQueue *q = nullptr;
        hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q));
        printf("  CreateCommandQueue: hr=0x%08lx q=%p\n", (unsigned long)hr, (void*)q);

        ID3D12Fence *fence = nullptr;
        hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (SUCCEEDED(hr) && q && fence) {
            HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            hr = q->Signal(fence, 1);
            if (SUCCEEDED(hr)) {
                fence->SetEventOnCompletion(1, ev);
                DWORD w = WaitForSingleObject(ev, 5000);
                printf("  GPU Fence Signal+Wait: wait=%lu completed=%llu\n",
                       (unsigned long)w, (unsigned long long)fence->GetCompletedValue());
            } else {
                printf("  GPU Fence Signal FAILED: 0x%08lx\n", (unsigned long)hr);
            }
            CloseHandle(ev);
        }
        if (fence) fence->Release();
        if (q) q->Release();
        dev->Release();
        ad->Release();
    }
    fac->Release();
}

static void test_opengl() {
    printf("=== OpenGL Probe ===\n");
    WNDCLASSA wc = {};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "DbyGlProbe";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("DbyGlProbe", "GL", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    HDC hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    HGLRC rc = wglCreateContext(hdc);
    if (rc && wglMakeCurrent(hdc, rc)) {
        printf("  GL_VENDOR   : %s\n", (const char*)glGetString(GL_VENDOR));
        printf("  GL_RENDERER : %s\n", (const char*)glGetString(GL_RENDERER));
        printf("  GL_VERSION  : %s\n", (const char*)glGetString(GL_VERSION));
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(rc);
    } else {
        printf("  wglCreateContext FAILED (err=%lu)\n", (unsigned long)GetLastError());
    }
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

int main() {
    test_d3d12();
    test_opengl();
    return 0;
}
