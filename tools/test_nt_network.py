#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Sockets of the original WS2_32.DLL on NeoXP's network (docs/NEOXP.md, phase 5).

    build/analysis-venv/bin/python tools/test_nt_network.py [--disk FOLDER] [--trace]
    NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_network.py

Runs tools/nt_sockets.c on a copy of an installed disk, without its logon. It
talks to itself and to an echo server here, and asks for names. Nothing leaves
this computer, but for the question for a name of the reserved domain
".invalid". Skipped where there is no installed Windows XP.
"""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
import argparse
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_build  # noqa: E402
import test_nt_desktop  # noqa: E402
import test_nt_probe  # noqa: E402


def echo(connection):
    with connection:
        while data := connection.recv(65536):
            connection.sendall(data)


def serve(server):
    while True:
        threading.Thread(target=echo, args=(server.accept()[0],), daemon=True).start()


def known_name():
    """A name with a dot that the resolver here knows; the guest asks for no others."""
    name = socket.gethostname()
    try:
        return name if '.' in name and socket.gethostbyname(name) else None
    except OSError:
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=ROOT / 'build/xp/c')
    parser.add_argument('--trace', action='store_true')
    options = parser.parse_args()
    if not (options.disk / 'WINDOWS/system32/mswsock.dll').is_file():
        print(f'SKIP: {options.disk} holds no installed Windows XP')
        return 77
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    server = socket.create_server(('127.0.0.1', 0))
    threading.Thread(target=serve, args=(server,), daemon=True).start()
    work = Path(tempfile.mkdtemp(prefix='network-', dir=ROOT / 'build'))
    try:
        test_nt_desktop.copy(options.disk, work / 'c')
        for source, target in (('nt_logon', 'WINDOWS/system32/winlogon.exe'), ('nt_sockets', 'SOCKETS.EXE')):
            (work / 'c' / target).unlink(missing_ok=True)
            nt_build.build(ROOT / f'tools/{source}.c', work / 'c' / target, test_nt_probe.tool, runner.parent)
        name = known_name()
        command = [str(runner), *(['--trace'] if options.trace else []), '--system', '--limit', '3000000', '--userinit',
                   f'C:\\SOCKETS.EXE {name or "-"} {server.getsockname()[1]}', str(work / 'c'), 'C:\\WINDOWS\\system32\\smss.exe']
        done = subprocess.run(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors='replace', timeout=100)
    finally:
        shutil.rmtree(work)
    log = done.stdout
    good = done.returncode == 0 and '  BAD  ' not in log and 'the sockets end' in log
    if options.trace or not good:
        print(log)
    else:
        print('\n'.join(line for line in log[log.index('WSAStartup') - 7:].splitlines() if line.startswith('  ok')))
    if not name:
        print('  --   no name of this computer to ask for')
    print('NT NETWORK', 'PASS' if good else 'FAIL')
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
