#!/usr/bin/env python3
"""Patch isolated a740_d11_video.cpp to gate codecs by QcomIris codec_mask (disable AV1 on SM8250)."""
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


# 1. Insert a740_video_probe_codec_mask and update a740_video_decode_enabled
txt = replace_once(
    txt,
    "static bool a740_video_decode_enabled(void) {\n"
    "    static int s_cached = -1;\n"
    "    if (s_cached < 0) {\n"
    "        char buf[16];\n"
    "        /* Default ON: SM8550 Iris v3 hardware decode (H.264 / HEVC Main & Main10 /\n"
    "         * VP9 Profile 0 & 2) runs with HFI_PROP_DECODE_ORDER_OUTPUT=1\n"
    "         * (WIN_IRIS_OPEN_FLAG_DECODE_ORDER) + timestamp-tagged DPB slice matching\n"
    "         * so B-frame streams decode in hardware with zero display-order jitter.\n"
    "         * Set ADRENO_D3D11_VIDEO_ENABLE_IRIS_DECODE=0 only for A/B diagnostics. */\n"
    '        DWORD n = GetEnvironmentVariableA("ADRENO_D3D11_VIDEO_ENABLE_IRIS_DECODE", buf, sizeof(buf));\n'
    "        s_cached = (n > 0 && buf[0] == '0') ? 0 : 1;\n"
    "    }\n"
    "    return s_cached != 0;\n"
    "}\n",
    "static uint32_t a740_video_probe_codec_mask(void) {\n"
    "    static LONG s_probed = 0;\n"
    "    static uint32_t s_mask = 0u;\n"
    "    if (!InterlockedCompareExchange(&s_probed, 1, 0)) {\n"
    "        uint32_t mask = 0u;\n"
    "        HANDLE h = a740_open_iris_device();\n"
    "        if (h != INVALID_HANDLE_VALUE) {\n"
    "            WIN_IRIS_INFO info;\n"
    "            DWORD retBytes = 0;\n"
    "            memset(&info, 0, sizeof(info));\n"
    "            if (DeviceIoControl(h, IOCTL_IRIS_GET_INFO, NULL, 0, &info, sizeof(info), &retBytes, NULL) &&\n"
    "                retBytes >= sizeof(info) && info.init_rc == 0) {\n"
    "                mask = info.codec_mask;\n"
    "            }\n"
    "            CloseHandle(h);\n"
    "        }\n"
    "        s_mask = mask;\n"
    "        InterlockedExchange(&s_probed, 2);\n"
    "    } else {\n"
    "        while (InterlockedCompareExchange(&s_probed, 2, 2) != 2)\n"
    "            SwitchToThread();\n"
    "    }\n"
    "    return s_mask;\n"
    "}\n"
    "\n"
    "static bool a740_video_decode_enabled(void) {\n"
    "    static int s_cached = -1;\n"
    "    if (s_cached < 0) {\n"
    "        char buf[16];\n"
    '        DWORD n = GetEnvironmentVariableA("ADRENO_D3D11_VIDEO_ENABLE_IRIS_DECODE", buf, sizeof(buf));\n'
    "        if (n > 0 && buf[0] == '0')\n"
    "            s_cached = 0;\n"
    "        else\n"
    "            s_cached = (a740_video_probe_codec_mask() != 0u) ? 1 : 0;\n"
    "    }\n"
    "    return s_cached != 0;\n"
    "}\n",
    "a740_video_probe_codec_mask + a740_video_decode_enabled",
)

# 2. Gate a740_video_av1_dxva_enabled by codec_mask unless explicitly forced =1
txt = replace_once(
    txt,
    "static bool a740_video_av1_dxva_enabled(void) {\n"
    "    static int s_cached = -1;\n"
    "    if (s_cached < 0) {\n"
    "        char buf[16];\n"
    "        /* Default ON: synthesizes full AV1 OBU_TEMPORAL_DELIMITER +\n"
    "         * OBU_SEQUENCE_HEADER + OBU_FRAME (uncompressed_header + tile_group_obu)\n"
    "         * from DXVA_PicParams_AV1 + DXVA_Tile_AV1[] with 8-slot DPB tracking for\n"
    "         * SM8550 Iris v3 hardware decode. Set ADRENO_D3D11_VIDEO_ENABLE_AV1_DXVA=0\n"
    "         * only for A/B diagnostics. */\n"
    '        DWORD n = GetEnvironmentVariableA("ADRENO_D3D11_VIDEO_ENABLE_AV1_DXVA", buf, sizeof(buf));\n'
    "        s_cached = (n > 0 && buf[0] == '0') ? 0 : 1;\n"
    "    }\n"
    "    return s_cached != 0;\n"
    "}\n",
    "static bool a740_video_av1_dxva_enabled(void) {\n"
    "    static int s_cached = -1;\n"
    "    if (s_cached < 0) {\n"
    "        char buf[16];\n"
    '        DWORD n = GetEnvironmentVariableA("ADRENO_D3D11_VIDEO_ENABLE_AV1_DXVA", buf, sizeof(buf));\n'
    "        if (n > 0 && buf[0] == '1')\n"
    "            s_cached = 1;\n"
    "        else if (n > 0 && buf[0] == '0')\n"
    "            s_cached = 0;\n"
    "        else\n"
    "            s_cached = ((a740_video_probe_codec_mask() & (1u << A740_IRIS_CODEC_AV1)) != 0u) ? 1 : 0;\n"
    "    }\n"
    "    return s_cached != 0;\n"
    "}\n",
    "a740_video_av1_dxva_enabled gated by codec_mask",
)

# 3. Video_CheckDecoderFormat: verify codec bit in codec_mask
txt = replace_once(
    txt,
    "    uint32_t codec = 0xFFFFFFFFu;\n"
    "    if (!a740_video_decode_enabled() ||\n"
    "        !a740_d11_video_profile_to_codec(pGuid, &codec, NULL) ||\n"
    "        (codec == A740_IRIS_CODEC_AV1 && !a740_video_av1_dxva_enabled())) {\n"
    "        *pSupported = FALSE;\n"
    "        return;\n"
    "    }\n",
    "    uint32_t codec = 0xFFFFFFFFu;\n"
    "    uint32_t mask = a740_video_probe_codec_mask();\n"
    "    if (!a740_video_decode_enabled() ||\n"
    "        !a740_d11_video_profile_to_codec(pGuid, &codec, NULL) ||\n"
    "        codec >= 32u ||\n"
    "        (codec == A740_IRIS_CODEC_AV1 ? !a740_video_av1_dxva_enabled() : ((mask & (1u << codec)) == 0u))) {\n"
    "        *pSupported = FALSE;\n"
    "        return;\n"
    "    }\n",
    "Video_CheckDecoderFormat: codec_mask check",
)

# 4. Video_GetDecoderConfigCount: verify codec bit in codec_mask
txt = replace_once(
    txt,
    "    if (!pDesc ||\n"
    "        !a740_video_decode_enabled() ||\n"
    "        !a740_d11_video_format_supported(&pDesc->Guid, (uint32_t)pDesc->OutputFormat) ||\n"
    "        pDesc->SampleWidth < 64u || pDesc->SampleHeight < 64u ||\n"
    "        pDesc->SampleWidth > 4096u || pDesc->SampleHeight > 2304u) {\n"
    "        *pCount = 0;\n"
    "        return;\n"
    "    }\n",
    "    uint32_t codec = 0xFFFFFFFFu;\n"
    "    uint32_t mask = a740_video_probe_codec_mask();\n"
    "    if (!pDesc ||\n"
    "        !a740_video_decode_enabled() ||\n"
    "        !a740_d11_video_profile_to_codec(&pDesc->Guid, &codec, NULL) ||\n"
    "        codec >= 32u ||\n"
    "        (codec == A740_IRIS_CODEC_AV1 ? !a740_video_av1_dxva_enabled() : ((mask & (1u << codec)) == 0u)) ||\n"
    "        !a740_d11_video_format_supported(&pDesc->Guid, (uint32_t)pDesc->OutputFormat) ||\n"
    "        pDesc->SampleWidth < 64u || pDesc->SampleHeight < 64u ||\n"
    "        pDesc->SampleWidth > 4096u || pDesc->SampleHeight > 2304u) {\n"
    "        *pCount = 0;\n"
    "        return;\n"
    "    }\n",
    "Video_GetDecoderConfigCount: codec_mask check",
)

if crlf:
    txt = txt.replace("\n", "\r\n")
p.write_bytes(txt.encode("utf-8"))
