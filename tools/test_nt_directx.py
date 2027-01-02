#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""DirectSound, DirectInput and DirectShow in an installed Windows XP.

    build/analysis-venv/bin/python tools/test_nt_directx.py [--disk FOLDER]

Runs tools/nt_directx.c on a copy of a disk whose welcome wizard is done and
whose one user has no password. Takes a minute. Skipped where there is no such
disk.
"""
import argparse
import array
import shutil
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_build  # noqa: E402
import test_nt_probe  # noqa: E402
from test_nt_desktop import copy, points  # noqa: E402

PICTURES = 7


def longest_tone(path):
    """The longest time 441 Hz is heard without a break, in seconds."""
    with wave.open(str(path)) as file:
        left = array.array('h', file.readframes(file.getnframes()))[0::2]
    best = now = 0
    for at in range(0, len(left) - 441, 441):    # pieces of 10 ms
        piece = left[at:at + 441]
        now = now + 1 if max(piece) > 5000 and 4 <= sum(a <= 0 < b for a, b in zip(piece, piece[1:])) <= 5 else 0
        best = max(best, now)
    return best / 100


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=ROOT / 'build/xp/c')
    options = parser.parse_args()
    if not (options.disk / 'WINDOWS/system32/config/neoxp.registry').is_file():
        print(f'SKIP: {options.disk} holds no installed Windows XP')
        return 77
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    work = Path(tempfile.mkdtemp(prefix='directx-', dir=ROOT / 'build'))
    failed = 0

    def check(good, text):
        nonlocal failed
        failed += not good
        print('  ok  ' if good else '  FAIL', text)
    try:
        copy(options.disk, work / 'c')
        nt_build.build(ROOT / 'tools/nt_directx.c', work / 'c/DX.EXE', test_nt_probe.tool, runner.parent)
        nt_build.sound_driver(work / 'c', test_nt_probe.tool, runner.parent)
        # The Run box, the program, then keys and clicks until it has seen them.
        steps = ['20000 key 5b e down', '50 key 13', '50 key 5b e up', r'2000 type C:\\DX.EXE\n', '2000 key 1e']
        for n in range(8):
            steps += ['500 key 1e', f'100 move {300 + 20 * n} {200 + 10 * n}', f'100 click {310 + 20 * n} {210 + 10 * n}']
        steps += [f'1500 screen {work / str(n)}.bmp' for n in range(PICTURES)] + ['22000 end']
        script, sound = work / 'script', work / 'sound.wav'
        script.write_text('\n'.join(steps) + '\n')
        done = subprocess.run([str(runner), '--system', '--keep', '--sound', str(sound), '--script', str(script), str(work / 'c'),
                               r'C:\WINDOWS\system32\smss.exe'], cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, errors='replace', timeout=200)
        log = done.stdout.splitlines(keepends=True)
        for line in log:
            if line.startswith(('  ok', '  BAD')):
                check(line.startswith('  ok'), line[7:].strip())
        check('DIRECTX END\n' in log, 'the program comes to its end')
        shown = [data for name in range(PICTURES) if (work / f'{name}.bmp').exists() for data in [points(work / f'{name}.bmp')[1]]
                 if data.count(b'\xfb\xfb\x03' * 20) > 1000]    # the clock of the film, as its codec draws it
        check(len(shown) > 1 and len(set(shown)) > 1, 'the film is seen, and moves')
        # It is played for a second. DirectSound mixes about 250 ms ahead here, and
        # a stop cuts that off.
        check(sound.exists() and 0.6 <= longest_tone(sound) <= 1.2, '441 Hz is heard from DirectSound without a break')
        if failed:
            print(''.join(log[-25:]))
    finally:
        shutil.rmtree(work)
    print('NT DIRECTX', 'FAIL' if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
