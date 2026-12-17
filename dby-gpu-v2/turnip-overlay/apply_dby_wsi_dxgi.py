#!/usr/bin/env python3
"""
apply_dby_wsi_dxgi.py - Zero-Copy DXGI FLIP_DISCARD WSI Shell for DBY-W09 Turnip

Replaces Mesa's Win32 GDI software WSI (16 MB CPU memcpy + StretchBlt per frame)
with a zero-copy DXGI FLIP_DISCARD swapchain backed directly by Turnip KMT BOs
via dby_d3d11umd*.dll's A740D11SetWsiShell hook + async present worker thread.
"""
import pathlib
import sys


def replace_once(path: pathlib.Path, old: str, new: str, label: str) -> None:
    if not path.is_file():
        raise SystemExit(f"FAIL: missing file {path} ({label})")
    text = path.read_text(encoding="utf-8")
    if new in text:
        print(f"[already] {label}")
        return
    if old not in text:
        raise SystemExit(f"FAIL: anchor not found in {path} for: {label}")
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"FAIL: anchor matched {count} times in {path} for: {label}")
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    print(f"[OK] {label}")


def main() -> None:
    if len(sys.argv) < 2:
        raise SystemExit("Usage: apply_dby_wsi_dxgi.py <mesa_root>")
    root = pathlib.Path(sys.argv[1]).resolve()

    # 1. tu_wsi.cc: disable sw_device by default on _WIN32 (DBY_WSI_SW=1 restores GDI)
    tu_wsi = root / "src/freedreno/vulkan/tu_wsi.cc"
    replace_once(
        tu_wsi,
        "#ifdef _WIN32\n"
        "   const struct wsi_device_options options = { .sw_device = true };\n"
        "#else\n",
        "#ifdef _WIN32\n"
        "   const char *sw_env = getenv(\"DBY_WSI_SW\");\n"
        "   const bool use_sw = (sw_env && sw_env[0] == '1');\n"
        "   const struct wsi_device_options options = { .sw_device = use_sw };\n"
        "#else\n",
        "tu_wsi.cc: enable hardware zero-copy DXGI WSI on _WIN32 (DBY_WSI_SW=1 fallback)",
    )

    # 2. wsi_common.h & wsi_common.c: expose GetMemoryWin32HandleKHR callback
    wsi_h = root / "src/vulkan/wsi/wsi_common.h"
    replace_once(
        wsi_h,
        "   WSI_CB(GetMemoryFdKHR);\n",
        "   WSI_CB(GetMemoryFdKHR);\n"
        "#ifdef VK_USE_PLATFORM_WIN32_KHR\n"
        "   WSI_CB(GetMemoryWin32HandleKHR);\n"
        "#endif\n",
        "wsi_common.h: add GetMemoryWin32HandleKHR callback",
    )
    wsi_c = root / "src/vulkan/wsi/wsi_common.c"
    replace_once(
        wsi_c,
        "      WSI_GET_CB(GetMemoryFdKHR);\n",
        "      WSI_GET_CB(GetMemoryFdKHR);\n"
        "#ifdef VK_USE_PLATFORM_WIN32_KHR\n"
        "      WSI_GET_CB(GetMemoryWin32HandleKHR);\n"
        "#endif\n",
        "wsi_common.c: load GetMemoryWin32HandleKHR callback",
    )

    # 3. wsi_common_win32.cpp: zero-copy DXGI FLIP_DISCARD WSI shell
    wsi_win32 = root / "src/vulkan/wsi/wsi_common_win32.cpp"

    replace_once(
        wsi_win32,
        "#include <dcomp.h>\n",
        "#include <dcomp.h>\n"
        "#include <d3d11.h>\n\n"
        "#define DBY_WSI_SHELL_MAX_BUFFERS 16u\n\n"
        "struct dby_present_job {\n"
        "   uint32_t image_index;\n"
        "   VkFence fence;\n"
        "   uint32_t gem_bo;\n"
        "   VkPresentModeKHR mode;\n"
        "};\n",
        "wsi_common_win32.cpp: include <d3d11.h> and define dby_present_job",
    )

    replace_once(
        wsi_win32,
        "   struct {\n"
        "      ID3D12Resource *swapchain_res;\n"
        "   } dxgi;\n",
        "   struct {\n"
        "      ID3D12Resource *swapchain_res;\n"
        "   } dxgi;\n"
        "   struct {\n"
        "      uint32_t gem_bo;\n"
        "   } wddm;\n",
        "wsi_common_win32.cpp: add wddm.gem_bo to wsi_win32_image",
    )

    replace_once(
        wsi_win32,
        "   HWND wnd;\n"
        "   HDC chain_dc;\n",
        "   HWND wnd;\n"
        "   HDC chain_dc;\n"
        "   struct {\n"
        "      HMODULE d3d11_mod;\n"
        "      HMODULE umd_mod;\n"
        "      bool umd_mod_owned;\n"
        "      ID3D11Device *dev;\n"
        "      ID3D11DeviceContext *ctx;\n"
        "      IDXGISwapChain *sc;\n"
        "      UINT sc_flags;\n"
        "      struct a740_wsi_shell_hook *shell;\n"
        "      uint32_t scanout_pitch;\n"
        "      uint32_t scanout_size;\n"
        "      uint32_t scanout_off;\n"
        "      uint32_t created_images;\n"
        "      uint32_t gem_bos[DBY_WSI_SHELL_MAX_BUFFERS];\n"
        "      bool active;\n"
        "      bool occluded;\n"
        "      CRITICAL_SECTION async_lock;\n"
        "      CONDITION_VARIABLE async_cv_work;\n"
        "      CONDITION_VARIABLE async_cv_done;\n"
        "      HANDLE async_thread;\n"
        "      bool async_init;\n"
        "      bool async_stop;\n"
        "      dby_present_job jobs[2];\n"
        "      unsigned head, occupied, depth;\n"
        "   } d3d11;\n"
        "   uint32_t next_image_index;\n",
        "wsi_common_win32.cpp: add zero-copy D3D11/DXGI WSI shell state to swapchain",
    )

    replace_once(
        wsi_win32,
        "   } else {\n"
        "      caps->surfaceCapabilities.minImageCount = 1;\n"
        "      /* Software callbacke, there is no real maximum */\n"
        "      caps->surfaceCapabilities.maxImageCount = 0;\n"
        "   }\n",
        "   } else {\n"
        "      caps->surfaceCapabilities.minImageCount = wsi_device->sw ? 1 : 3;\n"
        "      caps->surfaceCapabilities.maxImageCount = wsi_device->sw ? 0 : DBY_WSI_SHELL_MAX_BUFFERS;\n"
        "   }\n",
        "wsi_common_win32.cpp: advertise 3..16 images for zero-copy DXGI WSI",
    )

    replace_once(
        wsi_win32,
        "   if (wsi_device->sw || !wsi_device->win32.get_d3d12_command_queue) {\n"
        "      array = present_modes_gdi;\n"
        "      array_size = ARRAY_SIZE(present_modes_gdi);\n"
        "   } else {\n"
        "      array = present_modes_dxgi;\n"
        "      array_size = ARRAY_SIZE(present_modes_dxgi);\n"
        "   }\n",
        "   if (!wsi_device->sw) {\n"
        "      array = present_modes_dxgi;\n"
        "      array_size = ARRAY_SIZE(present_modes_dxgi);\n"
        "   } else {\n"
        "      array = present_modes_gdi;\n"
        "      array_size = ARRAY_SIZE(present_modes_gdi);\n"
        "   }\n",
        "wsi_common_win32.cpp: expose IMMEDIATE/MAILBOX/FIFO present modes when !sw",
    )

    dby_helpers = """/* ---- DBY-W09 Zero-Copy DXGI FLIP_DISCARD WSI Shell (via dby_d3d11umd*.dll) ---- */
/* Binary-identical to A740WsiShellHook in umd-dxvk/a740_d11_abi.h (108 bytes). */
#define A740_WSI_SHELL_MAGIC       0xA7405753u
#define A740_WSI_SHELL_VERSION     1u

struct a740_wsi_shell_hook {
   uint32_t magic;
   uint32_t version;
   uint32_t struct_size;
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   uint32_t size;
   uint32_t bo_offset;
   uint32_t bo_count;
   uint32_t alloc_cursor;
   volatile int32_t current_slot;
   uint32_t gem_bo[DBY_WSI_SHELL_MAX_BUFFERS];
};

typedef void (__cdecl *PFN_A740D11SetWsiShell)(struct a740_wsi_shell_hook *hook);

static const GUID DBY_IID_IDXGIDevice = {
   0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}
};
static const GUID DBY_IID_IDXGIFactory = {
   0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}
};

static DXGI_FORMAT
wsi_win32_vk_to_dxgi_format(VkFormat fmt, uint32_t *out_bpp)
{
   switch (fmt) {
   case VK_FORMAT_B8G8R8A8_UNORM:
   case VK_FORMAT_B8G8R8A8_SRGB:
      if (out_bpp) *out_bpp = 4u;
      return DXGI_FORMAT_B8G8R8A8_UNORM;
   case VK_FORMAT_R8G8B8A8_UNORM:
   case VK_FORMAT_R8G8B8A8_SRGB:
      if (out_bpp) *out_bpp = 4u;
      return DXGI_FORMAT_R8G8B8A8_UNORM;
   case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      if (out_bpp) *out_bpp = 4u;
      return DXGI_FORMAT_R10G10B10A2_UNORM;
   case VK_FORMAT_R16G16B16A16_SFLOAT:
      if (out_bpp) *out_bpp = 8u;
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   default:
      if (out_bpp) *out_bpp = 4u;
      return DXGI_FORMAT_B8G8R8A8_UNORM;
   }
}

static void
wsi_win32_populate_shell_hook(struct a740_wsi_shell_hook *sh,
                              const struct wsi_win32_swapchain *chain,
                              VkExtent2D extent, uint32_t num_images)
{
   memset(sh, 0, sizeof(*sh));
   sh->magic        = A740_WSI_SHELL_MAGIC;
   sh->version      = A740_WSI_SHELL_VERSION;
   sh->struct_size  = (uint32_t)sizeof(*sh);
   sh->width        = extent.width;
   sh->height       = extent.height;
   sh->pitch        = chain->d3d11.scanout_pitch;
   sh->size         = chain->d3d11.scanout_size;
   sh->bo_offset    = chain->d3d11.scanout_off;
   sh->bo_count     = num_images;
   sh->alloc_cursor = 0u;
   sh->current_slot = 0;
   for (uint32_t i = 0; i < num_images && i < DBY_WSI_SHELL_MAX_BUFFERS; i++)
      sh->gem_bo[i] = chain->d3d11.gem_bos[i];
}

static void
wsi_win32_set_image_idle(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image);

static inline void
wsi_win32_set_status(struct wsi_win32_swapchain *chain, VkResult st)
{
   if (chain->d3d11.async_init)
      EnterCriticalSection(&chain->d3d11.async_lock);
   if (chain->status == VK_SUCCESS || st == VK_ERROR_DEVICE_LOST)
      chain->status = st;
   if (chain->d3d11.async_init)
      LeaveCriticalSection(&chain->d3d11.async_lock);
}

static inline VkResult
wsi_win32_get_status(struct wsi_win32_swapchain *chain)
{
   if (chain->d3d11.async_init) {
      EnterCriticalSection(&chain->d3d11.async_lock);
      VkResult st = chain->status;
      LeaveCriticalSection(&chain->d3d11.async_lock);
      return st;
   }
   return chain->status;
}

static inline uint32_t
wsi_win32_current_slot(const struct wsi_win32_swapchain *chain)
{
   return (uint32_t)InterlockedCompareExchange(
      (volatile LONG *)&chain->d3d11.shell->current_slot, 0, 0);
}

static VkResult
wsi_win32_d3d11_present_exec(struct wsi_win32_swapchain *chain, const dby_present_job &job)
{
   auto &d = chain->d3d11;
   if (!d.active || !d.sc || !d.shell)
      return VK_ERROR_OUT_OF_DATE_KHR;

   if (job.fence != VK_NULL_HANDLE) {
      VkResult wr = chain->base.wsi->WaitForFences(chain->base.device, 1, &job.fence,
                                                   VK_TRUE, 500000000ULL);
      if (wr != VK_SUCCESS)
         return wr == VK_ERROR_DEVICE_LOST ? wr : VK_ERROR_OUT_OF_DATE_KHR;
   }

   VkResult st = wsi_win32_get_status(chain);
   if (st != VK_SUCCESS)
      return st;

   if (d.occluded) {
      if (wsi_win32_current_slot(chain) != job.image_index)
         return VK_SUCCESS;
      HRESULT test = d.sc->Present(0, DXGI_PRESENT_TEST);
      if (test == DXGI_STATUS_OCCLUDED)
         return VK_SUCCESS;
      if (test != S_OK)
         return (test == DXGI_ERROR_DEVICE_REMOVED || test == DXGI_ERROR_DEVICE_RESET)
                ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DATE_KHR;
      d.occluded = false;
   }

   const bool fifo = (job.mode == VK_PRESENT_MODE_FIFO_KHR);
   UINT flags = (job.mode == VK_PRESENT_MODE_IMMEDIATE_KHR &&
                 (d.sc_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING))
                ? DXGI_PRESENT_ALLOW_TEARING : 0u;
   HRESULT hr = d.sc->Present(fifo ? 1u : 0u, flags);
   if (hr == DXGI_ERROR_INVALID_CALL && flags) {
      flags = 0u;
      hr = d.sc->Present(0u, 0u);
   }
   if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
      return VK_ERROR_DEVICE_LOST;
   if (hr == DXGI_STATUS_OCCLUDED) {
      d.occluded = true;
      return VK_SUCCESS;
   }
   if (FAILED(hr))
      return VK_ERROR_OUT_OF_DATE_KHR;

   return VK_SUCCESS;
}

static VkResult
wsi_win32_finish_present(struct wsi_win32_swapchain *chain, const dby_present_job &job)
{
   VkResult res = wsi_win32_d3d11_present_exec(chain, job);
   if (res != VK_SUCCESS)
      wsi_win32_set_status(chain, res);
   wsi_win32_set_image_idle(chain, &chain->images[job.image_index]);
   return res;
}

static DWORD WINAPI
wsi_win32_d3d11_async_worker(LPVOID arg)
{
   auto *chain = static_cast<wsi_win32_swapchain *>(arg);
   auto &d = chain->d3d11;
   EnterCriticalSection(&d.async_lock);
   for (;;) {
      while (!d.occupied && !d.async_stop)
         SleepConditionVariableCS(&d.async_cv_work, &d.async_lock, INFINITE);
      if (!d.occupied)
         break;
      const dby_present_job job = d.jobs[d.head];
      LeaveCriticalSection(&d.async_lock);
      wsi_win32_finish_present(chain, job);
      EnterCriticalSection(&d.async_lock);
      d.head = (d.head + 1u) % ARRAY_SIZE(d.jobs);
      --d.occupied;
      WakeAllConditionVariable(&d.async_cv_done);
   }
   LeaveCriticalSection(&d.async_lock);
   return 0u;
}

static void
wsi_win32_d3d11_async_start(struct wsi_win32_swapchain *chain, uint32_t num_images)
{
   if (chain->d3d11.async_init || num_images < 3u)
      return;
   const char *sync_env = getenv("DBY_WSI_SYNC_PRESENT");
   if (sync_env && sync_env[0] == '1')
      return;
   InitializeCriticalSection(&chain->d3d11.async_lock);
   InitializeConditionVariable(&chain->d3d11.async_cv_work);
   InitializeConditionVariable(&chain->d3d11.async_cv_done);
   chain->d3d11.head = 0u;
   chain->d3d11.occupied = 0u;
   chain->d3d11.depth = MIN2(num_images - 1u, (uint32_t)ARRAY_SIZE(chain->d3d11.jobs));
   chain->d3d11.async_stop = false;
   chain->d3d11.async_thread = CreateThread(NULL, 0, wsi_win32_d3d11_async_worker, chain, 0, NULL);
   if (chain->d3d11.async_thread) {
      chain->d3d11.async_init = true;
   } else {
      DeleteCriticalSection(&chain->d3d11.async_lock);
   }
}

static void
wsi_win32_d3d11_async_stop(struct wsi_win32_swapchain *chain)
{
   if (!chain->d3d11.async_init)
      return;
   EnterCriticalSection(&chain->d3d11.async_lock);
   chain->d3d11.async_stop = true;
   WakeAllConditionVariable(&chain->d3d11.async_cv_work);
   WakeAllConditionVariable(&chain->d3d11.async_cv_done);
   LeaveCriticalSection(&chain->d3d11.async_lock);
   if (chain->d3d11.async_thread) {
      WaitForSingleObject(chain->d3d11.async_thread, 5000u);
      CloseHandle(chain->d3d11.async_thread);
      chain->d3d11.async_thread = NULL;
   }
   DeleteCriticalSection(&chain->d3d11.async_lock);
   chain->d3d11.async_init = false;
}

static bool
wsi_win32_init_d3d11_dxgi(struct wsi_win32_swapchain *chain,
                          wsi_win32_surface *surface,
                          VkSwapchainKHR old_swapchain_h,
                          HWND hwnd, VkExtent2D extent,
                          uint32_t num_images, VkFormat vk_fmt)
{
   if (!hwnd || num_images == 0 || num_images > DBY_WSI_SHELL_MAX_BUFFERS ||
       chain->d3d11.created_images != num_images)
      return false;

   uint32_t bpp = 4u;
   DXGI_FORMAT dxgi_fmt = wsi_win32_vk_to_dxgi_format(vk_fmt, &bpp);
   UINT buf_count = num_images;
   bool reused = false;

   struct wsi_win32_swapchain *prev = NULL;
   if (old_swapchain_h != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(wsi_swapchain, old_base, old_swapchain_h);
      prev = (struct wsi_win32_swapchain *)old_base;
   }
   if (prev && prev->d3d11.active && prev->d3d11.sc && prev->d3d11.dev &&
       prev->d3d11.ctx && prev->d3d11.shell && prev->wnd == hwnd) {
      wsi_win32_d3d11_async_stop(prev);
      HMODULE pmod = prev->d3d11.d3d11_mod;
      HMODULE pumd = prev->d3d11.umd_mod;
      bool pumd_owned = prev->d3d11.umd_mod_owned;
      ID3D11Device *pdev = prev->d3d11.dev;
      ID3D11DeviceContext *pctx = prev->d3d11.ctx;
      IDXGISwapChain *psc = prev->d3d11.sc;
      UINT pflags = prev->d3d11.sc_flags;
      struct a740_wsi_shell_hook *pshell = prev->d3d11.shell;
      prev->d3d11.active = false;
      prev->d3d11.sc = NULL;
      prev->d3d11.ctx = NULL;
      prev->d3d11.dev = NULL;
      prev->d3d11.shell = NULL;
      prev->d3d11.d3d11_mod = NULL;
      prev->d3d11.umd_mod = NULL;
      prev->d3d11.umd_mod_owned = false;
      if (surface && surface->current_swapchain == prev)
         surface->current_swapchain = NULL;
      pctx->ClearState();
      pctx->Flush();
      wsi_win32_populate_shell_hook(pshell, chain, extent, num_images);
      HRESULT rhr = psc->ResizeBuffers(buf_count, extent.width, extent.height, dxgi_fmt, pflags);
      if ((FAILED(rhr) || pshell->alloc_cursor != num_images) && pflags) {
         pflags = 0u;
         wsi_win32_populate_shell_hook(pshell, chain, extent, num_images);
         rhr = psc->ResizeBuffers(buf_count, extent.width, extent.height, dxgi_fmt, 0u);
      }
      if (SUCCEEDED(rhr) && pshell->alloc_cursor == num_images) {
         chain->d3d11.d3d11_mod = pmod;
         chain->d3d11.umd_mod = pumd;
         chain->d3d11.umd_mod_owned = pumd_owned;
         chain->d3d11.dev = pdev;
         chain->d3d11.ctx = pctx;
         chain->d3d11.sc = psc;
         chain->d3d11.sc_flags = pflags;
         chain->d3d11.shell = pshell;
         reused = true;
      } else {
         psc->Release();
         pctx->ClearState();
         pctx->Flush();
         pctx->Release();
         pdev->Release();
         free(pshell);
         if (pmod) FreeLibrary(pmod);
         if (pumd_owned && pumd) FreeLibrary(pumd);
      }
   }

   if (!reused) {
#if defined(_M_IX86) || defined(__i386__)
      const char *umd_name = "dby_d3d11umd_x86.dll";
#elif defined(_M_X64) || defined(__x86_64__)
      const char *umd_name = "dby_d3d11umd_x64.dll";
#else
      const char *umd_name = "dby_d3d11umd.dll";
#endif
      HMODULE umd_mod = GetModuleHandleA(umd_name);
      bool umd_owned = false;
      if (!umd_mod) {
         umd_mod = LoadLibraryExA(umd_name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
         if (!umd_mod)
            umd_mod = LoadLibraryA(umd_name);
         umd_owned = (umd_mod != NULL);
      }
      if (!umd_mod)
         return false;
      PFN_A740D11SetWsiShell pfnSetShell =
         (PFN_A740D11SetWsiShell)GetProcAddress(umd_mod, "A740D11SetWsiShell");
      if (!pfnSetShell) {
         if (umd_owned) FreeLibrary(umd_mod);
         return false;
      }
      HMODULE mod = LoadLibraryExA("d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (!mod)
         mod = LoadLibraryA("d3d11.dll");
      if (!mod) {
         if (umd_owned) FreeLibrary(umd_mod);
         return false;
      }
      PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN pfnCreate =
         (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(mod, "D3D11CreateDeviceAndSwapChain");
      if (!pfnCreate) {
         FreeLibrary(mod);
         if (umd_owned) FreeLibrary(umd_mod);
         return false;
      }
      struct a740_wsi_shell_hook *shell =
         (struct a740_wsi_shell_hook *)calloc(1, sizeof(*shell));
      if (!shell) {
         FreeLibrary(mod);
         if (umd_owned) FreeLibrary(umd_mod);
         return false;
      }
      wsi_win32_populate_shell_hook(shell, chain, extent, num_images);
      DXGI_SWAP_CHAIN_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.BufferCount = buf_count;
      desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
      desc.BufferDesc.Format = dxgi_fmt;
      desc.BufferDesc.Width = extent.width;
      desc.BufferDesc.Height = extent.height;
      desc.SampleDesc.Count = 1;
      desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      desc.Windowed = TRUE;
      desc.OutputWindow = hwnd;
      static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
      pfnSetShell(shell);
      HRESULT hr = pfnCreate(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                             levels, 2, D3D11_SDK_VERSION, &desc,
                             &chain->d3d11.sc, &chain->d3d11.dev, NULL, &chain->d3d11.ctx);
      if (FAILED(hr) || shell->alloc_cursor != num_images) {
         if (chain->d3d11.sc) { chain->d3d11.sc->Release(); chain->d3d11.sc = NULL; }
         if (chain->d3d11.ctx) { chain->d3d11.ctx->Release(); chain->d3d11.ctx = NULL; }
         if (chain->d3d11.dev) { chain->d3d11.dev->Release(); chain->d3d11.dev = NULL; }
         desc.Flags = 0u;
         wsi_win32_populate_shell_hook(shell, chain, extent, num_images);
         hr = pfnCreate(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                        levels, 2, D3D11_SDK_VERSION, &desc,
                        &chain->d3d11.sc, &chain->d3d11.dev, NULL, &chain->d3d11.ctx);
      }
      pfnSetShell(NULL);
      if (FAILED(hr) || !chain->d3d11.sc || !chain->d3d11.dev || !chain->d3d11.ctx ||
          shell->alloc_cursor != num_images) {
         if (chain->d3d11.sc) chain->d3d11.sc->Release();
         if (chain->d3d11.ctx) chain->d3d11.ctx->Release();
         if (chain->d3d11.dev) chain->d3d11.dev->Release();
         free(shell);
         FreeLibrary(mod);
         if (umd_owned) FreeLibrary(umd_mod);
         chain->d3d11.sc = NULL;
         chain->d3d11.ctx = NULL;
         chain->d3d11.dev = NULL;
         chain->d3d11.shell = NULL;
         chain->d3d11.d3d11_mod = NULL;
         chain->d3d11.umd_mod = NULL;
         chain->d3d11.umd_mod_owned = false;
         return false;
      }
      IDXGIDevice *dxgi_dev = NULL;
      if (SUCCEEDED(chain->d3d11.dev->QueryInterface(DBY_IID_IDXGIDevice, (void **)&dxgi_dev)) && dxgi_dev) {
         (void)dxgi_dev->SetGPUThreadPriority(7);
         IDXGIAdapter *dxgi_adp = NULL;
         if (SUCCEEDED(dxgi_dev->GetAdapter(&dxgi_adp)) && dxgi_adp) {
            IDXGIFactory *dxgi_fac = NULL;
            if (SUCCEEDED(dxgi_adp->GetParent(DBY_IID_IDXGIFactory, (void **)&dxgi_fac)) && dxgi_fac) {
               dxgi_fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
               dxgi_fac->Release();
            }
            dxgi_adp->Release();
         }
         dxgi_dev->Release();
      }
      chain->d3d11.d3d11_mod = mod;
      chain->d3d11.umd_mod = umd_mod;
      chain->d3d11.umd_mod_owned = umd_owned;
      chain->d3d11.sc_flags = desc.Flags;
      chain->d3d11.shell = shell;
   }

   chain->d3d11.active = true;
   wsi_win32_d3d11_async_start(chain, num_images);
   if (surface)
      surface->current_swapchain = chain;
   return true;
}

static VkResult
wsi_create_wddm_direct_buffer_mem(const struct wsi_swapchain *drv_chain,
                                  const struct wsi_image_info *info,
                                  struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   struct wsi_win32_image *wimg = container_of(image, struct wsi_win32_image, base);
   const struct wsi_device *wsi = drv_chain->wsi;

   const VkBufferCreateInfo buffer_info = {
      VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0,
      info->linear_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
   };
   VkResult result = wsi->CreateBuffer(drv_chain->device, &buffer_info, &drv_chain->alloc, &image->blit.buffer);
   if (result != VK_SUCCESS)
      return result;

   VkMemoryRequirements reqs;
   wsi->GetBufferMemoryRequirements(drv_chain->device, image->blit.buffer, &reqs);
   const VkExportMemoryAllocateInfo export_info = {
      VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, NULL,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   const VkMemoryAllocateInfo buf_mem_info = {
      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &export_info,
      reqs.size, info->select_image_memory_type(wsi, reqs.memoryTypeBits),
   };
   result = wsi->AllocateMemory(drv_chain->device, &buf_mem_info, &drv_chain->alloc, &image->blit.memory);
   if (result != VK_SUCCESS)
      return result;
   result = wsi->BindBufferMemory(drv_chain->device, image->blit.buffer, image->blit.memory, 0);
   if (result != VK_SUCCESS)
      return result;

   VkMemoryGetWin32HandleInfoKHR get_h = {
      VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, NULL,
      image->blit.memory, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   HANDLE kmt_h = NULL;
   result = wsi->GetMemoryWin32HandleKHR(drv_chain->device, &get_h, &kmt_h);
   uint32_t bo = (uint32_t)(uintptr_t)kmt_h;
   if (result != VK_SUCCESS || bo == 0u)
      return result != VK_SUCCESS ? result : VK_ERROR_OUT_OF_DEVICE_MEMORY;

   wimg->wddm.gem_bo = bo;
   if (chain->d3d11.created_images < DBY_WSI_SHELL_MAX_BUFFERS)
      chain->d3d11.gem_bos[chain->d3d11.created_images++] = bo;
   chain->d3d11.scanout_pitch = info->linear_stride;
   chain->d3d11.scanout_size = (uint32_t)reqs.size;
   chain->d3d11.scanout_off = 0u;

   wsi->GetImageMemoryRequirements(drv_chain->device, image->image, &reqs);
   const VkMemoryDedicatedAllocateInfo mem_ded = {
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, image->image, VK_NULL_HANDLE,
   };
   const VkMemoryAllocateInfo img_mem_info = {
      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &mem_ded,
      reqs.size, info->select_image_memory_type(wsi, reqs.memoryTypeBits),
   };
   result = wsi->AllocateMemory(drv_chain->device, &img_mem_info, &drv_chain->alloc, &image->memory);
   if (result != VK_SUCCESS)
      return result;
   image->num_planes = 1;
   image->sizes[0] = info->linear_size;
   image->row_pitches[0] = info->linear_stride;
   image->offsets[0] = 0;
   return VK_SUCCESS;
}

static VkResult
wsi_create_wddm_direct_linear_mem(const struct wsi_swapchain *drv_chain,
                                  const struct wsi_image_info *info,
                                  struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   struct wsi_win32_image *wimg = container_of(image, struct wsi_win32_image, base);
   const struct wsi_device *wsi = drv_chain->wsi;

   VkMemoryRequirements reqs;
   wsi->GetImageMemoryRequirements(drv_chain->device, image->image, &reqs);
   VkSubresourceLayout layout;
   VkImageSubresource subres = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
   wsi->GetImageSubresourceLayout(drv_chain->device, image->image, &subres, &layout);
   if (layout.offset != 0 || layout.rowPitch == 0 || reqs.size == 0)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   const VkExportMemoryAllocateInfo export_info = {
      VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, NULL,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   const VkMemoryDedicatedAllocateInfo mem_ded = {
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &export_info,
      image->image, VK_NULL_HANDLE,
   };
   const VkMemoryAllocateInfo img_mem_info = {
      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &mem_ded,
      reqs.size, info->select_image_memory_type(wsi, reqs.memoryTypeBits),
   };
   VkResult result = wsi->AllocateMemory(drv_chain->device, &img_mem_info, &drv_chain->alloc, &image->memory);
   if (result != VK_SUCCESS)
      return result;

   VkMemoryGetWin32HandleInfoKHR get_h = {
      VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, NULL,
      image->memory, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   HANDLE kmt_h = NULL;
   result = wsi->GetMemoryWin32HandleKHR(drv_chain->device, &get_h, &kmt_h);
   uint32_t bo = (uint32_t)(uintptr_t)kmt_h;
   if (result != VK_SUCCESS || bo == 0u) {
      wsi->FreeMemory(drv_chain->device, image->memory, &drv_chain->alloc);
      image->memory = VK_NULL_HANDLE;
      return result != VK_SUCCESS ? result : VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   wimg->wddm.gem_bo = bo;
   if (chain->d3d11.created_images < DBY_WSI_SHELL_MAX_BUFFERS)
      chain->d3d11.gem_bos[chain->d3d11.created_images++] = bo;
   chain->d3d11.scanout_pitch = (uint32_t)layout.rowPitch;
   chain->d3d11.scanout_size = (uint32_t)reqs.size;
   chain->d3d11.scanout_off = 0u;
   image->num_planes = 1;
   image->sizes[0] = (uint32_t)reqs.size;
   image->row_pitches[0] = (uint32_t)layout.rowPitch;
   image->offsets[0] = 0;
   return VK_SUCCESS;
}

static VkResult
wsi_win32_image_init(VkDevice device_h,"""

    replace_once(
        wsi_win32,
        "static VkResult\nwsi_win32_image_init(VkDevice device_h,",
        dby_helpers,
        "wsi_common_win32.cpp: add zero-copy DXGI WSI shell helpers",
    )

    replace_once(
        wsi_win32,
        "   if (chain->dxgi)\n"
        "      return VK_SUCCESS;\n\n"
        "   chain->chain_dc = GetDC(chain->wnd);\n",
        "   if (chain->dxgi || !chain->wsi->wsi->sw)\n"
        "      return VK_SUCCESS;\n\n"
        "   if (!chain->chain_dc)\n"
        "      chain->chain_dc = GetDC(chain->wnd);\n",
        "wsi_common_win32.cpp: skip GDI DIB allocation on hardware DXGI WSI",
    )

    replace_once(
        wsi_win32,
        "   for (uint32_t i = 0; i < chain->base.image_count; i++)\n"
        "      wsi_win32_image_finish(chain, allocator, &chain->images[i]);\n\n"
        "   DeleteDC(chain->chain_dc);\n",
        "   wsi_win32_d3d11_async_stop(chain);\n"
        "   if (chain->d3d11.ctx) {\n"
        "      chain->d3d11.ctx->ClearState();\n"
        "      chain->d3d11.ctx->Flush();\n"
        "   }\n"
        "   if (chain->d3d11.sc) chain->d3d11.sc->Release();\n"
        "   if (chain->d3d11.ctx) chain->d3d11.ctx->Release();\n"
        "   if (chain->d3d11.dev) chain->d3d11.dev->Release();\n"
        "   if (chain->d3d11.shell) {\n"
        "      free(chain->d3d11.shell);\n"
        "      chain->d3d11.shell = NULL;\n"
        "   }\n"
        "   if (chain->d3d11.d3d11_mod) FreeLibrary(chain->d3d11.d3d11_mod);\n"
        "   if (chain->d3d11.umd_mod_owned && chain->d3d11.umd_mod)\n"
        "      FreeLibrary(chain->d3d11.umd_mod);\n\n"
        "   for (uint32_t i = 0; i < chain->base.image_count; i++)\n"
        "      wsi_win32_image_finish(chain, allocator, &chain->images[i]);\n\n"
        "   if (chain->chain_dc)\n"
        "      ReleaseDC(chain->wnd, chain->chain_dc);\n",
        "wsi_common_win32.cpp: teardown async worker and DXGI shell before freeing BOs",
    )

    replace_once(
        wsi_win32,
        "static bool\n"
        "wsi_win32_find_idle_image(struct wsi_win32_swapchain *chain,\n"
        "                          uint32_t *out_image_index)\n"
        "{\n"
        "   for (uint32_t i = 0; i < chain->base.image_count; i++) {\n"
        "      if (chain->images[i].state == WSI_IMAGE_IDLE) {\n"
        "         *out_image_index = i;\n"
        "         chain->images[i].state = WSI_IMAGE_DRAWING;\n"
        "         return true;\n"
        "      }\n"
        "   }\n"
        "   return false;\n"
        "}\n",
        "static bool\n"
        "wsi_win32_find_idle_image(struct wsi_win32_swapchain *chain,\n"
        "                          uint32_t *out_image_index)\n"
        "{\n"
        "   uint32_t count = chain->base.image_count;\n"
        "   if (count == 0)\n"
        "      return false;\n"
        "   uint32_t start = chain->next_image_index % count;\n"
        "   for (uint32_t i = 0; i < count; i++) {\n"
        "      uint32_t idx = (start + i) % count;\n"
        "      if (chain->images[idx].state == WSI_IMAGE_IDLE) {\n"
        "         *out_image_index = idx;\n"
        "         chain->images[idx].state = WSI_IMAGE_DRAWING;\n"
        "         chain->next_image_index = (idx + 1u) % count;\n"
        "         return true;\n"
        "      }\n"
        "   }\n"
        "   return false;\n"
        "}\n",
        "wsi_common_win32.cpp: rotate image acquisition in cyclic DXGI order",
    )

    replace_once(
        wsi_win32,
        "   /* Bail early if the swapchain is broken */\n"
        "   if (chain->status != VK_SUCCESS)\n"
        "      return chain->status;\n\n"
        "   /* acquire timeout has to be explicitly handled for sw wsi */\n"
        "   if (!chain->dxgi)\n"
        "      return wsi_win32_acquire_idle_cpu_image(chain, info, image_index);\n",
        "   /* Bail early if the swapchain is broken */\n"
        "   VkResult cur_st = wsi_win32_get_status(chain);\n"
        "   if (cur_st != VK_SUCCESS)\n"
        "      return cur_st;\n\n"
        "   if (chain->d3d11.active && chain->wnd) {\n"
        "      RECT cr = { 0, 0, 0, 0 };\n"
        "      if (GetClientRect(chain->wnd, &cr)) {\n"
        "         uint32_t cw = (uint32_t)(cr.right - cr.left);\n"
        "         uint32_t ch = (uint32_t)(cr.bottom - cr.top);\n"
        "         if (cw > 0 && ch > 0 && (cw != chain->extent.width || ch != chain->extent.height))\n"
        "            return VK_ERROR_OUT_OF_DATE_KHR;\n"
        "      }\n"
        "   }\n\n"
        "   /* acquire timeout has to be explicitly handled for sw/d3d11-shell wsi */\n"
        "   if (!chain->dxgi)\n"
        "      return wsi_win32_acquire_idle_cpu_image(chain, info, image_index);\n",
        "wsi_common_win32.cpp: detect resize and check async status on acquire",
    )

    replace_once(
        wsi_win32,
        "   if (chain->dxgi)\n"
        "      return wsi_win32_queue_present_dxgi(chain, image, damage);\n\n"
        "   char *ptr = (char *)image->base.cpu_map;\n",
        "   if (chain->dxgi)\n"
        "      return wsi_win32_queue_present_dxgi(chain, image, damage);\n\n"
        "   if (chain->d3d11.active && chain->d3d11.sc) {\n"
        "      auto &d = chain->d3d11;\n"
        "      const dby_present_job job = {\n"
        "         image_index,\n"
        "         chain->base.fences ? chain->base.fences[image_index] : VK_NULL_HANDLE,\n"
        "         image->wddm.gem_bo,\n"
        "         chain->base.present_mode,\n"
        "      };\n"
        "      mtx_lock(&chain->acquire_mutex);\n"
        "      image->state = WSI_IMAGE_QUEUED;\n"
        "      mtx_unlock(&chain->acquire_mutex);\n"
        "      if (d.async_init) {\n"
        "         EnterCriticalSection(&d.async_lock);\n"
        "         while (d.occupied >= d.depth && !d.async_stop && chain->status == VK_SUCCESS)\n"
        "            SleepConditionVariableCS(&d.async_cv_done, &d.async_lock, INFINITE);\n"
        "         if (chain->status != VK_SUCCESS || d.async_stop) {\n"
        "            VkResult err = d.async_stop ? VK_ERROR_OUT_OF_DATE_KHR : chain->status;\n"
        "            LeaveCriticalSection(&d.async_lock);\n"
        "            wsi_win32_set_image_idle(chain, image);\n"
        "            return err;\n"
        "         }\n"
        "         d.jobs[(d.head + d.occupied) % ARRAY_SIZE(d.jobs)] = job;\n"
        "         ++d.occupied;\n"
        "         WakeConditionVariable(&d.async_cv_work);\n"
        "         LeaveCriticalSection(&d.async_lock);\n"
        "      } else {\n"
        "         VkResult pr = wsi_win32_finish_present(chain, job);\n"
        "         if (pr != VK_SUCCESS)\n"
        "            return pr;\n"
        "      }\n"
        "      if (chain->wnd) {\n"
        "         RECT cr = { 0, 0, 0, 0 };\n"
        "         if (GetClientRect(chain->wnd, &cr)) {\n"
        "            uint32_t cw = (uint32_t)(cr.right - cr.left);\n"
        "            uint32_t ch = (uint32_t)(cr.bottom - cr.top);\n"
        "            if (cw > 0 && ch > 0 && (cw != chain->extent.width || ch != chain->extent.height))\n"
        "               return VK_ERROR_OUT_OF_DATE_KHR;\n"
        "         }\n"
        "      }\n"
        "      return VK_SUCCESS;\n"
        "   }\n"
        "   if (!image->base.cpu_map) {\n"
        "      wsi_win32_set_image_idle(chain, image);\n"
        "      return VK_ERROR_OUT_OF_DATE_KHR;\n"
        "   }\n\n"
        "   char *ptr = (char *)image->base.cpu_map;\n",
        "wsi_common_win32.cpp: zero-copy async DXGI present path",
    )

    replace_once(
        wsi_win32,
        "   const unsigned num_images = create_info->minImageCount;\n",
        "   unsigned num_images = create_info->minImageCount;\n"
        "   if (!wsi_device->sw) {\n"
        "      if (num_images < 3u)\n"
        "         num_images = 3u;\n"
        "      if (num_images > DBY_WSI_SHELL_MAX_BUFFERS)\n"
        "         num_images = DBY_WSI_SHELL_MAX_BUFFERS;\n"
        "   }\n",
        "wsi_common_win32.cpp: enforce >= 3 images for DXGI FLIP_DISCARD",
    )

    replace_once(
        wsi_win32,
        "   if (image_params->image_type == WSI_IMAGE_TYPE_DXGI) {\n"
        "      result = wsi_win32_surface_create_swapchain_dxgi(surface, device, wsi, create_info, chain);\n"
        "      if (result != VK_SUCCESS)\n"
        "         goto fail;\n"
        "   }\n\n"
        "   for (uint32_t image = 0; image < num_images; image++) {\n"
        "      result = wsi_win32_image_init(device, chain,\n"
        "                                    create_info, allocator,\n"
        "                                    &chain->images[image]);\n"
        "      if (result != VK_SUCCESS)\n"
        "         goto fail;\n\n"
        "      chain->base.image_count++;\n"
        "   }\n",
        "   if (image_params->image_type == WSI_IMAGE_TYPE_DXGI) {\n"
        "      result = wsi_win32_surface_create_swapchain_dxgi(surface, device, wsi, create_info, chain);\n"
        "      if (result != VK_SUCCESS)\n"
        "         goto fail;\n"
        "   } else if (!wsi_device->sw && chain->base.blit.type == WSI_SWAPCHAIN_BUFFER_BLIT) {\n"
        "      uint32_t bpp = 4u;\n"
        "      (void)wsi_win32_vk_to_dxgi_format(create_info->imageFormat, &bpp);\n"
        "      bool linear_ok = create_info->imageArrayLayers == 1u && !(WSI_DEBUG & WSI_DEBUG_BUFFER);\n"
        "      if (linear_ok) {\n"
        "         VkFormatProperties fp;\n"
        "         memset(&fp, 0, sizeof(fp));\n"
        "         wsi_device->GetPhysicalDeviceFormatProperties(\n"
        "            wsi_device->pdevice, create_info->imageFormat, &fp);\n"
        "         VkFormatFeatureFlags req_ff = 0;\n"
        "         if (image_usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)\n"
        "            req_ff |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;\n"
        "         if (image_usage & VK_IMAGE_USAGE_SAMPLED_BIT)\n"
        "            req_ff |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;\n"
        "         if (image_usage & VK_IMAGE_USAGE_STORAGE_BIT)\n"
        "            req_ff |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;\n"
        "         if (image_usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)\n"
        "            req_ff |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;\n"
        "         if (image_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)\n"
        "            req_ff |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;\n"
        "         if ((fp.linearTilingFeatures & req_ff) != req_ff)\n"
        "            linear_ok = false;\n"
        "      }\n"
        "      if (linear_ok) {\n"
        "         VkImageCreateInfo probe_ci = chain->base.image_info.create;\n"
        "         probe_ci.tiling = VK_IMAGE_TILING_LINEAR;\n"
        "         VkImage probe_img = VK_NULL_HANDLE;\n"
        "         if (wsi_device->CreateImage(device, &probe_ci, allocator, &probe_img) == VK_SUCCESS) {\n"
        "            VkMemoryRequirements preqs;\n"
        "            VkSubresourceLayout playout;\n"
        "            VkImageSubresource psub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };\n"
        "            wsi_device->GetImageMemoryRequirements(device, probe_img, &preqs);\n"
        "            wsi_device->GetImageSubresourceLayout(device, probe_img, &psub, &playout);\n"
        "            wsi_device->DestroyImage(device, probe_img, allocator);\n"
        "            if (playout.offset == 0 &&\n"
        "                playout.rowPitch >= (VkDeviceSize)create_info->imageExtent.width * bpp &&\n"
        "                preqs.size > 0) {\n"
        "               chain->base.blit.type = WSI_SWAPCHAIN_NO_BLIT;\n"
        "               chain->base.image_info.create.tiling = VK_IMAGE_TILING_LINEAR;\n"
        "               chain->base.image_info.wsi.blit_src = false;\n"
        "               chain->base.image_info.finish_create = NULL;\n"
        "               chain->base.image_info.linear_stride = (uint32_t)playout.rowPitch;\n"
        "               chain->base.image_info.linear_size = (uint32_t)preqs.size;\n"
        "               chain->base.image_info.create_mem = wsi_create_wddm_direct_linear_mem;\n"
        "            } else {\n"
        "               linear_ok = false;\n"
        "            }\n"
        "         } else {\n"
        "            linear_ok = false;\n"
        "         }\n"
        "      }\n"
        "      if (!linear_ok) {\n"
        "         uint32_t stride = (create_info->imageExtent.width * bpp + 255u) & ~255u;\n"
        "         uint32_t lsize = (uint32_t)(((uint64_t)stride * create_info->imageExtent.height + 4095ULL) & ~4095ULL);\n"
        "         chain->base.image_info.linear_stride = stride;\n"
        "         chain->base.image_info.linear_size = lsize;\n"
        "         chain->base.image_info.create_mem = wsi_create_wddm_direct_buffer_mem;\n"
        "      }\n"
        "   }\n\n"
        "   for (uint32_t image = 0; image < num_images; image++) {\n"
        "      result = wsi_win32_image_init(device, chain,\n"
        "                                    create_info, allocator,\n"
        "                                    &chain->images[image]);\n"
        "      if (result != VK_SUCCESS)\n"
        "         goto fail;\n\n"
        "      chain->base.image_count++;\n"
        "   }\n\n"
        "   if (!wsi_device->sw && image_params->image_type != WSI_IMAGE_TYPE_DXGI) {\n"
        "      if (!wsi_win32_init_d3d11_dxgi(chain, surface, create_info->oldSwapchain,\n"
        "                                     surface->base.hwnd, create_info->imageExtent,\n"
        "                                     num_images, create_info->imageFormat)) {\n"
        "         result = VK_ERROR_INITIALIZATION_FAILED;\n"
        "         goto fail;\n"
        "      }\n"
        "   }\n",
        "wsi_common_win32.cpp: allocate KMT scanout BOs and bind zero-copy DXGI swapchain",
    )

    replace_once(
        wsi_win32,
        "   if (!wsi_device->sw) {\n"
        "      wsi->dxgi.factory = dxgi_get_factory(WSI_DEBUG & WSI_DEBUG_DXGI);\n",
        "   if (!wsi_device->sw && wsi_device->win32.get_d3d12_command_queue) {\n"
        "      wsi->dxgi.factory = dxgi_get_factory(WSI_DEBUG & WSI_DEBUG_DXGI);\n",
        "wsi_common_win32.cpp: skip D3D12/DComp init when get_d3d12_command_queue is NULL",
    )

    print("ALL_DBY_WSI_DXGI_PATCHES_OK")


if __name__ == "__main__":
    main()
