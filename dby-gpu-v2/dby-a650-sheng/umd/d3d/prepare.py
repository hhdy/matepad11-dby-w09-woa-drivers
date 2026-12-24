#!/usr/bin/env python3
"""Export clean Git trees from local object databases. Never patch the inputs."""
from pathlib import Path
from subprocess import check_output, run
import os
import sys

HERE = Path(__file__).resolve().parent
KMD = HERE.parents[1]
ROOT = Path('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2')
PINS = {
    'dxvk-umd': '086cea5b0008506d2c0779722f088998b0f00982',
    'vkd3d-proton': 'f5210c14b390d2d8000f5d234a3e4d97b3e6d415',
    'Adreno740-D3D11-DXVK': 'da6fcef09fe2989bf04d7be262a6eae3ad196386',
    'Adreno740-D3D12-VKD3D': '0dcfca59448ad7857b46ae01ac5390ee9d8bb759',
}


def export(repo, sha, dest, manifest):
    # Follow the parent object's gitlinks exactly, including nested submodules.
    git = ['git', '--no-optional-locks', '-C', repo]
    dest.mkdir(parents=True, exist_ok=True)
    with (dest / 'snapshot.tar').open('w+b') as archive:
        run([*git, 'archive', sha], stdout=archive, check=True)
        archive.seek(0)
        run(['tar', '-xf', '-', '-C', dest], stdin=archive, check=True)
    (dest / 'snapshot.tar').unlink()
    print(sha, dest.relative_to(manifest.parent), flush=True)
    with manifest.open('a') as f:
        print(sha, dest.relative_to(manifest.parent), file=f)
    for entry in check_output([*git, 'ls-tree', '-r', sha], text=True).splitlines():
        if entry.startswith('160000 commit '):
            pin, path = entry.split('\t')
            export(repo / path, pin.split()[2], dest / path, manifest)


def main():
    work = Path.cwd()
    if work.parent != Path('/root/mesa-build') or not work.name.startswith('sheng-d3d'):
        raise SystemExit('Run via build.sh in a fresh sheng-d3d workspace')
    cache = Path(os.getenv('D3D_CACHE', '/root/mesa-build/dby-v2'))
    manifest = work / 'inputs.txt'
    for repo, pin in PINS.items():
        src = ROOT / 'ref' if repo.startswith('Adreno') else cache
        if (work / repo).exists():
            raise SystemExit(f'Refusing to overwrite {work / repo}')
        export(src / repo, pin, work / repo, manifest)
    for patch in (work / 'Adreno740-D3D11-DXVK/apply_dxvk_adreno740.py',
                  ROOT / 'umd-dxvk/apply_dxvk_adreno650.py'):
        run([sys.executable, patch, work / 'dxvk-umd'], check=True)


if __name__ == '__main__':
    main()
