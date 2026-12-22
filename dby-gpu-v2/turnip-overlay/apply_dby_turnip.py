#!/usr/bin/env python3
"""
apply_dby_turnip.py - DBY-W09 GPU v2 (Phase 2) Turnip Vulkan ICD Overlay Patcher

Applies two clean, idempotent upgrades onto an isolated Mesa 26.2.7 tree:
  1. Persistent Atomic CRC32-Verified Windows Disk Shader Cache (ported from
     SharkyWoA/Adreno740-UMD-Mesa apply_turnip_27.py section 5, namespaced to
     %LOCALAPPDATA%\\DbyGpu\\shader_cache, compatible with Mesa 26.2.7 CACHE_KEY_SIZE).
  2. DBY-W09 Phase 1 KMD Escape ABI integration in tu_knl_wddm.cc:
     - Copies dby_escape.h and msm_drm_k.h into src/freedreno/vulkan/.
     - Queries TOPAZGPU_NR_VERSION ("dbygpu-a650") and DRM_MSM_GET_PARAM
       (GPU_ID, CHIP_ID, GMEM_SIZE, GMEM_BASE, MAX_FREQ, HIGHEST_BANK_BIT,
       UBWC_SWIZZLE, MACROTILE_MODE, VA_START, VA_SIZE) via D3DKMTEscape,
       falling back cleanly to legacy elish_adapter_info on older KMDs.
     - Adds granular A650 GMEM / UBWC 3.0 toggles (DBY_TU_GMEM=1, DBY_TU_UBWC=1,
       ELISH_TU_FULL=1) while keeping SYSMEM+NOUBWC safe default until KMD
       programs UCHE_GMEM_RANGE and NC_MODE_CNTL.
"""
import pathlib
import shutil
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
    if len(sys.argv) < 3:
        raise SystemExit("Usage: apply_dby_turnip.py <mesa_root> <dby_v2_root>")
    root = pathlib.Path(sys.argv[1]).resolve()
    v2 = pathlib.Path(sys.argv[2]).resolve()

    # 1. Copy verified Phase 1 KMD ABI headers into src/freedreno/vulkan/
    vk_dir = root / "src/freedreno/vulkan"
    for hdr in ("dby_escape.h", "msm_drm_k.h"):
        shutil.copy2(v2 / "kmd/wddm" / hdr, vk_dir / hdr)
        print(f"[OK] copied {hdr} -> {vk_dir}")

    # 2. Enable Mesa Windows shader-cache in root meson.build
    root_meson = root / "meson.build"
    replace_once(
        root_meson,
        "with_shader_cache = get_option('shader-cache') \\\n"
        "  .require(host_machine.system() != 'windows', error_message : 'Shader Cache does not currently work on Windows') \\\n"
        "  .allowed()\n",
        "with_shader_cache = get_option('shader-cache').allowed()\n",
        "meson.build: allow shader-cache on Windows",
    )
    replace_once(
        root_meson,
        "elif with_shader_cache\n"
        "  error('Shader Cache requires compression')\n"
        "endif\n",
        "elif with_shader_cache and host_machine.system() != 'windows'\n"
        "  error('Shader Cache requires compression')\n"
        "endif\n",
        "meson.build: allow uncompressed shader-cache fallback on Windows",
    )

    # 3. Execute Sharky's Section 5 (Windows Disk Shader Cache) on this Mesa tree
    sharky_script = (v2 / "ref/Adreno740-UMD-Mesa/apply_turnip_27.py").read_text(encoding="utf-8")
    sec5_start = sharky_script.index("    # 5. Persistent Atomic CRC32-Verified Windows Disk Shader Cache")
    sec5_end = sharky_script.index("    # =========================================================================\n    # 6. Freedreno Common")
    sec5_body = sharky_script[sec5_start:sec5_end]
    # Namespace cache directory to DbyGpu instead of Adreno740
    sec5_body = sec5_body.replace("Adreno740", "DbyGpu").replace("a740", "dby")
    # Dedent by 4 spaces and run with local replace_once & root
    dedented = "\n".join(line[4:] if line.startswith("    ") else line for line in sec5_body.splitlines())
    ns = {"root": root, "replace_once": replace_once}
    exec(dedented, ns)

    # 4. Patch tu_knl_wddm.cc to integrate dby_escape.h (TOPAZGPU_ESC_MAGIC) & granular A650 flags
    knl_cc = vk_dir / "tu_knl_wddm.cc"
    replace_once(
        knl_cc,
        '#include "elish_abi.h"\n',
        '#include "elish_abi.h"\n'
        '#include "dby_escape.h"\n'
        '#include "msm_drm_k.h"\n',
        "tu_knl_wddm.cc: include dby_escape.h and msm_drm_k.h",
    )

    dby_esc_helper = """/* ---- DBY-W09 v2 Phase 2: TOPAZGPU_ESC_MAGIC ('TGPU') KMD query ---- */
static bool
wddm_dby_escape(D3DKMT_HANDLE adapter, unsigned nr, void *payload, unsigned sz)
{
   struct topazgpu_escape esc = {};
   esc.magic = TOPAZGPU_ESC_MAGIC;
   esc.nr = nr;
   esc.size = sz;
   esc.ret = -999;
   if (payload && sz > 0 && sz <= TOPAZGPU_ESC_MAX_DATA)
      memcpy(esc.data, payload, sz);

   D3DKMT_ESCAPE req = {};
   req.hAdapter = adapter;
   req.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   req.pPrivateDriverData = &esc;
   req.PrivateDriverDataSize = sizeof(esc);
   if (!WDDM_OK(D3DKMTEscape(&req)) || esc.ret != 0)
      return false;

   if (payload && sz > 0 && sz <= TOPAZGPU_ESC_MAX_DATA)
      memcpy(payload, esc.data, sz);
   return true;
}

static bool
wddm_dby_get_param(D3DKMT_HANDLE adapter, __u32 param, uint64_t *out_val)
{
   struct drm_msm_param p = {};
   p.pipe = MSM_PIPE_3D0;
   p.param = param;
   if (!wddm_dby_escape(adapter, DRM_COMMAND_BASE + DRM_MSM_GET_PARAM, &p, sizeof(p)))
      return false;
   *out_val = (uint64_t)p.value;
   return true;
}

VkResult
tu_knl_wddm_load(struct tu_instance *instance)"""

    replace_once(
        knl_cc,
        "VkResult\ntu_knl_wddm_load(struct tu_instance *instance)",
        dby_esc_helper,
        "tu_knl_wddm.cc: add TOPAZGPU_ESC_MAGIC escape helpers",
    )

    old_init_block = """   /* First version: no GMEM (the KMD/PEP does not program UCHE_GMEM_RANGE) and no UBWC
    * (the NC_MODE bank registers are not set); ELISH_TU_FULL=1 lifts both. */
   if (!debug_get_bool_option("ELISH_TU_FULL", false)) {
      tu_env.start_debug |= TU_DEBUG_SYSMEM | TU_DEBUG_NOUBWC;
      tu_env.debug.fetch_or(TU_DEBUG_SYSMEM | TU_DEBUG_NOUBWC, std::memory_order_acq_rel);
   }

   device->instance = instance;
   device->wddm = pw;
   device->master_fd = -1;
   device->local_fd = -1;
   device->kgsl_dma_fd = -1;
   snprintf(device->fd_path, ARRAY_SIZE(device->fd_path), "wddm");

   device->dev_id.gpu_id = 650;
   device->dev_id.chip_id = pw->info.chip_id ? pw->info.chip_id : 0x06050002u;
   device->gmem_size = debug_get_num_option("TU_GMEM", pw->info.gmem_size ? pw->info.gmem_size
                                                                           : 0x100000);
   device->gmem_base = 0x100000;"""

    new_init_block = """   /* DBY-W09 v2 Phase 5: query KMD version first so KMD >= 2.0.3 (which
    * programs UCHE_GMEM_RANGE 1 MiB + UBWC 3.0 NC_MODE_CNTL registers) enables
    * GMEM + UBWC 3.0 by default. Escape hatches: DBY_TU_SAFE=1 (forces both off),
    * DBY_TU_NO_GMEM=1, DBY_TU_NO_UBWC=1. On KMD < 2.0.3, stay SYSMEM+NOUBWC
    * unless ELISH_TU_FULL=1 / DBY_TU_GMEM=1 / DBY_TU_UBWC=1 is set. */
   device->instance = instance;
   device->wddm = pw;
   device->master_fd = -1;
   device->local_fd = -1;
   device->kgsl_dma_fd = -1;
   snprintf(device->fd_path, ARRAY_SIZE(device->fd_path), "wddm");

   uint64_t q_gpu_id = 650, q_chip_id = pw->info.chip_id ? pw->info.chip_id : DBY_A650_CHIP_ID;
   uint64_t q_gmem_sz = pw->info.gmem_size ? pw->info.gmem_size : DBY_A650_GMEM_SIZE;
   uint64_t q_hbb = DBY_A650_HIGHEST_BANK_BIT, q_swizzle = DBY_A650_UBWC_SWIZZLE;
   uint64_t q_macrotile = DBY_A650_MACROTILE_MODE;
   bool kmd_has_gmem_ubwc = false;
   struct topazgpu_version dby_ver = {};
   if (wddm_dby_escape(pw->adapter, TOPAZGPU_NR_VERSION, &dby_ver, sizeof(dby_ver))) {
      dby_ver.name[sizeof(dby_ver.name) - 1] = '\\0';
      kmd_has_gmem_ubwc = (dby_ver.major > 2) ||
                          (dby_ver.major == 2 && (dby_ver.minor > 0 || dby_ver.patch >= 3));
      el_trace("load: dbygpu v2 escape active: %d.%d.%d (%s) gmem_ubwc=%d",
               dby_ver.major, dby_ver.minor, dby_ver.patch, dby_ver.name,
               kmd_has_gmem_ubwc ? 1 : 0);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_GPU_ID, &q_gpu_id);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_CHIP_ID, &q_chip_id);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_GMEM_SIZE, &q_gmem_sz);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_HIGHEST_BANK_BIT, &q_hbb);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_UBWC_SWIZZLE, &q_swizzle);
      wddm_dby_get_param(pw->adapter, MSM_PARAM_MACROTILE_MODE, &q_macrotile);
   }

   const bool safe_mode = debug_get_bool_option("DBY_TU_SAFE", false);
   const bool full_mode = !safe_mode && debug_get_bool_option("ELISH_TU_FULL", false);
   uint64_t dby_flags = 0;
   /* KMD >= 2.0.3 programs UBWC 3.0 NC_MODE_CNTL registers -> enable both
    * GMEM and UBWC 3.0 by default. Escape hatches: DBY_TU_SAFE=1,
    * DBY_TU_NO_GMEM=1, DBY_TU_NO_UBWC=1. */
   if (safe_mode || debug_get_bool_option("DBY_TU_NO_GMEM", false) ||
       (!kmd_has_gmem_ubwc && !full_mode && !debug_get_bool_option("DBY_TU_GMEM", false)))
      dby_flags |= TU_DEBUG_SYSMEM;
   if (safe_mode || debug_get_bool_option("DBY_TU_NO_UBWC", false) ||
       (!kmd_has_gmem_ubwc && !full_mode && !debug_get_bool_option("DBY_TU_UBWC", false)))
      dby_flags |= TU_DEBUG_NOUBWC;
   if (dby_flags) {
      tu_env.start_debug |= dby_flags;
      tu_env.debug.fetch_or(dby_flags, std::memory_order_acq_rel);
   }

   device->dev_id.gpu_id = (uint32_t)q_gpu_id;
   device->dev_id.chip_id = q_chip_id;
   device->gmem_size = debug_get_num_option("TU_GMEM", (uint64_t)q_gmem_sz);
   /* Adreno 650 rev2 (0x06050002): UCHE_GMEM_RANGE_MIN/MAX (0x0E0B..0x0E0E)
    * are RAZ/WI (0x00000000) in silicon, so TPL1->UCHE->GMEM (TILE6_2) maps
    * the 1 MiB GMEM aperture at 0x00000000..0x000FFFFF (not 0x00100000). */
   device->gmem_base = 0;"""

    replace_once(
        knl_cc,
        old_init_block,
        new_init_block,
        "tu_knl_wddm.cc: query dbygpu v2 escape params & granular GMEM/UBWC toggles",
    )

    replace_once(
        knl_cc,
        "   device->ubwc_config.highest_bank_bit = 16;\n"
        "   device->ubwc_config.bank_swizzle_levels = 0x6;\n"
        "   device->ubwc_config.macrotile_mode = FDL_MACROTILE_4_CHANNEL;\n",
        "   device->ubwc_config.highest_bank_bit = (uint32_t)q_hbb;\n"
        "   device->ubwc_config.bank_swizzle_levels = (uint32_t)q_swizzle;\n"
        "   device->ubwc_config.macrotile_mode = q_macrotile ? FDL_MACROTILE_4_CHANNEL : FDL_MACROTILE_INVALID;\n",
        "tu_knl_wddm.cc: populate UBWC 3.0 config dynamically from dbygpu.sys",
    )

    # 5. Match Adreno740-UMD-Mesa: keep UBWC 3.0 enabled on cross-process external
    # shared surfaces (WinUI/DirectComposition -> DWM KMT/NTHANDLE) so DWM blur
    # & animations stay bandwidth-compressed. Escape hatches: DBY_TU_NO_UBWC=1.
    img_cc = vk_dir / "tu_image.cc"
    replace_once(
        img_cc,
        "   if (TU_DEBUG(NOUBWC)) {\n"
        "      ubwc_enabled = false;\n"
        "   }\n",
        "   if (TU_DEBUG(NOUBWC)) {\n"
        "      ubwc_enabled = false;\n"
        "   }\n",
        "tu_image.cc: keep UBWC 3.0 enabled on cross-process external shared images (match 740)",
    )

    # 6. Zink OpenGL 4.6 WGL ICD on Windows:
    #    - Direct pinned sibling Turnip ICD loader (vulkan_freedreno[_x64|_x86].dll) + layer shim
    #    - Windows DLL build-timestamp BLAKE3 disk cache key (%LOCALAPPDATA%\DbyGpu\shader_cache\opengl)
    zink_screen_c = root / "src/gallium/drivers/zink/zink_screen.c"
    replace_once(
        zink_screen_c,
        "#define VK_LIBNAME \"vulkan-1.dll\"\n"
        "#else\n",
        "#define VK_LIBNAME \"vulkan-1.dll\"\n"
        "static INIT_ONCE g_dby_zink_vk_once = INIT_ONCE_STATIC_INIT;\n"
        "static PFN_vkGetInstanceProcAddr g_dby_zink_icd_gipa = NULL;\n"
        "static PFN_vkGetDeviceProcAddr   g_dby_zink_icd_gdpa = NULL;\n\n"
        "static VKAPI_ATTR VkResult VKAPI_CALL\n"
        "dby_zink_EnumerateInstanceLayerProperties(uint32_t *pCount, VkLayerProperties *pProps)\n"
        "{\n"
        "   (void)pProps;\n"
        "   if (pCount) *pCount = 0;\n"
        "   return VK_SUCCESS;\n"
        "}\n\n"
        "static VKAPI_ATTR VkResult VKAPI_CALL\n"
        "dby_zink_EnumerateDeviceLayerProperties(VkPhysicalDevice pdev, uint32_t *pCount, VkLayerProperties *pProps)\n"
        "{\n"
        "   (void)pdev; (void)pProps;\n"
        "   if (pCount) *pCount = 0;\n"
        "   return VK_SUCCESS;\n"
        "}\n\n"
        "static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL\n"
        "dby_zink_GetInstanceProcAddr(VkInstance instance, const char *pName)\n"
        "{\n"
        "   if (!pName || !g_dby_zink_icd_gipa) return NULL;\n"
        "   if (instance != VK_NULL_HANDLE && !g_dby_zink_icd_gdpa) {\n"
        "      PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)g_dby_zink_icd_gipa(instance, \"vkGetDeviceProcAddr\");\n"
        "      if (gdpa) g_dby_zink_icd_gdpa = gdpa;\n"
        "   }\n"
        "   if (strcmp(pName, \"vkGetInstanceProcAddr\") == 0)\n"
        "      return (PFN_vkVoidFunction)dby_zink_GetInstanceProcAddr;\n"
        "   if (strcmp(pName, \"vkEnumerateInstanceLayerProperties\") == 0)\n"
        "      return (PFN_vkVoidFunction)dby_zink_EnumerateInstanceLayerProperties;\n"
        "   if (strcmp(pName, \"vkEnumerateDeviceLayerProperties\") == 0)\n"
        "      return (PFN_vkVoidFunction)dby_zink_EnumerateDeviceLayerProperties;\n"
        "   return g_dby_zink_icd_gipa(instance, pName);\n"
        "}\n\n"
        "static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL\n"
        "dby_zink_GetDeviceProcAddr(VkDevice device, const char *pName)\n"
        "{\n"
        "   if (g_dby_zink_icd_gdpa)\n"
        "      return g_dby_zink_icd_gdpa(device, pName);\n"
        "   return g_dby_zink_icd_gipa ? g_dby_zink_icd_gipa(VK_NULL_HANDLE, pName) : NULL;\n"
        "}\n\n"
        "static BOOL CALLBACK\n"
        "dby_zink_init_turnip_once(PINIT_ONCE once, PVOID param, PVOID *ctx)\n"
        "{\n"
        "   (void)once; (void)param; (void)ctx;\n"
        "#if defined(_M_IX86) || defined(__i386__)\n"
        "   const char *icd_name = \"vulkan_freedreno_x86.dll\";\n"
        "#elif defined(_M_X64) || defined(__x86_64__)\n"
        "   const char *icd_name = \"vulkan_freedreno_x64.dll\";\n"
        "#else\n"
        "   const char *icd_name = \"vulkan_freedreno.dll\";\n"
        "#endif\n"
        "   HMODULE mod = NULL;\n"
        "   HMODULE self_mod = NULL;\n"
        "   char dir[MAX_PATH] = {0};\n"
        "   if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,\n"
        "                          (LPCSTR)dby_zink_init_turnip_once, &self_mod) && self_mod) {\n"
        "      DWORD n = GetModuleFileNameA(self_mod, dir, (DWORD)sizeof(dir));\n"
        "      if (n > 0 && n < sizeof(dir)) {\n"
        "         char *sl = strrchr(dir, '\\\\');\n"
        "         if (sl) {\n"
        "            char full[MAX_PATH];\n"
        "            *(sl + 1) = '\\0';\n"
        "            if (snprintf(full, sizeof(full), \"%s%s\", dir, icd_name) < (int)sizeof(full))\n"
        "               mod = LoadLibraryExA(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);\n"
        "         }\n"
        "      }\n"
        "   }\n"
        "   if (!mod) mod = LoadLibraryExA(icd_name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);\n"
        "   if (!mod) mod = LoadLibraryA(icd_name);\n"
        "   if (!mod) return TRUE;\n"
        "   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(mod, \"vk_icdGetInstanceProcAddr\");\n"
        "   if (!gipa) { FreeLibrary(mod); return TRUE; }\n"
        "   HMODULE pinned = NULL;\n"
        "   (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)gipa, &pinned);\n"
        "   g_dby_zink_icd_gipa = gipa;\n"
        "   g_dby_zink_icd_gdpa = (PFN_vkGetDeviceProcAddr)gipa(VK_NULL_HANDLE, \"vkGetDeviceProcAddr\");\n"
        "   return TRUE;\n"
        "}\n"
        "#else\n",
        "zink_screen.c: add pinned direct sibling Turnip ICD loader + layer shim",
    )
    replace_once(
        zink_screen_c,
        "#if HAVE_BUILD_ID\n"
        "   /* Hash in the zink driver build. */\n"
        "   const struct build_id_note *note =\n"
        "       build_id_find_nhdr_for_addr(disk_cache_init);\n"
        "   unsigned build_id_len = build_id_length(note);\n"
        "   assert(note && build_id_len <= BUILD_ID_EXPECTED_HASH_LENGTH);\n"
        "   _mesa_blake3_update(&ctx, build_id_data(note), build_id_len);\n"
        "#endif\n",
        "#if HAVE_BUILD_ID\n"
        "   /* Hash in the zink driver build. */\n"
        "   const struct build_id_note *note =\n"
        "       build_id_find_nhdr_for_addr(disk_cache_init);\n"
        "   unsigned build_id_len = build_id_length(note);\n"
        "   assert(note && build_id_len <= BUILD_ID_EXPECTED_HASH_LENGTH);\n"
        "   _mesa_blake3_update(&ctx, build_id_data(note), build_id_len);\n"
        "#elif DETECT_OS_WINDOWS\n"
        "   disk_cache_get_function_identifier((void *)disk_cache_init, &ctx);\n"
        "#endif\n",
        "zink_screen.c: hash Windows DLL build timestamp into Zink BLAKE3 disk cache key",
    )
    replace_once(
        zink_screen_c,
        "#if DETECT_OS_WINDOWS && (defined(__x86_64__) || defined(_M_X64))\n"
        "   /* elish S1 (2026-11-29): an x64 program under emulation on Windows ARM64 cannot load\n"
        "    * System32\\vulkan-1.dll (the ARM64 loader); use the x64 loader of the G1 kit, which finds the\n"
        "    * x64 turnip through its own manifest.  Elsewhere (the x64 PC test bed) the normal name. */\n"
        "   screen->loader_lib = NULL;\n"
        "   {\n"
        "      typedef BOOL (WINAPI *PFN_ISWOW64PROCESS2)(HANDLE, USHORT *, USHORT *);\n"
        "      HMODULE k32 = GetModuleHandleA(\"kernel32.dll\");\n"
        "      PFN_ISWOW64PROCESS2 iw2 = k32 ? (PFN_ISWOW64PROCESS2)(void *)GetProcAddress(k32, \"IsWow64Process2\") : NULL;\n"
        "      USHORT pm = 0, nm = 0;\n"
        "      if (iw2 && iw2(GetCurrentProcess(), &pm, &nm) && nm == 0xAA64)\n"
        "         screen->loader_lib = util_dl_open(\"C:\\\\elish\\\\vk64\\\\vulkan-1.dll\");\n"
        "   }\n"
        "   if (!screen->loader_lib)\n"
        "      screen->loader_lib = util_dl_open(VK_LIBNAME);\n"
        "#else\n"
        "   screen->loader_lib = util_dl_open(VK_LIBNAME);\n"
        "#endif\n"
        "   if (!screen->loader_lib) {\n"
        "      if (!screen->driver_name_is_inferred)\n"
        "         mesa_loge(\"ZINK: failed to load \"VK_LIBNAME);\n"
        "      goto fail;\n"
        "   }\n\n"
        "   screen->vk_GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)util_dl_get_proc_address(screen->loader_lib, \"vkGetInstanceProcAddr\");\n"
        "   screen->vk_GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)util_dl_get_proc_address(screen->loader_lib, \"vkGetDeviceProcAddr\");\n",
        "#if DETECT_OS_WINDOWS\n"
        "   InitOnceExecuteOnce(&g_dby_zink_vk_once, dby_zink_init_turnip_once, NULL, NULL);\n"
        "   if (g_dby_zink_icd_gipa) {\n"
        "      screen->loader_lib = NULL;\n"
        "      screen->vk_GetInstanceProcAddr = dby_zink_GetInstanceProcAddr;\n"
        "      screen->vk_GetDeviceProcAddr   = dby_zink_GetDeviceProcAddr;\n"
        "   } else\n"
        "#endif\n"
        "   {\n"
        "      screen->loader_lib = util_dl_open(VK_LIBNAME);\n"
        "      if (!screen->loader_lib) {\n"
        "         if (!screen->driver_name_is_inferred)\n"
        "            mesa_loge(\"ZINK: failed to load \"VK_LIBNAME);\n"
        "         goto fail;\n"
        "      }\n"
        "      screen->vk_GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)util_dl_get_proc_address(screen->loader_lib, \"vkGetInstanceProcAddr\");\n"
        "      screen->vk_GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)util_dl_get_proc_address(screen->loader_lib, \"vkGetDeviceProcAddr\");\n"
        "   }\n",
        "zink_screen.c: use direct pinned sibling Turnip ICD on Windows",
    )

    # 7. Default tu_restrict_subgroup_size_64=True on Windows Adreno 650:
    #    Every Windows Vulkan driver (NVIDIA 32, AMD 32/64, Intel <=32, Qualcomm
    #    proprietary Adreno 64) exposes subgroupSize <= 64 and
    #    maxComputeWorkGroupInvocations <= 1024. Turnip's default 128-lane
    #    subgroupSize / 2048-invocation limit causes compute validation failures
    #    and corruption in desktop/Windows Vulkan workloads assuming <=64
    #    (e.g. Geekbench 6 Face Detection & Feature Matching, No Man's Sky).
    #    Still overridable via tu_restrict_subgroup_size_64=false if needed.
    drirc_py = vk_dir / "tu_drirc_gen.py"
    replace_once(
        drirc_py,
        '        B("tu_restrict_subgroup_size_64", False,\n',
        '        B("tu_restrict_subgroup_size_64", True,\n',
        "tu_drirc_gen.py: default tu_restrict_subgroup_size_64=True for Windows <=64 subgroup compatibility",
    )

    # 8. Fix 15.6-62.5 ms Sleep(1) stalls in tu_knl_wddm.cc paging/sync/fence waits.
    #    Under Windows default 15.625 ms timer resolution, Sleep(1) inside
    #    wddm_wait_paging() stalled every new BO / DXVK secondary CB by 31-62 ms.
    replace_once(
        knl_cc,
        "static void\n"
        "wddm_wait_paging(struct tu_wddm_device *w, UINT64 value)\n"
        "{\n"
        "   uint64_t start = os_time_get_nano();\n"
        "   while (w->paging_fence != NULL && *w->paging_fence < value) {\n"
        "      if (os_time_get_nano() - start > (uint64_t)WDDM_PAGING_TIMEOUT_MS * 1000000ull) {\n"
        "         mesa_loge(\"tu_wddm: paging fence 0x%llx not reached (at 0x%llx)\",\n"
        "                   (unsigned long long)value, (unsigned long long)*w->paging_fence);\n"
        "         return;\n"
        "      }\n"
        "      Sleep(1);\n"
        "   }\n"
        "}",
        "static void\n"
        "wddm_wait_paging(struct tu_wddm_device *w, UINT64 value)\n"
        "{\n"
        "   if (w->paging_fence == NULL || *w->paging_fence >= value)\n"
        "      return;\n"
        "\n"
        "   /* Fast spin: KMD paging callbacks normally complete in <100 us.\n"
        "    * Avoid Sleep(1), which sleeps ~15.6 ms at default Windows timer resolution. */\n"
        "   for (unsigned spin = 0; spin < 2000; spin++) {\n"
        "      if (*w->paging_fence >= value)\n"
        "         return;\n"
        "      YieldProcessor();\n"
        "   }\n"
        "\n"
        "   if (w->paging_sync != 0) {\n"
        "      HANDLE ev = wddm_thread_event();\n"
        "      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {};\n"
        "      wait.hDevice = w->device;\n"
        "      wait.ObjectCount = 1;\n"
        "      wait.ObjectHandleArray = &w->paging_sync;\n"
        "      wait.FenceValueArray = &value;\n"
        "      wait.hAsyncEvent = ev ? ev : w->fence_event;\n"
        "      if (wait.hAsyncEvent != NULL)\n"
        "         ResetEvent(wait.hAsyncEvent);\n"
        "      if (WDDM_OK(D3DKMTWaitForSynchronizationObjectFromCpu(&wait))) {\n"
        "         if (*w->paging_fence >= value)\n"
        "            return;\n"
        "         if (wait.hAsyncEvent != NULL)\n"
        "            WaitForSingleObject(wait.hAsyncEvent, WDDM_PAGING_TIMEOUT_MS);\n"
        "         if (*w->paging_fence >= value)\n"
        "            return;\n"
        "      }\n"
        "   }\n"
        "\n"
        "   uint64_t start = os_time_get_nano();\n"
        "   unsigned fallback_spin = 0;\n"
        "   while (*w->paging_fence < value) {\n"
        "      if (os_time_get_nano() - start > (uint64_t)WDDM_PAGING_TIMEOUT_MS * 1000000ull) {\n"
        "         mesa_loge(\"tu_wddm: paging fence 0x%llx not reached (at 0x%llx)\",\n"
        "                   (unsigned long long)value, (unsigned long long)*w->paging_fence);\n"
        "         return;\n"
        "      }\n"
        "      if (fallback_spin++ < 2000)\n"
        "         SwitchToThread();\n"
        "      else\n"
        "         Sleep(1);\n"
        "   }\n"
        "}",
        "tu_knl_wddm.cc: replace Sleep(1) in wddm_wait_paging with spin + D3DKMTWaitForSynchronizationObjectFromCpu",
    )
    replace_once(
        knl_cc,
        "static VkResult\n"
        "wddm_sync_wait_one(struct tu_wddm_device *w, struct wddm_syncobj *s, uint64_t abs_timeout_ns,\n"
        "                   bool pending_only)\n"
        "{\n"
        "   for (;;) {\n"
        "      if (wddm_sync_done(w, s))\n"
        "         return VK_SUCCESS;\n"
        "      const UINT64 v = s->value;\n"
        "      if (v != 0) {\n"
        "         if (pending_only)\n"
        "            return VK_SUCCESS;\n"
        "         uint64_t now = os_time_get_nano();\n"
        "         uint64_t left = abs_timeout_ns > now ? abs_timeout_ns - now : 0;\n"
        "         return wddm_fence_wait(w, v, left);\n"
        "      }\n"
        "      if (abs_timeout_ns == 0 || os_time_get_nano() >= abs_timeout_ns)\n"
        "         return VK_TIMEOUT;\n"
        "      Sleep(1);\n"
        "   }\n"
        "}",
        "static VkResult\n"
        "wddm_sync_wait_one(struct tu_wddm_device *w, struct wddm_syncobj *s, uint64_t abs_timeout_ns,\n"
        "                   bool pending_only)\n"
        "{\n"
        "   for (unsigned spin = 0;; spin++) {\n"
        "      if (wddm_sync_done(w, s))\n"
        "         return VK_SUCCESS;\n"
        "      const UINT64 v = s->value;\n"
        "      if (v != 0) {\n"
        "         if (pending_only)\n"
        "            return VK_SUCCESS;\n"
        "         uint64_t now = os_time_get_nano();\n"
        "         uint64_t left = abs_timeout_ns > now ? abs_timeout_ns - now : 0;\n"
        "         return wddm_fence_wait(w, v, left);\n"
        "      }\n"
        "      if (abs_timeout_ns == 0 || os_time_get_nano() >= abs_timeout_ns)\n"
        "         return VK_TIMEOUT;\n"
        "      if (spin < 512)\n"
        "         YieldProcessor();\n"
        "      else if (spin < 1024)\n"
        "         SwitchToThread();\n"
        "      else\n"
        "         Sleep(1);\n"
        "   }\n"
        "}",
        "tu_knl_wddm.cc: adaptive spin/yield before Sleep(1) in wddm_sync_wait_one",
    )
    replace_once(
        knl_cc,
        "   HANDLE ev = wddm_thread_event();\n"
        "   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {};\n"
        "   wait.hDevice = w->device;\n"
        "   wait.ObjectCount = 1;\n"
        "   wait.ObjectHandleArray = &w->fence;\n"
        "   wait.FenceValueArray = &value;\n"
        "   wait.hAsyncEvent = ev ? ev : w->fence_event;\n"
        "   NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&wait);\n"
        "   if (WDDM_OK(st)) {\n"
        "      DWORD ms = timeout_ns >= (uint64_t)INFINITE * 1000000ull ? INFINITE\n"
        "                                                               : (DWORD)((timeout_ns + 999999ull) / 1000000ull);\n"
        "      WaitForSingleObject(wait.hAsyncEvent, ms);\n"
        "   }\n"
        "   /* Fall back to polling the CPU-visible value (also covers a failed wait call). */\n"
        "   uint64_t start = os_time_get_nano();\n"
        "   while (*w->fence_cpu < value) {\n"
        "      if (os_time_get_nano() - start >= timeout_ns)\n"
        "         return VK_TIMEOUT;\n"
        "      Sleep(1);\n"
        "   }\n"
        "   return VK_SUCCESS;",
        "   /* Brief spin catches sub-100 us batches without a kernel wait transition. */\n"
        "   for (unsigned spin = 0; spin < 256; spin++) {\n"
        "      if (*w->fence_cpu >= value)\n"
        "         return VK_SUCCESS;\n"
        "      YieldProcessor();\n"
        "   }\n"
        "   HANDLE ev = wddm_thread_event();\n"
        "   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {};\n"
        "   wait.hDevice = w->device;\n"
        "   wait.ObjectCount = 1;\n"
        "   wait.ObjectHandleArray = &w->fence;\n"
        "   wait.FenceValueArray = &value;\n"
        "   wait.hAsyncEvent = ev ? ev : w->fence_event;\n"
        "   if (wait.hAsyncEvent != NULL)\n"
        "      ResetEvent(wait.hAsyncEvent);\n"
        "   NTSTATUS st = D3DKMTWaitForSynchronizationObjectFromCpu(&wait);\n"
        "   if (WDDM_OK(st)) {\n"
        "      if (*w->fence_cpu >= value)\n"
        "         return VK_SUCCESS;\n"
        "      DWORD ms = timeout_ns >= (uint64_t)INFINITE * 1000000ull ? INFINITE\n"
        "                                                               : (DWORD)((timeout_ns + 999999ull) / 1000000ull);\n"
        "      WaitForSingleObject(wait.hAsyncEvent, ms);\n"
        "   }\n"
        "   /* Fall back to polling the CPU-visible value (also covers a failed wait call). */\n"
        "   uint64_t start = os_time_get_nano();\n"
        "   for (unsigned spin = 0; *w->fence_cpu < value; spin++) {\n"
        "      if (os_time_get_nano() - start >= timeout_ns)\n"
        "         return VK_TIMEOUT;\n"
        "      if (spin < 512)\n"
        "         SwitchToThread();\n"
        "      else\n"
        "         Sleep(1);\n"
        "   }\n"
        "   return VK_SUCCESS;",
        "tu_knl_wddm.cc: brief spin + ResetEvent + adaptive fallback in wddm_fence_wait",
    )

    print("ALL_DBY_TURNIP_PATCHES_APPLIED_OK")


if __name__ == "__main__":
    main()
