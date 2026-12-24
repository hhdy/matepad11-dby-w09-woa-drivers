#!/usr/bin/env python3
from pathlib import Path

helpers = Path('/root/mesa-build/dby-v2/vkd3d-proton/libs/vkd3d/wddm_bridge_helpers.c')
txt = helpers.read_text()

add = '''
HRESULT vkd3d_get_resource_subresource_layout(ID3D12Resource *iface, unsigned int subresource,
        UINT64 *offset, UINT64 *row_pitch, UINT64 *depth_pitch)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    struct d3d12_device *dev;
    const struct vkd3d_vk_device_procs *vk_procs;
    VkImageSubresource sub;
    VkSubresourceLayout layout;
    unsigned int mip_levels, array_layers, plane_count, plane, layer, mip;

    if (!res || !res->device)
        return E_INVALIDARG;
    if (offset) *offset = 0;
    if (row_pitch) *row_pitch = 0;
    if (depth_pitch) *depth_pitch = 0;

    if (!d3d12_resource_is_texture(res))
    {
        if (row_pitch) *row_pitch = res->desc.Width;
        if (depth_pitch) *depth_pitch = res->desc.Width;
        return S_OK;
    }

    dev = res->device;
    vk_procs = &dev->vk_procs;
    mip_levels = res->desc.MipLevels ? res->desc.MipLevels : 1u;
    array_layers = (res->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) ? 1u :
            (res->desc.DepthOrArraySize ? res->desc.DepthOrArraySize : 1u);
    plane_count = res->format ? res->format->plane_count : 1u;
    if (plane_count == 0) plane_count = 1u;

    mip = subresource % mip_levels;
    layer = (subresource / mip_levels) % array_layers;
    plane = subresource / (mip_levels * array_layers);

    memset(&sub, 0, sizeof(sub));
    if (plane_count > 1)
        sub.aspectMask = (plane == 0) ? VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_PLANE_1_BIT;
    else if (res->format && (res->format->vk_aspect_mask & VK_IMAGE_ASPECT_DEPTH_BIT))
        sub.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    else
        sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    sub.mipLevel = mip;
    sub.arrayLayer = layer;

    memset(&layout, 0, sizeof(layout));
    VK_CALL(vkGetImageSubresourceLayout(dev->vk_device, res->res.vk_image, &sub, &layout));
    if (offset) *offset = layout.offset;
    if (row_pitch) *row_pitch = layout.rowPitch;
    if (depth_pitch) *depth_pitch = layout.depthPitch ? layout.depthPitch : layout.arrayPitch;
    return S_OK;
}

HRESULT vkd3d_flush_resource_cpu_writes(ID3D12Resource *iface)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    struct d3d12_device *dev;
    const struct vkd3d_vk_device_procs *vk_procs;
    VkMappedMemoryRange range;

    if (!res || !res->device || !res->mem.vk_memory)
        return S_OK;
    if (res->mem.vk_memory_properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        return S_OK;

    dev = res->device;
    vk_procs = &dev->vk_procs;
    memset(&range, 0, sizeof(range));
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = res->mem.vk_memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    VK_CALL(vkFlushMappedMemoryRanges(dev->vk_device, 1, &range));
    return S_OK;
}
'''

if 'HRESULT vkd3d_get_resource_subresource_layout(' not in txt:
    txt = txt + add
    helpers.write_text(txt)
    print("Appended layout + flush helpers")
else:
    print("Already present")
