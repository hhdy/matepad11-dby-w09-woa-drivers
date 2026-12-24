#!/usr/bin/env python3
from pathlib import Path

p = Path('/root/mesa-build/dby-v2/d3d12-umd/apply_vkd3d_wddm.py')
txt = p.read_text()

# 1. Fix include/vkd3d.h anchor
old_h = '''    replace_once(
        vkd3d_h,
        "HRESULT vkd3d_get_resource_subresource_layout(ID3D12Resource *resource, unsigned int subresource,\\n"
        "        UINT64 *offset, UINT64 *row_pitch, UINT64 *depth_pitch);\\n"
        "#endif",
        "HRESULT vkd3d_get_resource_subresource_layout(ID3D12Resource *resource, unsigned int subresource,\\n"
        "        UINT64 *offset, UINT64 *row_pitch, UINT64 *depth_pitch);\\n"
        "HRESULT vkd3d_flush_resource_cpu_writes(ID3D12Resource *resource);\\n"
        "#endif",
        "declare vkd3d_flush_resource_cpu_writes under VKD3D_BUILD_UMD",
    )'''

new_h = '''    replace_once(
        vkd3d_h,
        "#ifdef __cplusplus\\n}\\n#endif  /* __cplusplus */",
        "HRESULT vkd3d_get_resource_subresource_layout(ID3D12Resource *resource, unsigned int subresource,\\n"
        "        UINT64 *offset, UINT64 *row_pitch, UINT64 *depth_pitch);\\n"
        "HRESULT vkd3d_flush_resource_cpu_writes(ID3D12Resource *resource);\\n\\n"
        "#ifdef __cplusplus\\n}\\n#endif  /* __cplusplus */",
        "declare vkd3d_get_resource_subresource_layout and vkd3d_flush_resource_cpu_writes",
    )'''
if old_h in txt:
    txt = txt.replace(old_h, new_h, 1)

# 2. Fix libs/vkd3d-shader/dxil.c anchor for upstream vkd3d-proton
old_dxil = '''    replace_once(
        dxil_c,
        "#ifdef VKD3D_BUILD_UMD\\n"
        "        /* The DDI exposes registers, not the original DXIL semantic names.\\n"
        "         * d3d12_pipeline.c encodes register/component as the semantic index. */\\n"
        "        if (e->semantic_name && e->semantic_index == 4 * d3d_output->start_row + d3d_output->start_col)\\n"
        "#else",
        "#ifdef VKD3D_BUILD_UMD\\n"
        "        /* The DDI exposes registers for non-SV outputs (__WDDM_REG__) and semantic names for SV_* outputs. */\\n"
        "        if (e->semantic_name && (!strcmp(e->semantic_name, \\"__WDDM_REG__\\")\\n"
        "                ? e->semantic_index == 4 * d3d_output->start_row + d3d_output->start_col\\n"
        "                : (!ascii_strcasecmp(e->semantic_name, d3d_output->semantic)\\n"
        "                    && e->semantic_index == d3d_output->semantic_index)))\\n"
        "#else",
        "support both __WDDM_REG__ register index and named SV_* stream-output matching under VKD3D_BUILD_UMD",
    )'''

new_dxil = '''    replace_once(
        dxil_c,
        "        if (!ascii_strcasecmp(e->semantic_name, d3d_output->semantic) && e->semantic_index == d3d_output->semantic_index)",
        "        if (e->semantic_name && (!strcmp(e->semantic_name, \\"__WDDM_REG__\\")\\n"
        "                ? e->semantic_index == 4 * d3d_output->start_row + d3d_output->start_col\\n"
        "                : (!ascii_strcasecmp(e->semantic_name, d3d_output->semantic)\\n"
        "                    && e->semantic_index == d3d_output->semantic_index)))",
        "support both __WDDM_REG__ register index and named SV_* stream-output matching",
    )'''
if old_dxil in txt:
    txt = txt.replace(old_dxil, new_dxil, 1)

p.write_text(txt)
print("Updated apply_vkd3d_wddm.py for dxil.c")
