#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The second half of Windows XP's Setup: the original SETUP.EXE on NeoXP.

    python tools/nt_textmode.py --iso XP.iso
    build/analysis-venv/bin/python tools/nt_install.py [--key-file FILE] [--accept-eula] [--name NAME] ...

Every answer given here goes into $winnt$.inf, as for an unattended
installation; Setup asks for the others in its own windows. Whoever installs
brings a product key, in the first line of a file outside of this repository.
It goes to the installed disk and nowhere else; nothing here prints it.
Windows itself judges the key and, later, activation.
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_textmode  # noqa: E402
import test_nt_probe  # noqa: E402

def read_key(path):
    """The key as Setup wants it. What is wrong with it is said without showing it."""
    text = path.read_text(errors='replace').lstrip('\ufeff').strip().splitlines()
    letters = re.sub('[^A-Z0-9]', '', text[0].upper()) if text else ''
    if len(letters) != 25:
        raise SystemExit(f'{path}: the first line is no product key of 25 letters and digits')
    return '-'.join(letters[i:i + 5] for i in range(0, 25, 5))


def quoted(text):
    if re.search('["\\r\\n]', text):
        raise SystemExit('an answer for Setup cannot have quotes or line ends')
    return f'"{text}"'


def answers(options, key=None):
    """The sections of $winnt$.inf that are not about the disc."""
    # With an answer to everything Setup has to ask it shows no page at all.
    complete = key and options.accept_eula and options.name and options.computer and options.blank_password and options.time_zone is not None
    mode = 'FullUnattended' if complete else 'DefaultHide' if key else 'ProvideDefault'
    sections = {
        'Unattended': {'UnattendMode': mode, 'OemSkipEula': 'Yes' if options.accept_eula else 'No', 'TargetPath': '\\WINDOWS'},
        'GuiUnattended': {'AdminPassword': '*' if options.blank_password else None, 'OemSkipWelcome': '1' if complete else None,
                          'OemSkipRegional': '1' if complete else None, 'TimeZone': None if options.time_zone is None else f'{options.time_zone:03}'},
        'UserData': {'ProductKey': key, 'FullName': options.name, 'OrgName': options.organization, 'ComputerName': options.computer},
        'Display': dict(zip(('Xresolution', 'YResolution', 'BitsPerPel'), options.display.split('x'))) if options.display else {},
        'Identification': {'JoinWorkgroup': options.workgroup},
        'Networking': {'InstallDefaultComponents': 'Yes'}}
    text = ''
    for section, values in sections.items():
        given = [f'{name} = {quoted(str(value))}\n' for name, value in values.items() if value is not None]
        text += f'\n[{section}]\n' + ''.join(given) if given else ''
    return text


def write_answers(disk, text):
    data = nt_textmode.ANSWERS.replace('UnattendedInstall = "no"', 'UnattendedInstall = "yes"')
    place = disk / 'WINDOWS/system32/$winnt$.inf'
    # Nobody else on this computer has to read it: the key is there.
    place.unlink(missing_ok=True)
    with open(os.open(place, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'w') as file:
        file.write(data + text)


def command(runner, disk, trace=False, script=None, screen=None, limit=2000000000):
    return [str(runner), *(['--trace'] if trace else []), '--system', '--keep', '--setup', 'setup.exe -newsetup',
            *(['--script', str(script)] if script else []), *(['--screen', str(screen)] if screen else []),
            '--limit', str(limit), str(disk), 'C:\\WINDOWS\\system32\\smss.exe']


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=nt_textmode.DISK)
    parser.add_argument('--key-file', type=Path, help='a file whose first line is your product key')
    parser.add_argument('--accept-eula', action='store_true', help="you have read Microsoft's licence, I386/EULA.TXT, and accept it")
    parser.add_argument('--name', help='of the owner')
    parser.add_argument('--organization')
    parser.add_argument('--computer', help='its name in the network')
    parser.add_argument('--workgroup')
    parser.add_argument('--blank-password', action='store_true', help='the Administrator gets no password')
    parser.add_argument('--time-zone', type=int, help='the number UNATTEND.TXT documents: 85 is Greenwich')
    parser.add_argument('--display', metavar='WIDTHxHEIGHTxBITS')
    parser.add_argument('--log', type=Path, help='what the kernel says; SETUP.LOG beside the disk by default')
    parser.add_argument('--trace', action='store_true', help='every service call too')
    parser.add_argument('--script', type=Path, help='what to type and click, see src/nt/nt_input.cpp')
    parser.add_argument('--screen', type=Path, help='a picture of the end')
    options = parser.parse_args()
    if options.display and not re.fullmatch(r'\d+x\d+x\d+', options.display):
        raise SystemExit('--display wants for example 800x600x16')
    if not (options.disk / 'WINDOWS/system32/setup.exe').is_file():
        raise SystemExit(f'{options.disk} holds no Windows to install: run tools/nt_textmode.py first')
    write_answers(options.disk, answers(options, read_key(options.key_file) if options.key_file else None))
    options.log = options.log or options.disk.parent / 'setup.log'
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    with open(options.log, 'w') as log:
        done = subprocess.run(command(runner, options.disk, options.trace, options.script, options.screen), cwd=ROOT,
                              stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
    print(f'Setup came to its end with {done.returncode}; {options.log} and WINDOWS/setuplog.txt on the disk say more')
    sys.exit(done.returncode)


if __name__ == '__main__':
    main()
