#!/usr/bin/env python3
from pathlib import Path

root = Path('/root/mesa-build/dby-v2/vkd3d-proton')

# 1. Declare vkd3d_acquire_resource_cpu_pointer and vkd3d_clear_root_arguments in include/vkd3d.h
vkd3d_h = root / 'include/vkd3d.h'
htxt = vkd3d_h.read_text()
if 'vkd3d_acquire_resource_cpu_pointer' not in htxt:
    anchor = 'HRESULT vkd3d_flush_resource_cpu_writes(ID3D12Resource *resource);'
    assert anchor in htxt
    htxt = htxt.replace(
        anchor,
        anchor + '\n'
        'HRESULT vkd3d_acquire_resource_cpu_pointer(ID3D12Resource *resource, void **ptr);\n'
        'void vkd3d_clear_root_arguments(ID3D12GraphicsCommandList *command_list);',
        1
    )
    vkd3d_h.write_text(htxt)

# 2. Update wddm_bridge_helpers.c
helpers = root / 'libs/vkd3d/wddm_bridge_helpers.c'
txt = helpers.read_text()

old_borrowed = '''HRESULT vkd3d_wddm_create_borrowed_image_resource(ID3D12Device *iface,
        const D3D12_RESOURCE_DESC *desc, VkImage vk_image, bool is_import,
        D3D12_RESOURCE_STATES initial_state, ID3D12Resource **out_res)
{
    struct vkd3d_image_resource_create_info info;
    struct d3d12_resource *obj;
    ID3D12Resource *res = NULL;
    HRESULT hr;

    if (out_res)
        *out_res = NULL;
    if (!iface || !desc || vk_image == VK_NULL_HANDLE || !out_res)
        return E_INVALIDARG;

    memset(&info, 0, sizeof(info));
    info.vk_image      = vk_image;
    info.desc          = *desc;
    info.present_state = initial_state;

    hr = vkd3d_create_image_resource(iface, &info, &res);
    if (FAILED(hr) || !res)
        return FAILED(hr) ? hr : E_FAIL;

    obj = impl_from_ID3D12Resource(res);
    if (obj)
    {
        obj->initial_state = initial_state;
        obj->initial_layout_transition = is_import ? 0u : 1u;
    }
    *out_res = res;
    return S_OK;
}'''

new_borrowed = '''HRESULT vkd3d_wddm_create_borrowed_image_resource(ID3D12Device *iface,
        const D3D12_RESOURCE_DESC *desc, VkImage vk_image, bool is_import,
        D3D12_RESOURCE_STATES initial_state, ID3D12Resource **out_res)
{
    struct d3d12_device *dev;
    struct d3d12_resource *obj = NULL;
    D3D12_RESOURCE_DESC1 desc1;
    HRESULT hr;

    if (out_res)
        *out_res = NULL;
    if (!iface || !desc || vk_image == VK_NULL_HANDLE || !out_res)
        return E_INVALIDARG;

    dev = impl_from_ID3D12Device((d3d12_device_iface *)iface);
    if (!dev)
        return E_INVALIDARG;

    memset(&desc1, 0, sizeof(desc1));
    desc1.Dimension        = desc->Dimension;
    desc1.Alignment        = desc->Alignment;
    desc1.Width            = desc->Width;
    desc1.Height           = desc->Height;
    desc1.DepthOrArraySize = desc->DepthOrArraySize;
    desc1.MipLevels        = desc->MipLevels;
    desc1.Format           = desc->Format;
    desc1.SampleDesc       = desc->SampleDesc;
    desc1.Layout           = desc->Layout;
    desc1.Flags            = desc->Flags;

    hr = d3d12_resource_create_borrowed(dev, &desc1, (UINT64)vk_image, &obj);
    if (FAILED(hr) || !obj)
        return FAILED(hr) ? hr : E_FAIL;

    obj->initial_state = initial_state;
    obj->initial_layout_transition = is_import ? 0u : 1u;
    *out_res = (ID3D12Resource *)&obj->ID3D12Resource_iface;
    return S_OK;
}

HRESULT vkd3d_acquire_resource_cpu_pointer(ID3D12Resource *iface, void **out_ptr)
{
    void *p;
    if (out_ptr)
        *out_ptr = NULL;
    if (!iface || !out_ptr)
        return E_INVALIDARG;
    p = vkd3d_wddm_resource_get_cpu_address(iface);
    if (!p)
        return E_FAIL;
    *out_ptr = p;
    return S_OK;
}

void vkd3d_clear_root_arguments(ID3D12GraphicsCommandList *iface)
{
    if (!iface)
        return;
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(iface, NULL);
    ID3D12GraphicsCommandList_SetComputeRootSignature(iface, NULL);
}'''

if old_borrowed in txt:
    txt = txt.replace(old_borrowed, new_borrowed, 1)
    helpers.write_text(txt)
    print("Patched wddm_bridge_helpers.c successfully")
else:
    print("Already patched or anchor not found")
