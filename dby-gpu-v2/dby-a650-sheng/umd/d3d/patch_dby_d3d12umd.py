#!/usr/bin/env python3
"""Patch isolated dby_d3d12umd.cpp for DBY-W09 / Adreno 650 (no ref/ edits)."""
import pathlib
import sys

p = pathlib.Path(sys.argv[1]).resolve()
raw = p.read_bytes()
crlf = b"\r\n" in raw
txt = raw.decode("utf-8").replace("\r\n", "\n")


def replace_once(src: str, old: str, new: str, label: str) -> str:
    if new in src:
        print(f"[already] {label}")
        return src
    cnt = src.count(old)
    if cnt != 1:
        raise SystemExit(f"FAIL ({cnt} matches): {label} in {p}")
    print(f"[OK] {label}")
    return src.replace(old, new, 1)


# 1. Replace OpenAdapter12 hardcoded A740 defaults & log with A650
txt = replace_once(
    txt,
    "    a->chipId    = 0x43050A01U;\n"
    "    a->gmemBytes = 3U * 1024U * 1024U;\n"
    "    a->maxFreqHz = 680000000ULL;\n"
    "    a->vaStart   = 0x0000000010000000ULL;\n"
    "    a->vaSize    = 0x0000007F00000000ULL;\n",
    "    a->chipId    = 0x06050002U;\n"
    "    a->gmemBytes = 1U * 1024U * 1024U;\n"
    "    a->maxFreqHz = 587000000ULL;\n"
    "    a->vaStart   = 0x0000000002000000ULL;\n"
    "    a->vaSize    = 0x0000007EFE000000ULL;\n",
    "OpenAdapter12: A650 default hardware constants",
)

txt = replace_once(
    txt,
    '    D12Log("D12 OpenAdapter12(vkd3d-proton): exe=%s Adreno 740 (0x%08x) DDI 0098/0041 diag1 flOv=0x%lx ready\\n",\n',
    '    D12Log("D12 OpenAdapter12(vkd3d-proton): exe=%s Adreno 650 (0x%08x) DDI 0098/0041 diag1 flOv=0x%lx ready\\n",\n',
    "OpenAdapter12: A650 identity log",
)

# 2. Add A740QueryKmdAdapterParams right after A740EscapeDev
txt = replace_once(
    txt,
    "    if (data && size > 0) memcpy(data, esc.data, size);\n"
    "    return 0;\n"
    "}\n",
    "    if (data && size > 0) memcpy(data, esc.data, size);\n"
    "    return 0;\n"
    "}\n"
    "\n"
    "static void A740QueryKmdAdapterParams(A740D12Device *dev) {\n"
    "    if (!dev || !dev->adapter) return;\n"
    "    struct drm_msm_param p;\n"
    "    auto queryOne = [&](uint32_t param, uint64_t *out) -> bool {\n"
    "        memset(&p, 0, sizeof(p));\n"
    "        p.pipe = MSM_PIPE_3D0;\n"
    "        p.param = param;\n"
    "        if (A740EscapeDev(dev, DRM_COMMAND_BASE + DRM_MSM_GET_PARAM, &p, sizeof(p)) == 0) {\n"
    "            *out = p.value;\n"
    "            return true;\n"
    "        }\n"
    "        return false;\n"
    "    };\n"
    "    uint64_t v = 0;\n"
    "    if (queryOne(MSM_PARAM_CHIP_ID, &v) && v != 0)   dev->adapter->chipId    = (uint32_t)v;\n"
    "    if (queryOne(MSM_PARAM_GMEM_SIZE, &v) && v != 0) dev->adapter->gmemBytes = (uint32_t)v;\n"
    "    if (queryOne(MSM_PARAM_MAX_FREQ, &v) && v != 0)  dev->adapter->maxFreqHz = v;\n"
    "    if (queryOne(MSM_PARAM_VA_START, &v) && v != 0)  dev->adapter->vaStart   = v;\n"
    "    if (queryOne(MSM_PARAM_VA_SIZE, &v) && v != 0)   dev->adapter->vaSize    = v;\n"
    "}\n",
    "Add A740QueryKmdAdapterParams",
)

# 3. Call A740QueryKmdAdapterParams(dev) after saving dev->ktCallbacks in D12CreateDevice
txt = replace_once(
    txt,
    "    if (pArgs->pKTCallbacks) {\n"
    "        dev->ktCallbacks    = *pArgs->pKTCallbacks;\n"
    "        dev->hasKtCallbacks = true;\n"
    "    }\n",
    "    if (pArgs->pKTCallbacks) {\n"
    "        dev->ktCallbacks    = *pArgs->pKTCallbacks;\n"
    "        dev->hasKtCallbacks = true;\n"
    "        A740QueryKmdAdapterParams(dev);\n"
    "    }\n",
    "D12CreateDevice: call A740QueryKmdAdapterParams",
)

# Also check if any other "Adreno 740" string remains in logs/descriptions
if "Adreno 740" in txt:
    txt = txt.replace("Adreno 740", "Adreno 650")
    print("[OK] Replaced remaining 'Adreno 740' strings with 'Adreno 650'")

if crlf:
    txt = txt.replace("\n", "\r\n")
p.write_bytes(txt.encode("utf-8"))
