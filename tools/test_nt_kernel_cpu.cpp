// SPDX-License-Identifier: GPL-2.0-or-later
// The processor patterns original kernel-mode code of Windows XP needs, in
// the address space WIN32K.SYS expects, with a host in the place of NTOSKRNL
// (docs/NEOXP.md): a service call through the stub of the shared user data,
// FS moved from the TEB to the processor control region, calls through an
// import table to gates, a callback into user mode out of a service, session
// pages two processes share, and a fault on a user pointer inside the kernel.
// The last part only reports what an engine does with privileged
// instructions. Run by tools/test_nt_kernel_cpu.py.
#include "../src/x86_cpu.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
using X86::CpuError;
using X86::Prot;
using X86::Reg;
#define CHECK(condition) \
    do \
    { \
        if (!(condition)) \
        { \
            printf("NT KERNEL CPU FAILED line %d: %s\n", __LINE__, #condition); \
            exit(1); \
        } \
    } while (0)
static void okay(unsigned error) { CHECK(error == CpuError::Ok); }

static constexpr unsigned UserCode = 0x00400000, UserData = 0x00410000, UserStack = 0x00130000, Teb = 0x7ffdc000,
                          SharedData = 0x7ffe0000, Gdt = 0x80038000, Gates = 0x80400000, Session = 0xbf800000,
                          KernelStack = 0xf8a00000, Pcr = 0xffdfc000, Kpcr = Pcr + 0x3000, Block = 0x4000;
static constexpr unsigned Service = Session + 0x100, Patched = Session + 0x200, Probe = Session + 0x300,
                          Imports = Session + 0x2000, Counter = Session + 0x3000;
static constexpr unsigned GateAllocate = Gates + 0x10, GateCallback = Gates + 0x20, GateExit = Gates + 0x30,
                          GateReturn = Gates + 0x40;
static constexpr unsigned Callback = UserCode + 0x200, Stub = UserCode + 0x100;
static constexpr unsigned TebSelector = 0x3b, PcrSelector = 0x30;

struct Process
{
    X86::Cpu *cpu = nullptr;
    unsigned service = 0, argument = 0, user_eip = 0, user_esp = 0;
    unsigned allocations = 0, callbacks = 0, fault_address = 0, fault_eip = 0, interrupt = 0;
    bool entered = false;
};
static unsigned Get(X86::Cpu &cpu, int reg)
{
    unsigned value = 0;
    okay(cpu.Get(reg, value));
    return value;
}
static unsigned Load(X86::Cpu &cpu, unsigned address)
{
    unsigned value = 0;
    okay(cpu.Read(address, &value, 4));
    return value;
}
static void Store(X86::Cpu &cpu, unsigned address, unsigned value) { okay(cpu.Write(address, &value, 4)); }
static void Code(X86::Cpu &cpu, unsigned address, std::initializer_list<unsigned char> bytes)
{
    okay(cpu.Write(address, bytes.begin(), unsigned(bytes.size())));
    okay(cpu.InvalidateCode(address & ~0xfffu, 0x1000));
}
static void Interrupt(X86::Cpu &cpu, unsigned number, void *context)
{
    auto &process = *static_cast<Process *>(context);
    process.interrupt = number;
    if (number == 0x2e)
    {
        process.entered = true;
        process.service = Get(cpu, Reg::Eax);
        // The stub passes its stack pointer: two return addresses, then the arguments.
        process.argument = Load(cpu, Get(cpu, Reg::Edx) + 8);
    }
    cpu.Stop();
}
static bool Fault(X86::Cpu &cpu, unsigned, unsigned address, unsigned, void *context)
{
    auto &process = *static_cast<Process *>(context);
    process.fault_address = address;
    process.fault_eip = Get(cpu, Reg::Eip);
    return false;
}
static void Gate(X86::Cpu &cpu, unsigned address, void *context)
{
    auto &process = *static_cast<Process *>(context);
    if (address == GateAllocate)
    {
        CHECK(Get(cpu, Reg::Fs) == PcrSelector);
        CHECK(Load(cpu, Get(cpu, Reg::Esp) + 4) == 0x77);
        ++process.allocations;
        okay(cpu.Set(Reg::Eax, 0xe1000000));
    }
    else if (address == GateCallback)
    {
        // What KeUserModeCallback does: user code on the user stack, with the
        // kernel frames of the service waiting below.
        X86::CpuContext *saved = nullptr;
        okay(cpu.NewContext(saved));
        okay(cpu.Save(saved));
        const unsigned stack = process.user_esp - 0x100;
        Store(cpu, stack, GateReturn);
        okay(cpu.Set(Reg::Esp, stack));
        okay(cpu.Set(Reg::Fs, TebSelector));
        okay(cpu.Run(Callback, GateReturn));
        CHECK(Get(cpu, Reg::Eip) == GateReturn);
        const unsigned answer = Get(cpu, Reg::Eax);
        okay(cpu.Restore(saved));
        cpu.FreeContext(saved);
        ++process.callbacks;
        okay(cpu.Set(Reg::Eax, answer));
    }
}
static void Start(Process &process, void *session)
{
    okay(X86::CreateCpu(X86::ProcessCpuBackend(), process.cpu));
    X86::Cpu &cpu = *process.cpu;
    okay(cpu.SetInterruptHook(Interrupt, &process));
    okay(cpu.SetFaultHook(Fault, &process));
    okay(cpu.SetGateHook(Gates, Gates + 0xfff, Gate, &process));
    for (unsigned address : {UserCode, Gates})
        okay(cpu.Map(address, Block, Prot::All));
    for (unsigned address : {UserData, UserStack, Teb, SharedData, Gdt, KernelStack, Pcr})
        okay(cpu.Map(address, Block, Prot::Read | Prot::Write));
    okay(cpu.MapHost(Session, Block, Prot::All, session));
    // The selectors of Windows XP. Every segment is flat; code runs at one
    // privilege level, since the host and not the processor guards the edge.
    auto segment = [](unsigned base, unsigned access) {
        return 0x00c000000000ffffull | (unsigned long long)(0xf0000) << 32 | (unsigned long long)access << 40 |
               (unsigned long long)(base & 0xffffff) << 16 | (unsigned long long)(base >> 24) << 56;
    };
    const unsigned long long table[] = {0, segment(0, 0x9a), segment(0, 0x92), segment(0, 0xfa), segment(0, 0xf2),
                                        0, segment(Kpcr, 0x92), segment(Teb, 0xf2)};
    okay(cpu.Write(Gdt, table, sizeof table));
    X86::DescriptorTable gdt;
    gdt.base = Gdt;
    gdt.limit = sizeof table - 1;
    okay(cpu.SetWide(Reg::Gdtr, &gdt));
    okay(cpu.Set(Reg::Cr0, 1));
    okay(cpu.Set(Reg::Cs, 8));
    okay(cpu.Set(Reg::Ss, 0x10));
    for (int reg : {Reg::Ds, Reg::Es})
        okay(cpu.Set(reg, 0x23));
    okay(cpu.Set(Reg::Fs, TebSelector));
    // The gates return the way their functions do.
    Code(cpu, GateAllocate, {0xc2, 4, 0});
    Code(cpu, GateCallback, {0xc3});
    Code(cpu, GateExit, {0xc3});
    Code(cpu, GateReturn, {0xc3});
    Store(cpu, Teb + 0x18, Teb);
    Store(cpu, Kpcr + 0x124, Kpcr + 0x200);          // the current thread
    Store(cpu, Kpcr + 0x200 + 0x44, 0x81234000);     // its process
    Store(cpu, SharedData + 0x300, UserCode + 0x180);
    Code(cpu, UserCode, {0x68, 0x34, 0x12, 0, 0,     // push 1234h
                         0xe8, 0xf6, 0, 0, 0,        // call Stub
                         0xa3, 0, 0, 0x41, 0,        // mov [UserData],eax
                         0x64, 0xa1, 0x18, 0, 0, 0,  // mov eax,fs:[18h]
                         0x90});
    Code(cpu, Stub, {0xb8, 5, 0x10, 0, 0,            // mov eax,1005h
                     0xba, 0, 3, 0xfe, 0x7f,         // mov edx,7FFE0300h
                     0xff, 0x12,                     // call [edx]
                     0xc2, 4, 0});                   // ret 4
    Code(cpu, UserCode + 0x180, {0x8b, 0xd4,         // mov edx,esp
                                 0xcd, 0x2e,         // int 2Eh
                                 0xc3});
    Code(cpu, Callback, {0x64, 0xa1, 0x18, 0, 0, 0,  // mov eax,fs:[18h]
                         0x83, 0xc0, 0x07,           // add eax,7
                         0xc3});
}
static void Serve(Process &process)
{
    X86::Cpu &cpu = *process.cpu;
    process.user_eip = Get(cpu, Reg::Eip);
    process.user_esp = Get(cpu, Reg::Esp);
    const unsigned stack = KernelStack + Block - 0x100;
    Store(cpu, stack, GateExit);
    Store(cpu, stack + 4, process.argument);
    okay(cpu.Set(Reg::Esp, stack));
    okay(cpu.Set(Reg::Fs, PcrSelector));
    okay(cpu.Run(Service, GateExit));
    CHECK(Get(cpu, Reg::Eip) == GateExit);
    CHECK(Get(cpu, Reg::Esp) == stack + 8);
    okay(cpu.Set(Reg::Esp, process.user_esp));
    okay(cpu.Set(Reg::Fs, TebSelector));
}
static void RoundTrip(Process &process, unsigned count)
{
    X86::Cpu &cpu = *process.cpu;
    process.entered = false;
    okay(cpu.Set(Reg::Esp, UserStack + 0x3000));
    const unsigned end = UserCode + 21;
    okay(cpu.Run(UserCode, end));
    CHECK(process.entered && process.service == 0x1005 && process.argument == 0x1234);
    CHECK(Get(cpu, Reg::Eip) == UserCode + 0x184);
    Serve(process);
    okay(cpu.Run(process.user_eip, end));
    CHECK(Get(cpu, Reg::Eip) == end && Get(cpu, Reg::Esp) == UserStack + 0x3000);
    // process of the thread + argument + the callback's answer
    CHECK(Load(cpu, UserData) == 0x81234000u + 0x1234 + Teb + 7);
    CHECK(Get(cpu, Reg::Eax) == Teb);
    CHECK(Load(cpu, Counter) == count);
}
static void Privileged(Process &process)
{
    struct Row
    {
        const char *name;
        unsigned char bytes[3];
        unsigned size;
    };
    const Row rows[] = {{"cli", {0xfa}, 1}, {"sti", {0xfb}, 1}, {"hlt", {0xf4}, 1},
                        {"in al,dx", {0xec}, 1}, {"out dx,al", {0xee}, 1}, {"mov eax,cr0", {0x0f, 0x20, 0xc0}, 3},
                        {"mov cr0,eax", {0x0f, 0x22, 0xc0}, 3}, {"mov eax,cr3", {0x0f, 0x20, 0xd8}, 3},
                        {"clts", {0x0f, 0x06}, 2}, {"rdmsr", {0x0f, 0x32}, 2}, {"invlpg [eax]", {0x0f, 0x01, 0x38}, 3},
                        {"wbinvd", {0x0f, 0x09}, 2}, {"sysenter", {0x0f, 0x34}, 2}, {"pushfd", {0x9c}, 1}};
    X86::Cpu &cpu = *process.cpu;
    for (const Row &row : rows)
    {
        unsigned char code[16];
        memset(code, 0x90, sizeof code);
        memcpy(code, row.bytes, row.size);
        okay(cpu.Write(Probe, code, sizeof code));
        okay(cpu.InvalidateCode(Session, 0x1000));
        okay(cpu.Set(Reg::Esp, KernelStack + 0x2000));
        okay(cpu.Set(Reg::Eax, 1));
        okay(cpu.Set(Reg::Edx, 0x3da));
        process.interrupt = 0;
        const unsigned error = cpu.Run(Probe, Probe + 8);
        const unsigned eip = Get(cpu, Reg::Eip);
        printf("  %-14s %s error=%u interrupt=%u eip=+%d\n", row.name, eip == Probe + 8 ? "ran    " : "stopped", error,
               process.interrupt, int(eip - Probe));
    }
}
int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    void *session = aligned_alloc(0x10000, 0x10000);
    memset(session, 0, 0x10000);
    Process first, second;
    Start(first, session);
    Start(second, session);
    X86::Cpu &cpu = *first.cpu;
    // Written once: the other process has the same bytes.
    Store(cpu, Imports, GateAllocate);
    Store(cpu, Imports + 4, GateCallback);
    Code(cpu, Service, {0x56,                                // push esi
                        0x64, 0xa1, 0x24, 1, 0, 0,           // mov eax,fs:[124h]
                        0x8b, 0x70, 0x44,                    // mov esi,[eax+44h]
                        0x03, 0x74, 0x24, 8,                 // add esi,[esp+8]
                        0x6a, 0x77,                          // push 77h
                        0xff, 0x15, 0, 0x20, 0x80, 0xbf,     // call [Imports]
                        0xff, 0x15, 4, 0x20, 0x80, 0xbf,     // call [Imports+4]
                        0xff, 0x05, 0, 0x30, 0x80, 0xbf,     // inc dword [Counter]
                        0x03, 0xc6,                          // add eax,esi
                        0x5e,                                // pop esi
                        0xc2, 4, 0});                        // ret 4
    okay(second.cpu->InvalidateCode(Session, 0x1000));
    RoundTrip(first, 1);
    RoundTrip(second, 2);
    RoundTrip(first, 3);
    CHECK(first.allocations == 2 && first.callbacks == 2 && second.allocations == 1 && second.callbacks == 1);
    printf("  service, gates, callback and shared session pages: right\n");
    // Code one process changes is the other's code too, once it is told.
    Code(cpu, Patched, {0xb8, 1, 0, 0, 0, 0x90});
    for (Process *process : {&first, &second})
    {
        okay(process->cpu->InvalidateCode(Session, 0x1000));
        okay(process->cpu->Run(Patched, Patched + 5));
        CHECK(Get(*process->cpu, Reg::Eax) == 1);
    }
    Code(cpu, Patched, {0xb8, 2, 0, 0, 0, 0x90});
    okay(second.cpu->InvalidateCode(Session, 0x1000));
    okay(second.cpu->Run(Patched, Patched + 5));
    CHECK(Get(*second.cpu, Reg::Eax) == 2);
    printf("  changed session code in the other process: right\n");
    // mov eax,[10000h]: a bad user pointer, which the code's own handler gets.
    Code(cpu, Probe, {0xa1, 0, 0, 1, 0, 0x90});
    const unsigned error = cpu.Run(Probe, Probe + 5);
    CHECK(X86::CpuMemoryError(error) && first.fault_address == 0x10000 && Get(cpu, Reg::Eip) == Probe);
    printf("  fault on a user pointer in the kernel: right\n");
    Privileged(first);
    delete first.cpu;
    delete second.cpu;
    free(session);
    printf("NT KERNEL CPU PASS\n");
    return 0;
}
