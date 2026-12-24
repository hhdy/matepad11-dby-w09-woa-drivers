#!/usr/bin/env python3
from pathlib import Path

helpers = Path('/root/mesa-build/dby-v2/vkd3d-proton/libs/vkd3d/wddm_bridge_helpers.c')
txt = helpers.read_text()

idx = txt.index('HRESULT vkd3d_flush_resource_cpu_writes(')
txt = txt[:idx] + '''HRESULT vkd3d_flush_resource_cpu_writes(ID3D12Resource *iface)
{
    (void)iface;
    __sync_synchronize();
    return S_OK;
}
'''
helpers.write_text(txt)
print("Fixed vkd3d_flush_resource_cpu_writes")
