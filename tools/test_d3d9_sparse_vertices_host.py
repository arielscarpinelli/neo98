#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Small indexed draws out of a large vertex buffer, with Direct3D 9.

A program may keep many objects in one vertex buffer and name all of it as the
range of every draw. The driver copied that whole range for each of them; now
it copies the vertices the indices use. tools/d3d9_sparse_vertices_fixture.c
draws two halves of a picture whose corners are spread over 8192 vertices:
with an FVF, a declaration and a vertex shader, with indices of 16 and 32 bits,
from a base vertex, and with vertices that change between two draws. The driver
also keeps the textures of the draw before while nothing can have changed them:
the fixture changes the texture, its contents, and draws into it between two
draws. Its depth buffer is D24X8, and smaller than one of its targets. The time of 4000 such draws is printed, not
judged. The test runs on the DirectX 9 copy of tools/dx9_tree.py, or on --tree DIR.

    build/analysis-venv/bin/python tools/test_d3d9_sparse_vertices_host.py [--no-build] [--binary HOST] [--tree DIR]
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

LEFT, RIGHT = 0xff8000, 0x0080ff
WANTED = {f'{way}-{bits}{base}': (RIGHT, LEFT) if base else (LEFT, RIGHT)
          for way in ('fvf', 'declaration', 'shader') for bits in (16, 32) for base in ('', '-base')}
WANTED |= {'changed': (RIGHT, 0xff00ff), 'textures': (LEFT, RIGHT), 'new-contents': (RIGHT, LEFT),
           # The middle of the larger target, which is in its right half.
           'drawn-into': (LEFT, RIGHT), 'small-depth': (RIGHT, RIGHT), 'many': (LEFT, RIGHT)}


def near(pixel, wanted):
    return all(abs((pixel >> shift & 255) - (wanted >> shift & 255)) <= 1 for shift in (16, 8, 0))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--no-build', action='store_true')
    parser.add_argument('--binary', type=Path)
    parser.add_argument('--tree', type=Path)
    args = parser.parse_args()
    tree = args.tree or dx9_tree.require_tree()
    out = neo98.output_directory('d3d9-sparse-vertices')
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    binary = args.binary or (ROOT / 'build/native-app/neo98-host' if args.no_build
                             else build_host() if sys.platform == 'darwin'
                             else build_host(name='neo98-host-vulkan', vulkan=True))
    drive = out / 'c'
    subprocess.run(['cp', *(['-c'] if sys.platform == 'darwin' else ['--reflink=auto']), '-R',
                    f'{tree.resolve()}/', str(drive)], check=True)
    plain_fixture.build('d3d9_sparse_vertices_fixture.c', drive / 'SPARSE.EXE', ('kernel32', 'user32'))
    lines, log = plain_fixture.run(out, binary, drive, r'C:\SPARSE.EXE', r'C:\SPARSE.TXT', seconds=60)
    failures = [] if lines[-1:] == ['end'] else [f'incomplete: {lines[-3:]} {log[-600:]}']
    if 'no D24X8' in lines:
        failures.append('the device does not open with a D24X8 depth buffer')
    for name, wanted in WANTED.items():
        found = [line.split()[1:] for line in lines if line.startswith(f'{name} ')]
        if len(found) != 1 or not all(near(int(pixel, 16), colour) for pixel, colour in zip(found[0], wanted)):
            failures.append(f'{name}: {found}, not {wanted[0]:06x} {wanted[1]:06x}')
    for failure in failures:
        print('FAIL', failure)
    print(*[line for line in lines if line.startswith('time ')], sep='\n')
    print(f'D3D9 SPARSE VERTICES {"FAIL" if failures else "PASS"}: {len(WANTED)} pictures')
    return 1 if failures else 0


if __name__ == '__main__':
    raise SystemExit(main())
