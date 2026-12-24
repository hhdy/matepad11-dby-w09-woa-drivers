#!/usr/bin/env python3
import pathlib
import sys

tree = pathlib.Path(sys.argv[1]).resolve()


def replace_once(path: pathlib.Path, old: str, new: str, label: str):
    raw = path.read_bytes()
    crlf = b"\r\n" in raw
    txt = raw.decode("utf-8").replace("\r\n", "\n")
    if new in txt:
        print(f"[already] {label} ({path})")
        return
    cnt = txt.count(old)
    if cnt != 1:
        raise SystemExit(f"FAIL ({cnt} matches): {label} in {path}")
    out = txt.replace(old, new, 1)
    if crlf:
        out = out.replace("\n", "\r\n")
    path.write_bytes(out.encode("utf-8"))
    print(f"[OK] {label} ({path})")


# 1a. tu_device.cc: skip try_create_for_drm fallback on FD_WDDM && TU_HAS_MSM
tu_dev = tree / "src/freedreno/vulkan/tu_device.cc"
replace_once(
    tu_dev,
    "   instance->vk.physical_devices.try_create_for_drm =\n"
    "      tu_physical_device_try_create;\n"
    "   instance->vk.physical_devices.enumerate = tu_enumerate_devices;\n",
    "#if !(defined(FD_WDDM) && defined(TU_HAS_MSM))\n"
    "   instance->vk.physical_devices.try_create_for_drm =\n"
    "      tu_physical_device_try_create;\n"
    "#endif\n"
    "   instance->vk.physical_devices.enumerate = tu_enumerate_devices;\n",
    "tu_device.cc: skip try_create_for_drm fallback on FD_WDDM+TU_HAS_MSM",
)

# 1b. tu_knl.cc: route try_create open/close to fd_wddm_open_kmt/fd_wddm_close
tu_knl = tree / "src/freedreno/vulkan/tu_knl.cc"
replace_once(
    tu_knl,
    "   fd = open(path, O_RDWR | O_CLOEXEC);\n"
    "   if (fd < 0) {\n"
    "      return vk_startup_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,\n"
    '                               "failed to open device %s", path);\n'
    "   }\n",
    "#if defined(FD_WDDM) && defined(TU_HAS_MSM)\n"
    "   fd = fd_wddm_open_kmt();\n"
    "#else\n"
    "   fd = open(path, O_RDWR | O_CLOEXEC);\n"
    "#endif\n"
    "   if (fd < 0) {\n"
    "      return vk_startup_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,\n"
    '                               "failed to open device %s", path);\n'
    "   }\n",
    "tu_knl.cc: route try_create open() to fd_wddm_open_kmt() on FD_WDDM",
)
replace_once(
    tu_knl,
    "   if (!version) {\n"
    "      close(fd);\n"
    "      return vk_startup_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,\n",
    "   if (!version) {\n"
    "#if defined(FD_WDDM) && defined(TU_HAS_MSM)\n"
    "      fd_wddm_close(fd);\n"
    "#else\n"
    "      close(fd);\n"
    "#endif\n"
    "      return vk_startup_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,\n",
    "tu_knl.cc: route !version close(fd) to fd_wddm_close() on FD_WDDM",
)
replace_once(
    tu_knl,
    "      if (master_fd != -1)\n"
    "         close(master_fd);\n"
    "      close(fd);\n"
    "      vk_free(&instance->vk.alloc, device);\n",
    "      if (master_fd != -1)\n"
    "         close(master_fd);\n"
    "#if defined(FD_WDDM) && defined(TU_HAS_MSM)\n"
    "      fd_wddm_close(fd);\n"
    "#else\n"
    "      close(fd);\n"
    "#endif\n"
    "      vk_free(&instance->vk.alloc, device);\n",
    "tu_knl.cc: route error-path close(fd) to fd_wddm_close() on FD_WDDM",
)

# 1c. fd_wddm.c: 8-byte align fd_wddm_probe_adapter escape packet
fd_wddm = tree / "src/freedreno/drm/wddm/fd_wddm.c"
replace_once(
    fd_wddm,
    "   struct topazgpu_escape e;\n"
    "   memset(&e, 0, sizeof(e));\n"
    "   e.magic = TOPAZGPU_ESC_MAGIC;\n"
    "   e.nr = TOPAZGPU_NR_VERSION;\n"
    "   e.size = sizeof(struct topazgpu_version);\n"
    "\n"
    "   D3DKMT_ESCAPE esc;\n"
    "   memset(&esc, 0, sizeof(esc));\n"
    "   esc.hAdapter = hAdapter;\n"
    "   esc.hDevice = hDevice;\n"
    "   esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;\n"
    "   esc.pPrivateDriverData = &e;\n"
    "   esc.PrivateDriverDataSize = sizeof(e);\n"
    "\n"
    "   bool ok = false;\n"
    "   if (NT_SUCCESS(pfnEscape(&esc)) && e.ret == 0) {\n"
    "      const struct topazgpu_version *v = (const struct topazgpu_version *)e.data;\n",
    "   union {\n"
    "      struct topazgpu_escape e;\n"
    "      uint64_t align8;\n"
    "   } pkt;\n"
    "   memset(&pkt, 0, sizeof(pkt));\n"
    "   pkt.e.magic = TOPAZGPU_ESC_MAGIC;\n"
    "   pkt.e.nr = TOPAZGPU_NR_VERSION;\n"
    "   pkt.e.size = sizeof(struct topazgpu_version);\n"
    "\n"
    "   D3DKMT_ESCAPE esc;\n"
    "   memset(&esc, 0, sizeof(esc));\n"
    "   esc.hAdapter = hAdapter;\n"
    "   esc.hDevice = hDevice;\n"
    "   esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;\n"
    "   esc.pPrivateDriverData = &pkt.e;\n"
    "   esc.PrivateDriverDataSize = sizeof(pkt.e);\n"
    "\n"
    "   bool ok = false;\n"
    "   if (NT_SUCCESS(pfnEscape(&esc)) && pkt.e.ret == 0) {\n"
    "      const struct topazgpu_version *v = (const struct topazgpu_version *)pkt.e.data;\n",
    "fd_wddm.c: 8-byte align fd_wddm_probe_adapter escape packet",
)

# 1d. tu_knl_drm_msm.cc: query MSM_PARAM_PRIORITIES before msm_common_has_preemption
tu_msm = tree / "src/freedreno/vulkan/tu_knl_drm_msm.cc"
replace_once(
    tu_msm,
    "   device->has_preemption = msm_common_has_preemption(device->local_fd, device->submitqueue_priority_count / 2);\n"
    "\n"
    "   device->is_perf_cntr_selectable = true;\n"
    "\n"
    "   /* Even if kernel is new enough, the GPU itself may not support it. */\n"
    "   device->has_cached_coherent_memory =\n"
    "      (device->msm_minor_version >= 8) && msm_common_is_memory_type_supported(fd, os_page_size, MSM_BO_CACHED_COHERENT);\n"
    "\n"
    "   tu_drm_set_debuginfo(fd);\n"
    "\n"
    "   device->submitqueue_priority_count = tu_drm_get_param_or(fd, MSM_PARAM_PRIORITIES, &val, 1);\n"
    "   assert(device->submitqueue_priority_count >= 1);\n",
    "   device->submitqueue_priority_count = tu_drm_get_param_or(fd, MSM_PARAM_PRIORITIES, &val, 1);\n"
    "   assert(device->submitqueue_priority_count >= 1);\n"
    "\n"
    "   device->has_preemption =\n"
    "      (device->submitqueue_priority_count > 1) &&\n"
    "      msm_common_has_preemption(device->local_fd, device->submitqueue_priority_count / 2);\n"
    "\n"
    "   device->is_perf_cntr_selectable = true;\n"
    "\n"
    "   /* Even if kernel is new enough, the GPU itself may not support it. */\n"
    "   device->has_cached_coherent_memory =\n"
    "      (device->msm_minor_version >= 8) && msm_common_is_memory_type_supported(fd, os_page_size, MSM_BO_CACHED_COHERENT);\n"
    "\n"
    "   tu_drm_set_debuginfo(fd);\n",
    "tu_knl_drm_msm.cc: query MSM_PARAM_PRIORITIES before msm_common_has_preemption",
)
