// SPDX-License-Identifier: GPL-2.0-or-later
// The start of a process, the turns of its threads, traps and exceptions.
// The services are in nt_services.cpp and nt_files.cpp.
#include "nt_kernel.h"
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
namespace Nt
{
using X86::Reg;
static constexpr unsigned SharedData = 0x7ffe0000, FirstTeb = 0x7ffde000, PebAddress = 0x7ffdf000, Gdt = 0x80038000;
static constexpr unsigned TebSelector = 0x3b, DataSelector = 0x23, CodeSelector = 0x1b;
static constexpr unsigned ContextBytes = 0x2cc, ContextFull = 0x10007;
static constexpr int Slice = 50000;    // blocks

unsigned long long SystemTime()
{
    using namespace std::chrono;
    return 116444736000000000ull + duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100;
}
unsigned long long InterruptTime()
{
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    // A machine that has just started is some seconds old at its first program.
    return 100000000ull + duration_cast<nanoseconds>(steady_clock::now() - start).count() / 100;
}
static std::string Format(const char *format, ...)
{
    char text[512];
    va_list list;
    va_start(list, format);
    vsnprintf(text, sizeof text, format, list);
    va_end(list);
    return text;
}
Kernel::Kernel(Options given) : options(std::move(given)) {}
Kernel::~Kernel()
{
    handles.clear();
    for (auto &thread : threads)
        if (thread->registers)
            cpu->FreeContext(thread->registers);
    threads.clear();
    delete cpu;
    memory.reset();
}
void Kernel::Fail(const std::string &text)
{
    if (failure.empty())
        failure = text;
    ended = true;
}
void Kernel::OnInterrupt(X86::Cpu &cpu, unsigned number, void *context)
{
    static_cast<Kernel *>(context)->interrupt = int(number);
    cpu.Stop();
}
bool Kernel::OnFault(X86::Cpu &, unsigned kind, unsigned address, unsigned, void *context)
{
    auto &kernel = *static_cast<Kernel *>(context);
    kernel.faulted = true;
    kernel.fault_kind = kind;
    kernel.fault_address = address;
    return false;
}
void Kernel::OnBudget(X86::Cpu &cpu, unsigned address, void *context)
{
    auto &kernel = *static_cast<Kernel *>(context);
    if (!kernel.counted)
        return OnBlock(cpu, address, context);
    kernel.slice_over = true;
    cpu.Stop();
}
void Kernel::OnBlock(X86::Cpu &cpu, unsigned, void *context)
{
    auto &kernel = *static_cast<Kernel *>(context);
    if (kernel.blocks-- > 0)
        return;
    kernel.slice_over = true;
    cpu.Stop();
}

static std::vector<unsigned char> ReadAll(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    return std::vector<unsigned char>(std::istreambuf_iterator<char>(file), {});
}
bool Kernel::LoadSystem()
{
    bool exists = false, parent = false;
    const auto path = HostPath(u"\\SystemRoot\\system32\\ntdll.dll", exists, parent);
    ntdll = exists ? Image::Parse(ReadAll(path), "\\WINDOWS\\system32\\ntdll.dll") : nullptr;
    if (!ntdll)
        return Fail("C:\\WINDOWS\\system32\\ntdll.dll is missing or no i386 image"), false;
    if (!Good(ntdll->Map(*memory, ntdll_base)))
        return Fail("NTDLL cannot be mapped"), false;
    unsigned fast_return = 0;
    for (const auto &[name, rva] : ntdll->Exports())
    {
        const unsigned address = ntdll_base + rva;
        if (name == "KiUserApcDispatcher") apc_entry = address;
        else if (name == "KiUserExceptionDispatcher") exception_entry = address;
        else if (name == "LdrInitializeThunk") thunk_entry = address;
        else if (name == "KiFastSystemCallRet") fast_return = address;
        else if (name == "KiIntSystemCall")
            memcpy(shared_data->bytes + 0x300, &address, 4);
        // mov eax,number / mov edx,7FFE0300h / call [edx] / ret bytes
        const unsigned at = ntdll->Offset(rva);
        const auto *code = ntdll->bytes.data() + at;
        if (name.compare(0, 2, "Nt") || !at || at + 15 > ntdll->bytes.size() || code[0] != 0xb8 || code[5] != 0xba)
            continue;
        Entry entry;
        entry.name = name;
        entry.body = Body(name);
        entry.words = code[12] == 0xc2 ? (code[13] | code[14] << 8) / 4 : 0;
        services[code[1] | code[2] << 8 | code[3] << 16] = entry;
    }
    memcpy(shared_data->bytes + 0x304, &fast_return, 4);
    unsigned call = 0;
    memcpy(&call, shared_data->bytes + 0x300, 4);
    if (!apc_entry || !exception_entry || !thunk_entry || !call || services.empty())
        return Fail("NTDLL lacks the entries of Windows XP"), false;
    return true;
}
void Kernel::RefreshSharedData()
{
    // KSYSTEM_TIME: low, high and high again, for readers without a lock.
    auto store = [&](unsigned offset, unsigned long long time) {
        const unsigned parts[3] = {unsigned(time), unsigned(time >> 32), unsigned(time >> 32)};
        memcpy(shared_data->bytes + offset, parts, sizeof parts);
    };
    const auto now = InterruptTime();
    store(0x08, now);
    store(0x14, SystemTime());
    // The tick of a single processor is 15.625 ms; the multiplier is that in
    // milliseconds, shifted by 24 bits.
    const unsigned ticks = unsigned(now / 156250);
    memcpy(shared_data->bytes, &ticks, 4);
}
// Builds a block of strings that points into itself.
struct Block
{
    unsigned base;
    std::vector<unsigned char> bytes;
    void Put(unsigned offset, unsigned value, unsigned size = 4) { memcpy(bytes.data() + offset, &value, size); }
    void String(unsigned offset, const std::u16string &text)
    {
        const unsigned at = unsigned(bytes.size()), count = unsigned(text.size() * 2);
        bytes.resize((at + count + 2 + 3) & ~3u);
        memcpy(bytes.data() + at, text.data(), count);
        Put(offset, count, 2);
        Put(offset + 2, count + 2, 2);
        Put(offset + 4, base + at);
    }
};
static std::u16string Wide(const std::string &text) { return std::u16string(text.begin(), text.end()); }
unsigned Kernel::NewPeb(const Image &image)
{
    const unsigned address = PebAddress;
    if (!memory->Place(address, 0x1000, Page::ReadWrite))
        return 0;
    Block peb{address, std::vector<unsigned char>(0x210)};
    peb.Put(0x04, 0xffffffff);                // Mutant
    peb.Put(0x08, program_base);
    // Code pages and the table of capital letters, each a file in SYSTEM32.
    unsigned offset = 0x58;
    for (const char16_t *name : {u"c_1252.nls", u"c_437.nls", u"l_intl.nls"})
    {
        bool exists = false, parent = false;
        const auto path = HostPath(std::u16string(u"\\SystemRoot\\system32\\") + name, exists, parent);
        const auto bytes = exists ? ReadAll(path) : std::vector<unsigned char>();
        unsigned at = 0;
        if (bytes.empty() || !Good(memory->Map(at, unsigned(bytes.size()), Page::ReadOnly, Mem::Mapped, nullptr, "")))
            return 0;
        cpu->Write(at, bytes.data(), unsigned(bytes.size()));
        peb.Put(offset, at);
        offset += 4;
    }
    peb.Put(0x64, 1);                         // NumberOfProcessors
    const long long critical = -2592000ll * 10000000;    // 30 days
    memcpy(peb.bytes.data() + 0x70, &critical, 8);
    peb.Put(0x78, 0x100000);                  // heap: segment reserve and commit, decommit thresholds
    peb.Put(0x7c, 0x2000);
    peb.Put(0x80, 0x10000);
    peb.Put(0x84, 0x1000);
    peb.Put(0x8c, (0x1000 - 0x210) / 4);      // MaximumNumberOfHeaps and their table behind the PEB
    peb.Put(0x90, address + 0x210);
    peb.Put(0xa4, 5);                         // 5.1.2600, service pack 3
    peb.Put(0xa8, 1);
    peb.Put(0xac, 2600, 2);
    peb.Put(0xae, 0x300, 2);
    peb.Put(0xb0, 2);
    peb.Put(0xb4, image.subsystem);
    peb.Put(0xb8, image.major);
    peb.Put(0xbc, image.minor);
    // RTL_USER_PROCESS_PARAMETERS, normalized, and the environment.
    unsigned parameters = 0, bytes = 0x4000;
    if (!Good(memory->Allocate(parameters, bytes, Mem::Reserve | Mem::Commit, Page::ReadWrite)))
        return 0;
    Block block{parameters, std::vector<unsigned char>(0x290)};
    block.Put(0x08, 1);
    block.String(0x24, u"C:\\");
    block.Put(0x26, 520, 2);                  // the current directory is changed in place
    block.bytes.resize(block.bytes.size() + 520);
    block.String(0x30, u"C:\\WINDOWS\\system32;C:\\WINDOWS");
    block.String(0x38, Wide(options.image));
    block.String(0x40, Wide(options.command_line));
    block.String(0x70, Wide(options.image));
    block.String(0x78, u"WinSta0\\Default");
    block.Put(0x00, 0x1000);
    block.Put(0x04, unsigned(block.bytes.size()));
    if (block.bytes.size() > 0x1000)
        return 0;
    std::u16string environment;
    for (const char16_t *line : {u"Path=C:\\WINDOWS\\system32;C:\\WINDOWS", u"SystemDrive=C:", u"SystemRoot=C:\\WINDOWS",
                                 u"TEMP=C:\\WINDOWS\\TEMP", u"windir=C:\\WINDOWS"})
        environment.append(line).push_back(0);
    environment.push_back(0);
    block.Put(0x48, parameters + 0x1000);
    memory->Write(parameters, block.bytes.data(), unsigned(block.bytes.size()));
    memory->Write(parameters + 0x1000, environment.data(), unsigned(environment.size() * 2));
    peb.Put(0x10, parameters);
    memory->Write(address, peb.bytes.data(), unsigned(peb.bytes.size()));
    return address;
}
bool Kernel::Start()
{
    if (X86::CreateCpu(X86::ProcessCpuBackend(), cpu, "NeoXP"))
        return Fail("No x86 processor"), false;
    memory = std::make_unique<AddressSpace>(*cpu);
    cpu->SetInterruptHook(OnInterrupt, this);
    cpu->SetFaultHook(OnFault, this);
    counted = true;
    cpu->SetBudgetHook(OnBudget, this, counted);
    // The shared data, which only the kernel writes.
    shared_data = std::make_shared<HostMemory>(0x1000);
    if (!shared_data->bytes || !memory->Place(SharedData, 0x1000, Page::ReadOnly, shared_data))
        return Fail("The shared data cannot be mapped"), false;
    unsigned char *shared = shared_data->bytes;
    const unsigned multiplier = 0x0fa00000, machine = 0x014c014c, workstation = 1, major = 5, minor = 1;
    memcpy(shared + 0x04, &multiplier, 4);
    memcpy(shared + 0x2c, &machine, 4);
    memcpy(shared + 0x30, u"C:\\WINDOWS", 22);
    memcpy(shared + 0x264, &workstation, 4);
    shared[0x268] = 1;
    memcpy(shared + 0x26c, &major, 4);
    memcpy(shared + 0x270, &minor, 4);
    for (unsigned feature : {2u, 3u, 6u, 8u, 10u})    // CMPXCHG8B, MMX, SSE, RDTSC, SSE2
        shared[0x274 + feature] = 1;
    RefreshSharedData();
    cpu->Map(Gdt, 0x1000, X86::Prot::Read | X86::Prot::Write);
    auto segment = [](unsigned long long base, unsigned long long access) {
        return 0x00cf00000000ffffull | access << 40 | (base & 0xffffff) << 16 | (base >> 24) << 56;
    };
    const unsigned long long table[] = {0, segment(0, 0x9a), segment(0, 0x92), segment(0, 0xfa), segment(0, 0xf2), 0, 0,
                                        segment(0, 0xf2)};
    cpu->Write(Gdt, table, sizeof table);
    X86::DescriptorTable gdt;
    gdt.base = Gdt;
    gdt.limit = sizeof table - 1;
    cpu->SetWide(Reg::Gdtr, &gdt);
    Set(Reg::Cr0, 1);
    // One privilege level for everything: the edge is guarded by the kernel.
    Set(Reg::Cs, 8);
    Set(Reg::Ss, 0x10);
    for (int reg : {Reg::Ds, Reg::Es})
        Set(reg, DataSelector);
    Set(Reg::Fpcw, 0x27f);
    Set(Reg::Fptag, 0xffff);
    Set(Reg::Mxcsr, 0x1f80);
    StartRegistry();
    if (!LoadSystem())
        return false;
    bool exists = false, parent = false;
    const auto path = HostPath(u"\\??\\" + Wide(options.image), exists, parent);
    program = exists ? Image::Parse(ReadAll(path), options.image.substr(2)) : nullptr;
    if (!program)
        return Fail(options.image + " is missing or no i386 program"), false;
    if (!Good(program->Map(*memory, program_base)))
        return Fail("The program cannot be mapped"), false;
    struct ProcessObject : Object { ProcessObject() : Object(Kind::Process) {} bool Signaled(const Thread &) const override { return false; } };
    process = std::make_shared<ProcessObject>();
    cookie = unsigned(SystemTime()) * 2654435761u | 1;
    if (!(peb = NewPeb(*program)))
        return Fail("No process environment block: is a code page file missing in SYSTEM32?"), false;
    // The stack: reserved whole, its end committed, a guard page below.
    unsigned allocation = 0, size = std::max(program->stack_reserve, 0x40000u);
    memory->Allocate(allocation, size, Mem::Reserve, Page::ReadWrite);
    const unsigned base = allocation + size;
    unsigned commit = std::min(std::max((program->stack_commit + 0xfff) & ~0xfffu, 0x4000u), size - 0x3000);
    unsigned limit = base - commit;
    memory->Allocate(limit, commit, Mem::Commit, Page::ReadWrite);
    unsigned guard = limit - 0x1000, guard_size = 0x1000;
    memory->Allocate(guard, guard_size, Mem::Commit, Page::ReadWrite | Page::Guard);
    // A native program gets the PEB as the argument of its entry.
    const unsigned frame[2] = {0, peb};
    memory->Write(base - 8, frame, sizeof frame);
    return NewThread(program_base + program->entry, base - 8, base, limit, allocation, 0, 0) != nullptr;
}
std::shared_ptr<Thread> Kernel::NewThread(unsigned eip, unsigned esp, unsigned stack_base, unsigned stack_limit,
                                          unsigned stack_allocation, unsigned eax, unsigned ebx)
{
    auto thread = std::make_shared<Thread>();
    unsigned teb = FirstTeb;
    while (memory->Find(teb))
        teb -= 0x1000;
    if (!memory->Place(teb, 0x1000, Page::ReadWrite))
        return nullptr;
    thread->teb = teb;
    thread->id = next_id += 4;
    thread->start = eip;
    std::vector<unsigned char> block(0xfb8);
    auto put = [&](unsigned offset, unsigned value, unsigned bytes = 4) { memcpy(block.data() + offset, &value, bytes); };
    put(0x00, 0xffffffff);          // the end of the exception list
    put(0x04, stack_base);
    put(0x08, stack_limit);
    put(0x18, teb);
    put(0x20, 0x100);               // process and thread
    put(0x24, thread->id);
    put(0x30, peb);
    put(0xc4, 0x409);
    put(0xbfa, 522, 2);             // StaticUnicodeString
    put(0xbfc, teb + 0xc00);
    put(0xe0c, stack_allocation);
    memory->Write(teb, block.data(), unsigned(block.size()));
    // The first code of a thread is NTDLL's: it starts the process or tells
    // the DLLs of the new thread, and goes on with the context given here.
    X86::CpuContext *saved = nullptr;
    cpu->NewContext(saved);
    cpu->Save(saved);
    for (int reg : {Reg::Ecx, Reg::Edx, Reg::Esi, Reg::Edi, Reg::Ebp})
        Set(reg, 0);
    Set(Reg::Eax, eax);
    Set(Reg::Ebx, ebx);
    Set(Reg::Eip, eip);
    Set(Reg::Esp, esp);
    Set(Reg::Eflags, 0x202);
    unsigned frame = (esp - ContextBytes) & ~3u;
    const unsigned head[4] = {thunk_entry, 0, ntdll_base, 0};
    bool good = SaveContext(frame, eax) && memory->Write(frame - 16, head, sizeof head);
    Set(Reg::Esp, frame - 16);
    Set(Reg::Eip, apc_entry);
    cpu->NewContext(thread->registers);
    cpu->Save(thread->registers);
    cpu->Restore(saved);
    cpu->FreeContext(saved);
    if (!good)
        return nullptr;
    threads.push_back(thread);
    return thread;
}
bool Kernel::SaveContext(unsigned address, unsigned eax)
{
    unsigned char block[ContextBytes] = {};
    auto put = [&](unsigned offset, unsigned value) { memcpy(block + offset, &value, 4); };
    put(0x00, ContextFull);
    put(0x90, TebSelector);
    put(0x94, DataSelector);
    put(0x98, DataSelector);
    put(0x9c, Get(Reg::Edi));
    put(0xa0, Get(Reg::Esi));
    put(0xa4, Get(Reg::Ebx));
    put(0xa8, Get(Reg::Edx));
    put(0xac, Get(Reg::Ecx));
    put(0xb0, eax);
    put(0xb4, Get(Reg::Ebp));
    put(0xb8, Get(Reg::Eip));
    put(0xbc, CodeSelector);
    put(0xc0, Get(Reg::Eflags));
    put(0xc4, Get(Reg::Esp));
    put(0xc8, DataSelector);
    return memory->Write(address, block, sizeof block);
}
bool Kernel::LoadContext(unsigned address)
{
    unsigned char block[0xcc];
    if (!memory->Read(address, block, sizeof block))
        return false;
    auto get = [&](unsigned offset) { unsigned value; memcpy(&value, block + offset, 4); return value; };
    const unsigned flags = get(0);
    if (flags & 2)
    {
        Set(Reg::Edi, get(0x9c));
        Set(Reg::Esi, get(0xa0));
        Set(Reg::Ebx, get(0xa4));
        Set(Reg::Edx, get(0xa8));
        Set(Reg::Ecx, get(0xac));
        Set(Reg::Eax, get(0xb0));
    }
    if (flags & 1)
    {
        Set(Reg::Ebp, get(0xb4));
        Set(Reg::Eip, get(0xb8));
        // Flags a program may change, and interrupts stay on.
        Set(Reg::Eflags, (get(0xc0) & 0x50dd5) | 0x202);
        Set(Reg::Esp, get(0xc4));
    }
    return true;
}
void Kernel::SwitchTo(Thread &thread)
{
    if (current == &thread)
        return;
    if (current && current->state != Thread::State::Ended)
        cpu->Save(current->registers);
    cpu->Restore(thread.registers);
    current = &thread;
    // FS is one descriptor whose base is the block of the thread that runs.
    const unsigned long long base = thread.teb;
    const unsigned long long descriptor = 0x00cff2000000ffffull | (base & 0xffffff) << 16 | (base >> 24) << 56;
    cpu->Write(Gdt + (TebSelector & ~7u), &descriptor, 8);
    Set(Reg::Fs, TebSelector);
}
void Kernel::EndThread(Thread &thread, unsigned status)
{
    thread.state = Thread::State::Ended;
    thread.exit_status = status;
    thread.wait.clear();
    for (auto &[handle, entry] : handles)
        if (entry.object->kind == Kind::Mutant)
        {
            auto &mutant = static_cast<Mutant &>(*entry.object);
            if (mutant.owner == &thread)
            {
                mutant.owner = nullptr;
                mutant.count = 0;
                mutant.abandoned = true;
            }
        }
    Wake();
}
bool Kernel::Raise(Thread &thread, const Record &record, unsigned context)
{
    if (options.trace)
        Log(Format("[%03x] exception %08x at %08x, information %x %08x", thread.id, record.code, record.address,
                   record.information[0], record.information[1]));
    // Below the stack pointer: the context, the record and the two pointers
    // KiUserExceptionDispatcher takes.
    unsigned char copy[ContextBytes];
    if (context && !memory->Read(context, copy, sizeof copy))
        return false;
    const unsigned at = ((Get(Reg::Esp) - ContextBytes) & ~3u), where = at - sizeof(Record), frame = where - 8;
    // The pages under the stack pointer may still be the guard.
    for (unsigned page = Get(Reg::Esp) & ~0xfffu; page >= (frame & ~0xfffu); page -= 0x1000)
        GrowStack(thread, page);
    const unsigned pointers[2] = {where, at};
    const bool good = (context ? memory->Write(at, copy, sizeof copy) : SaveContext(at, Get(Reg::Eax))) &&
                      memory->Write(where, &record, sizeof record) && memory->Write(frame, pointers, sizeof pointers);
    if (!good)
    {
        Fail(Format("Exception %08x at %08x, and no stack to report it on", record.code, record.address));
        return false;
    }
    Set(Reg::Esp, frame);
    Set(Reg::Eip, exception_entry);
    return true;
}
bool Kernel::GrowStack(Thread &thread, unsigned address)
{
    unsigned allocation = 0, limit = 0;
    const unsigned page = address & ~0xfffu;
    memory->Get(thread.teb + 0xe0c, allocation);
    memory->Get(thread.teb + 0x08, limit);
    if (page < allocation || page >= limit || !(memory->Rights(page) & Page::Guard))
        return false;
    memory->SetPage(page, Page::ReadWrite);
    memory->Put(thread.teb + 0x08, page);
    if (page - allocation < 0x2000)    // the last pages stay closed: a stack overflow
        return true;
    unsigned next = page - 0x1000, size = 0x1000;
    memory->Allocate(next, size, Mem::Commit, Page::ReadWrite | Page::Guard);
    return true;
}
bool Kernel::DeliverApc(Thread &thread)
{
    if (thread.apcs.empty())
        return false;
    const Apc apc = thread.apcs.front();
    thread.apcs.pop_front();
    const unsigned frame = (Get(Reg::Esp) - ContextBytes) & ~3u;
    const unsigned head[4] = {apc.routine, apc.context, apc.first, apc.second};
    if (!SaveContext(frame, Get(Reg::Eax)) || !memory->Write(frame - 16, head, sizeof head))
        return false;
    Set(Reg::Esp, frame - 16);
    Set(Reg::Eip, apc_entry);
    return true;
}
void Kernel::Trap(Thread &thread, unsigned error)
{
    Record record = {};
    record.address = Get(Reg::Eip);
    if (interrupt == 0x2d)
    {
        // The debug service of DbgPrint: EAX 1, text and length in ECX and
        // EDX. The INT3 behind it is for debuggers that take the call.
        if (Get(Reg::Eax) == 1)
        {
            std::string text(Get(Reg::Edx) & 0xffff, 0);
            if (memory->Read(Get(Reg::Ecx), text.data(), unsigned(text.size())))
                Log("DbgPrint: " + text);
        }
        Set(Reg::Eax, 0);
        Set(Reg::Eip, Get(Reg::Eip) + 1);
        return;
    }
    if (interrupt == 3)
    {
        // The engines differ in where they stop; Windows names the INT3.
        unsigned char before = 0;
        if (memory->Get(record.address - 1, before) && before == 0xcc)
            Set(Reg::Eip, --record.address);
        record.code = Breakpoint;
        record.count = 1;
    }
    else if (interrupt == 1)
        record.code = SingleStep;
    else if (interrupt == 0)
        record.code = IntegerDivide;
    else if (interrupt == 6 || error == X86::CpuError::InvalidInstruction)
        record.code = IllegalInstruction;
    else if (faulted && X86::CpuMemoryError(error))
    {
        using X86::CpuFault;
        const unsigned rights = memory->Rights(fault_address);
        if ((rights & Page::Guard) && GrowStack(thread, fault_address))
            return;
        if (fault_kind == CpuFault::FetchProtected && (AddressSpace::CpuRights(rights) & X86::Prot::Read))
        {
            Log(Format("code in a page of data at %08x", fault_address));
            memory->SetPage(fault_address, AddressSpace::CpuRights(rights) & X86::Prot::Write ? Page::ExecuteReadWrite
                                                                                              : Page::ExecuteRead);
            cpu->InvalidateCode(fault_address & ~0xfffu, 0x1000);
            return;
        }
        record.count = 2;
        record.information[0] = fault_kind == CpuFault::WriteUnmapped || fault_kind == CpuFault::WriteProtected ? 1 : 0;
        record.information[1] = fault_address;
        record.code = AccessViolation;
        if (rights & Page::Guard)
        {
            memory->SetPage(fault_address, rights & ~Page::Guard);
            record.code = GuardPage;
        }
    }
    else if (interrupt >= 0)
    {
        // A software interrupt without a gate is a general protection fault.
        record.code = AccessViolation;
        record.count = 2;
        record.information[1] = 0xffffffff;
    }
    else if (error == X86::CpuError::Exception)
        record.code = PrivilegedInstruction;
    else
        return Fail(Format("The processor stopped with error %u (%s) at %08x", error, X86::CpuErrorText(error), record.address));
    Raise(thread, record);
}
void Kernel::Call(Thread &thread)
{
    ++calls;
    const unsigned number = Get(Reg::Eax), arguments = Get(Reg::Edx);
    auto found = services.find(number);
    if (found == services.end())
    {
        Set(Reg::Eax, 0xc000001c);    // STATUS_INVALID_SYSTEM_SERVICE
        return;
    }
    const Entry &entry = found->second;
    unsigned a[20] = {};
    if (!memory->Read(arguments, a, std::min(entry.words, 20u) * 4))
    {
        Set(Reg::Eax, AccessViolation);
        return;
    }
    no_result = false;
    unsigned status = NotImplemented;
    if (entry.body)
        status = (this->*entry.body)(thread, a);
    else if (!missing[entry.name]++)
        Log("not there yet: " + entry.name);
    if (options.trace)
    {
        std::string line = Format("[%03x] %s(", thread.id, entry.name.c_str());
        for (unsigned i = 0; i < entry.words && i < 20; ++i)
            line += Format(i ? ", %x" : "%x", a[i]);
        Log(line + (no_result ? ")" : thread.state == Thread::State::Waiting ? ") waits" : Format(") = %08x", status)));
    }
    if (!no_result && thread.state == Thread::State::Ready)
        Set(Reg::Eax, status);
    if (options.limit && calls >= options.limit)
        Fail(Format("Given up after %llu service calls", calls));
}
void Kernel::Schedule()
{
    for (;;)
    {
        Wake();
        bool sleeping = false;
        unsigned long long next = ~0ull;
        for (size_t i = 0; i < threads.size(); ++i)
        {
            Thread &thread = *threads[(turn + i) % threads.size()];
            if (thread.state == Thread::State::Ready && !thread.suspended)
            {
                turn = (turn + i + 1) % threads.size();
                return SwitchTo(thread);
            }
            if (thread.state == Thread::State::Waiting && thread.deadline)
            {
                sleeping = true;
                next = std::min(next, thread.deadline);
            }
        }
        if (!sleeping)
            return Fail("Every thread waits for something that never comes");
        const auto now = InterruptTime();
        if (next > now)
            std::this_thread::sleep_for(std::chrono::nanoseconds((next - now) * 100));
    }
}
bool Kernel::Run()
{
    if (!Start())
        return false;
    bool next = true;
    while (!ended)
    {
        if (next || current->state != Thread::State::Ready || current->suspended)
            Schedule();
        if (ended)
            break;
        next = false;
        if (current->has_result)
            Set(Reg::Eax, current->result);
        if (current->has_apc)
            DeliverApc(*current);
        current->has_result = current->has_apc = false;
        RefreshSharedData();
        interrupt = -1;
        faulted = slice_over = false;
        blocks = Slice;
        if (counted)
            cpu->Budget(Slice);
        const unsigned error = cpu->Run(Get(Reg::Eip), 0);
        if (interrupt == 0x2e)
        {
            turn_over = false;
            Call(*current);
            next = turn_over;
        }
        else if (interrupt >= 0 || error)
            Trap(*current, error);
        else if (slice_over)
            next = true;
        else
        {
            // Unicorn carries out HLT and stands behind it.
            unsigned char before = 0;
            const unsigned eip = Get(Reg::Eip);
            if (memory->Get(eip - 1, before) && before == 0xf4)
                Set(Reg::Eip, eip - 1);
            Trap(*current, X86::CpuError::Exception);
        }
    }
    return failure.empty();
}
} // namespace Nt
