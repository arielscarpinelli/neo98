#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The place of the Camera shortcut in the Start menu of a Windows in any language.

tools/test_camera_shortcut.cpp checks tools/host_devices/start_menu.h on a
volume in memory, without a machine.

    python3 tools/test_camera_shortcut.py
"""
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import neo98  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
# The registry without an image of Windows, so nothing here is generated from it.
SOURCES = ('tools/test_camera_shortcut.cpp', 'src/registry.cpp', 'src/registry_persist.cpp', 'src/config_manager.cpp',
           'src/files.cpp', 'src/system_tree.cpp', 'src/volume.cpp')


def main():
    out = neo98.output_directory('camera-shortcut')
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    binary = out / 'test-camera-shortcut'
    subprocess.run(['clang++', '-std=c++17', '-O1', '-g', '-fsanitize=address,undefined', '-DNEO98_NO_REGISTRY_IMAGE',
                    '-I', str(ROOT / 'tools'), *[str(ROOT / name) for name in SOURCES], '-o', str(binary)],
                   env=neo98.tool_environment(), check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
    print(result.stdout + result.stderr, end='')
    return 0 if result.returncode == 0 and 'CAMERA SHORTCUT PASS' in result.stdout else 1


if __name__ == '__main__':
    sys.exit(main())
