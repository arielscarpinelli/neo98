#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Programs of Windows XP with keyboard and mouse on NeoXP's kernel (docs/NEOXP.md, phase 3).

    python tools/nt_disk.py --iso XP.iso
    build/analysis-venv/bin/python tools/test_nt_gui.py [--trace] [CASE ...]
    NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_gui.py

Starts the original SMSS, CSRSS and WIN32K, a stand-in for WINLOGON
(nt_logon.c) and one program for each case, types and clicks as a user does,
and looks at the picture, at files the program wrote, and at how it ended.
Without the files of a Windows XP disc the test is skipped.
"""
if __name__ == '__main__':
    import platform as _platform
    import sys as _sys
    if _sys.platform != 'darwin' and _platform.machine() != 'aarch64':
        print('SKIP: the Unicorn, FEX and ARM64 engines run on ARM64 hosts only; Linux x64 runs x86 code natively')
        _sys.exit(77)
import array
import concurrent.futures
import re
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
import neo98  # noqa: E402
import nt_build  # noqa: E402
import nt_disk  # noqa: E402
import test_nt_probe  # noqa: E402

SYSTEM = 'C:\\WINDOWS\\system32\\'
ALT_F4 = ['300 key 38 down', '50 key 3e', '50 key 38 up']


def points(path, color=None):
    """How many points of the picture differ from the desktop, or have a color (blue, green, red)."""
    data = path.read_bytes()[54:] if path.exists() else b''
    desktop = (165, 110, 58)
    seen = zip(data[0::3], data[1::3], data[2::3])
    return sum(one == color if color else one != desktop for one in seen)


def tones(path):
    """The sound that was recorded, in seconds: of 441 Hz, and of anything else."""
    with wave.open(str(path)) as file:
        left = array.array('h', file.readframes(file.getnframes()))[0::2]
    tone = other = 0
    for at in range(0, len(left) - 441, 441):    # pieces of 10 ms
        piece = left[at:at + 441]
        if max(piece) - min(piece) > 200:
            rises = sum(a <= 0 < b for a, b in zip(piece, piece[1:]))
            tone, other = (tone + 1, other) if 4 <= rises <= 5 and max(piece) > 5000 else (tone, other + 1)
    return tone / 100, other / 100


# The name, the program, the script (a picture is {1} or {2}), and the checks:
# functions of the log, the pictures and the folder for files.
def milliseconds(log, what):
    found = re.search(rf'milliseconds of {what}: (\d+)', log)
    return int(found[1]) if found else 1 << 30


CASES = {
    'window': ('C:\\WINDOW.EXE', [], {
        'the program draws its window and ends': lambda log, one, two, out: 'ended with status 00000000' in log and '  BAD  ' not in log,
    }),
    'parallel': ('C:\\PARALLEL.EXE', [], {
        'threads take turns': lambda log, one, two, out: 'ended with status 00000000' in log and '  BAD  ' not in log and '  processors: 1\n' in log,
        'four programs compute beside each other': lambda log, one, two, out: milliseconds(log, 'four programs') < milliseconds(log, 'one program') * 5 / 2,
    }),
    'one-thread': ('C:\\PARALLEL.EXE', [], {
        'threads take turns': lambda log, one, two, out: 'ended with status 00000000' in log and '  BAD  ' not in log and '  processors: 1\n' in log,
    }),
    'sound': ('C:\\TONE.EXE', [], {
        'WINMM plays waves and a note': lambda log, one, two, out: '  ok   and closes' in log and '  BAD  ' not in log,
        'a second of 441 Hz is heard, and the note': lambda log, one, two, out: 0.95 <= tones(out / 'sound.wav')[0] <= 1.1 and tones(out / 'sound.wav')[1] > 0.3,
    }),
    'notepad': (SYSTEM + 'notepad.exe', ['2500 screen {1}', '100 type Typed with the keyboard', '700 screen {2}', *ALT_F4, '700 type n', '8000 end'], {
        'Notepad shows a white page': lambda log, one, two, out: points(one, (255, 255, 255)) > 100000,
        'the letters appear': lambda log, one, two, out: points(two, (0, 0, 0)) > points(one, (0, 0, 0)) + 300,
        'Alt+F4 and "No" end it': lambda log, one, two, out: 'script: end' not in log,
    }),
    'calc': (SYSTEM + 'calc.exe', ['2500 screen {1}', '100 type 12*12=', '700 screen {2}', *ALT_F4, '8000 end'], {
        'Calculator answers': lambda log, one, two, out: points(one) > 50000 and one.read_bytes() != two.read_bytes(),
        'Alt+F4 ends it': lambda log, one, two, out: 'script: end' not in log,
    }),
    'winmine': (SYSTEM + 'winmine.exe', ['2500 screen {1}', '100 click 166 244', '700 screen {2}', *ALT_F4, '8000 end'], {
        'a click opens squares': lambda log, one, two, out: points(one) > 20000 and one.read_bytes() != two.read_bytes(),
        'Alt+F4 ends it': lambda log, one, two, out: 'script: end' not in log,
    }),
    'cmd': (SYSTEM + 'cmd.exe', ['2500 type echo Hello from NeoXP>{out}\\\\one.txt\\n', '500 screen {1}', '100 type cmd /c type {out}\\\\one.txt>{out}\\\\two.txt\\n',
                                 '1500 type notepad\\n', '2000 screen {2}', *ALT_F4, '700 type exit\\n', '8000 end'], {
        'the console shows': lambda log, one, two, out: points(one, (0, 0, 0)) > 100000,
        'CMD writes a file': lambda log, one, two, out: (out / 'one.txt').exists() and (out / 'one.txt').read_bytes() == b'Hello from NeoXP\r\n',
        'a child of CMD copies it': lambda log, one, two, out: (out / 'two.txt').exists() and (out / 'two.txt').read_bytes() == b'Hello from NeoXP\r\n',
        'CMD starts Notepad': lambda log, one, two, out: points(two, (255, 255, 255)) > 100000,
        'exit ends it': lambda log, one, two, out: 'script: end' not in log,
    }),
}


def run(name, runner, disk, trace):
    program, script, checks = CASES[name]
    with tempfile.TemporaryDirectory() as folder:
        disk = nt_disk.linked(disk, folder, {'winlogon.exe': runner.parent / 'winlogon.exe',
                                            'neosound.drv': runner.parent / 'neosound.drv'})
        for made in ('window.exe', 'tone.exe', 'parallel.exe'):
            (disk / made.upper()).unlink(missing_ok=True)
            (disk / made.upper()).symlink_to((runner.parent / made).resolve())
        out = disk / 'OUT'
        out.mkdir()
        one, two, steps = out / '1.bmp', out / '2.bmp', out / 'script.txt'
        words = {'{1}': str(one), '{2}': str(two), '{out}': 'C:\\' + out.name}
        text = '\n'.join(script) + '\n'
        for word, value in words.items():
            # In what is typed a backslash and an n are the Enter key.
            text = text.replace(word, value.replace('\\', '\\\\') if word == '{out}' else value)
        steps.write_text(text)
        command = [str(runner), *(['--one-thread'] if name == 'one-thread' else []), *trace, '--sound', str(out / 'sound.wav'), '--system', '--userinit', program, '--limit', '3000000', *(['--script', str(steps)] if script else []),
                   str(disk), SYSTEM + 'smss.exe']
        try:
            result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=100)
            log, code = result.stdout, result.returncode
        except subprocess.TimeoutExpired as late:
            log, code = (late.stdout or b'').decode(errors='replace') + '\nno end within 100 s\n', -1
        found = {'the run ends by itself': code == 0, 'no service is missing': 'not there yet: ' not in log}
        for check, test in checks.items():
            found[check] = bool(test(log, one, two, out))
    return log, found


def main():
    disk = nt_disk.DISK
    system = disk / 'WINDOWS/system32'
    if not all((system / name).exists() for name in ('smss.exe', 'csrss.exe', 'win32k.sys', 'notepad.exe', 'cmd.exe', 'config/neoxp.registry')):
        print('SKIP: no files of Windows XP; tools/nt_disk.py --iso puts them on ' + str(disk))
        sys.exit(77)
    trace = [argument for argument in sys.argv[1:] if argument == '--trace']
    names = [argument for argument in sys.argv[1:] if not argument.startswith('--')] or list(CASES)
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    nt_build.build(ROOT / 'tools/nt_logon.c', runner.parent / 'winlogon.exe', test_nt_probe.tool, runner.parent)
    nt_build.build(ROOT / 'tools/nt_window.c', runner.parent / 'window.exe', test_nt_probe.tool, runner.parent)
    nt_build.build(ROOT / 'tools/nt_parallel.c', runner.parent / 'parallel.exe', test_nt_probe.tool, runner.parent)
    nt_build.build(ROOT / 'tools/nt_tone.c', runner.parent / 'tone.exe', test_nt_probe.tool, runner.parent)
    nt_build.build(ROOT / 'tools/nt_sound_driver.c', runner.parent / 'neosound.drv', test_nt_probe.tool, runner.parent, library=True)
    good = True
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        for name, (log, found) in zip(names, pool.map(lambda name: run(name, runner, disk, trace), names)):
            print(f'{name}:')
            if trace or not all(found.values()):
                print(log, end='')
            for check, passed in found.items():
                print(('  ok   ' if passed else '  BAD  ') + check)
            good = good and all(found.values())
    if not good:
        sys.exit('NT GUI FAILED')
    print('NT GUI PASS')


if __name__ == '__main__':
    main()
