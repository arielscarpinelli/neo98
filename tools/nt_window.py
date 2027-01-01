#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Opens an installed Windows XP in a window.

    build/analysis-venv/bin/python tools/nt_window.py [--disk FOLDER]

The disk comes from tools/nt_textmode.py and tools/nt_install.py. What is done
in the window stays on it. Start > Turn Off Computer ends it properly; closing
the window writes the registry, but gives no program the time to save.
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import neo98  # noqa: E402
import nt_build  # noqa: E402
import test_nt_probe  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--disk', type=Path, default=ROOT / 'build/xp/c')
    parser.add_argument('--events', type=Path, help='input for the tests, see Player in tools/nt_window.cpp')
    options = parser.parse_args()
    if not (options.disk / 'WINDOWS/system32/config/neoxp.registry').is_file():
        raise SystemExit(f'{options.disk} holds no installed Windows')
    runner = test_nt_probe.build_runner(neo98.tool_environment(), window=True)
    nt_build.sound_driver(options.disk, test_nt_probe.tool, runner.parent)
    log = options.disk.parent / 'window.log'
    with open(log, 'w') as file:
        done = subprocess.run([str(runner), *(['--events', str(options.events)] if options.events else []), str(options.disk)],
                              cwd=ROOT, stderr=file)
    if done.returncode:
        raise SystemExit(f'NeoXP stopped with {done.returncode}; {log} says more')


if __name__ == '__main__':
    main()
