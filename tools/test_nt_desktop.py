#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Starts an installed Windows XP, logs on, plays 3D Pinball and turns it off.

    build/analysis-venv/bin/python tools/test_nt_desktop.py [--disk FOLDER]

Needs a disk whose welcome wizard is done and whose one user has no password;
it works on a copy. Takes a minute. Skipped where there is no such disk.
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import test_nt_probe  # noqa: E402

PINBALL = r'"C:\\Program Files\\Windows NT\\Pinball\\PINBALL.EXE"\n'


def copy(disk, target):
    """Without using the space twice where the file system can share it."""
    flags = ['-cR'] if sys.platform == 'darwin' else ['-a', '--reflink=auto']
    subprocess.run(['cp', *flags, str(disk), str(target)], check=True)


def points(path):
    data = path.read_bytes()
    size = [int.from_bytes(data[at:at + 4], 'little') for at in (18, 22)]
    return size, data[54:]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=ROOT / 'build/xp/c')
    options = parser.parse_args()
    if not (options.disk / 'WINDOWS/system32/config/neoxp.registry').is_file():
        print(f'SKIP: {options.disk} holds no installed Windows XP')
        return 77
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    work = Path(tempfile.mkdtemp(prefix='desktop-', dir=ROOT / 'build'))
    failed = 0

    def check(good, text):
        nonlocal failed
        failed += not good
        print('  ok  ' if good else '  FAIL', text)
    try:
        copy(options.disk, work / 'c')
        pictures = [work / f'{n}.bmp' for n in range(3)]
        script = work / 'script'
        # Windows key and R, Pinball, its plunger; then the Start menu, Turn Off Computer, Turn Off.
        script.write_text(f'''35000 screen {pictures[0]}
100 key 5b e down
50 key 13
50 key 5b e up
2500 type {PINBALL}
14000 screen {pictures[1]}
100 key 39 down
1500 key 39 up
1200 screen {pictures[2]}
100 click 48 585
3000 click 305 548
4000 type u
60000 end
''')
        done = subprocess.run([str(runner), '--system', '--keep', '--script', str(script), str(work / 'c'), r'C:\WINDOWS\system32\smss.exe'],
                              cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, errors='replace', timeout=300)
        log = done.stderr
        check(re.search(r'is C:\\WINDOWS\\Explorer\.EXE', log, re.I), 'the user is logged on and Explorer starts')
        if pictures[0].exists():
            (width, height), data = points(pictures[0])
            row = (width * 3 + 3) & ~3
            # The middle of the task bar: blue with Luna, grey (red = green = blue) without.
            blue, green, red = data[row * 15 + width // 2 * 3:][:3]
            check(blue > 150 and blue > red + 80, f'the task bar has the colours of Luna ({red}, {green}, {blue})')
        else:
            check(False, 'the desktop is shown')
        check('PINBALL.EXE' in log and 'is C:\\Program Files\\Windows NT\\Pinball' in log, 'Run starts Pinball')
        check(pictures[1].exists() and pictures[2].exists() and points(pictures[1])[1] != points(pictures[2])[1], 'the ball is off')
        check('the system shuts down' in log, 'Turn Off Computer ends the machine')
        check('hard error' not in log and 'stopped:' not in log, 'nothing broke on the way')
        if failed:
            print('\n'.join(log.splitlines()[-25:]))
    finally:
        shutil.rmtree(work)
    print('NT DESKTOP', 'FAIL' if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
