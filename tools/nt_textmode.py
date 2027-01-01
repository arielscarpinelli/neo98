#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The first half of Windows XP's Setup, the one in text mode, done on the host.

    python tools/nt_textmode.py --iso XP.iso [--disk FOLDER]

Puts every file of the user's disc where TXTSETUP.SIF says, makes the first
registry, keeps the disc's I386 as the local source and leaves $winnt$.inf for
the second half: the original SETUP.EXE, started by tools/nt_install.py.
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools')]
import nt_hive  # noqa: E402

DISK = ROOT / 'build/xp-setup/c'
SOURCE = '$WIN_NT$.~LS'
# What Setup picks by the computer it finds: one processor and a VGA screen.
CHOSEN = {'ntoskrnl.exe': 'system32/ntoskrnl.exe', 'hal.dll': 'system32/hal.dll', 'vga.dll': 'system32/vga.dll',
          'vga.sys': 'system32/drivers/vga.sys', 'vgafix.fon': 'Fonts/vgafix.fon', 'vgasys.fon': 'Fonts/vgasys.fon'}
BOOT = r'''[boot loader]
timeout=30
default=multi(0)disk(0)rdisk(0)partition(1)\WINDOWS
[operating systems]
multi(0)disk(0)rdisk(0)partition(1)\WINDOWS="Microsoft Windows XP" /fastdetect
'''
ANSWERS = r'''[Data]
UnattendedInstall = "no"
FloppylessBootPath = "no"
ProductType = "winnt"
StandardServerUpgrade = "no"
Win9xUpgrade = "no"
WinNtUpgrade = "no"
Win31Upgrade = "no"
MsDosInitiated = "1"
LocalSource = "1"
SourcePath = "\Device\HarddiskVolume1\$WIN_NT$.~LS"
DosPath = "C:\$WIN_NT$.~LS"
'''


def sections(data):
    """Each section's lines as (name, fields)."""
    out, now = {}, None
    for line in nt_hive.lines(data):
        if line.startswith('['):
            now = out.setdefault(line.strip('[] \t').lower(), [])
        elif now is not None:
            name, _, rest = line.partition('=')
            now.append((name.strip().strip('"'), [field.strip() for field in nt_hive.fields(rest)]))
    return out


def expander(setup):
    """Puts in the texts of the disc's language: %XPStartU% is Windows XP Startup.wav."""
    strings = {name.lower(): fields[0] for name, fields in setup['strings'] if fields}
    return lambda text: re.sub('%([^%]*)%', lambda m: strings.get(m[1].lower(), m[0]), text)


def folders_of(setup):
    """The folders under WINDOWS by their numbers."""
    expand = expander(setup)
    known = {}

    def one_spelling(path):
        # System32 and system32 are one folder, on a host that tells them apart too.
        parts = path.strip('\\').split('\\')
        return '/'.join(known.setdefault('/'.join(parts[:i + 1]).lower(), part) for i, part in enumerate(parts))
    return {number: one_spelling(expand(fields[0])) for number, fields in setup['winntdirectories']}


def about(setup, source):
    """The language, the code pages and the service pack of the disc."""
    nls = dict(setup['nls'])
    packs = [int(path.suffix[3:]) for path in source.parent.glob('WIN51*.SP*') if path.suffix[3:].isdigit()]
    return {'ansi': nls['AnsiCodepage'][1], 'oem': nls['OemCodepage'][1], 'mac': nls['MacCodepage'][1],
            'language': nls['UnicodeCasetable'][1], 'layout': nls['DefaultLayout'][0], 'pack': str(max(packs)) if packs else ''}


def chosen(setup):
    """Those files with the keyboard and the screen font of the disc's language."""
    nls = dict(setup['nls'])
    keyboard = dict(setup['files.keyboardlayout'])[nls['DefaultLayout'][0]][0].lower()
    font = nls['OemHalFont'][0].lower()
    return CHOSEN | {keyboard: f'system32/{keyboard}', font: f'Fonts/{font}'}


def plan(setup, folders):
    """(name on the disc, place under WINDOWS) for a new installation."""
    files, expand = {}, expander(setup)
    for section in ('sourcedisksfiles', 'sourcedisksfiles.x86'):
        for name, fields in setup.get(section, ()):
            fields += [''] * (11 - len(fields))
            # The disposition of a new installation: 0 or nothing to copy, 1
            # only over an older file, 2 unless there is one, 3 not at all.
            if fields[7] in folders and fields[9] in ('', '0', '2'):
                files[name.lower(), fields[7]] = (folders[fields[7]], expand(fields[10]) or name.lower())
    return [*chosen(setup).items()] + [(name, f'{folder}/{target}' if folder else target) for (name, _), (folder, target) in files.items()]


def packed(name):
    """CONFIG.NT is CONFIG.NT_ on the disc, KERNEL32.DLL KERNEL32.DL_ and NETWORKS NETWORKS._."""
    stem, dot, kind = name.rpartition('.')
    return f'{name}._' if not dot else f'{stem}.{kind[:2]}_'


def place(source, target):
    """Copies a file, unpacking it when the disc has it packed."""
    target.parent.mkdir(parents=True, exist_ok=True)
    if not source.name.endswith('_'):
        shutil.copyfile(source, target)
        return
    tool = shutil.which('7z') or shutil.which('7zz')
    with open(target, 'wb') as file:
        subprocess.run([tool, 'e', '-so', '-y', str(source)], stdout=file, stderr=subprocess.DEVNULL, check=True)


def fill(iso, disk):
    """Returns the names TXTSETUP.SIF wants and the disc does not have."""
    tool = shutil.which('7z') or shutil.which('7zz')
    if not tool:
        raise SystemExit('7z is missing')
    source = disk / SOURCE / 'I386'
    if not source.exists():
        disk.mkdir(parents=True, exist_ok=True)
        # Under another name until it is whole.
        partial = disk / (SOURCE + '.part')
        shutil.rmtree(partial, ignore_errors=True)
        subprocess.run([tool, 'x', '-y', f'-o{partial}', str(iso), 'I386', 'WIN51*'], stdout=subprocess.DEVNULL, check=True)
        partial.rename(disk / SOURCE)
    there = {path.name.lower(): path for path in source.iterdir() if path.is_file()}
    windows, missing, work = disk / 'WINDOWS', [], []
    setup = sections((source / 'TXTSETUP.SIF').read_bytes())
    folders = folders_of(setup)
    with tempfile.TemporaryDirectory(dir=disk) as drivers:
        # The service pack's archive has the newer one where both have a file.
        for archive in dict(setup['setupdata'])['DriverCabName']:
            subprocess.run([tool, 'e', '-y', f'-o{drivers}', str(source / archive.upper())], stdout=subprocess.DEVNULL, check=True)
        inside = {path.name.lower(): path for path in Path(drivers).iterdir()}
        for name, target in plan(setup, folders):
            found = there.get(name) or there.get(packed(name)) or inside.get(name)
            if not found:
                missing.append(name)
            elif not (windows / target).exists():
                work.append((found, windows / target))
        with ThreadPoolExecutor(6) as pool:
            list(pool.map(lambda one: place(*one), work))
    for folder in (*folders.values(), 'TEMP'):
        (windows / folder).mkdir(parents=True, exist_ok=True)
    registry = windows / 'system32/config/neoxp.registry'
    if not registry.exists():
        # What kind of disc this is, for the second half to hold the product key against.
        disc = dict(sections((source / 'SETUPP.INI').read_bytes())['pid'])
        nt_hive.make({name: (source / name).read_bytes() for name in nt_hive.FILES}, registry,
                     [(r'\REGISTRY\MACHINE\SYSTEM\Setup\Pid', 'Pid', disc['Pid'][0]),
                      (r'\REGISTRY\MACHINE\SYSTEM\Setup', 'SystemPartition', r'\Device\HarddiskVolume1'),
                      (r'\REGISTRY\MACHINE\SYSTEM\Setup', 'OsLoaderPath', '\\'),
                      (r'\REGISTRY\MACHINE\SOFTWARE\Microsoft\Windows\CurrentVersion\Setup', 'BootDir', 'C:\\')], about(setup, source))
    (windows / 'system32/$winnt$.inf').write_text(ANSWERS)
    (disk / 'boot.ini').write_text(BOOT, newline='\r\n')
    return missing


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--iso', type=Path, required=True)
    parser.add_argument('--disk', type=Path, default=DISK)
    options = parser.parse_args()
    if not options.iso.is_file():
        raise SystemExit(f'{options.iso} is missing')
    missing = fill(options.iso, options.disk)
    if missing:
        print('Not on the disc: ' + ', '.join(sorted(missing)))
    print(f'{options.disk}: ready for SETUP.EXE')


if __name__ == '__main__':
    main()
