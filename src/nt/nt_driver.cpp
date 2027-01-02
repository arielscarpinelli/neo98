// SPDX-License-Identifier: GPL-2.0-or-later
// Original kernel code: how WIN32K.SYS and display drivers are loaded, how
// they call the kernel and how the kernel calls them.
//
// NTOSKRNL.EXE of the user's disc is loaded as a library. Half of what
// WIN32K.SYS imports from it works on its arguments alone (strings, heaps,
// tables, security identifiers), and that code runs as it is. Where a function
// touches the state of the system, a trap instruction is laid over its entry,
// so calls from drivers and from inside NTOSKRNL.EXE both come here.
#include "nt_kernel.h"
#include <strings.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
namespace Nt
{
using X86::Reg;
static constexpr unsigned LibraryBase = 0x804d8000, Stubs = 0x80010000, StubBytes = 0x4000, Kpcr = 0xffdff000;
static constexpr unsigned Stacks = 0xf0000000, StackBytes = 0x10000;
static constexpr unsigned ContextBytes = 0x2cc;

const Kernel::Export *Kernel::Exported(const std::string &name)
{
    static const Export table[] = {
#define NT_EXPORT(name, words, fast) {#name, &Kernel::X##name, words, fast},
#include "nt_exports.inc"
#undef NT_EXPORT
    };
    for (const auto &one : table)
        if (name == one.name)
            return &one;
    return nullptr;
}
// Functions of NTOSKRNL.EXE that work on their arguments, on objects in the
// memory of the caller or on fields of thread and process bodies.
static bool SelfContained(const std::string &name)
{
    for (const char *prefix : {"Rtl", "Ldr", "_all", "_aul", "_str", "_wcs", "_except_handler3", "str", "wcs", "Interlocked",
                               "mem", "PsGet", "PsIs", "PsSetThread", "KeInitialize", "KeReadState", "KeQuery", "SeToken"})
        if (name.starts_with(prefix))
            return true;
    for (const char *whole : {"qsort", "swprintf", "vsprintf", "toupper", "DbgPrint", "DbgBreakPoint", "KeClearEvent",
                              "KeEnterCriticalRegion", "KeLeaveCriticalRegion", "KeAreApcsDisabled", "KeIsAttachedProcess",
                              "KeSetKernelStackSwapEnable", "PsSetProcessWindowStation", "PsSetProcessPriorityClass",
                              "ExInitializePagedLookasideList", "ExAcquireRundownProtection", "ExReleaseRundownProtection",
                              "ExWaitForRundownProtectionRelease", "ExRundownCompleted", "ExSystemTimeToLocalTime",
                              "ExIsProcessorFeaturePresent", "ExAcquireFastMutexUnsafe", "ExReleaseFastMutexUnsafe",
                              "ExGetExclusiveWaiterCount", "ExGetSharedWaiterCount", "ExRaiseAccessViolation",
                              "ExRaiseDatatypeMisalignment", "ExSystemExceptionFilter", "ProbeForWrite",
                              "PsDereferenceImpersonationToken", "PsDereferencePrimaryToken"})
        if (name == whole)
            return true;
    return false;
}
static std::string Hex(unsigned value)
{
    char text[16];
    snprintf(text, sizeof text, "%x", value);
    return text;
}
std::string Kernel::Where(unsigned address)
{
    for (const auto &module : modules)
        if (address - module->base < module->image->size)
        {
            const unsigned rva = address - module->base;
            std::pair<std::string, unsigned> best;
            for (const auto &one : module->image->Exports())
                if (one.second <= rva && one.second >= best.second)
                    best = one;
            return module->name + "+" + Hex(rva) + (rva - best.second < 0x1000 ? " (" + best.first + "+" + Hex(rva - best.second) + ")" : "");
        }
    return Hex(address);
}
unsigned Kernel::Symbol(const char *name)
{
    const auto &library = *modules.front();
    const unsigned rva = library.image->Export(name);
    return rva ? library.base + rva : 0;
}
void Kernel::Patch(unsigned address, Gate gate)
{
    system->Put<unsigned short>(address, 0x2ccd);    // INT 2Ch
    gates[address] = std::move(gate);
}
unsigned Kernel::Stub(Gate gate)
{
    const unsigned address = Stubs + stub_used;
    stub_used += 16;
    if (stub_used > StubBytes)
        return Fail("Too many entries for drivers"), Stubs;
    Patch(address, std::move(gate));
    return address;
}
unsigned Kernel::Bind(const std::string &file, const std::string &name)
{
    unsigned status;
    bool exists, parent;
    HostPath(u"\\SystemRoot\\system32\\drivers\\" + std::u16string(file.begin(), file.end()), exists, parent);
    // A driver that only this one needs comes with it.
    if (exists && !Exported(name))
        LoadModule(file, status);
    for (size_t i = 1; i < modules.size(); ++i)
        if (const Module &module = *modules[i]; !strcasecmp(module.name.c_str(), file.c_str()))
            if (const unsigned rva = module.image->Export(name.c_str()))
            {
                const unsigned table = module.image->exports, pe = system->Get<unsigned>(module.base + 60);
                if (rva < table || rva >= table + system->Get<unsigned>(module.base + pe + 24 + 100))
                    return module.base + rva;
                // It stands in another file: "win32k.EngAllocMem"
                const std::string other = reinterpret_cast<char *>(system->Host(module.base + rva));
                const size_t dot = other.find('.');
                return Bind(other.substr(0, dot) + ".sys", other.substr(dot + 1));
            }
    const unsigned original = Symbol(name.c_str());
    if (original && gates.contains(original))
        return original;
    if (const Export *found = Exported(name == "_DxApiGetVersion@0" ? "DxApiGetVersion" : name))
        return Stub({name, found->body, found->words, found->fast});
    if (name == "ExAcquireFastMutex" || name == "ExReleaseFastMutex")
        return Symbol((name + "Unsafe").c_str());
    if (original)
    {
        // Data, or code that can run as it is.
        bool code = false;
        for (const auto &section : modules.front()->image->sections)
            code = code || (original - LibraryBase - section.rva < section.size && section.flags & 0x20000000);
        if (!code || SelfContained(name))
            return original;
    }
    return Stub({file + "!" + name});
}
Kernel::Module *Kernel::LoadModule(const std::string &name, unsigned &status)
{
    for (auto &module : modules)
        if (!strcasecmp(module->name.c_str(), name.c_str()))
            return status = ImageNotAtBase, module.get();
    bool exists, parent;
    auto path = HostPath(u"\\SystemRoot\\system32\\" + std::u16string(name.begin(), name.end()), exists, parent);
    if (!exists)
        path = HostPath(u"\\SystemRoot\\system32\\drivers\\" + std::u16string(name.begin(), name.end()), exists, parent);
    std::ifstream file(path, std::ios::binary);
    auto module = std::make_unique<Module>();
    module->name = name;
    module->image = exists ? Image::Parse(std::vector<unsigned char>(std::istreambuf_iterator<char>(file), {}), name) : nullptr;
    if (!module->image)
        return status = ObjectNameNotFound, nullptr;
    const Image &image = *module->image;
    auto memory = std::make_shared<HostMemory>(image.size);
    memcpy(memory->bytes, image.bytes.data(), image.headers);
    for (const auto &section : image.sections)
        memcpy(memory->bytes + section.rva, image.bytes.data() + section.offset,
               std::min({section.raw, (section.size + 0xfff) & ~0xfffu, image.size - section.rva}));
    const bool library = modules.empty();
    module->base = library ? LibraryBase : image.base;
    // Most drivers are linked for 10000h, where programs have their memory.
    if (module->base < 0x80000000 || !system->Map(module->base, image.size, memory, X86::Prot::Read | X86::Prot::Write))
    {
        module->base = system->MapView(image.size, memory);
        if (!module->base)
            return status = NoMemory, nullptr;
    }
    const unsigned base = module->base, pe = system->Get<unsigned>(base + 60), delta = base - image.base;
    const auto directory = [&](unsigned index) { return system->Get<unsigned>(base + pe + 24 + 96 + 8 * index); };
    if (delta)
    {
        const unsigned start = directory(5), size = system->Get<unsigned>(base + pe + 24 + 96 + 8 * 5 + 4);
        for (unsigned at = start; start && at + 8 <= start + size;)
        {
            const unsigned page = system->Get<unsigned>(base + at), bytes = system->Get<unsigned>(base + at + 4);
            if (bytes < 8)
                break;
            for (unsigned i = 8; i < bytes; i += 2)
            {
                const unsigned entry = system->Get<unsigned short>(base + at + i), where = base + page + (entry & 0xfff);
                if (entry >> 12 == 3)
                    system->Put(where, system->Get<unsigned>(where) + delta);
            }
            at += bytes;
        }
    }
    modules.push_back(std::move(module));
    Module &made = *modules.back();
    if (library)
    {
        for (const auto &[exported, rva] : image.Exports())
        {
            const bool zw = exported.starts_with("Zw"), nt = exported.starts_with("Nt");
            if (const Export *found = Exported(exported))
                Patch(base + rva, {exported, found->body, found->words, found->fast});
            else if (zw || nt)
                for (const auto &[number, entry] : services)
                    if (!entry.name.compare(2, std::string::npos, exported, 2))
                        Patch(base + rva, {entry.name, entry.body, entry.words, false, true});
        }
        // What NTOSKRNL.EXE asks of the HAL is asked here.
    }
    for (unsigned at = directory(1); at && system->Get<unsigned>(base + at + 12); at += 20)
    {
        const auto text = [&](unsigned rva) { return std::string(reinterpret_cast<char *>(system->Host(base + rva))); };
        const std::string from = text(system->Get<unsigned>(base + at + 12));
        const unsigned slots = system->Get<unsigned>(base + at + 16), names = system->Get<unsigned>(base + at) ? system->Get<unsigned>(base + at) : slots;
        for (unsigned i = 0;; i += 4)
        {
            const unsigned entry = system->Get<unsigned>(base + names + i);
            if (!entry)
                break;
            system->Put(base + slots + i, Bind(from, entry >> 31 ? "#" + std::to_string(entry & 0xffff) : text(entry + 2)));
        }
    }
    for (unsigned page = 0; page < image.size; page += 0x1000)
    {
        bool write = false, execute = false;
        for (const auto &section : image.sections)
            if (section.rva < page + 0x1000 && section.rva + section.size > page)
            {
                write = write || section.flags & 0x80000000;
                execute = execute || section.flags & 0x20000000;
            }
        if (execute)
            system->Protect(base + page, 0x1000, write ? X86::Prot::All : X86::Prot::Read | X86::Prot::Exec);
    }
    status = Success;
    return &made;
}
// ------------------------------------------------- calls into and out of it
void Kernel::CallGuest(Thread &thread, unsigned address, std::initializer_list<unsigned> arguments,
                       std::function<void(unsigned)> done)
{
    std::vector<unsigned> words{return_gate};
    words.insert(words.end(), arguments);
    const unsigned stack = Get(Reg::Esp), at = stack - unsigned(words.size() * 4);
    memory->kernel = true;
    if (!memory->Write(at, words.data(), unsigned(words.size() * 4)))
        return Fail("The kernel stack of a thread is used up at " + Where(address));
    thread.returns.push_back({stack, std::move(done)});
    Set(Reg::Esp, at);
    Set(Reg::Eip, address);
}
void Kernel::PassGate(Thread &thread, unsigned address)
{
    const unsigned stack = Get(Reg::Esp);
    if (address == return_gate)
    {
        // Calls an exception has unwound never come back.
        while (!thread.returns.empty() && thread.returns.back().stack < stack)
            thread.returns.pop_back();
        if (thread.returns.empty())
            return Fail("A return without a call");
        const Return back = std::move(thread.returns.back());
        thread.returns.pop_back();
        Set(Reg::Esp, back.stack);
        return back.done(Get(Reg::Eax));
    }
    const Gate &gate = gates[address];
    unsigned words[24] = {}, back = 0;
    memory->Get(stack, back);
    const unsigned registers = gate.fast ? std::min(gate.words, 2u) : 0;
    words[0] = Get(Reg::Ecx);
    words[1] = Get(Reg::Edx);
    memory->Read(stack + 4, words + registers, (gate.words - registers) * 4);
    if (!gate.body)
    {
        if (!gate.service)
            return Fail("Kernel code needs " + gate.name + ", called from " + Where(back));
        if (!missing[gate.name]++)
            Log("not there yet: " + gate.name + ", called from " + Where(back));
    }
    // The call returns first; what the function then does to the registers
    // or the thread happens at the caller.
    Set(Reg::Esp, stack + 4 + (gate.words - registers) * 4);
    Set(Reg::Eip, back);
    no_result = false;
    ++calls;
    const unsigned status = gate.body ? (this->*gate.body)(thread, words) : unsigned(NotImplemented);
    if (options.trace)
    {
        std::string line = "[" + Hex(thread.id) + "]   " + gate.name + "(";
        for (unsigned i = 0; i < gate.words; ++i)
            line += (i ? ", " : "") + Hex(words[i]);
        Log(line + (no_result ? ")" : thread.state == Thread::State::Waiting ? ") waits" : ") = " + Hex(status)) + " from " + Where(back));
    }
    if (!no_result && thread.state == Thread::State::Ready && current == &thread)
        Set(Reg::Eax, status);
}
void Kernel::NeedKernelStack(Thread &thread)
{
    if (thread.kernel_top)
        return;
    const unsigned base = Stacks + next_stack++ * 2 * StackBytes;
    system->Map(base, StackBytes, std::make_shared<HostMemory>(StackBytes), X86::Prot::Read | X86::Prot::Write);
    thread.kernel_stack = base;
    thread.kernel_top = base + StackBytes - 16;
    for (const auto &one : threads)
        if (one.get() == &thread)
            Body(one);
    system->Put(thread.body + 0x18, thread.kernel_top);
    system->Put(thread.body + 0x1c, thread.kernel_stack);
    system->Put(thread.body + 0x168, thread.kernel_top);
}
void Kernel::EnterKernel(Thread &thread, UserState &state)
{
    for (int i = 0; i < 8; ++i)
        state.general[i] = Get(i);
    state.eip = Get(Reg::Eip);
    state.flags = Get(Reg::Eflags);
    NeedKernelStack(thread);
    thread.user_stack = state.general[Reg::Esp];
    state.exceptions = thread.exceptions;
    thread.exceptions = 0xffffffff;
    thread.in_kernel = true;
    system->Put<unsigned char>(thread.body + 0x140, 1);
    SetThreadBlock(thread);
    Set(Reg::Esp, thread.returns.empty() ? thread.kernel_top : thread.returns.back().stack - 0x100);
    Set(Reg::Eflags, 0x202);
}
void Kernel::LeaveKernel(Thread &thread, const UserState &state, unsigned result)
{
    for (int i = 0; i < 8; ++i)
        Set(i, state.general[i]);
    Set(Reg::Eax, result);
    Set(Reg::Eip, state.eip);
    Set(Reg::Eflags, state.flags);
    thread.in_kernel = false;
    thread.exceptions = state.exceptions;
    SetThreadBlock(thread);
}
void Kernel::CallDriverService(Thread &thread, unsigned number, unsigned arguments)
{
    if (number >= service_count)
        return Set(Reg::Eax, 0xc000001c);    // STATUS_INVALID_SYSTEM_SERVICE
    const unsigned bytes = system->Get<unsigned char>(service_bytes + number), target = system->Get<unsigned>(service_table + 4 * number);
    std::vector<unsigned> words(bytes / 4);
    if (!memory->Read(arguments, words.data(), bytes))
        return Set(Reg::Eax, AccessViolation);
    UserState state;
    EnterKernel(thread, state);
    auto call = [this, &thread, target, words, state, number] {
        const unsigned stack = Get(Reg::Esp);
        memory->kernel = true;
        memory->Write(stack - unsigned(words.size() * 4), words.data(), unsigned(words.size() * 4));
        Set(Reg::Esp, stack - unsigned(words.size() * 4));
        CallGuest(thread, target, {}, [this, &thread, state, number](unsigned result) {
            if (options.trace)
                Log("[" + Hex(thread.id) + "] win32k service " + Hex(0x1000 + number) + " = " + Hex(result));
            LeaveKernel(thread, state, result);
        });
        thread.returns.back().stack = stack;
    };
    if (system->Get<unsigned>(thread.body + 0x130))
        return call();
    // The first such call makes the thread, and its process, one of windows.
    const unsigned process = system->Get<unsigned>(thread.body + 0x44);
    auto thread_first = [this, &thread, call, state](unsigned status) {
        if (!Good(status))
            return LeaveKernel(thread, state, status);
        CallGuest(thread, callouts[1], {thread.body, 0}, [this, &thread, call, state](unsigned result) {
            if (!Good(result))
                return LeaveKernel(thread, state, result);
            call();
        });
    };
    // Every time: CSRSS may have made the structure of the process already, and
    // WIN32K.SYS answers 4000001Bh for a process it has finished with.
    CallGuest(thread, callouts[0], {process, 1}, thread_first);
}
std::shared_ptr<Thread> Kernel::NewSystemThread(Process &owner, std::function<void(Thread &)> start)
{
    Process *before = now;
    Enter(&owner);
    auto thread = std::make_shared<Thread>();
    thread->process = &owner;
    thread->id = next_id += 4;
    thread->in_kernel = true;
    threads.push_back(thread);
    NeedKernelStack(*thread);
    system->Put(thread->body + 0x248, 0x10u);    // a system thread
    X86::CpuContext *saved = nullptr;
    cpu->NewContext(saved);
    cpu->Save(saved);
    for (int i = 0; i < 8; ++i)
        Set(i, 0);
    Set(Reg::Esp, thread->kernel_top);
    Set(Reg::Eflags, 0x202);
    start(*thread);
    cpu->NewContext(thread->registers);
    cpu->Save(thread->registers);
    cpu->Restore(saved);
    cpu->FreeContext(saved);
    Enter(before);
    Host(thread);
    return thread;
}
// --------------------------------------------------- exceptions in the kernel
void Kernel::RaiseKernel(Thread &thread, const Record &record)
{
    const unsigned context = (Get(Reg::Esp) - ContextBytes) & ~3u, at = context - sizeof(Record);
    if (options.trace)
        Log("kernel exception " + Hex(record.code) + " at " + Where(record.address) + ", information " + Hex(record.information[0]) + " " + Hex(record.information[1]));
    if (!SaveContext(context, Get(Reg::Eax)) || !memory->Write(at, &record, sizeof record))
        return Fail("An exception in the kernel without a stack at " + Where(record.address));
    Set(Reg::Esp, at - 16);
    Dispatch(thread, at, context, system->Get<unsigned>(Kpcr));
}
void Kernel::Dispatch(Thread &thread, unsigned record, unsigned context, unsigned frame)
{
    if (frame == 0xffffffff || !system->Host(frame, 8))
    {
        const Record what = system->Get<Record>(record);
        std::string text = "Kernel exception " + Hex(what.code) + " at " + Where(what.address) + ", information " +
                           Hex(what.information[0]) + " " + Hex(what.information[1]) + "; called from";
        unsigned ebp = system->Get<unsigned>(context + 0xb4);
        for (int i = 0; i < 12 && system->Host(ebp, 8); ++i, ebp = system->Get<unsigned>(ebp))
            text += "\n|   " + Where(system->Get<unsigned>(ebp + 4));
        return Fail(text);
    }
    CallGuest(thread, system->Get<unsigned>(frame + 4), {record, frame, context, 0},
              [this, &thread, record, context, frame](unsigned answer) {
                  if (!answer)
                      LoadContext(context);
                  else
                      Dispatch(thread, record, context, system->Get<unsigned>(frame));
              });
}
void Kernel::Unwind(Thread &thread, unsigned target, unsigned record, std::function<void()> done)
{
    const unsigned frame = system->Get<unsigned>(Kpcr);
    if (frame == target || frame == 0xffffffff || !system->Host(frame, 8))
        return done();
    // The record lies below the stack of the caller; calls go below it.
    CallGuest(thread, system->Get<unsigned>(frame + 4), {record, frame, 0, 0}, [this, &thread, target, record, done, frame](unsigned) {
        system->Put(Kpcr, system->Get<unsigned>(frame));
        Unwind(thread, target, record, done);
    });
}
// -------------------------------------------------------------------- start
bool Kernel::StartSystem()
{
    system->Map(Kpcr & ~0x3fffu, 0x4000, std::make_shared<HostMemory>(0x4000), X86::Prot::Read | X86::Prot::Write);
    system->Put(Kpcr, 0xffffffffu);
    system->Put(Kpcr + 0x1c, Kpcr);
    system->Put(Kpcr + 0x20, Kpcr + 0x120);
    system->Map(Stubs, StubBytes, std::make_shared<HostMemory>(StubBytes), X86::Prot::All);
    return_gate = Stub({"return"});
    unsigned status;
    if (!LoadModule("ntoskrnl.exe", status))
        return Fail("C:\\WINDOWS\\system32\\ntoskrnl.exe is missing"), false;
    system->Put(Symbol("MmHighestUserAddress"), 0x7ffeffffu);
    system->Put(Symbol("MmUserProbeAddress"), 0x7fff0000u);
    system->Put(Symbol("MmSystemRangeStart"), 0x80000000u);
    tick_count = Symbol("KeTickCount");
    MakeSecurityExports();
    for (const auto &[symbol, name] : {std::pair{"ExEventObjectType", u"Event"}, {"ExSemaphoreObjectType", u"Semaphore"},
                                       {"ExWindowStationObjectType", u"WindowStation"}, {"ExDesktopObjectType", u"Desktop"},
                                       {"MmSectionObjectType", u"Section"}, {"PsProcessType", u"Process"}, {"PsThreadType", u"Thread"},
                                       {"PsJobType", u"Job"}, {"IoFileObjectType", u"File"}, {"IoDriverObjectType", u"Driver"},
                                       {"SeTokenObjectType", u"Token"}, {"LpcPortObjectType", u"Port"}})
        NewType(symbol, name);
    const auto machine = NewProcess();
    if (!machine)
        return false;
    machine->image = "System";
    machine->id = 4;
    // The code pages, as the loader of Windows hands them over.
    unsigned tables[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        bool exists, parent;
        const auto path = HostPath(std::u16string(u"\\SystemRoot\\system32\\") + std::u16string_view(std::array{u"c_1252.nls", u"c_437.nls", u"l_intl.nls"}[i]).data(), exists, parent);
        std::ifstream file(path, std::ios::binary);
        const std::vector<char> bytes(std::istreambuf_iterator<char>(file), {});
        if (bytes.empty() || !(tables[i] = system->Allocate(unsigned(bytes.size()))))
            return Fail("A code page file is missing in SYSTEM32"), false;
        memcpy(system->Host(tables[i], unsigned(bytes.size())), bytes.data(), bytes.size());
    }
    // The function that takes them over is not exported; its first bytes tell.
    static const unsigned char begin[] = {0x8b, 0xff, 0x55, 0x8b, 0xec, 0x53, 0x56, 0x8b, 0x75, 0x08, 0x66, 0x83, 0x7e, 0x38, 0x00, 0x57, 0xbb, 0x00, 0x02};
    const auto &library = *modules.front()->image;
    // So do those around the head of its list of handle tables, which atom
    // tables are made of.
    static const unsigned char insert[] = {0x8d, 0x43, 0x1c, 0x89, 0x48, 0x04, 0xc7, 0x00};
    unsigned translations = 0;
    for (const auto &section : library.sections)
    {
        const auto first_byte = library.bytes.begin() + section.offset, last = first_byte + section.raw;
        const auto found = std::search(first_byte, last, std::begin(begin), std::end(begin));
        const auto list = std::search(first_byte, last, std::begin(insert), std::end(insert));
        if (found != last)
            translations = modules.front()->base + section.rva + unsigned(found - first_byte);
        if (list != last)
        {
            const unsigned head = system->Get<unsigned>(modules.front()->base + section.rva + unsigned(list - first_byte) + 8);
            system->Put(head, (unsigned long long)head << 32 | head);
        }
    }
    if (!translations)
        return Fail("NTOSKRNL.EXE is not the one of Windows XP"), false;
    const unsigned info = system->Allocate(0x60);
    memset(system->Host(info, 0x60), 0, 0x60);
    // Capital and small letters: two tables behind their sizes.
    system->Put(info + 0x58, tables[2] + 4);
    system->Put(info + 0x5c, tables[2] + 2 + 2 * system->Get<unsigned short>(tables[2] + 2) + 2);
    NewSystemThread(*machine, [&, this](Thread &thread) {
        Thread *self = &thread;
        CallGuest(thread, Symbol("RtlInitCodePageTable"), {tables[0], info + 0x2c}, [=, this](unsigned) {
            CallGuest(*self, Symbol("RtlInitCodePageTable"), {tables[1], info}, [=, this](unsigned) {
                CallGuest(*self, translations, {info}, [=, this](unsigned) {
                    if (options.win32k)
                        StartWin32k(*self);
                    else
                        EndThread(*self, Success);
                });
            });
        });
    });
    return true;
}
void Kernel::MakeSecurityExports()
{
    // SE_EXPORTS: the numbers of the privileges, then the well-known
    // identifiers, each a pointer.
    const unsigned at = system->Allocate(0x140);
    memset(system->Host(at, 0x140), 0, 0x140);
    unsigned offset = 0;
    for (const unsigned privilege : {2, 3, 4, 5, 0, 7, 8, 9, 10, 15, 14, 11, 12, 13, 16, 17, 18, 19, 20, 21, 22, 23, 24})
    {
        system->Put(at + offset, (unsigned long long)privilege);
        offset += 8;
    }
    struct Sid { unsigned char authority; std::vector<unsigned> parts; };
    auto put = [&](unsigned where, const Sid &sid) {
        const unsigned made = system->Allocate(8 + 4 * unsigned(sid.parts.size()));
        system->Put(made, 1u | unsigned(sid.parts.size()) << 8);
        system->Put(made + 4, unsigned(sid.authority) << 24);
        for (unsigned i = 0; i < sid.parts.size(); ++i)
            system->Put(made + 8 + 4 * i, sid.parts[i]);
        system->Put(at + where, made);
    };
    const Sid known[] = {{0, {0}}, {1, {0}}, {2, {0}}, {3, {0}}, {3, {1}}, {5, {}}, {5, {1}}, {5, {2}}, {5, {3}}, {5, {4}}, {5, {18}},
                         {5, {32, 544}}, {5, {32, 545}}, {5, {32, 546}}, {5, {32, 547}}, {5, {32, 548}}, {5, {32, 549}},
                         {5, {32, 550}}, {5, {32, 551}}, {5, {11}}, {5, {12}}, {5, {7}}};
    for (const Sid &sid : known)
    {
        put(offset, sid);
        offset += 4;
    }
    for (const unsigned privilege : {25, 26, 27})
    {
        system->Put(at + offset, (unsigned long long)privilege);
        offset += 8;
    }
    put(offset, {5, {19}});
    put(offset + 4, {5, {20}});
    system->Put(Symbol("SeExports"), at);
}
void Kernel::StartWin32k(Thread &thread)
{
    unsigned status;
    Module *module = LoadModule("win32k.sys", status);
    if (!module)
        return Fail("C:\\WINDOWS\\system32\\win32k.sys is missing");
    const unsigned driver = system->Allocate(0xa8), path = system->Allocate(8);
    memset(system->Host(driver, 0xa8), 0, 0xa8);
    system->Put(driver, 0x00a80004u);
    system->Put(driver + 0x0c, module->base);
    system->Put(driver + 0x10, module->image->size);
    system->Put(path, 0ull);
    module->object = driver;
    Log("WIN32K.SYS starts at " + Hex(module->base));
    CallGuest(thread, module->base + module->image->entry, {driver, path}, [this, &thread](unsigned answer) {
        Log("WIN32K.SYS has started, status " + Hex(answer));
        if (!Good(answer))
            return Fail("WIN32K.SYS did not start: " + Hex(answer));
        EndThread(thread, Success);
    });
}
} // namespace Nt
