#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Several host threads in one guest process (X86::Cpu::NewThread), which only FEXCore can do."""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import native_app  # noqa: E402


def main():
    if native_app.process_engine() != 'fex':
        print('SKIP: only FEXCore runs the threads of a process beside each other')
        return 77
    import build_fex_host
    out = ROOT / 'build/cpu-threads'
    out.mkdir(parents=True, exist_ok=True)
    library = ROOT / 'build/unicorn-host/lib' / ('libunicorn.2.dylib' if sys.platform == 'darwin' else 'libunicorn.so.2')
    sources = [ROOT / 'tools/test_cpu_threads.cpp', ROOT / 'tools/host_fex_cpu.cpp',
               *(ROOT / 'src' / name for name in ('x86_cpu.cpp', 'x86_cpu_unicorn.cpp', 'x86_address_space.cpp'))]
    subprocess.run(['clang++', '-std=c++20', '-O2', '-g', *build_fex_host.compile_flags(), *map(str, sources),
                    *map(str, build_fex_host.libraries()), str(library), '-Wl,-rpath,' + str(library.parent), '-o', str(out / 'test')],
                   cwd=ROOT, env=neo98.tool_environment(), check=True)
    # What goes wrong between threads does not go wrong every time.
    for _ in range(3):
        result = subprocess.run([str(out / 'test')], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
        if result.returncode or 'CPU THREADS PASS' not in result.stdout:
            print(result.stdout)
            return 1
    print(result.stdout, end='')
    return 0


if __name__ == '__main__':
    sys.exit(main())
