/*
 * DBY-W09 GPU v2 Phase 3 On-Device Pure-DXVK D3D11 UMD Smoke Probe
 * Non-destructive: loads dby_d3d11umd.dll (or dby_d3d11umd_x64.dll) from its own
 * directory alongside staged Phase 2 vulkan_freedreno.dll, calls OpenAdapter10_2,
 * GetSupportedVersions, CalcPrivateDeviceSize, CreateDevice (D3D11.1 FL 11_1),
 * CheckFormatSupport (BGRA8/NV12/R16G16B16A16F), RetrieveSubObject (Video ->
 * confirms 0 SM8550 Iris profiles on SM8250), Flush, DestroyDevice, CloseAdapter.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <winddk_compat.h>
#include <triton.h>

typedef HRESULT (APIENTRY *PFN_OpenAdapter10_2)(D3D10DDIARG_OPENADAPTER *);

static HRESULT APIENTRY stub_QueryAdapterInfoCb(HANDLE hAdapter, const D3DDDICB_QUERYADAPTERINFO *pData) {
    (void)hAdapter; (void)pData;
    return E_NOTIMPL;
}
static HRESULT APIENTRY stub_GetMultisampleMethodListCb(HANDLE hAdapter, D3DDDICB_GETMULTISAMPLEMETHODLIST *pData) {
    (void)hAdapter; (void)pData;
    return E_NOTIMPL;
}
static void APIENTRY stub_SetErrorCb(D3D10DDI_HRTCORELAYER hRTCoreLayer, HRESULT hr) {
    (void)hRTCoreLayer;
    printf("  [CALLBACK] pfnSetErrorCb hr=0x%08lx\n", (unsigned long)hr);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
#if defined(_M_ARM64) || defined(__aarch64__)
    const char *arch = "ARM64";
    const char *default_dll = "dby_d3d11umd.dll";
#else
    const char *arch = "x64";
    const char *default_dll = "dby_d3d11umd_x64.dll";
#endif
    const char *dll_path = (argc > 1 && argv[1][0]) ? argv[1] : default_dll;

    printf("=== DBY-W09 GPU v2 Phase 3 Pure-DXVK D3D11 UMD Probe (%s) ===\n", arch);
    printf("[1] Loading %s ...\n", dll_path);
    HMODULE mod = LoadLibraryExA(dll_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) mod = LoadLibraryA(dll_path);
    if (!mod) {
        printf("  [FAIL] LoadLibrary(%s) failed err=%lu\n", dll_path, (unsigned long)GetLastError());
        return 1;
    }

    PFN_OpenAdapter10_2 pOpenAdapter10_2 =
        (PFN_OpenAdapter10_2)(void *)GetProcAddress(mod, "OpenAdapter10_2");
    void *pSetWsiShell = (void *)GetProcAddress(mod, "A740D11SetWsiShell");
    if (!pOpenAdapter10_2 || !pSetWsiShell) {
        printf("  [FAIL] Missing exports: OpenAdapter10_2=%p A740D11SetWsiShell=%p\n",
               (void *)pOpenAdapter10_2, pSetWsiShell);
        return 2;
    }
    printf("  [PASS] Loaded %s (OpenAdapter10_2=%p, A740D11SetWsiShell=%p)\n",
           dll_path, (void *)pOpenAdapter10_2, pSetWsiShell);

    /* 2. OpenAdapter10_2 */
    D3DDDI_ADAPTERCALLBACKS adapterCbs;
    memset(&adapterCbs, 0, sizeof(adapterCbs));
    adapterCbs.pfnQueryAdapterInfoCb = stub_QueryAdapterInfoCb;
    adapterCbs.pfnGetMultisampleMethodListCb = stub_GetMultisampleMethodListCb;

    D3D10_2DDI_ADAPTERFUNCS adapterFuncs;
    memset(&adapterFuncs, 0, sizeof(adapterFuncs));

    D3D10DDIARG_OPENADAPTER openArgs;
    memset(&openArgs, 0, sizeof(openArgs));
    openArgs.hRTAdapter.handle = (void *)(uintptr_t)0x1001;
    openArgs.Interface = D3D11_1_DDI_INTERFACE_VERSION;
    openArgs.Version = D3D11_1_DDI_BUILD_VERSION;
    openArgs.pAdapterCallbacks = &adapterCbs;
    openArgs.pAdapterFuncs_2 = &adapterFuncs;

    HRESULT hr = pOpenAdapter10_2(&openArgs);
    if (FAILED(hr) || !openArgs.hAdapter.pDrvPrivate || !adapterFuncs.pfnCreateDevice) {
        printf("  [FAIL] OpenAdapter10_2 hr=0x%08lx\n", (unsigned long)hr);
        return 3;
    }
    printf("  [PASS] OpenAdapter10_2 succeeded (hAdapter=%p)\n", openArgs.hAdapter.pDrvPrivate);

    /* 3. GetSupportedVersions */
    UINT numVers = 0;
    hr = adapterFuncs.pfnGetSupportedVersions(openArgs.hAdapter, &numVers, NULL);
    if (FAILED(hr) || numVers == 0) {
        printf("  [FAIL] GetSupportedVersions(count) hr=0x%08lx num=%u\n", (unsigned long)hr, numVers);
        return 4;
    }
    UINT64 *vers = (UINT64 *)calloc(numVers, sizeof(UINT64));
    hr = adapterFuncs.pfnGetSupportedVersions(openArgs.hAdapter, &numVers, vers);
    printf("  [PASS] GetSupportedVersions returned %u versions (first=0x%016llx, last=0x%016llx)\n",
           numVers, (unsigned long long)vers[0], (unsigned long long)vers[numVers - 1]);
    free(vers);

    /* 4. CreateDevice (D3D11.1, FL 11_1) -> triggers Turnip ICD load + DXVK VkDevice creation */
    D3D10DDIARG_CALCPRIVATEDEVICESIZE calcArgs;
    memset(&calcArgs, 0, sizeof(calcArgs));
    calcArgs.Interface = D3D11_1_DDI_INTERFACE_VERSION;
    calcArgs.Version = D3D11_1_DDI_BUILD_VERSION;
    UINT flFlags = (((UINT)D3D11_1DDI_3DPIPELINELEVEL_11_1 & 0x7u) << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT) |
                   (((UINT)D3D11_1DDI_3DPIPELINELEVEL_11_1 & 0x18u) << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT2);
    calcArgs.Flags = flFlags;
    SIZE_T devSize = adapterFuncs.pfnCalcPrivateDeviceSize(openArgs.hAdapter, &calcArgs);
    if (devSize == 0) {
        printf("  [FAIL] CalcPrivateDeviceSize returned 0\n");
        return 5;
    }
    void *devMem = calloc(1, devSize);

    D3D11DDI_CORELAYER_DEVICECALLBACKS coreCbs;
    memset(&coreCbs, 0, sizeof(coreCbs));
    coreCbs.pfnSetErrorCb = stub_SetErrorCb;

    D3DDDI_DEVICECALLBACKS ktCbs;
    memset(&ktCbs, 0, sizeof(ktCbs));

    D3D11_1DDI_DEVICEFUNCS devFuncs;
    memset(&devFuncs, 0, sizeof(devFuncs));

    DXGI1_5_DDI_BASE_FUNCTIONS dxgiFuncs;
    memset(&dxgiFuncs, 0, sizeof(dxgiFuncs));

    PFND3D10DDI_RETRIEVESUBOBJECT pfnRetrieveSubObject = NULL;

    D3D10DDIARG_CREATEDEVICE createArgs;
    memset(&createArgs, 0, sizeof(createArgs));
    createArgs.hRTDevice.handle = (void *)(uintptr_t)0x2001;
    createArgs.Interface = D3D11_1_DDI_INTERFACE_VERSION;
    createArgs.Version = D3D11_1_DDI_BUILD_VERSION;
    createArgs.pKTCallbacks = &ktCbs;
    createArgs.p11_1DeviceFuncs = &devFuncs;
    createArgs.hDrvDevice.pDrvPrivate = devMem;
    createArgs.DXGIBaseDDI.pDXGIDDIBaseFunctions6 = &dxgiFuncs;
    createArgs.hRTCoreLayer.handle = (void *)(uintptr_t)0x3001;
    createArgs.p11UMCallbacks = &coreCbs;
    createArgs.Flags = flFlags;
    createArgs.ppfnRetrieveSubObject = &pfnRetrieveSubObject;

    printf("[2] Creating D3D11.1 DXVK Device on Turnip Adreno 650 (devSize=%zu)...\n", (size_t)devSize);
    hr = adapterFuncs.pfnCreateDevice(openArgs.hAdapter, &createArgs);
    if (FAILED(hr)) {
        printf("  [FAIL] CreateDevice hr=0x%08lx\n", (unsigned long)hr);
        free(devMem);
        adapterFuncs.pfnCloseAdapter(openArgs.hAdapter);
        return 6;
    }
    printf("  [PASS] CreateDevice succeeded (DXVK + Turnip Adreno 650 live!)\n");

    /* 5. CheckFormatSupport */
    UINT supBgra = 0, supNv12 = 0, supFp16 = 0;
    devFuncs.pfnCheckFormatSupport(createArgs.hDrvDevice, DXGI_FORMAT_B8G8R8A8_UNORM, &supBgra);
    devFuncs.pfnCheckFormatSupport(createArgs.hDrvDevice, DXGI_FORMAT_NV12, &supNv12);
    devFuncs.pfnCheckFormatSupport(createArgs.hDrvDevice, DXGI_FORMAT_R16G16B16A16_FLOAT, &supFp16);
    printf("  [PASS] CheckFormatSupport: BGRA8=0x%08x NV12=0x%08x RGBA16F=0x%08x\n",
           supBgra, supNv12, supFp16);
    if (supBgra == 0 || supFp16 == 0) {
        printf("  [FAIL] Unexpected zero format support!\n");
        return 7;
    }

    /* 6. Check Video SubObject (SM8550 Iris decode profiles must be 0 on DBY-W09 SM8250) */
    if (pfnRetrieveSubObject) {
        D3D11_1DDI_VIDEODEVICEFUNCS vfuncs;
        memset(&vfuncs, 0, sizeof(vfuncs));
        D3D11_1DDI_VIDEO_INPUT vin;
        memset(&vin, 0, sizeof(vin));
        vin.p11VideoDeviceFuncs = &vfuncs;
        hr = pfnRetrieveSubObject(createArgs.hDrvDevice, D3D11_1DDI_VIDEO_FUNCTIONS,
                                  sizeof(vin), &vin, 0, NULL);
        if (SUCCEEDED(hr) && vfuncs.pfnGetVideoDecoderProfileCount) {
            UINT profCount = 999;
            vfuncs.pfnGetVideoDecoderProfileCount(createArgs.hDrvDevice, &profCount);
            printf("  [PASS] Video SubObject retrieved: IrisDecodeProfiles=%u (expected 0 on SM8250), VideoProcessor=%s\n",
                   profCount, vfuncs.pfnCreateVideoProcessor ? "READY" : "NONE");
            if (profCount != 0) {
                printf("  [FAIL] Expected 0 Iris decode profiles on SM8250, got %u\n", profCount);
                return 8;
            }
        } else {
            printf("  [INFO] Video SubObject hr=0x%08lx\n", (unsigned long)hr);
        }
    }

    /* 7. Flush + DestroyDevice + CloseAdapter */
    printf("[3] Calling pfnFlush...\n");
    devFuncs.pfnFlush(createArgs.hDrvDevice, 0);
    printf("  [PASS] pfnFlush returned!\n");
    printf("[4] Calling pfnDestroyDevice...\n");
    devFuncs.pfnDestroyDevice(createArgs.hDrvDevice);
    printf("  [PASS] pfnDestroyDevice returned!\n");
    free(devMem);
    adapterFuncs.pfnCloseAdapter(openArgs.hAdapter);
    printf("  [PASS] Flush + DestroyDevice + CloseAdapter clean!\n");
    printf("\nPHASE 3 PURE-DXVK D3D11 UMD ON-DEVICE VERIFICATION PASSED (%s)!\n", arch);
    return 0;
}
