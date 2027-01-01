#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What the kernel-mode and system files of Windows XP ask of the layer below.

NeoXP runs WIN32K.SYS and the user-mode system DLLs as they are and puts its
own kernel under them (docs/NEOXP.md). This tool reads how clean that edge is:

  imports      every function and datum a file takes from the kernel, and the
               number of places that use it
  privileged   instructions that need ring 0 and would not run as they stand
  kpcr         accesses through FS, by offset
  structures   fields of kernel objects the code reads for itself, past the
               exported functions: the offsets used on a pointer that came
               from FS:[124h] or from a function such as PsGetCurrentProcess
  addresses    fixed kernel addresses in the code (shared user data, page
               tables, the processor control region)
  services     the numbers of the system service stubs in NTDLL, USER32, GDI32

    python3 tools/nt_census.py --iso XP.iso
    python3 tools/nt_census.py WIN32K.SYS [--kernel NTOSKRNL.EXE] [--json OUT]

The code is followed from the entry point, the exports and the pointers the
relocations name. A finding is `sure` when direct flow from such a start with
a function prologue leads to it; code behind any other pointer may be data
that lies between functions, and its findings are `unsure`. Structure fields
are followed inside straight-line code only, so the list is a lower bound: a
pointer that is kept in memory or passed on is lost.

Needs the Python module capstone (tools/requirements.txt); --iso needs 7z.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

SYSTEM_FILES = ('WIN32K.SYS', 'NTOSKRNL.EXE', 'NTDLL.DLL', 'USER32.DLL', 'GDI32.DLL', 'KERNEL32.DLL',
                'ADVAPI32.DLL', 'CSRSS.EXE', 'CSRSRV.DLL', 'BASESRV.DLL', 'WINSRV.DLL', 'SMSS.EXE',
                'FRAMEBUF.DLL', 'WATCHDOG.SYS', 'DXG.SYS', 'DXGTHK.SYS')

PRIVILEGED = {'cli', 'sti', 'hlt', 'in', 'out', 'insb', 'insd', 'insw', 'outsb', 'outsd', 'outsw', 'lgdt', 'lidt',
              'lldt', 'ltr', 'lmsw', 'clts', 'invd', 'wbinvd', 'invlpg', 'rdmsr', 'wrmsr', 'rdpmc', 'iretd',
              'sysexit', 'sysenter', 'int'}
# Not refused in ring 3, but they show or change what ring 0 would.
SENSITIVE = {'pushfd', 'popfd', 'sgdt', 'sidt', 'sldt', 'str', 'smsw'}
# Functions whose answer is a pointer to an object of the kernel.
OBJECTS = {
    'PsGetCurrentThread': 'thread', 'KeGetCurrentThread': 'thread',
    'PsGetCurrentProcess': 'process', 'IoGetCurrentProcess': 'process',
    'PsGetThreadProcess': 'process', 'PsGetCurrentThreadProcess': 'process',
}
REGISTERS = ('eax', 'ecx', 'edx', 'ebx', 'esi', 'edi', 'ebp', 'esp')
VOLATILE = ('eax', 'ecx', 'edx')
PARTS = {'al': 'eax', 'ah': 'eax', 'ax': 'eax', 'cl': 'ecx', 'ch': 'ecx', 'cx': 'ecx', 'dl': 'edx', 'dh': 'edx',
         'dx': 'edx', 'bl': 'ebx', 'bh': 'ebx', 'bx': 'ebx', 'si': 'esi', 'di': 'edi', 'bp': 'ebp', 'sp': 'esp'}
READ_ONLY = {'cmp', 'test', 'push', 'jmp', 'call', 'bt'}
ENDS = {'ret', 'retf', 'jmp', 'iretd', 'int3', 'hlt'}
MEMORY = re.compile(r'(?:(\w\w):)?\[([^\]]*)\]')


class NotPe(ValueError):
    pass


class Image:
    """The parts of an i386 PE file the census needs."""

    def __init__(self, data):
        self.data = data
        if data[:2] != b'MZ':
            raise NotPe('no MZ header')
        pe = self.u32(60)
        if data[pe:pe + 4] != b'PE\0\0' or struct.unpack_from('<H', data, pe + 4)[0] != 0x14c:
            raise NotPe('not an i386 PE file')
        count, self.stamp = struct.unpack_from('<HI', data, pe + 6)
        optional = pe + 24
        self.entry, self.base = self.u32(optional + 16), self.u32(optional + 28)
        self.size, self.checksum = self.u32(optional + 56), self.u32(optional + 64)
        self.subsystem = struct.unpack_from('<H', data, optional + 68)[0]
        directories = self.u32(optional + 92)
        self.directory = [struct.unpack_from('<II', data, optional + 96 + 8 * i) if i < directories else (0, 0)
                          for i in range(16)]
        table = optional + struct.unpack_from('<H', data, pe + 20)[0]
        self.sections = []
        for i in range(count):
            at = table + 40 * i
            name = data[at:at + 8].rstrip(b'\0').decode('latin-1')
            virtual, rva, raw, offset = struct.unpack_from('<IIII', data, at + 8)
            self.sections.append((name, rva, max(virtual, raw), offset, raw, self.u32(at + 36)))

    def u32(self, offset):
        return struct.unpack_from('<I', self.data, offset)[0]

    def offset(self, rva):
        for _, start, _, offset, raw, _ in self.sections:
            if start <= rva < start + raw:
                return offset + rva - start
        return None

    def executable(self, rva):
        return any(start <= rva < start + size and flags & 0x20000000
                   for _, start, size, _, _, flags in self.sections)

    def value(self, rva):
        offset = self.offset(rva)
        return None if offset is None or offset + 4 > len(self.data) else self.u32(offset)

    def text(self, rva):
        offset = self.offset(rva)
        return '' if offset is None else self.data[offset:self.data.index(b'\0', offset)].decode('latin-1')

    def imports(self):
        """{address of the slot: (DLL, name)}, delay imports left out."""
        found = {}
        at = self.directory[1][0]
        while at:
            names, _, _, dll, slots = (self.value(at + 4 * i) for i in range(5))
            if not dll:
                break
            dll = self.text(dll).upper()
            index = 0
            while entry := self.value((names or slots) + 4 * index):
                name = f'#{entry & 0xffff}' if entry >> 31 else self.text(entry + 2)
                found[self.base + slots + 4 * index] = (dll, name)
                index += 1
            at += 20
        return found

    def exports(self):
        """{name or '#ordinal': rva}; a forwarder has no code and is left out."""
        rva, size = self.directory[0]
        if not rva:
            return {}
        first, functions, names = (self.value(rva + o) for o in (16, 20, 24))
        table, name_table, ordinals = (self.value(rva + o) for o in (28, 32, 36))
        found, named = {}, set()
        for i in range(names):
            index = struct.unpack_from('<H', self.data, self.offset(ordinals + 2 * i))[0]
            named.add(index)
            found[self.text(self.value(name_table + 4 * i))] = self.value(table + 4 * index)
        for i in range(functions):
            if i not in named and self.value(table + 4 * i):
                found[f'#{first + i}'] = self.value(table + 4 * i)
        return {name: at for name, at in found.items() if not rva <= at < rva + size}

    def relocations(self):
        """The RVA of every 32-bit word the loader would move."""
        found = set()
        rva, size = self.directory[5]
        end = rva + size
        while rva and rva + 8 <= end:
            page, block = self.value(rva), self.value(rva + 4)
            if not block:
                break
            for i in range((block - 8) // 2):
                entry = struct.unpack_from('<H', self.data, self.offset(rva + 8 + 2 * i))[0]
                if entry >> 12 == 3:
                    found.add(page + (entry & 0xfff))
            rva += block
        return found


def number(text):
    return int(text, 16) if text.startswith('0x') else int(text)


def is_number(text):
    return bool(re.fullmatch(r'0x[0-9a-f]+|\d+', text))


class Census:
    def __init__(self, image):
        import capstone
        self.image = image
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.slots = image.imports()
        self.moved = image.relocations()
        self.seen = {}        # RVA: (size, sure)
        self.uses = Counter()
        self.privileged, self.sensitive, self.kpcr = [], [], []
        self.fields, self.addresses = [], []

    def prologue(self, rva):
        offset = self.image.offset(rva)
        head = self.image.data[offset:offset + 5]
        return (head[:5] == b'\x8b\xff\x55\x8b\xec' or head[:3] == b'\x55\x8b\xec'
                or (head[:1] == b'\x6a' and head[2:3] == b'\x68'))

    def run(self):
        image = self.image
        starts = list(image.exports().values()) + ([image.entry] if image.entry else [])
        sure = [(rva, True) for rva in starts if image.executable(rva)]
        # Pointers in data, such as the service table.
        unsure = []
        for site in sorted(self.moved):
            if not image.executable(site):
                target = image.value(site)
                self.pointer(target, sure, unsure)
        # Sure code goes first, so no doubtful start claims its bytes.
        while sure or unsure:
            rva, certain = (sure or unsure).pop()
            if rva not in self.seen:
                self.follow(rva, certain, sure, unsure)
        return self

    def pointer(self, address, sure, unsure):
        rva = (address or 0) - self.image.base
        # A relocated word is a table entry; an instruction never begins with one.
        if self.image.executable(rva) and self.image.offset(rva) is not None and rva not in self.moved:
            if self.prologue(rva):
                sure.append((rva, True))
            else:
                unsure.append((rva, False))

    def follow(self, rva, certain, sure, unsure):
        image, base = self.image, self.image.base
        branches = sure if certain else unsure
        origin = {}           # register: what kernel object it points at
        loaded = {}           # register: import slot it holds
        while image.executable(rva) and rva not in self.seen:
            offset = image.offset(rva)
            if offset is None:
                return
            decoded = next(self.decoder.disasm_lite(image.data[offset:offset + 15], base + rva), None)
            if decoded is None:
                return
            address, size, name, text = decoded
            self.seen[rva] = (size, certain)
            name = name.split()[-1]
            operands = [part.strip() for part in text.split(',')] if text else []
            memory = MEMORY.search(text)
            source = None
            if name in PRIVILEGED or re.search(r'\b[cd]r\d\b', text):
                self.privileged.append((address, (name + ' ' + text).strip(), certain))
            elif name in SENSITIVE:
                self.sensitive.append((address, name, certain))
            slot = None
            if memory:
                segment, inside = memory.groups()
                terms = re.split(r' ([+-]) ', inside)
                plain = [t for t in terms if t not in '+-']
                fixed = number(inside) if is_number(inside) else None
                if segment == 'fs' and name != 'lea':
                    self.kpcr.append((address, fixed, certain))
                    if fixed == 0x124:
                        source = 'thread'
                elif fixed in self.slots:
                    slot = fixed
                elif plain[0] in origin and len(plain) <= 2 and (len(plain) == 1 or is_number(plain[1])) \
                        and '-' not in terms:
                    at = number(plain[1]) if len(plain) == 2 else 0
                    if name != 'lea':
                        self.fields.append((address, origin[plain[0]], at, certain))
                        if name == 'mov' and origin[plain[0]].count('>') < 1:
                            source = f'{origin[plain[0]]}>{at:X}h'
                # jmp [reg*4 + table]: the entries are code.
                if name == 'jmp' and '*4' in inside and is_number(plain[-1]):
                    entry = number(plain[-1]) - base
                    while entry in self.moved and image.executable(entry):
                        branches.append((image.value(entry) - base, certain))
                        entry += 4
            # A value of this size outside the brackets is an address only in
            # the two shared pages; C0000005h is a status.
            inside = memory.group(2) if memory else ''
            for word in re.findall(r'0x[0-9a-f]+', text):
                value = number(word)
                if 0x7ffe0000 <= value < 0x7ffe1000 or 0xffdf0000 <= value < 0xffdf1000 \
                        or word in inside and (0xc0000000 <= value < 0xc0800000 or 0xffdff000 <= value < 0xffe00000):
                    self.addresses.append((address, value, certain))
            if slot and name not in ('call', 'jmp'):
                self.uses[self.slots[slot], 'read'] += 1
            # Immediates the loader moves: callbacks, but strings too.
            for site in range(rva + 1, rva + size - 3):
                if site in self.moved and not (memory and hex(image.value(site))[2:] in memory.group(2)):
                    self.pointer(image.value(site), sure, unsure)
            if name == 'call':
                target = self.slots.get(slot) or self.slots.get(loaded.get(text))
                if target:
                    self.uses[target, 'call'] += 1
                elif is_number(text):
                    callee = number(text) - base
                    target = self.thunk(callee)
                    branches.append((callee, certain))
                for register in VOLATILE:
                    origin.pop(register, None)
                    loaded.pop(register, None)
                if target and target[1] in OBJECTS:
                    origin['eax'] = OBJECTS[target[1]]
            elif name == 'jmp' and slot:
                self.uses[self.slots[slot], 'call'] += 1
            elif name.startswith('j') or name.startswith('loop'):
                if is_number(text):
                    branches.append((number(text) - base, certain))
            elif operands and name not in READ_ONLY:
                changed = [PARTS.get(operands[0], operands[0])]
                if name == 'xchg':
                    changed.append(PARTS.get(operands[1], operands[1]))
                if name in ('mul', 'div', 'idiv') or name == 'imul' and len(operands) == 1:
                    changed = ['eax', 'edx']
                copied = len(operands) == 2 and name == 'mov' and operands[1] in REGISTERS
                held = (origin.get(operands[1]), loaded.get(operands[1])) if copied else (source, slot)
                for register in changed:
                    origin.pop(register, None)
                    loaded.pop(register, None)
                if name == 'mov' and operands[0] in REGISTERS:
                    if held[0]:
                        origin[operands[0]] = held[0]
                    if held[1]:
                        loaded[operands[0]] = held[1]
            elif name in ('cdq', 'cpuid', 'rdtsc'):
                for register in ('edx',) if name == 'cdq' else ('eax', 'ecx', 'edx', 'ebx'):
                    origin.pop(register, None)
                    loaded.pop(register, None)
            if name in ENDS:
                return
            rva += size

    def thunk(self, rva):
        """The import behind a `jmp [slot]` the linker put between."""
        offset = self.image.offset(rva)
        if offset is not None and self.image.data[offset:offset + 2] == b'\xff\x25':
            return self.slots.get(self.image.u32(offset + 2))
        return None


def services(image):
    """{number: (argument bytes, exported names)} of the XP service stubs."""
    names = defaultdict(list)
    for name, rva in image.exports().items():
        names[rva].append(name)
    found = {}
    # mov eax,number / mov edx,7FFE0300h / call [edx] or call edx / ret n
    for match in re.finditer(rb'\xb8(....)\xba\x00\x03\xfe\x7f\xff(?:\x12|\xd2)(?:\xc2(..)|\xc3)', image.data, re.S):
        number_ = struct.unpack('<I', match[1])[0]
        bytes_ = struct.unpack('<H', match[2])[0] if match[2] else 0
        for _, start, _, offset, raw, flags in image.sections:
            if flags & 0x20000000 and offset <= match.start() < offset + raw:
                exported = names.get(start + match.start() - offset, [])
                # NTDLL exports each service as Nt and Zw.
                exported = [n for n in exported if not ('Nt' + n[2:] in exported and n.startswith('Zw'))]
                if number_ not in found or exported:
                    found[number_] = (bytes_, sorted(exported))
    return found


def report(path, kernel=None):
    image = Image(Path(path).read_bytes())
    census = Census(image).run()
    exported = kernel.exports() if kernel else {}
    wanted = []
    for dll, name in sorted(set(census.slots.values())):
        entry = {'dll': dll, 'name': name, 'calls': census.uses[(dll, name), 'call'],
                 'reads': census.uses[(dll, name), 'read']}
        if kernel and dll == 'NTOSKRNL.EXE':
            entry['kind'] = ('missing' if name not in exported
                             else 'function' if kernel.executable(exported[name]) else 'data')
        wanted.append(entry)

    def places(rows, key):
        groups = defaultdict(lambda: {'sure': 0, 'unsure': 0, 'first': None})
        for row in sorted(rows):
            group = groups[key(row)]
            group['sure' if row[-1] else 'unsure'] += 1
            group['first'] = group['first'] or f'{row[0]:08X}'
        return dict(sorted(groups.items()))

    code = sum(size for _, _, size, _, _, flags in image.sections if flags & 0x20000000)
    return {
        'file': Path(path).name.upper(), 'sha256': hashlib.sha256(image.data).hexdigest(),
        'timestamp': f'{image.stamp:08X}', 'base': f'{image.base:08X}', 'image_bytes': image.size,
        'code_bytes': code,
        'followed_sure': sum(size for size, sure in census.seen.values() if sure),
        'followed_unsure': sum(size for size, sure in census.seen.values() if not sure),
        'imports': wanted,
        'privileged': places(census.privileged, lambda r: r[1]),
        'sensitive': places(census.sensitive, lambda r: r[1]),
        'kpcr': places(census.kpcr, lambda r: 'computed' if r[1] is None else f'{r[1]:03X}h'),
        'structures': places(census.fields, lambda r: f'{r[1]}+{r[2]:03X}h'),
        'addresses': places(census.addresses, lambda r: f'{r[1]:08X}'),
        'services': {f'{n:04X}': {'bytes': b, 'names': names}
                     for n, (b, names) in sorted(services(image).items())},
    }


def show(result, limit):
    print(f"\n{result['file']}  sha256 {result['sha256'][:16]}  timestamp {result['timestamp']}  "
          f"base {result['base']}")
    print(f"  code: {result['code_bytes']} bytes, followed {result['followed_sure']} sure "
          f"and {result['followed_unsure']} unsure")
    by_dll = defaultdict(list)
    for entry in result['imports']:
        by_dll[entry['dll']].append(entry)
    for dll, entries in by_dll.items():
        kinds = Counter(entry.get('kind', 'imported') for entry in entries)
        print(f"  imports from {dll}: {len(entries)} (" + ', '.join(f'{n} {k}' for k, n in kinds.items()) + ')')
    for title in ('privileged', 'sensitive', 'kpcr', 'structures', 'addresses'):
        groups = result[title]
        print(f"  {title}: {len(groups)} kinds, {sum(g['sure'] for g in groups.values())} places sure, "
              f"{sum(g['unsure'] for g in groups.values())} unsure")
        ordered = sorted(groups.items(), key=lambda item: (-item[1]['sure'], -item[1]['unsure'], item[0]))
        for name, group in ordered[:limit]:
            print(f"    {name:<32} {group['sure']:>5} sure {group['unsure']:>5} unsure  first {group['first']}")
        if len(ordered) > limit:
            print(f'    ... {len(ordered) - limit} more in the JSON')
    if result['services']:
        print(f"  services: {len(result['services'])}, {min(result['services'])}h to {max(result['services'])}h")


def extract(iso, folder):
    """The system files out of the I386 folder of an XP disc."""
    tool = shutil.which('7z') or shutil.which('7zz')
    if not tool:
        raise SystemExit('--iso needs 7z')
    packed = folder / 'packed'
    wanted = [name for file in SYSTEM_FILES for name in (file, file[:-1] + '_')]
    run = subprocess.run([tool, 'e', '-y', f'-o{packed}', str(iso), *(f'I386/{name}' for name in wanted),
                          *(f'i386/{name.lower()}' for name in wanted)], capture_output=True, text=True)
    files = {path.name.upper(): path for path in packed.glob('*')} if packed.exists() else {}
    if not files:
        raise SystemExit('No I386 system files in this image. 7z said:\n' + (run.stdout + run.stderr)[-600:])
    found = {}
    for file in SYSTEM_FILES:
        if file in files:
            found[file] = files[file]
        elif file[:-1] + '_' in files:
            target = folder / file.split('.')[0]
            subprocess.run([tool, 'e', '-y', f'-o{target}', str(files[file[:-1] + '_'])], capture_output=True)
            unpacked = list(target.glob('*')) if target.exists() else []
            if len(unpacked) == 1:
                found[file] = unpacked[0]
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('files', nargs='*', type=Path)
    parser.add_argument('--iso', type=Path, help='take the system files from an XP disc image')
    parser.add_argument('--kernel', type=Path, help='NTOSKRNL.EXE, to tell functions from data')
    parser.add_argument('--json', type=Path, help='write everything here')
    parser.add_argument('--limit', type=int, default=25, help='lines per list on the screen')
    options = parser.parse_args()
    if not options.files and not options.iso:
        parser.error('name files or give --iso')
    with tempfile.TemporaryDirectory() as temporary:
        files = {path.name.upper(): path for path in options.files}
        if options.iso:
            files = {**extract(options.iso, Path(temporary)), **files}
            missing = [name for name in SYSTEM_FILES if name not in files]
            if missing:
                print('Not found in the image: ' + ', '.join(missing), file=sys.stderr)
        kernel = options.kernel or files.get('NTOSKRNL.EXE')
        kernel = Image(kernel.read_bytes()) if kernel else None
        results = []
        for name, path in files.items():
            if name == 'NTOSKRNL.EXE' and options.iso:
                continue
            try:
                results.append(report(path, kernel))
            except NotPe as error:
                print(f'{name}: {error}', file=sys.stderr)
                continue
            show(results[-1], options.limit)
    if options.json:
        options.json.parent.mkdir(parents=True, exist_ok=True)
        options.json.write_text(json.dumps({'version': 1, 'files': results}, indent=1) + '\n')
    return 0 if results else 1


if __name__ == '__main__':
    sys.exit(main())
