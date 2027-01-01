#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The devices NeoXP describes, seen by the original SETUPAPI.DLL (docs/NEOXP.md, phase 5).

    build/analysis-venv/bin/python tools/test_nt_devices.py [--disk FOLDER] [--trace]
    NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_devices.py

Runs tools/nt_devices.c in the place of USERINIT.EXE on a copy of an installed
disk that logs on by itself: SETUPAPI.DLL asks a service. Skipped where there is no installed Windows XP.
"""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
import argparse
import shutil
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

LAST = 'the devices end'    # the last line of tools/nt_devices.c


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=ROOT / 'build/xp/c')
    parser.add_argument('--trace', action='store_true')
    options = parser.parse_args()
    if not (options.disk / 'WINDOWS/system32/umpnpmgr.dll').is_file():
        print(f'SKIP: {options.disk} holds no installed Windows XP')
        return 77
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    work = Path(tempfile.mkdtemp(prefix='devices-', dir=ROOT / 'build'))
    try:
        test_nt_desktop.copy(options.disk, work / 'c')
        nt_build.sound_driver(work / 'c', test_nt_probe.tool, runner.parent)
        nt_build.build(ROOT / 'tools/nt_devices.c', work / 'c/DEVICES.EXE', test_nt_probe.tool, runner.parent)
        command = [str(runner), *(['--trace'] if options.trace else []), '--system', '--userinit', 'C:\\DEVICES.EXE', str(work / 'c'),
                   'C:\\WINDOWS\\system32\\smss.exe']
        lines = []
        with subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors='replace') as process:
            late = threading.Timer(150, process.kill)
            late.start()
            for line in process.stdout:
                lines.append(line)
                if LAST in line:    # the logon would go on
                    process.kill()
            late.cancel()
        card = work / 'c/CARD.TXT'
        shown = card.read_text(errors='replace') if card.exists() else ''
    finally:
        shutil.rmtree(work)
    log = ''.join(lines)
    good = '  BAD  ' not in log and LAST in log
    # Without a network here there is no card there either.
    if 'NeoXP Network Adapter' in log:
        listed = 'NeoXP network adapter' in shown and 'Subnet Mask' in shown
        print('  ok   IPCONFIG.EXE shows the card' if listed else '  BAD  IPCONFIG.EXE shows the card')
        good = good and listed
    if options.trace or not good:
        print(log)
    else:
        print('\n'.join(line for line in log.splitlines() if line.startswith('  ok')))
    print('NT DEVICES', 'PASS' if good else 'FAIL')
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
