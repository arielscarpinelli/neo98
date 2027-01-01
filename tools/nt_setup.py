#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The first start of Windows XP on NeoXP: makes the accounts of the computer.

    python tools/nt_disk.py --iso XP.iso
    build/analysis-venv/bin/python tools/nt_setup.py [--trace FILE]

LSASS.EXE makes its databases and a number for the computer. WINLOGON.EXE
starts nt_setup.c in the place of Setup, which adds the first user, Owner,
without a password. The result is the registry of the disk,
system32/config/neoxp.registry.
"""
import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_build  # noqa: E402
import nt_disk  # noqa: E402
import test_nt_probe  # noqa: E402

CONFIG = 'WINDOWS/system32/config/neoxp.registry'


def has(registry, key):
    return key.encode('utf-16le').lower() in registry.read_bytes().lower()


def prepare(runner, disk, folder, log=None):
    """Runs the first start on a linked disk in a folder; returns its registry, or None."""
    program = runner.parent / 'nt_setup.exe'
    nt_build.build(ROOT / 'tools/nt_setup.c', program, test_nt_probe.tool, runner.parent)
    linked = nt_disk.linked(disk, folder, {'nt_setup.exe': program})
    # Side by side assemblies come later. Until Setup is over CSRSS does not
    # look at their policies, and what depends on one would not start.
    (linked / 'WINDOWS/WinSxS').unlink()
    (linked / 'WINDOWS/WinSxS').mkdir()
    registry = linked / CONFIG
    command = [str(runner), *(['--trace'] if log else []), '--system', '--keep', '--setup', 'C:\\WINDOWS\\system32\\nt_setup.exe', '--limit', '3000000',
               str(linked), 'C:\\WINDOWS\\system32\\smss.exe']
    try:
        said = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=60).stdout
    except subprocess.TimeoutExpired as late:
        said = (late.stdout or b'').decode(errors='replace') + '\nno end within 60 s\n'
    if log:
        log.write_text(said)
    good = '  BAD  ' not in said and 'the system shuts down' in said and has(registry, 'SAM\\SAM\\Domains\\Account\\Users\\Names\\Owner')
    return registry if good else None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=nt_disk.DISK)
    parser.add_argument('--trace', type=Path, help='writes what the system does to a file')
    options = parser.parse_args()
    place = options.disk / CONFIG
    if has(place, 'Users\\Names\\Owner'):
        print('the accounts are there already')
        return
    runner = test_nt_probe.build_runner(neo98.tool_environment())
    with tempfile.TemporaryDirectory() as folder:
        registry = prepare(runner, options.disk, folder, options.trace)
        if not registry:
            raise SystemExit('the first start failed; --trace FILE shows more')
        shutil.copyfile(registry, place.with_suffix('.new'))
        place.with_suffix('.new').replace(place)
    print('the computer has its accounts: Owner, without a password')


if __name__ == '__main__':
    main()
