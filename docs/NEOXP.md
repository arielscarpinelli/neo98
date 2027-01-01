# Windows XP on Neo98

An experiment on the branch `neoxp`: run the programs and the desktop of
Windows XP Professional SP3 (32 bits) the way Neo98 runs those of Windows 98,
without a virtual PC.

## Where the edge is

Neo98 replaces KERNEL32, USER32, GDI32, ADVAPI32 and WINMM. On Windows XP
those DLLs are thin: windows and drawing live in WIN32K.SYS, and everything
else goes through NTDLL to the kernel. So the edge lies lower:

| Part | Whose |
| --- | --- |
| Programs, the shell, USER32, GDI32, KERNEL32, NTDLL | the original |
| CSRSS, WINLOGON, LSASS, SERVICES | the original |
| WIN32K.SYS | the original, if phase 0 finds its edge clean |
| What WIN32K.SYS and NTDLL ask of NTOSKRNL: memory, objects, threads, files, registry, LPC | NeoXP's own, in `src/nt/` |
| Display, sound and network below the drivers' interfaces | NeoXP's own, on what Neo98 has |

Kernel mode is a convention here. WIN32K.SYS is x86 code at the upper end of
the address space; its imports lead to gates, as those of a Windows 98 program
do. The processor guards nothing between the two modes.

The sources are the public documentation, ReactOS (each file with its own
licence) and measurements on an installed Windows. Leaked source code of
Microsoft is not used. Activation is not bypassed.

## Phases

| Phase | Work | Done when |
| --- | --- | --- |
| 0 | What WIN32K.SYS asks for; kernel code on FEX | the list is there and nothing blocks |
| 1 | Services, memory, objects, threads, exceptions, files, registry | a program that uses NTDLL alone runs and ends |
| 2 | LPC, SMSS, CSRSS, WIN32K.SYS, a frame buffer | WIN32K.SYS starts and draws |
| 3 | Input, fonts, child processes, console | Notepad and CMD can be used |
| 4 | WINLOGON, LSASS, SERVICES, RPC, Explorer | logon and desktop |
| 5 | Direct3D, sound, network | a 3D game with sound |
| 6 | Setup, seamless mode, packages | an app to install |

Two games are the yardsticks:

- The Even More Incredible Machine (TEMIM.EXE), a 16-bit program for Windows
  3.x that imports KERNEL, USER and GDI alone. It is the goal for 16-bit
  programs, which come after phase 4: the original NTVDM and its Windows on
  Windows layer, with Unicorn for the 16-bit code.
- The demo of The Incredible Machine 3 (TIMDEMO.EXE), a 32-bit program that
  needs no setup. It is a step on the way, for phase 3.

If phase 0 or phase 2 fails, the plan changes before anything is built on it.

## Phase 0

`tools/nt_census.py` reads the system files of a disc and lists the imports,
the privileged instructions, and the fields of kernel objects the code reads
without an exported function. The last list decides whether WIN32K.SYS can
stay the original. `tools/test_nt_census.py` checks the tool.

```sh
python3 tools/nt_census.py --iso XP.iso --json build/nt-census.json
```

`tools/test_nt_kernel_cpu.py` runs the patterns of kernel code on FEX or
Unicorn: a service call, FS between the TEB and the processor control region,
gates, a callback into user mode, session pages shared by two processes and a
fault inside the kernel. It also reports what the engine does with privileged
instructions.

### Result: WIN32K.SYS stays the original

Measured on the English disc of Windows XP Professional SP3. 92 percent of the
code of WIN32K.SYS was followed.

| Question | Answer |
| --- | --- |
| Imports from the kernel | 376: 357 functions and 19 data. ReactOS has an entry for all but one (`SeTokenIsWriteRestricted`), though an entry need not be complete |
| Other imports | 3 from HAL, 9 from WATCHDOG, 1 from DXAPI |
| Fields of threads and processes read past the functions | none found, neither on the answers of `PsGetCurrentThread` and its like nor on the registers handed to 424 calls that take a thread or a process |
| Privileged instructions | none in code that was surely code; the 8 doubtful places lie among tables |
| FS | offsets 0 (the exception list) and 18h only |
| Fixed addresses | the shared user data, at 7FFE0000h and FFDF0000h |
| The alternative | 649 different services of WIN32K.SYS are called by USER32, GDI32 and WINSRV |

NTDLL calls 284 services of the kernel.

The patterns of kernel code run on FEX and on Unicorn. FEX stops at privileged
instructions; Unicorn carries them out.

Not measured: what it costs that FEX translates WIN32K.SYS again for each
process. A pointer kept in memory and read later is beyond what the census
sees, so a field read that way would show itself in phase 2.

## Phase 1

`src/nt` is the kernel. It maps the original NTDLL.DLL and a program, makes
the process environment block, the thread blocks and the shared user data, and
starts the first thread where Windows starts it, at NTDLL's APC dispatcher.
From there on NTDLL does the work: heap, loader, critical sections, and the
search for an exception handler.

```sh
python3 tools/nt_disk.py --iso XP.iso
build/analysis-venv/bin/python tools/test_nt_probe.py            # --trace lists every service call
NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_probe.py
```

The first command copies NTDLL and the code pages from the user's disc to
`build/xp-files/c`, the drive C: of the test. The second builds
`tools/nt_probe.c`, a program that imports from NTDLL alone, and runs it.

How it works:

- The numbers of the services are read from the stubs of the NTDLL that runs,
  and the kernel binds its functions to them by name. A service that is not
  there is logged by name and answers `STATUS_NOT_IMPLEMENTED`.
- Shared user data names `KiIntSystemCall` (INT 2Eh) as the way into the
  kernel, because FEX refuses SYSENTER.
- No guest thread waits on the host's stack. A run of the processor ends at
  a service call, a fault or the end of the time slice, and a thread that
  waits is a set of registers and a state.

### Result: the original NTDLL runs

All 40 checks of the program pass on FEX and on Unicorn: exceptions and
unwinding, heaps, page rights, a growing stack, threads, events, semaphores,
mutants, APCs, files, sections and the registry. A run is some 60000 service
calls in less than half a second on FEX.

Left out, and needed later:

- The kernel holds one process. Ports, child processes and the directories of
  the object manager come with phase 2.
- The registry lives in memory only and has no hive files.
- A view of a file is a copy: what is written into it does not reach the file.
- There is no security: every access is granted. The context of an exception
  carries the general registers, not those of the FPU and SSE.
- Waits on keyed events, and the priorities of threads.
