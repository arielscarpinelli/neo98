#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds the small Windows programs of NeoXP's tests with LLVM alone."""
import functools
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def apart(builder):
    """Tests run beside each other: what comes between source and program gets a folder of its own."""
    @functools.wraps(builder)
    def run(*arguments, **options):
        *arguments, out = arguments
        out.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out, prefix='build-') as folder:
            return builder(*arguments, Path(folder), **options)
    return run


@apart
def build(source, target, tool, out, subsystem='windows', library=False, include=None):
    """The import libraries come from the declarations in nt_gui.h."""
    libraries = []
    text = (ROOT / 'tools/nt_gui.h').read_text()
    for name_of_library in ('NTDLL', 'KERNEL32', 'USER32', 'GDI32', 'NETAPI32', 'ADVAPI32', 'WINMM', 'WS2_32', 'SETUPAPI', 'DSOUND', 'DDRAW', 'DINPUT8', 'OLE32', 'OPENGL32'):
        lines = [f'LIBRARY {name_of_library}.dll', 'EXPORTS']
        for name, arguments in re.findall(rf'^{name_of_library} .*?STD (\w+)\((.*)\);', text, re.M):
            lines.append(f"    {name}@{0 if arguments == 'void' else 4 * (arguments.count(',') + 1)}")
        if name_of_library == 'NTDLL':
            lines += ['    memcpy', '    memset']
        definition, made = out / f'{name_of_library}.def', out / f'gui-{name_of_library}.lib'
        definition.write_text('\n'.join(lines) + '\n')
        subprocess.run([tool('llvm-dlltool', 'llvm'), '-k', '-m', 'i386', '-d', str(definition), '-l', str(made)], check=True)
        libraries.append(str(made))
    compiled = out / (source.stem + '.obj')
    subprocess.run([tool('clang', 'llvm'), '--target=i686-pc-windows-msvc', '-march=pentium3', '-O1', '-ffreestanding', '-fno-builtin',
                    '-mno-stack-arg-probe', '-fno-stack-protector', '-fshort-wchar', '-Wall',
                    *(['-std=c++20', '-fno-exceptions', '-fno-rtti', '-Xclang', '-fno-threadsafe-statics'] if source.suffix == '.cpp' else []),
                    *(['-I', str(include)] if include else []), '-c', str(source), '-o', str(compiled)], check=True)
    # A library can be moved; a program of the tests stays where it is linked.
    place = ['/dll'] if library else ['/fixed', '/base:0x400000']
    subprocess.run([tool('lld-link', 'lld'), '/nologo', f'/subsystem:{subsystem},5.01', '/entry:Main', '/nodefaultlib', '/safeseh:no',
                    *place, f'/implib:{out / (source.stem + "-made.lib")}', f'/out:{target}', str(compiled), *libraries], check=True)


# The pyramids of Neo98, by DirectX and by what they draw with.
PYRAMIDS = {
    'D3D7': ('d3d_pyramid', ()),
    'D3D8': ('d3d89_pyramid', ()),
    'D3D9': ('d3d89_pyramid', ('DX9', 'TEXTURED')),
    'D3D9TNL': ('d3d89_pyramid', ('DX9', 'TNL', 'BUFFERS')),
    'D3D9SHAD': ('d3d89_pyramid', ('DX9', 'TNL', 'TEXTURED', 'SHADER=20', 'VSHADER=20', 'DECL')),
    'D3D9VOL': ('d3d89_pyramid', ('DX9', 'VOLUME')),
}


@apart
def pyramids(disk, tool, out):
    """Puts the programs on a disk and C:\\PYRAMIDS.BAT, which runs them in turn."""
    names = {'KERNEL32': ('LoadLibraryA@4', 'GetProcAddress@8', 'ExitProcess@4', 'Sleep@4'),
             'USER32': ('RegisterClassA@4', 'CreateWindowExA@48', 'DefWindowProcA@16', 'ShowWindow@8', 'SetForegroundWindow@4',
                        'GetSystemMetrics@4', 'PeekMessageA@20', 'TranslateMessage@4', 'DispatchMessageA@4', 'PostQuitMessage@4'),
             'NTDLL': ('NtDisplayString@4', 'memcpy', 'memset')}
    libraries = []
    for library, functions in names.items():
        definition, made = out / f'pyramid-{library}.def', out / f'pyramid-{library}.lib'
        definition.write_text('\n'.join([f'LIBRARY {library}.dll', 'EXPORTS', *(f'    {name}' for name in functions)]) + '\n')
        subprocess.run([tool('llvm-dlltool', 'llvm'), '-k', '-m', 'i386', '-d', str(definition), '-l', str(made)], check=True)
        libraries.append(str(made))
    compiler = [tool('clang', 'llvm'), '--target=i686-pc-windows-msvc', '-march=pentium3', '-O1', '-ffreestanding', '-fno-builtin',
                '-mno-stack-arg-probe', '-fno-stack-protector', '-w', '-I', str(ROOT / 'tools')]
    say = out / 'nt_pyramid.obj'
    subprocess.run([*compiler, '-fshort-wchar', '-c', str(ROOT / 'tools/nt_pyramid.c'), '-o', str(say)], check=True)
    for name, (source, defines) in PYRAMIDS.items():
        # The last picture stands long enough to be seen, not the ten seconds of Neo98.
        text, compiled = out / f'{name}.c', out / f'{name}.obj'
        text.write_text((ROOT / f'tools/{source}_fixture.c').read_text().replace('Sleep(10000)', 'Sleep(1500)'))
        subprocess.run([*compiler, *(f'-D{define}' for define in defines), '-DHOLD_FRAME', '-DOutputDebugStringA=PyramidSay',
                        '-c', str(text), '-o', str(compiled)], check=True)
        subprocess.run([tool('lld-link', 'lld'), '/nologo', '/subsystem:windows,5.01', '/entry:mainCRTStartup', '/nodefaultlib', '/safeseh:no',
                        '/fixed', '/base:0x400000', '/ignore:4217', f'/out:{disk / name}.EXE', str(compiled), str(say), *libraries], check=True)
    (disk / 'PYRAMIDS.BAT').write_bytes(''.join(f'start /wait C:\\{name}.EXE\r\n' for name in PYRAMIDS).encode())


def sound_driver(disk, tool, out):
    """Puts the driver of the sound card on a disk; the kernel finds it there."""
    build(ROOT / 'tools/nt_sound_driver.c', disk / 'WINDOWS/system32/neosound.drv', tool, out, library=True)


def glide_exports(target):
    """The functions of GLIDE2X.DLL with their numbers, which all lead to Enter."""
    lines = []
    for name, number, size in re.findall(r'\{"(\S+)", (\w+), (\d+)\}', (ROOT / 'src/win98_glide_exports.h').read_text()):
        if number == 'guFogTableIndexToW':
            function = '_FogTableIndexToW@4'
        else:
            lines.append(f'extern "C" __declspec(naked) void Glide_{number}() {{ asm volatile("leal 4(%%esp), %%eax\\n\\tpushl %%eax\\n\\tpushl %0\\n\\t'
                         f'calll _Enter@8\\n\\tretl ${size}" :: "i"(Win98Glide::{number})); }}')
            function = f'_Glide_{number}'
        lines.append(f'#pragma comment(linker, "/export:{name}={function}")')
    target.write_text('\n'.join(lines) + '\n')


def drivers(disk, tool, out):
    """Puts the drivers that live in programs on a disk: sound, OpenGL and Glide."""
    sound_driver(disk, tool, out)
    build(ROOT / 'tools/nt_opengl_driver.cpp', disk / 'WINDOWS/system32/neogl32.dll', tool, out, library=True)
    glide_exports(out / 'nt_glide_exports.inc')
    build(ROOT / 'tools/nt_glide_driver.cpp', disk / 'WINDOWS/system32/glide2x.dll', tool, out, library=True, include=out)
