; SPDX-License-Identifier: GPL-2.0-or-later
; A small driver with one of everything tools/nt_census.py looks for.
; nasm -f bin: the file layout equals the memory layout.
bits 32
BASE equ 0x10000
org BASE
%define RVA(x) ((x) - BASE)
    dw 'MZ'
    times 58 db 0
    dd RVA(pe)
pe: dd 'PE'
    dw 0x14c, 2
    dd 0x12345678, 0, 0
    dw sections - optional, 0x102
optional:
    dw 0x10b, 0
    dd 0, 0, 0, RVA(entry), 0, 0, BASE, 0x200, 0x200
    dd 0, 0, 0, 0, RVA(end), 0x200, 0
    dw 1, 0
    dd 0, 0, 0, 0, 0, 16
    dd RVA(exports), exports_end - exports, RVA(imports), 40
    dd 0, 0, 0, 0, 0, 0
    dd RVA(relocations), relocations_end - relocations
    times 20 dd 0
sections:
    db '.text', 0, 0, 0
    dd text_end - text, RVA(text), text_end - text, RVA(text), 0, 0, 0, 0x60000020
    db '.data', 0, 0, 0
    dd end - data, RVA(data), end - data, RVA(data), 0, 0, 0, 0xc0000040
align 0x200
text:
entry:
    mov edi, edi
    push ebp
    db 0x8b, 0xec                ; mov ebp, esp as the compiler writes it
    mov eax, [fs:0x124]
    mov ecx, [eax + 0x44]        ; thread+044h
    mov edx, [ecx + 0x84]        ; thread>44h+084h
    call [slot_process]
    mov esi, eax
    test byte [esi + 0x248], 1   ; process+248h
    mov edi, [slot_pool]
    push 0
    call edi
    push 1
    call edi
    call thunk
    mov eax, [0xffdf0320]
    mov dword [esp + 4], 0xc0000001 ; a status, no address
    cli
    sti
    movzx eax, al
    cmp eax, 1
    ja case_out
r1: jmp [eax * 4 + table]
case_one:
    mov cr0, eax
case_out:
r2: push callback
    call [slot_process]
    mov eax, [eax + 8]           ; process+008h
    pop ebp
    ret
table:
r3: dd case_one
r4: dd case_out
thunk:
    jmp [slot_data]
callback:
    push ebp
    db 0x8b, 0xec                ; mov ebp, esp as the compiler writes it
    in al, dx
    pop ebp
    ret 4
constant:                        ; data between functions, never code
    db 0xfa, 0xf4, 0xfa, 0xf4
pointed:                         ; reached by a pointer without a prologue
    hlt
service:
    mov eax, 0x1005
    mov edx, 0x7ffe0300
    call [edx]
    ret 8
text_end:
align 0x200
data:
r5: dd pointed
imports:
    dd RVA(names), 0, 0, RVA(dll), RVA(slots)
    times 5 dd 0
names: dd RVA(n1), RVA(n2), RVA(n3), 0
slots:
slot_process: dd RVA(n1)
slot_pool: dd RVA(n2)
slot_data: dd RVA(n3)
    dd 0
dll: db 'ntoskrnl.exe', 0
n1: db 0, 0, 'PsGetCurrentProcess', 0
n2: db 0, 0, 'ExAllocatePool', 0
n3: db 0, 0, 'DbgPrint', 0
align 4
exports:
    dd 0, 0, 0, RVA(dll), 1, 1, 1, RVA(functions), RVA(export_names), RVA(ordinals)
functions: dd RVA(service)
export_names: dd RVA(service_name)
ordinals: dw 0
service_name: db 'NtUserFixture', 0
exports_end:
align 4
relocations:
    dd 0, relocations_end - relocations
    dw 0x3000 + RVA(r1) + 3, 0x3000 + RVA(r2) + 1, 0x3000 + RVA(r3), 0x3000 + RVA(r4), 0x3000 + RVA(r5), 0
relocations_end:
align 0x200
end:
