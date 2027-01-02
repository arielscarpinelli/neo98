#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Glide, OpenGL, DirectDraw, Direct3D, DirectSound, DirectInput and DirectShow in an installed Windows XP.

    build/analysis-venv/bin/python tools/test_nt_directx.py [--disk FOLDER]

Runs tools/nt_directx.c, tools/nt_ddraw.c, tools/nt_opengl.c, tools/nt_glide.c,
tools/nt_mip_levels.c and the pyramids of Neo98 in Direct3D 7, 8 and 9, each on its own copy of a disk whose welcome wizard is done and
whose one user has no password. Takes a minute. Skipped where there is no such
disk; without a GPU backend Direct3D is left out.
"""
import argparse
import array
import shutil
import subprocess
import sys
import tempfile
import wave
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_build  # noqa: E402
import test_nt_probe  # noqa: E402
from test_nt_desktop import copy, points  # noqa: E402

PICTURES, DRAWN, TURNS, QUARTERS = 7, 20, 60, 30
FACES = (b'\x00\x00\xff', b'\x00\xff\x00', b'\xff\x00\x00', b'\x00\xff\xff')    # red, green, blue, yellow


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
    parser.add_argument('--jobs', type=int, default=3, help='systems that run at once; 1 for a small host')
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

    def run(name, program, steps):
        """Starts a program from the Run box; the lines of the log."""
        folder = work / name
        folder.mkdir()
        copy(options.disk, folder / 'c')
        if program:
            nt_build.build(ROOT / 'tools' / program, folder / 'c/DX.EXE', test_nt_probe.tool, runner.parent)
        else:
            nt_build.pyramids(folder / 'c', test_nt_probe.tool, runner.parent / 'pyramids')
        nt_build.drivers(folder / 'c', test_nt_probe.tool, runner.parent)
        steps = ['20000 key 5b e down', '50 key 13', '50 key 5b e up', r'2000 type C:\\' + ('DX.EXE' if program else 'PYRAMIDS.BAT') + r'\n'] + steps
        (folder / 'script').write_text('\n'.join(steps) + '\n')
        done = subprocess.run([str(runner), '--system', '--keep', '--sound', str(folder / 'sound.wav'), '--script', str(folder / 'script'),
                               str(folder / 'c'), r'C:\WINDOWS\system32\smss.exe'], cwd=ROOT, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=400)
        check(done.returncode == 0, f'the run of {name} ends well ({done.returncode})')
        return done.stdout.splitlines(keepends=True)

    def report(log):
        for line in log:
            if line.startswith(('  ok', '  BAD')):
                check(line.startswith('  ok'), line[7:].strip())
    try:
        # Keys and clicks until the program has seen them.
        steps = ['2000 key 1e']
        for n in range(8):
            steps += ['500 key 1e', f'100 move {300 + 20 * n} {200 + 10 * n}', f'100 click {310 + 20 * n} {210 + 10 * n}']
        steps += [f'1500 screen {work / str(n)}.bmp' for n in range(PICTURES)] + ['22000 end']
        draws = [f'500 screen {work / f"draw{n}"}.bmp' for n in range(DRAWN)] + ['4000 end']
        with ThreadPoolExecutor(options.jobs) as pool:    # more at once, and the desktop is late for what the script types
            others, drawing = pool.submit(run, 'others', 'nt_directx.c', steps), pool.submit(run, 'draw', 'nt_ddraw.c', draws)
            turns = [f'500 screen {work / f"turn{n}"}.bmp' for n in range(TURNS)] + ['500 end']
            turning = pool.submit(run, 'turn', None, turns)
            quarters = [f'300 screen {work / f"gl{n}"}.bmp' for n in range(QUARTERS)] + ['500 end']
            quartering = pool.submit(run, 'opengl', 'nt_opengl.c', quarters)
            glides = [f'300 screen {work / f"glide{n}"}.bmp' for n in range(QUARTERS)] + ['500 end']
            gliding = pool.submit(run, 'glide', 'nt_glide.c', glides)
            leveling = pool.submit(run, 'levels', 'nt_mip_levels.c', ['9000 end'])
            log, drawn, turned, opened, glided, leveled = (each.result() for each in (others, drawing, turning, quartering, gliding, leveling))
        sound = work / 'others/sound.wav'
        report(drawn)
        check('DIRECTDRAW END\n' in drawn, 'DirectDraw comes to its end')
        colors = [points(work / f'draw{n}.bmp') for n in range(DRAWN) if (work / f'draw{n}.bmp').exists()]
        full = [data for size, data in colors if tuple(size) == (640, 480)]
        check(any(data.count(b'\x00\x00\xff') > 250000 for data in full), 'the red picture is seen')
        check(any(data.count(b'\x00\xff\x00') > 250000 and data.count(b'\xff\x00\x00' * 100) >= 90 for data in full),
              'then the green one with the blue square')
        check(colors and tuple(colors[-1][0]) != (640, 480), 'the desktop has its size again')
        if any('no GPU backend' in line for line in turned):
            print('  --   Direct3D, OpenGL and Glide left out: no GPU backend')
        else:
            report(leveled)
            check('LEVELS END\n' in leveled, 'the small levels come to their end')
            report(glided)
            check('GLIDE END\n' in glided, 'Glide comes to its end')
            looks = [points(work / f'glide{n}.bmp') for n in range(QUARTERS) if (work / f'glide{n}.bmp').exists()]
            check(sum(tuple(size) == (640, 480) and all(data.count(face * 300) >= 230 for face in FACES) for size, data in looks) >= 6,
                  'the card shows four quarters, the last time too')
            report(opened)
            check('OPENGL END\n' in opened, 'OpenGL comes to its end')
            looks = [points(work / f'gl{n}.bmp') for n in range(QUARTERS) if (work / f'gl{n}.bmp').exists()]
            looks = [data for size, data in looks if tuple(size) == (640, 480)]
            check(any(all(data.count(face * 300) >= 230 for face in FACES) for data in looks), 'four quarters fill the screen')
            check(any(data.count(b'\x00\x00\x7f' * 300) >= 230 for data in looks), 'the ramp makes them darker')
            said = [line.strip() for line in turned if line.startswith('D3DPYR ')]
            check(said.count('D3DPYR done=00000001') == len(nt_build.PYRAMIDS) and not any('fail' in line for line in said),
                  f'{len(nt_build.PYRAMIDS)} pyramids in Direct3D 7, 8 and 9 come to their end')
            # Each leaves the desktop's size and returns to it.
            good, inside = [], False
            for n in range(TURNS):
                size, data = points(work / f'turn{n}.bmp')
                if tuple(size) == (640, 480):
                    if not inside:
                        good.append(False)
                    good[-1] |= sum(data.count(face * 20) > 100 for face in FACES) >= 2
                inside = tuple(size) == (640, 480)
            check(len(good) == len(nt_build.PYRAMIDS) and all(good), f'each is seen with two of its faces: {good}')
        report(log)
        check('DIRECTX END\n' in log, 'the program comes to its end')
        shown = [data for name in range(PICTURES) if (work / f'{name}.bmp').exists() for data in [points(work / f'{name}.bmp')[1]]
                 if data.count(b'\xfb\xfb\x03' * 20) > 1000]    # the clock of the film, as its codec draws it
        check(len(shown) > 1 and len(set(shown)) > 1, 'the film is seen, and moves')
        # It is played for a second. DirectSound mixes about 250 ms ahead here, and
        # a stop cuts that off.
        check(sound.exists() and 0.6 <= longest_tone(sound) <= 1.2, '441 Hz is heard from DirectSound without a break')
        if failed:
            print(''.join(drawn[-25:] + log[-25:] + opened[-25:] + glided[-25:] + leveled[-25:]))
    finally:
        shutil.rmtree(work)
    print('NT DIRECTX', 'FAIL' if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
