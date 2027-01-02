#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A program that uses only the original NTDLL.DLL, on NeoXP's kernel (docs/NEOXP.md, phase 1).

    python tools/nt_disk.py --iso XP.iso
    build/analysis-venv/bin/python tools/test_nt_probe.py [--trace]
    NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_probe.py

Builds src/nt with tools/nt_run.cpp and the program tools/nt_probe.c and runs
them. Without the files of a Windows XP disc the test is skipped.
"""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
import neo98  # noqa: E402
import nt_disk  # noqa: E402

OUT = ROOT / 'build/nt'


def tool(name, package):
    for folder in (f'/opt/homebrew/opt/{package}/bin', f'/usr/local/opt/{package}/bin'):
        if (Path(folder) / name).exists():
            return str(Path(folder) / name)
    found = shutil.which(name)
    if not found:
        print(f'SKIP: {name} is missing')
        sys.exit(77)
    return found


def build_runner(env, window=False):
    """nt-run, or with window=True nt-window, which needs SDL 2."""
    import native_app
    fex = native_app.process_engine() == 'fex'
    library = ROOT / 'build/unicorn-host/lib' / ('libunicorn.2.dylib' if sys.platform == 'darwin' else 'libunicorn.so.2')
    sources = [ROOT / ('tools/nt_window.cpp' if window else 'tools/nt_run.cpp'), *sorted((ROOT / 'src/nt').glob('*.cpp')), ROOT / 'src/x86_cpu.cpp',
               ROOT / 'src/x86_cpu_unicorn.cpp', *(ROOT / 'src' / f'{part}.cpp' for part in ('sound_mixer', 'sound_synth', 'sound_microphone', 'pc_speaker')), ROOT / 'src/x86_address_space.cpp',
               ROOT / 'src/opengl_context.cpp', ROOT / 'src/glide_context.cpp']
    flags, extra = ['-std=c++20', '-O2', '-g'], []
    frameworks = []
    graphics = []    # the GPU: Metal here, Vulkan elsewhere unless NEO98_WITH_VULKAN=0
    if sys.platform == 'darwin':
        sources += [ROOT / 'tools/host_metal.mm', ROOT / 'src/d3d_shader_msl.cpp']
        frameworks = ['-framework', 'Metal', '-framework', 'Foundation']
    elif os.environ.get('NEO98_WITH_VULKAN', '1') == '1':
        graphics = [str(path) for path in native_app.vulkan_objects()]
        flags += ['-DNEO98_WITH_VULKAN']
        frameworks = ['-lvulkan', '-ldl']
    sdl = {option: subprocess.check_output(['sdl2-config', option], text=True).split() if window else [] for option in ('--cflags', '--libs')}
    if fex:
        import build_fex_host
        flags += build_fex_host.compile_flags()
        sources.append(ROOT / 'tools/host_fex_cpu.cpp')
        extra = [str(path) for path in build_fex_host.libraries()]
    objects = OUT / ('fex' if fex else 'unicorn')
    objects.mkdir(parents=True, exist_ok=True)
    newest = max(path.stat().st_mtime for folder in ('src', 'src/nt') for path in (ROOT / folder).iterdir()
                 if path.suffix in ('.h', '.inc'))

    def compile_one(source):
        target = objects / (source.stem + '.o')
        if not target.exists() or target.stat().st_mtime < max(newest, source.stat().st_mtime):
            warnings = ['-Wall', '-Wextra'] if source.parent.name == 'nt' else ['-w']
            own = [*sdl['--cflags'], '-DNEO98_MICROPHONE_WITHOUT_PERMISSION'] if source.name == 'nt_window.cpp' else ['-fobjc-arc'] if source.suffix == '.mm' else []
            subprocess.run(['clang++', *flags, *own, *warnings, '-c', str(source), '-o', str(target)], cwd=ROOT, env=env, check=True)
        return str(target)
    with ThreadPoolExecutor(4) as pool:
        compiled = list(pool.map(compile_one, sources))
    binary = objects / ('nt-window' if window else 'nt-run')
    subprocess.run(['clang++', *compiled, *graphics, *extra, *sdl['--libs'], *frameworks, str(library), '-Wl,-rpath,' + str(library.parent), '-o', str(binary)],
                   cwd=ROOT, env=env, check=True)
    return binary


def build_program(source, target):
    """A native i386 program whose only library is NTDLL."""
    OUT.mkdir(parents=True, exist_ok=True)
    text = source.read_text()
    definitions = ['LIBRARY ntdll.dll', 'EXPORTS']
    for convention, name, arguments in re.findall(r'^IMPORT [\w ]*?\*?\s*(STD|__cdecl) (\w+)\((.*)\);', text, re.M):
        count = 0 if arguments == 'void' else arguments.count(',') + 1
        definitions.append(f'    {name}@{4 * count}' if convention == 'STD' else f'    {name}')
    (OUT / 'ntdll.def').write_text('\n'.join(definitions) + '\n')
    subprocess.run([tool('llvm-dlltool', 'llvm'), '-k', '-m', 'i386', '-d', str(OUT / 'ntdll.def'), '-l', str(OUT / 'ntdll.lib')],
                   check=True)
    subprocess.run([tool('clang', 'llvm'), '--target=i686-pc-windows-msvc', '-march=pentium3', '-O1', '-ffreestanding',
                    '-fno-builtin', '-mno-stack-arg-probe', '-fno-stack-protector', '-Wall', '-Wextra', '-c', str(source), '-o', str(OUT / 'probe.obj')], check=True)
    subprocess.run([tool('lld-link', 'lld'), '/nologo', '/subsystem:native,5.01', '/entry:Main', '/nodefaultlib',
                    '/safeseh:no', '/fixed', '/base:0x400000', f'/out:{target}', str(OUT / 'probe.obj'), str(OUT / 'ntdll.lib')],
                   check=True)


def main():
    disk = nt_disk.DISK
    if not (disk / 'WINDOWS/system32/ntdll.dll').exists():
        print('SKIP: no files of Windows XP; tools/nt_disk.py --iso puts them on ' + str(disk))
        sys.exit(77)
    env = neo98.tool_environment()
    build_program(ROOT / 'tools/nt_probe.c', disk / 'PROBE.EXE')
    runner = build_runner(env)
    command = [str(runner), *(argument for argument in sys.argv[1:] if argument == '--trace'), '--limit', '3000000',
               str(disk), 'C:\\PROBE.EXE']
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    print(result.stdout, end='')
    if result.returncode or '0 checks failed' not in result.stdout.splitlines() or 'BAD' in result.stdout:
        sys.exit(f'NT PROBE FAILED ({result.returncode})')
    print('NT PROBE PASS')


if __name__ == '__main__':
    main()
