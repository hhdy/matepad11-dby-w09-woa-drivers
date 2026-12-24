#!/usr/bin/env python3
"""Full-stack static PE / ICD / INF / negative-assertion gate for DBY-W09 A650."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
V2_ROOT = ROOT.parent
OUT = ROOT / 'out'
TOOL = '/opt/llvm-mingw/bin/llvm-readobj'
MACHINES = {'arm64': 'ARM64', 'x64': 'AMD64', 'x86': 'I386'}
FORBIDDEN_IMPORTS = {'dxgi.dll', 'd3d12.dll', 'd3d12core.dll', 'vulkan-1.dll'}
OGL_EXPORTS = {
    'DrvCopyContext', 'DrvCreateContext', 'DrvCreateLayerContext',
    'DrvDeleteContext', 'DrvDescribeLayerPlane', 'DrvDescribePixelFormat',
    'DrvGetLayerPaletteEntries', 'DrvGetProcAddress', 'DrvPresentBuffers',
    'DrvRealizeLayerPalette', 'DrvReleaseContext', 'DrvSetCallbackProcs',
    'DrvSetContext', 'DrvSetLayerPaletteEntries', 'DrvSetPixelFormat',
    'DrvShareLists', 'DrvSwapBuffers', 'DrvSwapLayerBuffers',
    'DrvValidateVersion',
}
EXPORTS = {
    'vulkan': {'vk_icdGetInstanceProcAddr', 'vk_icdGetPhysicalDeviceProcAddr',
               'vk_icdNegotiateLoaderICDInterfaceVersion'},
    'd3d11': {'OpenAdapter10_2', 'A740D11SetWsiShell'},
    'd3d12': {'OpenAdapter12'},
    'ogl_dispatch': OGL_EXPORTS,
    'ogl_freedreno': OGL_EXPORTS,
    'ogl_zink': OGL_EXPORTS,
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def inspect(path: Path, arch: str, role: str, sibling=None):
    require(path.is_file(), f'missing artifact: {path}')
    raw = path.read_bytes()
    extra_flags = ['--coff-load-config'] if role == 'ogl_dispatch' and arch == 'arm64' else []
    info = subprocess.check_output(
        [TOOL, '--file-headers', '--coff-imports', '--coff-exports', *extra_flags, str(path)],
        text=True,
    )
    machine = re.search(r'Machine: IMAGE_FILE_MACHINE_(\w+) ', info).group(1)
    expected_machine = 'ARM64X' if (role == 'ogl_dispatch' and arch == 'arm64') else MACHINES[arch]
    require(machine == expected_machine, f'{path}: machine {machine} != {expected_machine}')
    names = re.findall(r'^(Import|DelayImport|Export) \{\s+(?:Ordinal: \d+\s+)?Name: (\S+)', info, re.M)
    imports = {n.lower() for k, n in names if k != 'Export'}
    exports = {n for k, n in names if k == 'Export'}

    if role not in ('kmd', 'venus'):
        require(imports and not (imports & FORBIDDEN_IMPORTS), f'{path}: forbidden imports {imports & FORBIDDEN_IMPORTS}')
        require(b'adreno740_d3d11umd.dll' not in raw and b'adreno740_d3d11umd_x86.dll' not in raw,
                f'{path}: stale adreno740_d3d11umd reference')
        require(b'elish_ext_register' not in raw, f'{path}: forbidden elish_ext_register reference')

    missing = EXPORTS.get(role, set()) - exports
    require(not missing, f'{path}: missing exports {sorted(missing)}')

    if role == 'd3d12':
        require(exports == {'OpenAdapter12'}, f'{path}: unexpected exports {sorted(exports)}')
        require(b'Adreno 650' in raw, f'{path}: missing Adreno 650 identity')
        require(b'Adreno 740' not in raw, f'{path}: stale Adreno 740 identity')
        require(b'43050a01' not in raw.lower(), f'{path}: stale 0x43050A01 identity string')

    if role == 'ogl_dispatch':
        require(exports == OGL_EXPORTS, f'{path}: unexpected dispatcher exports')
        require(imports == {'kernel32.dll', 'advapi32.dll'}, f'{path}: dispatcher imports {sorted(imports)}')
        if arch == 'arm64':
            require('CHPEMetadataPointer:' in info and 'CHPEMetadataPointer: 0x0\n' not in info,
                    f'{path}: missing ARM64X CHPE metadata')

    if role == 'ogl_freedreno':
        require(b'wddm://adreno740' in raw, f'{path}: missing wddm://adreno740')
        require(b'A740D11SetWsiShell' in raw, f'{path}: missing A740D11SetWsiShell')
        if sibling:
            require(sibling.encode('utf-16le') in raw or sibling.encode('ascii') in raw,
                    f'{path}: missing {sibling} binding')

    if role == 'ogl_zink':
        if sibling:
            require(sibling.encode('ascii') + b'\0' in raw, f'{path}: missing {sibling} binding')

    if role == 'kmd':
        require(b'Adreno 740' not in raw and 'Adreno 740'.encode('utf-16le') not in raw,
                f'{path}: stale Adreno 740 string in KMD')

    if role == 'venus':
        require('Adreno740GemDmaBuf'.encode('utf-16le') in raw, f'{path}: missing Adreno740GemDmaBuf callback')

    if sibling and role in ('vulkan', 'd3d11', 'd3d12'):
        require(sibling.encode() + b'\0' in raw, f'{path}: missing {sibling} binding')

    rel = str(path.relative_to(V2_ROOT)) if str(path).startswith(str(V2_ROOT)) else str(path)
    return dict(path=rel, machine=machine, size=len(raw),
                sha256=hashlib.sha256(raw).hexdigest(), imports=sorted(imports),
                exports=sorted(exports), sibling=sibling)


def parse_inf_source_files(inf_path: Path):
    txt = inf_path.read_text(encoding='utf-8')
    in_sec = False
    files = set()
    for line in txt.splitlines():
        s = line.strip()
        if not s or s.startswith(';'):
            continue
        if s.startswith('['):
            in_sec = (s.lower() == '[sourcedisksfiles]')
            continue
        if in_sec and '=' in s:
            files.add(s.split('=', 1)[0].strip().lower())
    return files


def check_arch(arch: str):
    idx = list(MACHINES).index(arch)
    suffix = {'arm64': '', 'x64': '_x64', 'x86': '_x86'}[arch]
    names = {k: v[idx] for k, v in json.loads((ROOT / 'umd/inputs.json').read_text())['artifacts'].items()}
    mesa = OUT / 'umd/mesa' / arch
    d3d = OUT / 'umd/d3d'
    icd = mesa / (Path(names['vulkan']).stem + '_icd.json')
    manifest = json.loads(icd.read_text())['ICD']
    require(manifest['library_path'] == './' + names['vulkan'], f'{icd}: ICD library_path mismatch')
    require(manifest['library_arch'] == ('32' if arch == 'x86' else '64'), f'{icd}: ICD bitness mismatch')
    rows = [
        inspect(OUT / 'pkg/dbygpu.sys', 'arm64', 'kmd'),
        inspect(mesa / names['vulkan'], arch, 'vulkan', names['d3d11']),
        inspect(d3d / 'dxvk' / arch / names['d3d11'], arch, 'd3d11', names['vulkan']),
        inspect(d3d / 'vkd3d' / names['d3d12'], arch, 'd3d12', names['vulkan']),
        inspect(mesa / f'dby_ogl_freedreno{suffix}.dll', arch, 'ogl_freedreno', names['d3d11']),
        inspect(mesa / f'dby_ogl_zink{suffix}.dll', arch, 'ogl_zink', names['vulkan']),
    ]
    if arch == 'arm64':
        rows.append(inspect(OUT / 'umd/mesa/dby_ogl.dll', 'arm64', 'ogl_dispatch'))
    elif arch == 'x86':
        rows.append(inspect(OUT / 'umd/mesa/x86/dby_ogl_x86.dll', 'x86', 'ogl_dispatch'))
    report = dict(arch=arch, icd=manifest, files=rows)
    (OUT / f'pe-{arch}.json').write_text(json.dumps(report, indent=2) + '\n')
    for row in rows:
        print(row['path'], row['machine'], row['size'], row['sha256'])
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arch', choices=list(MACHINES) + ['all'], default='arm64')
    ap.add_argument('--check-pkg-full', action='store_true')
    args = ap.parse_args()

    arches = ['arm64', 'x64', 'x86'] if args.arch == 'all' else [args.arch]
    for a in arches:
        check_arch(a)

    if args.arch == 'all':
        venus = inspect(V2_ROOT / 'venus/out/pkg/dbyvenus.sys', 'arm64', 'venus')
        print(venus['path'], venus['machine'], venus['size'], venus['sha256'])

    if args.check_pkg_full:
        pkg = OUT / 'pkg-full'
        inf = pkg / 'dbygpu.inf'
        require(inf.is_file(), f'missing {inf}')
        inf_files = parse_inf_source_files(inf)
        pkg_files = {p.name.lower() for p in pkg.iterdir()
                     if p.is_file() and p.name.lower() not in ('dbygpu.inf', 'dbygpu.cat', 'manifest.json')}
        require(inf_files == pkg_files,
                f'INF/pkg-full mismatch: only_in_inf={sorted(inf_files - pkg_files)} only_in_pkg={sorted(pkg_files - inf_files)}')
        print(f'[OK] pkg-full 1:1 INF match ({len(inf_files)} files)')


if __name__ == '__main__':
    main()
