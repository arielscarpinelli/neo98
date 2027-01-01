#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds the small Windows programs of NeoXP's tests with LLVM alone."""
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def build(source, target, tool, out, subsystem='windows'):
    """The import libraries come from the declarations in nt_gui.h."""
    out.mkdir(parents=True, exist_ok=True)
    libraries = []
    text = (ROOT / 'tools/nt_gui.h').read_text()
    for library in ('NTDLL', 'KERNEL32', 'USER32', 'GDI32', 'NETAPI32', 'ADVAPI32'):
        lines = [f'LIBRARY {library}.dll', 'EXPORTS']
        for name, arguments in re.findall(rf'^{library} .*?STD (\w+)\((.*)\);', text, re.M):
            lines.append(f"    {name}@{0 if arguments == 'void' else 4 * (arguments.count(',') + 1)}")
        if library == 'NTDLL':
            lines += ['    memcpy', '    memset']
        definition, made = out / f'{library}.def', out / f'gui-{library}.lib'
        definition.write_text('\n'.join(lines) + '\n')
        subprocess.run([tool('llvm-dlltool', 'llvm'), '-k', '-m', 'i386', '-d', str(definition), '-l', str(made)], check=True)
        libraries.append(str(made))
    compiled = out / (source.stem + '.obj')
    subprocess.run([tool('clang', 'llvm'), '--target=i686-pc-windows-msvc', '-march=pentium3', '-O1', '-ffreestanding', '-fno-builtin',
                    '-mno-stack-arg-probe', '-fno-stack-protector', '-fshort-wchar', '-Wall', '-c', str(source), '-o', str(compiled)], check=True)
    subprocess.run([tool('lld-link', 'lld'), '/nologo', f'/subsystem:{subsystem},5.01', '/entry:Main', '/nodefaultlib', '/safeseh:no',
                    '/fixed', '/base:0x400000', f'/out:{target}', str(compiled), *libraries], check=True)
