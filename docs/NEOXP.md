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
| 4 | WINLOGON, LSASS, SERVICES, RPC, themes, Explorer | logon and desktop, with the Luna theme |
| 5 | Direct3D, OpenGL, Glide, sound, network | 3DMark05 runs, and Descent 3 with Glide and with OpenGL, and The Chronicles of Riddick: Escape from Butcher Bay with OpenGL, with sound |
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

All 45 checks of the program pass on FEX and on Unicorn: exceptions and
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

## Phase 2

The kernel now has a system half, which all processes share, and starts
Windows XP the way it starts itself:

```sh
build/analysis-venv/bin/python tools/test_nt_system.py            # --trace lists every call
NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_system.py
```

`tools/nt_disk.py` also copies what this needs from the disc, and
`tools/nt_hive.py` makes the first registry of the disc's HIVE*.INF files, as
Setup does.

### Decision: NTOSKRNL.EXE is a library

WIN32K.SYS imports some 370 functions of NTOSKRNL.EXE. Many only compute:
strings, heaps, atoms, bitmaps, security identifiers. The kernel loads the
original file from the user's disc and lets those run as they are. It never
starts it. Each function that touches the state of the system (objects, waits,
memory, processes, devices) has its entry replaced by a gate to a native one.
So have the services under their `Nt` and `Zw` names, which are those of
phase 1. A function that is on neither list stops the run with its name.

How it works:

- Objects are native. One that original code asks for gets a body in the
  system half, with the fields of service pack 3 that WIN32K.SYS reads.
- A native function that calls original code leaves a continuation behind and
  returns. Nothing waits on the host's stack.
- Exceptions of kernel code are dispatched natively, along the chain of
  handlers at the KPCR.
- Ports (LPC), directories and symbolic links of the object manager, process
  creation and the memory of another process are there for SMSS and CSRSS.
- The screen is a native `\Device\Video0` under the original FRAMEBUF.DLL,
  which is one of the drivers the registry of the disc names for VgaSave. It
  has modes from 640 by 480 to 1280 by 1024 in 16 and 32 bits.

### Result: WIN32K.SYS starts and paints

SMSS makes its directories, links and known DLLs and loads WIN32K.SYS. It starts
CSRSS, whose WINSRV brings up the window manager. FRAMEBUF.DLL sets 640 by 480
by 32, and WIN32K.SYS fills the screen with the desktop's color of the disc's
registry, 58 110 165. CSRSS and SMSS then find each other through ports, and
SMSS looks for WINLOGON.EXE. The test hides it, so SMSS ends
with the error Windows ends with, c000021a. That is about 8600 calls in 0.6 s
on FEX and 1.5 s on Unicorn.

Left out, and needed later:

- Nothing but the background is drawn yet: no window, no text, no pointer,
  no input (phase 3).
- A server port cannot give a view of its own section to a client yet.
- Everything runs as the system, and every access is granted.
- `NtNotifyChangeKey` never reports a change.
- Real hive files. The gaps of phase 1 in file views, FPU contexts and keyed
  events are still there.

## Phase 3

Programs of Windows XP start from the disk of the test, and can be used:

```sh
build/analysis-venv/bin/python tools/test_nt_gui.py            # or the name of a case: notepad, cmd, ...
NEO98_CPU=unicorn build/analysis-venv/bin/python tools/test_nt_gui.py
```

There is no logon yet. `tools/nt_logon.c` stands in for WINLOGON.EXE: it makes
the window station and the desktops and starts the program the registry names
as Userinit. `nt-run --userinit PROGRAM` names another one, and `--script FILE`
types, moves the mouse, clicks and saves pictures at given times.

How it works:

- The keyboard and the mouse are native devices under the names of the class
  drivers, which WIN32K.SYS opens and reads itself.
- WIN32K.SYS is told of every process and thread with windows, and of its end.
  Only the thread itself can run that code, so one that is to end is woken and
  leaves when it stands in user mode. Ports it registered get
  LPC_CLIENT_DIED, by which CSRSS lets go of it.
- The console is the original one, in WINSRV.DLL inside CSRSS.
- A stack grows inside the fault hook, in the middle of the instruction. To
  stop there and start the instruction anew is wrong on FEX: at a fault the
  registers need not hold yet what earlier instructions of the block did. After
  `sub esp, eax; push ebx` a function lost its frame that way.

### Result: Notepad, Calculator, Minesweeper and CMD work

Drawn by the original USER32, GDI32 and WIN32K.SYS, with text, menus and the
pointer. CMD lists folders, writes files, hands a redirected file to a child
and starts Notepad. The demo of The Incredible Machine 3 starts from CMD and
answers to clicks up to its main menu; no puzzle was played, and it has no
sound. The checks pass on FEX and on Unicorn, on macOS.

Left out, and needed later:

- Linux. Nothing of NeoXP was run there yet. On ARM64 it has the same two
  engines. On x64 neither is built, the tests are skipped, and NeoXP has no
  engine for kernel code.
- The themed look. The theme service comes with phase 4; until then windows
  have the classic look.
- Pipes, so `dir | more` does not work.
- No service control manager: programs that ask for it are told it is absent.
- The registers at a fault that a program handles and resumes from, on FEX
  (see above).
- The gaps of phase 1 and 2 in file views, security, hive files,
  `NtNotifyChangeKey`, server views and FPU contexts.

## Phase 4

The original Setup installs Windows XP, and the installed Windows is used in a
window:

```sh
python tools/nt_textmode.py --iso XP.iso                       # lays out the disk, build/xp-setup/c
build/analysis-venv/bin/python tools/nt_install.py --key-file FILE --accept-eula --name NAME --computer NAME --time-zone 85 --blank-password
build/analysis-venv/bin/python tools/nt_window.py --disk build/xp-setup/c
build/analysis-venv/bin/python tools/test_nt_desktop.py --disk FOLDER
```

Whoever installs brings a disc and a product key. The key goes from the file to
the answers on the installed disk and is not shown. Activation is left to
Windows: nothing here changes or answers for it. The first start goes through
the welcome wizard; the test needs a disk on which that is done.

How it works:

- The text mode half of Setup is `tools/nt_textmode.py`. It reads TXTSETUP.SIF
  for the files, the folders, the language and the keyboard. The graphical half
  is the original SETUP.EXE.
- WINLOGON, LSASS, SERVICES, RPC, DCOM, the theme service and Explorer are the
  original ones. The kernel has tokens and reads access lists, as RPCSS does not
  let anybody in on a made-up answer.
- The turn of a thread ends after 15 ms as well as after its blocks: one that
  only calls the system would never let another run.
- An ended process gives back its processor and its memory. Setup starts
  well over a hundred of them, more than there are processors to hand out.
- Hidden, system and read-only are kept in the extended attribute
  `user.neoxp.attributes` of the host's file.
- The window runs in the first thread of the host and the kernel in another.
  They share a queue of input and the memory of the screen.
- FEX patch 0021 decodes opcode 82h, an alias of 80h. Patch 0022 keeps loads
  whose value nobody uses, because they may fault, and `faultload` in
  `tools/build_unicorn_host.py` does the same for Unicorn.

### Result: the desktop with Luna

Setup takes about 5 minutes on an Apple silicon Mac, a start to the desktop 35
to 40 seconds. 3D Pinball can be played, and Turn Off Computer ends the machine.
The desktop test passes on FEX; the tests of the phases before it pass on FEX
and on Unicorn.

Of 12 seconds of the start, the main thread was asleep for 16 %, and choosing
and waking threads took about 2 %. The rest goes mostly to translating code and
to signals of the host (17 %). Threads of the host for each thread of Windows
would therefore not make the start faster; fewer signals and translated code
that is kept between starts would.

Left out, and needed later:

- Linux. Nothing was run there yet, and on x64 there is still no engine for
  kernel code (see phase 3).
- Setup cannot prepare the network.
- `NtLoadDriver`. Nobody is told of changes in folders or keys, so Explorer does
  not show new files by itself.
- Access lists are read where a service asks for a check. The kernel's own
  objects, files and keys are still open to everybody.
- The window sends the keys of an American keyboard.
- Priorities of threads.

## Phase 5, begun: sound and network

```sh
build/analysis-venv/bin/python tools/test_nt_gui.py sound
build/analysis-venv/bin/python tools/test_nt_network.py [--disk FOLDER]
```

`nt-run --sound FILE.WAV` keeps the first two minutes of what is heard.

Sound:

- WINMM.DLL is the original one. Under it is a driver of our own, NEOSOUND.DRV
  (`tools/nt_sound_driver.c`), which `tools/nt_window.py` puts on the disk. The
  kernel names it in the registry when it is there.
- `\Device\NeoSound` (`src/nt/nt_sound.cpp`) hands waves and notes to the mixer
  and the synthesizer Neo98 has too.

Network:

- WS2_32.DLL, MSWSOCK.DLL, DNSAPI.DLL, IPHLPAPI.DLL and PING.EXE are the
  original ones. `src/nt/nt_net.cpp` stands in for AFD.SYS and TCPIP.SYS over
  the host's sockets (`tools/host_net.h`).
- The card has the address of the host's. Names go to 10.0.2.3, which is the
  host's resolver.
- What Windows listens on is reached from this host only. This Windows gets no
  security updates. A port the host does not give, such as those below 1024,
  becomes another one there; programs inside Windows still see the one they
  asked for. Programs in Windows do reach what listens on 127.0.0.1 of the host.

Devices:

- `src/nt/nt_devices.cpp` describes what NeoXP gives to Windows: screen, sound,
  network, disk, keyboard, mouse and processor. Device Manager and SETUPAPI.DLL
  list them, and IPCONFIG.EXE shows the card. No chip and no bus is imitated. The list is made at each start and
  is not written to the disk.
- `tools/test_nt_devices.py` checks it through the original SETUPAPI.DLL.

The socket test passes on FEX and on Unicorn, and so does the sound test. Windows
plays its startup sound, 3D Pinball is heard, `ping google.com` is answered and
Internet Explorer 6 shows http://example.com. All of it on macOS only.

Threads:

- Each process of Windows is a thread of the host (`src/nt/nt_threads.cpp`), and
  the host shares out its processors: programs run side by side. The threads of
  one process take turns on its host thread, 15 ms at most, as on a machine
  with one processor, which is what Windows sees. A thread whose wait ends from
  outside of the process goes first. The kernel, WIN32K.SYS included, has one
  lock.
- Work on files and the registry gives the turn away, as a thread does that
  waits for a real disk. LSASS relies on it: it makes a thread, saves its keys,
  and counts on what the thread did in the meantime. Without that the system
  shut down at two of nine starts.
- It used to be a host thread for each thread of Windows. Then FEX has to keep
  the order in which an x86 shows the stores of a thread to others, which took a
  fifth of the pictures of Quake III, and programs written for one processor met
  races: 3DMark03 hung or crashed at every second start. A program that computes
  on several threads gains nothing from more processors now.
- Memory that processes share is not kept in that order. Programs guard it with
  objects of the kernel as a rule.
- The x87 computes with doubles until a program asks for 64 bits of precision,
  which takes many times as long. It goes back when no thread of the process
  needs them any more (`X87ReturnAllToDoubles`, `tools/host_fex_cpu.cpp`).
- `--one-thread` lets all threads take turns on one host thread, and Windows
  sees one processor. Unicorn always runs that way. It is there for old games
  and to compare.
- On an M2 Pro, `timedemo` of the Quake III demo gives 429 to 455 pictures a
  second instead of 324 to 341, as many as on Windows 98 with Neo98.
- While programs wait for the network the host tells when a socket is ready.
  With `--one-thread` the kernel looks every 5 ms.
- `tools/test_cpu_threads.py` checks the engine, and the cases `parallel` and
  `one-thread` of `tools/test_nt_gui.py` the kernel.

DirectX:

- DirectDraw: the original DXG.SYS over FRAMEBUF.DLL, to which the kernel adds the
  functions of a driver with DirectDraw (`src/nt/nt_display.cpp`). There are
  128 MB of video memory; a flip moves the place the picture starts at, 60 times
  a second. Blits are done by DirectDraw itself, on the processor.
- Direct3D 7, 8 and 9: the driver is the one of Neo98. The blocks of a call are the
  same in both systems and only the records of the surfaces differ, so the code is
  shared (`src/direct3d_hal.inc`) and `src/nt/nt_direct3d.cpp` keeps a record in the
  form of Windows 98 for each surface of DXG.SYS. The GPU draws (Metal);
  `NEO98_GPU=none` leaves Direct3D out, and `NEOXP_TRACE_D3D=1` logs its calls. With
  Direct3D on, the driver does the blits too.
- Compressed textures in system memory are described by the bytes of a row of
  blocks and the number of such rows, those in video memory by their points.
  Direct3D 9 copies the levels below 4x4 out of surfaces of a whole block
  (`tools/nt_mip_levels.c`).
- A picture comes from the GPU to memory only if the monitor gets to show it: the
  first one after each blank, and the last one when a program stops. A program
  that does not wait for the blank draws the others for nobody. One that waits
  has each of its pictures copied.
- On a Mac with Apple Silicon one of 16 bits goes to the window as the GPU has it,
  and is written to video memory, as 5-6-5, only when somebody locks it or the
  flips stop for three blanks. What GDI draws on it in that time is lost.
- DirectX 8 and 9 look for DDCAPS2_FLIPNOVSYNC in the capabilities of Direct3D. A
  program that does not want to wait for the blank need not; `HalFlip` of Windows
  98 always waits.
- 3DMark2000 and 3DMark03 run all their tests, and the pictures look like those on
  Windows 98.
- 3DMark05 runs its three games and both CPU tests. Its look at the hardware asks
  WMI, which needs a repository made by Setup: a Windows installed on a NeoXP
  before it told of the page file has an almost empty one. To make it again, move
  `system32\wbem\Repository` away and run MOFCOMP.EXE on the files of
  `system32\wbem`.
  It shows the processor and the system, but no name for the graphics card.
- The ramp of the monitor (`SetDeviceGammaRamp`) is put on the picture on its way to
  the window; the memory of the screen does not have it.
- DirectSound, DirectInput and DirectShow are the original ones and need nothing
  of their own. `tools/test_nt_directx.py` plays a tone, reads keys and the
  mouse, plays a WAV, `clock.avi` and a WMA, and flips and blits with
  DirectDraw. With one thread it can fail on a busy machine: the tone breaks. It needs an installed Windows.

OpenGL:

- OPENGL32.DLL is the original one. The display driver names an installable client
  driver (`DrvEscape`), the registry its file, and NEOGL32.DLL
  (`tools/nt_opengl_driver.cpp`) is loaded into the program. `tools/nt_window.py` puts
  it on the disk, like the driver for sound.
- That one draws nothing. Calls that need no answer wait in a list of the thread, and
  the next one that does takes them along to `\Device\NeoOpenGL`
  (`src/nt/nt_opengl.cpp`), where they end in the contexts of Neo98
  (`src/opengl_context.cpp`): OpenGL 1.1 with multitexture, compiled vertex arrays
  and packed pixels.
- A window gets its picture through GDI, so windows above it stay. One that covers the
  screen, without a pointer, writes to the screen itself, and then pictures the
  monitor never shows stay with the GPU.
- There is one picture for each blank of the screen. `NEO98_UNCAPPED=1` leaves the
  wait out, and `NEO98_NO_OPENGL=1` the driver: programs then get the software of
  OPENGL32.DLL.
- The demo of Quake III Arena runs in a window and on the whole screen.

Glide:

- GLIDE2X.DLL (`tools/nt_glide_driver.cpp`) is ours, as the driver of a 3dfx card was
  the vendor's, and `tools/nt_window.py` puts it on the disk. Calls that only change
  the state or draw wait in a list with their vertices; the next one that answers
  takes them along to `\Device\NeoGlide` (`src/nt/nt_glide.cpp`), where they end in
  the card of Neo98 (`src/glide_context.cpp`).
- The card takes the whole screen in a mode of 16 bits, from 320 by 200 to 1280 by
  1024 points.
- `NEO98_UNCAPPED=1` leaves out the wait for the blank, and `NEO98_NO_GLIDE=1` the
  card: programs then do not find it.
- The second demo of Descent 3 runs.

Left out, and needed later:

- Recording, the volume control of the tray (there is no mixer device), and the
  instruments of GM.DLS: notes are played by the plain voices of Neo98.
- DirectSound mixes about 250 ms ahead, as it does over any driver of WINMM.DLL.
- OpenGL: the extensions newer games ask for (compressed textures, cube maps, vertex
  buffers, programs for vertices and fragments), which Riddick needs, and
  `WGL_EXT_swap_control`.
- Glide: 1600 by 1200 points, pictures larger than the mode
  (`NEO98_GLIDE_SCALE`), and programs that bring a GLIDE2X.DLL of their own, which
  Windows XP finds first.
- Overlays and video ports of DirectDraw; shader model 3 of Direct3D.
- Joysticks, and recording through DirectShow.
- AcceptEx, multicast, raw sockets, IPv6, NetBIOS and shared folders.
  Internet Explorer 6 knows none of today's encryption, so most https pages will
  not open.
- While a program plays sound, the kernel looks every 5 ms.
- No device can be added, removed or disabled, and programs that look for a
  card by its PCI number find none.
- Only one thread at a time is in the kernel. Drawing and windows do not get
  faster with more processors.
- Linux on ARM64 is not safe yet. On a Raspberry Pi 5 with Vulkan the desktop,
  Quake III and Descent 3 run, but 2 of about 55 starts crashed, and with a host
  thread for each process Quake III ended without a result twice. With
  `NEOXP_ONE_THREAD=1` it is stable.
- With a host that has far too much to do the start can fail (WINLOGON ends with
  status 1), and `tools/test_nt_system.py` hung once in more than 800 starts. The
  reasons are not known.
