#!/usr/bin/env python3
from pathlib import Path

p = Path('/root/mesa-build/dby-v2/d3d12-umd/apply_vkd3d_wddm.py')
txt = p.read_text()

old_m = '''    replace_once(
        root_meson,
        "elif vkd3d_platform == 'windows'\\n"
        "  lib_dxgi         = vkd3d_compiler.find_library('dxgi')\\n"
        "  lib_gdi32        = vkd3d_compiler.find_library('gdi32')\\n"
        "  lib_version      = vkd3d_compiler.find_library('version')\\n"
        "  lib_pathcch      = vkd3d_compiler.find_library('pathcch')\\n"
        "  lib_psapi        = vkd3d_compiler.find_library('psapi')\\n"
        "  lib_ntdll        = vkd3d_compiler.find_library('ntdll')\\n"
        "  vkd3d_extra_libs = [ threads_dep, lib_version, lib_pathcch, lib_psapi, lib_ntdll ]\\n",
        "elif vkd3d_platform == 'windows'\\n"
        "  lib_gdi32        = vkd3d_compiler.find_library('gdi32')\\n"
        "  lib_version      = vkd3d_compiler.find_library('version')\\n"
        "  lib_pathcch      = vkd3d_compiler.find_library('pathcch')\\n"
        "  lib_psapi        = vkd3d_compiler.find_library('psapi')\\n"
        "  lib_ntdll        = vkd3d_compiler.find_library('ntdll')\\n"
        "  vkd3d_extra_libs = [ threads_dep, lib_version, lib_pathcch, lib_psapi, lib_ntdll ]\\n",
        "drop unused dxgi library dependency for WDDM UMD static lib",
    )'''

new_m = '''    replace_once(
        root_meson,
        "elif vkd3d_platform == 'windows'\\n"
        "  lib_dxgi         = vkd3d_compiler.find_library('dxgi')\\n"
        "  lib_gdi32        = vkd3d_compiler.find_library('gdi32')\\n"
        "  lib_version      = vkd3d_compiler.find_library('version')\\n"
        "  lib_pathcch      = vkd3d_compiler.find_library('pathcch')\\n"
        "  vkd3d_extra_libs = [ threads_dep, lib_version, lib_pathcch ]\\n",
        "elif vkd3d_platform == 'windows'\\n"
        "  lib_gdi32        = vkd3d_compiler.find_library('gdi32')\\n"
        "  lib_version      = vkd3d_compiler.find_library('version')\\n"
        "  lib_pathcch      = vkd3d_compiler.find_library('pathcch')\\n"
        "  vkd3d_extra_libs = [ threads_dep, lib_version, lib_pathcch ]\\n",
        "drop unused dxgi library dependency for WDDM UMD static lib",
    )'''

assert old_m in txt, "old_m not found"
txt = txt.replace(old_m, new_m, 1)
p.write_text(txt)
print("Patched meson.build anchor in apply_vkd3d_wddm.py")
