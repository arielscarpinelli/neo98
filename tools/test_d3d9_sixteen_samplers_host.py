#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Direct3D 9 pixel shaders with more than eight samplers.

tools/d3d9_sixteen_samplers_fixture.c samples each of the sixteen textures a
pixel shader of model 2.0 can have, and adds nine of them in one shader. The
number of a sampler used to be taken modulo eight: the ninth texture was the
first one. 3DMark05 draws its water with nine, and showed its shadow map there.
The test runs on the DirectX 9 copy of tools/dx9_tree.py, or on --tree DIR.

    build/analysis-venv/bin/python tools/test_d3d9_sixteen_samplers_host.py [--no-build] [--binary HOST] [--tree DIR]
"""
from __future__ import annotations
if __name__ == '__main__':
    import shutil as _shutil, sys as _sys
    if not _shutil.which('i686-w64-mingw32-gcc'):  # the fixture is built with it; docs/BUILDING.md
        print('SKIP: needs i686-w64-mingw32-gcc')
        _sys.exit(77)

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import dx9_tree  # noqa: E402
import neo98  # noqa: E402
from native_app import ROOT, build_host  # noqa: E402
import plain_fixture  # noqa: E402


def colour(sampler):
    return (0x10 + sampler) << 16 | sampler << 8


def wanted():
    """Inside the texture its colour; past its edge the colour again, or black where it clamps."""
    def both(name, first, samplers):
        return name, first, sum(map(colour, samplers)), sum(colour(s) for s in samplers if not s & 1)
    yield from (both('one', s, [s]) for s in range(16))
    yield both('nine', 0, range(9))
    yield both('nine', 7, range(7, 16))
    yield 'changed', 9, colour(2), colour(2)
    yield both('restored', 9, [9])


def near(pixel, wanted):
    return all(abs((pixel >> shift & 255) - (wanted >> shift & 255)) <= 2 for shift in (16, 8, 0))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--no-build', action='store_true')
    parser.add_argument('--binary', type=Path)
    parser.add_argument('--tree', type=Path)
    args = parser.parse_args()
    tree = args.tree or dx9_tree.require_tree()
    out = neo98.output_directory('d3d9-sixteen-samplers')
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    binary = args.binary or (ROOT / 'build/native-app/neo98-host' if args.no_build
                             else build_host() if sys.platform == 'darwin'
                             else build_host(name='neo98-host-vulkan', vulkan=True))
    drive = out / 'c'
    subprocess.run(['cp', *(['-c'] if sys.platform == 'darwin' else ['--reflink=auto']), '-R',
                    f'{tree.resolve()}/', str(drive)], check=True)
    plain_fixture.build('d3d9_sixteen_samplers_fixture.c', drive / 'SAMPLERS.EXE', ('kernel32', 'user32'))
    lines, log = plain_fixture.run(out, binary, drive, r'C:\SAMPLERS.EXE', r'C:\SAMPLERS.TXT', seconds=60)
    failures = [] if lines[-1:] == ['end'] else [f'incomplete: {lines[-3:]} {log[-600:]}']
    for name, first, inside, outside in wanted():
        found = [line.split()[2:] for line in lines if line.startswith(f'{name} {first} ')]
        if len(found) != 1 or not all(near(int(pixel, 16), want) for pixel, want in zip(found[0], (inside, outside))):
            failures.append(f'{name}, sampler {first}: {found}, not {inside:06x} {outside:06x}')
    for failure in failures:
        print('FAIL', failure)
    print(f'D3D9 SIXTEEN SAMPLERS {"FAIL" if failures else "PASS"}: {len(list(wanted()))} pictures')
    return 1 if failures else 0


if __name__ == '__main__':
    raise SystemExit(main())
