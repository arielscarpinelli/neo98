#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The registry of a new Windows XP, from the INF files of the user's disc.

Setup makes its first hives from HIVESYS, HIVESFT, HIVECLS and HIVEDEF.INF.
This does the same into one plain file the kernel of NeoXP reads at its start:
"NXR1", then for each key or value the lengths and the texts in UTF-16.
Real hive files are for a later phase.
"""
import re
import struct
from pathlib import Path

FILES = ('HIVEDEF.INF', 'HIVESFT.INF', 'HIVECLS.INF', 'HIVESYS.INF')
ROOTS = {'HKLM': r'\REGISTRY\MACHINE', 'HKCR': r'\REGISTRY\MACHINE\SOFTWARE\Classes', 'HKCU': r'\REGISTRY\USER\.DEFAULT',
         'HKU': r'\REGISTRY\USER'}
SZ, EXPAND, BINARY, DWORD, MULTI = 1, 2, 3, 4, 7
CONTROL = r'\REGISTRY\MACHINE\SYSTEM\CurrentControlSet\Control'
VERSION = r'\REGISTRY\MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion'


def lines(data):
    text = data.decode('utf-16') if data[:2] == b'\xff\xfe' else data.decode('cp1252')
    held = ''
    for line in text.splitlines():
        quoted = False
        for at, letter in enumerate(line):
            if letter == '"':
                quoted = not quoted
            elif letter == ';' and not quoted:
                line = line[:at]
                break
        line = line.strip()
        if line.endswith('\\') and not quoted:
            held += line[:-1]
            continue
        line, held = held + line, ''
        if line:
            yield line


def fields(line):
    """Splits at commas outside quotes; a doubled quote inside is one quote."""
    parts, now, quoted, at = [], '', False, 0
    while at < len(line):
        letter = line[at]
        if letter == '"':
            if quoted and line[at + 1:at + 2] == '"':
                now += '"'
                at += 1
            else:
                quoted = not quoted
        elif letter == ',' and not quoted:
            parts.append(now)
            now = ''
        elif quoted or not letter.isspace() or now:
            now += letter
        at += 1
    return parts + [now]


def number(text):
    text = text.strip()
    try:
        return int(text, 16 if text.lower().startswith('0x') else 10) & 0xffffffff
    except ValueError:
        return 0


def value(flags, data):
    kind = flags & 0xffff0001
    if kind == 0x00010001:
        # One number, or its four bytes.
        raw = bytes(int(part, 16) for part in data) if len(data) == 4 else struct.pack('<I', number(data[0]) if data else 0)
        return DWORD, raw
    if kind & 1:
        # The disc has a list that is cut short by the line after it.
        good = re.match('[0-9a-f, ]*', ','.join(data).lower())[0] if data else ''
        raw = bytes(int(part, 16) & 255 for part in good.split(',') if part.strip())
        return (BINARY if kind == 1 else 0 if kind == 0x00020001 else kind >> 16), raw
    if kind == 0x00010000:
        return MULTI, ''.join(part + '\0' for part in data if part).encode('utf-16le') + b'\0\0'
    return (EXPAND if kind == 0x00020000 else SZ), ((data[0] if data else '') + '\0').encode('utf-16le')


def read(data, out):
    strings, section, work = {}, '', []
    for line in lines(data):
        if line.startswith('['):
            section = line.strip('[] \t').lower()
        elif section == 'strings' and '=' in line:
            name, text = line.split('=', 1)
            strings[name.strip().strip('"').lower()] = fields(text)[0]
        elif section == 'addreg':
            work.append(line)

    def expand(text):
        return re.sub('%([^%]*)%', lambda m: '%' if not m[1] else strings.get(m[1].lower(), m[0]), text)

    for line in work:
        root, *rest = [expand(part) for part in fields(line)]
        root = ROOTS.get(root.strip().upper())
        if not root:
            continue
        rest += [''] * (3 - len(rest))
        key = root + ('\\' + rest[0].strip('\\') if rest[0] else '')
        values = out.setdefault(key.lower(), (key, {}))[1]
        flags = number(rest[2])
        # Only the key; or a value to take away.
        if flags & 0x10 or (len(rest) == 3 and not rest[1]):
            continue
        if flags & 4:
            values.pop(rest[1].lower(), None)
            continue
        kind, raw = value(flags, rest[3:])
        known = values.get(rest[1].lower())
        if known and flags & 2:
            continue
        if known and flags & 0xffff0009 == 0x00010008:
            raw = known[2][:-2] + raw
        values[rest[1].lower()] = (rest[1], kind, raw)


def defaults(out):
    """What Setup adds from the answers of the user: here, English."""
    def put(key, **values):
        here = out.setdefault(key.lower(), (key, {}))[1]
        for name, text in values.items():
            here[name.lower()] = (name, SZ, (text + '\0').encode('utf-16le')) if isinstance(text, str) else (name, DWORD, struct.pack('<I', text))
    put(CONTROL + r'\Nls\CodePage', ACP='1252', OEMCP='437', MACCP='10000')
    put(CONTROL + r'\Nls\Language', Default='0409', InstallLanguage='0409')
    put(CONTROL + r'\Nls\Locale', **{'': '00000409'})
    put(VERSION, CurrentVersion='5.1', CurrentBuildNumber='2600', CSDVersion='Service Pack 3', SystemRoot='C:\\WINDOWS',
        ProductName='Microsoft Windows XP', PathName='C:\\WINDOWS')
    # Setup is over. Until then CSRSS passes over the policies of side by side
    # assemblies and WINLOGON.EXE starts Setup.
    put(CONTROL.split(r'\CurrentControlSet')[0] + r'\Setup', SystemSetupInProgress=0, SetupType=0, CmdLine='')


def make(files, target):
    """files: the bytes of each INF. Writes the registry, returns its size."""
    out = {}
    for name in FILES:
        read(files[name], out)
    defaults(out)
    blob, count = [b'NXR1'], 0
    for key, values in out.values():
        path = key.encode('utf-16le')
        blob.append(struct.pack('<HHII', len(key), 0xffff, 0, 0) + path)
        for name, kind, raw in values.values():
            blob.append(struct.pack('<HHII', len(key), len(name), kind, len(raw)) + path + name.encode('utf-16le') + raw)
            count += 1
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(b''.join(blob))
    return len(out), count
