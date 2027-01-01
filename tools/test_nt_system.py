#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The original SMSS, WIN32K and CSRSS on NeoXP's kernel (docs/NEOXP.md, phase 2).

    python tools/nt_disk.py --iso XP.iso
    build/analysis-venv/bin/python tools/test_nt_system.py [--trace]
    NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_system.py

Starts SMSS.EXE as Windows does. It loads WIN32K.SYS, which takes the screen
and paints the desktop, starts CSRSS.EXE, talks to it through ports, and looks
for WINLOGON.EXE, which this test hides: there the run ends.
Without the files of a Windows XP disc the test is skipped.
"""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
import neo98  # noqa: E402
import nt_disk  # noqa: E402
import test_nt_probe  # noqa: E402

DESKTOP = bytes((165, 110, 58))    # blue, green, red


def without_winlogon(disk, folder):
    """The same disk through links, without the stand-in test_nt_gui.py puts there."""
    for path in disk.iterdir():
        if path.name.upper() != 'WINDOWS':
            (folder / path.name).symlink_to(path.resolve())
    for place in ('WINDOWS', 'WINDOWS/system32'):
        (folder / place).mkdir()
        for path in (disk / place).iterdir():
            if path.name.lower() not in ('system32', 'winlogon.exe'):
                (folder / place / path.name).symlink_to(path.resolve())
    return folder


def main():
    disk = nt_disk.DISK
    system = disk / 'WINDOWS/system32'
    if not all((system / name).exists() for name in ('smss.exe', 'csrss.exe', 'win32k.sys', 'config/neoxp.registry')):
        print('SKIP: no files of Windows XP; tools/nt_disk.py --iso puts them on ' + str(disk))
        sys.exit(77)
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    picture = runner.parent / 'screen.bmp'
    picture.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        command = [str(runner), *(argument for argument in sys.argv[1:] if argument == '--trace'), '--system', '--limit', '3000000',
                   '--screen', str(picture), str(without_winlogon(disk, Path(folder))), 'C:\\WINDOWS\\system32\\smss.exe']
        result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    print(result.stdout, end='')
    pixels = picture.read_bytes()[54:] if picture.exists() else b''
    checks = {
        'the run ends by itself': result.returncode == 0,
        'WIN32K.SYS starts': 'WIN32K.SYS has started, status 0' in result.stdout,
        'SMSS starts CSRSS': 'is C:\\WINDOWS\\system32\\csrss.exe' in result.stdout,
        'FRAMEBUF.DLL sets a mode': 'the screen has 640 by 480 points of 32 bits' in result.stdout,
        'the desktop is painted': pixels == DESKTOP * (640 * 480),
        'CSRSS reports to SMSS, which looks for WINLOGON': 'hard error c000021a "Windows Logon Process" c0000034' in result.stdout,
    }
    for name, good in checks.items():
        print(('  ok   ' if good else '  BAD  ') + name)
    if not all(checks.values()):
        sys.exit(f'NT SYSTEM FAILED ({result.returncode})')
    print('NT SYSTEM PASS')


if __name__ == '__main__':
    main()
