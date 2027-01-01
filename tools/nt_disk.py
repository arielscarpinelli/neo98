#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Puts the files NeoXP's kernel starts with on a folder that is its drive C:.

    python tools/nt_disk.py --iso XP.iso [--disk build/xp-files/c]

They come from the user's own Windows XP disc and stay out of the repository.
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

import nt_hive

ROOT = Path(__file__).resolve().parents[1]
DISK = ROOT / 'build/xp-files/c'
SYSTEM32 = ('NTDLL.DLL', 'C_1252.NLS', 'C_437.NLS', 'L_INTL.NLS', 'LOCALE.NLS', 'UNICODE.NLS', 'SORTKEY.NLS',
            'SORTTBLS.NLS', 'CTYPE.NLS', 'NTOSKRNL.EXE', 'WIN32K.SYS', 'SMSS.EXE', 'CSRSS.EXE', 'CSRSRV.DLL', 'BASESRV.DLL',
            'WINSRV.DLL', 'KERNEL32.DLL', 'USER32.DLL', 'GDI32.DLL', 'FRAMEBUF.DLL')
DRIVERS = ('DXG.SYS', 'DXGTHK.SYS')
# What programs with windows and CMD use, and the programs themselves.
PROGRAMS = ('ADVAPI32.DLL', 'RPCRT4.DLL', 'SECUR32.DLL', 'MSVCRT.DLL', 'COMCTL32.DLL', 'COMDLG32.DLL', 'SHELL32.DLL', 'SHLWAPI.DLL',
            'WINSPOOL.DRV', 'IMM32.DLL', 'LPK.DLL', 'USP10.DLL', 'VERSION.DLL', 'OLE32.DLL', 'OLEAUT32.DLL', 'UXTHEME.DLL',
            'MSCTF.DLL', 'SXS.DLL', 'APPHELP.DLL', 'WINMM.DLL', 'MSVCRT40.DLL', 'KBDUS.DLL', 'CONIME.EXE', 'CMD.EXE', 'NOTEPAD.EXE',
            'WINMINE.EXE', 'CALC.EXE', 'SOL.EXE', 'CARDS.DLL')
FONTS = ('VGASYS.FON', 'VGAFIX.FON', 'VGAOEM.FON', 'SSERIFE.FON', 'SERIFE.FON', 'COURE.FON', 'SMALLE.FON', 'DOSAPP.FON', 'MARLETT.TTF',
         'MICROSS.TTF', 'TAHOMA.TTF', 'TAHOMABD.TTF', 'ARIAL.TTF', 'ARIALBD.TTF', 'COUR.TTF', 'LUCON.TTF', 'TIMES.TTF', 'SYMBOL.TTF')

# Side by side assemblies: folder on the disc, files, name and version. The
# last part of a name is a hash over the rest, as CSRSS looks for it.
CONTROLS = '6595b64144ccf1df_6.0.2600.5512_x-ww_35d4ce83'
ASSEMBLIES = {
    'I386/ASMS/60/MSFT/WINDOWS/COMMON/CONTROLS/CONTROLS.MAN': f'Manifests/x86_Microsoft.Windows.Common-Controls_{CONTROLS}.Manifest',
    'I386/ASMS/60/MSFT/WINDOWS/COMMON/CONTROLS/COMCTL32.DL_': f'x86_Microsoft.Windows.Common-Controls_{CONTROLS}/comctl32.dll',
    'I386/ASMS/60/POLICY/60/COMCTL/COMCTL.MAN':
        'Policies/x86_policy.6.0.Microsoft.Windows.Common-Controls_6595b64144ccf1df_x-ww_5ddad775/6.0.2600.5512.Policy'}


def unpack(archive, names, folder):
    tool = shutil.which('7z') or shutil.which('7zz')
    if not tool:
        raise SystemExit('7z is missing')
    subprocess.run([tool, 'e', '-y', f'-o{folder}', str(archive), *names], capture_output=True)
    return {path.name.upper(): path for path in Path(folder).glob('*')} if Path(folder).exists() else {}


def fill(iso, disk=DISK):
    """Copies what is not there yet; returns the names the disc does not have."""
    system = disk / 'WINDOWS/system32'
    system.mkdir(parents=True, exist_ok=True)
    (disk / 'WINDOWS/TEMP').mkdir(exist_ok=True)
    (system / 'drivers').mkdir(exist_ok=True)
    (disk / 'WINDOWS/Fonts').mkdir(exist_ok=True)
    places = {name: system / name.lower() for name in SYSTEM32} | {name: system / 'drivers' / name.lower() for name in DRIVERS}
    places |= {name: system / name.lower() for name in PROGRAMS} | {name: disk / 'WINDOWS/Fonts' / name.lower() for name in FONTS}
    wanted = [name for name, place in places.items() if not place.exists()]
    registry = system / 'config/neoxp.registry'
    if not registry.exists():
        with tempfile.TemporaryDirectory() as temporary:
            files = unpack(iso, ['I386/' + name for name in nt_hive.FILES], temporary)
            nt_hive.make({name: files[name].read_bytes() for name in nt_hive.FILES}, registry)
    missing = []
    for source, target in ASSEMBLIES.items():
        place = disk / 'WINDOWS/WinSxS' / target
        if not place.exists():
            place.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory() as temporary:
                file = next(iter(unpack(iso, [source], Path(temporary) / 'disc').values()), None)
                if file and source.endswith('_'):
                    file = next(iter(unpack(file, [], Path(temporary) / 'file').values()), None)
                if file:
                    shutil.copyfile(file, place)
                else:
                    missing.append(source)
    if not wanted:
        return missing
    with tempfile.TemporaryDirectory() as temporary:
        names = [folder + name for file in wanted for folder in ('I386/', 'I386/SYSTEM32/') for name in (file, file[:-1] + '_')]
        files = unpack(iso, names, Path(temporary) / 'disc')
        for name in wanted:
            # I386/SYSTEM32 has the SMSS.EXE of text mode setup; the one of
            # Windows is the packed file.
            source = files.get(name)
            if name[:-1] + '_' in files:
                source = next(iter(unpack(files[name[:-1] + '_'], [], Path(temporary) / name).values()), None)
            if source:
                shutil.copyfile(source, places[name])
            else:
                missing.append(name)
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
        raise SystemExit('Not found on the disc: ' + ', '.join(missing))
    print(f'{options.disk}: ready')


if __name__ == '__main__':
    main()
