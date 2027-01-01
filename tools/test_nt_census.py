#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/nt_census.py over a driver whose content is known to the byte.

    build/analysis-venv/bin/python tools/test_nt_census.py
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))


def main():
    try:
        import capstone  # noqa: F401
    except ImportError:
        print('SKIP: needs the Python module capstone')
        return 77
    if not shutil.which('nasm'):
        print('SKIP: needs nasm')
        return 77
    import nt_census
    with tempfile.TemporaryDirectory() as temporary:
        driver = Path(temporary) / 'FIXTURE.SYS'
        subprocess.run(['nasm', '-f', 'bin', str(TOOLS / 'nt_census_fixture.asm'), '-o', str(driver)], check=True)
        result = nt_census.report(driver, nt_census.Image(driver.read_bytes()))

    def counts(title):
        return {name: (group['sure'], group['unsure']) for name, group in result[title].items()}

    assert {e['name']: (e['calls'], e['reads'], e['kind']) for e in result['imports']} == {
        'PsGetCurrentProcess': (2, 0, 'missing'), 'ExAllocatePool': (2, 1, 'missing'),
        'DbgPrint': (1, 0, 'missing')}, result['imports']
    # The bytes of `constant` are cli and hlt; only the hlt behind a pointer counts.
    assert counts('privileged') == {'cli': (1, 0), 'sti': (1, 0), 'mov cr0, eax': (1, 0),
                                    'in al, dx': (1, 0), 'hlt': (0, 1)}, counts('privileged')
    assert counts('kpcr') == {'124h': (1, 0)}, counts('kpcr')
    assert counts('structures') == {'thread+044h': (1, 0), 'thread>44h+084h': (1, 0), 'process+248h': (1, 0),
                                    'process+008h': (1, 0)}, counts('structures')
    assert counts('addresses') == {'FFDF0320': (1, 0), '7FFE0300': (1, 0)}, counts('addresses')
    assert result['services'] == {'1005': {'bytes': 8, 'names': ['NtUserFixture']}}, result['services']
    print('NT CENSUS PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
