/*
 * wddm_bridge_helpers.c - Minimal internal accessors for WDDM OpenAdapter12 DDI bridge.
 */
#define VKD3D_DBG_CHANNEL VKD3D_DBG_CHANNEL_API
#include "vkd3d_private.h"

void *vkd3d_wddm_heap_get_cpu_address(ID3D12Heap *iface)
{
    struct d3d12_heap *heap = impl_from_ID3D12Heap(iface);
    if (!heap || !heap->allocation.cpu_address)
        return NULL;
    /* Account for Turnip's 64 KiB BDA realignment_offset (memory.c:padded_bda) so CPU writes
     * land at the exact same offset that placed resources slice for GPU VAs and buffer binds. */
    return void_ptr_offset(heap->allocation.cpu_address, heap->allocation.realignment_offset);
}

void *vkd3d_wddm_resource_get_cpu_address(ID3D12Resource *iface)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    if (!res || !d3d12_resource_is_cpu_accessible(res) || !res->mem.cpu_address)
        return NULL;
    return void_ptr_offset(res->mem.cpu_address, res->mem.realignment_offset);
}

HRESULT vkd3d_wddm_create_borrowed_image_resource(ID3D12Device *iface,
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
}

bool vkd3d_wddm_resource_get_vk_image(ID3D12Resource *iface, VkImage *out_image,
        VkImageLayout *out_layout, VkFormat *out_format)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    if (!res || !d3d12_resource_is_texture(res) || res->res.vk_image == VK_NULL_HANDLE)
        return false;
    if (out_image)
        *out_image = res->res.vk_image;
    if (out_layout)
        *out_layout = res->initial_layout_transition
                ? VK_IMAGE_LAYOUT_UNDEFINED
                : d3d12_resource_pick_layout(res, res->common_layout);
    if (out_format)
        *out_format = res->format ? res->format->vk_format : VK_FORMAT_UNDEFINED;
    return true;
}

VkImageLayout vkd3d_wddm_resource_get_common_layout(ID3D12Resource *iface)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    if (!res)
        return VK_IMAGE_LAYOUT_GENERAL;
    return d3d12_resource_pick_layout(res, res->common_layout);
}

void vkd3d_wddm_device_get_vk_handles(ID3D12Device *iface, VkInstance *out_inst,
        VkPhysicalDevice *out_phys, VkDevice *out_dev,
        PFN_vkGetInstanceProcAddr *out_gipa, PFN_vkGetDeviceProcAddr *out_gdpa)
{
    struct d3d12_device *dev = impl_from_ID3D12Device((d3d12_device_iface *)iface);
    if (!dev)
        return;
    if (out_inst)
        *out_inst = dev->vkd3d_instance ? dev->vkd3d_instance->vk_instance : VK_NULL_HANDLE;
    if (out_phys)
        *out_phys = dev->vk_physical_device;
    if (out_dev)
        *out_dev = dev->vk_device;
    if (out_gipa)
        *out_gipa = dev->vkd3d_instance ? dev->vkd3d_instance->vk_global_procs.vkGetInstanceProcAddr : NULL;
    if (out_gdpa)
        *out_gdpa = dev->vkd3d_instance ? dev->vkd3d_instance->vk_procs.vkGetDeviceProcAddr : NULL;
}

void vkd3d_wddm_resource_mark_initialized(ID3D12Resource *iface)
{
    struct d3d12_resource *res = impl_from_ID3D12Resource(iface);
    if (res)
        res->initial_layout_transition = 0;
}

/* Production debug-control hooks normally provided by standalone d3d12core/main.c */
bool vkd3d_debug_control_is_test_suite(void)
{
    return false;
}

bool vkd3d_debug_control_explode_on_vvl_error(void)
{
    return false;
}

bool vkd3d_debug_control_has_out_of_spec_test_behavior(VKD3D_DEBUG_CONTROL_OUT_OF_SPEC_BEHAVIOR behavior)
{
    (void)behavior;
    return false;
}

VKD3D_DEBUG_CONTROL_BEHAVIOR_FLAGS vkd3d_debug_control_get_behavior_flags(void)
{
    return (VKD3D_DEBUG_CONTROL_BEHAVIOR_FLAGS)0;
}

bool vkd3d_debug_control_mute_message_id(const char *vuid)
{
    (void)vuid;
    return false;
}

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
    uint32_t mem_type;

    if (!res || !res->device || !res->mem.cpu_address)
        return E_INVALIDARG;

    dev = res->device;
    mem_type = res->mem.device_allocation.vk_memory_type;
    if (mem_type >= dev->memory_properties.memoryTypeCount)
        return E_INVALIDARG;

    __sync_synchronize();

    if (!(dev->memory_properties.memoryTypes[mem_type].propertyFlags &
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
    {
        PFN_vkGetDeviceProcAddr gdpa;
        PFN_vkFlushMappedMemoryRanges pfn_flush;
        VkMappedMemoryRange range;
        VkDeviceSize atom, base_off, aligned_off, res_size, end_off, alloc_size, aligned_size;
        VkResult vr;

        if (res->mem.device_allocation.vk_memory == VK_NULL_HANDLE)
            return E_FAIL;

        gdpa = dev->vkd3d_instance ? dev->vkd3d_instance->vk_procs.vkGetDeviceProcAddr : NULL;
        pfn_flush = gdpa ? (PFN_vkFlushMappedMemoryRanges)gdpa(dev->vk_device, "vkFlushMappedMemoryRanges") : NULL;
        if (!pfn_flush)
            return E_FAIL;

        atom = dev->device_info.properties2.properties.limits.nonCoherentAtomSize;
        if (atom == 0)
            atom = 64;

        base_off = res->mem.offset + (VkDeviceSize)res->mem.realignment_offset;
        alloc_size = res->mem.device_allocation.size;
        if (alloc_size != 0 && base_off >= alloc_size)
            return E_INVALIDARG;

        aligned_off = (base_off / atom) * atom;
        res_size = res->mem.resource.size;
        if (res_size == 0)
        {
            aligned_size = VK_WHOLE_SIZE;
        }
        else
        {
            end_off = base_off + res_size;
            if (alloc_size != 0 && end_off >= alloc_size)
            {
                aligned_size = VK_WHOLE_SIZE;
            }
            else
            {
                VkDeviceSize aligned_end = ((end_off + atom - 1) / atom) * atom;
                if (alloc_size != 0 && aligned_end > alloc_size)
                    aligned_size = VK_WHOLE_SIZE;
                else
                    aligned_size = aligned_end - aligned_off;
            }
        }

        memset(&range, 0, sizeof(range));
        range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = res->mem.device_allocation.vk_memory;
        range.offset = aligned_off;
        range.size   = aligned_size;

        vr = pfn_flush(dev->vk_device, 1, &range);
        if (vr != VK_SUCCESS)
            return hresult_from_vk_result(vr);
    }

    return S_OK;
}
