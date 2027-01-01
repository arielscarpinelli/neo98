// SPDX-License-Identifier: GPL-2.0-or-later
// NeoXP's own kernel under the original NTDLL of Windows XP (docs/NEOXP.md).
//
// Nothing here waits on the host's stack. Guest code runs in Kernel::Run until
// something ends the processor's run: a service call, a fault or the end of
// the time slice. The service then runs to its end, or it puts its thread to
// sleep and another thread goes on. So a thread is a set of registers and a
// state, and a kernel stack is not needed until original kernel code runs.
#pragma once
#include "nt_image.h"
#include "nt_memory.h"
#include "nt_registry.h"
#include "nt_status.h"
#include <cstdio>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
namespace Nt
{
struct Thread;
struct Process;
enum class Kind { Event, Mutant, Semaphore, Thread, Process, Section, File, KeyedEvent, Key };
struct Object
{
    explicit Object(Kind kind) : kind(kind) {}
    virtual ~Object() = default;
    const Kind kind;
    std::u16string name;
    // Objects to wait for.
    virtual bool Signaled(const Thread &) const { return true; }
    virtual void Take(Thread &) {}
};
using ObjectRef = std::shared_ptr<Object>;
struct Event : Object
{
    Event() : Object(Kind::Event) {}
    bool manual = false, set = false;
    bool Signaled(const Thread &) const override { return set; }
    void Take(Thread &) override { set = set && manual; }
};
struct Mutant : Object
{
    Mutant() : Object(Kind::Mutant) {}
    Thread *owner = nullptr;
    unsigned count = 0;
    bool abandoned = false;
    bool Signaled(const Thread &thread) const override { return !owner || owner == &thread; }
    void Take(Thread &thread) override { owner = &thread; ++count; }
};
struct Semaphore : Object
{
    Semaphore() : Object(Kind::Semaphore) {}
    int count = 0, limit = 0;
    bool Signaled(const Thread &) const override { return count > 0; }
    void Take(Thread &) override { --count; }
};
struct Section : Object
{
    Section() : Object(Kind::Section) {}
    std::shared_ptr<Image> image;
    std::shared_ptr<HostMemory> memory;
    unsigned size = 0, protect = 0, attributes = 0;
    std::string file;
};
struct File : Object
{
    File() : Object(Kind::File) {}
    ~File() override;
    int descriptor = -1;
    bool directory = false, remove = false;
    std::string path;
    long long position = 0;
};
struct Apc
{
    unsigned routine, context, first, second;
};
struct Thread : Object
{
    Thread() : Object(Kind::Thread) {}
    enum class State { Ready, Waiting, Ended } state = State::Ready;
    unsigned id = 0, teb = 0, start = 0, exit_status = Pending, suspended = 0;
    X86::CpuContext *registers = nullptr;
    // The wait of a sleeping thread. deadline in units of 100 ns, 0 for none.
    std::vector<ObjectRef> wait;
    bool wait_all = false, alertable = false;
    unsigned long long deadline = 0;
    // What the thread finds when it goes on.
    bool has_result = false, has_apc = false;
    unsigned result = 0;
    std::deque<Apc> apcs;
    bool Signaled(const Thread &) const override { return state == State::Ended; }
};
struct Handle
{
    ObjectRef object;
    unsigned access = 0;
};
struct Record    // EXCEPTION_RECORD
{
    unsigned code, flags, next, address, count, information[15];
};

class Kernel
{
  public:
    struct Options
    {
        std::string drive_c;                 // the host folder behind C:
        std::string image, command_line;     // C:\... of the program
        bool trace = false;
        unsigned long long limit = 0;        // most service calls before the run is given up
        std::function<void(const std::string &)> print;
        std::function<void(const std::string &)> log;
    };
    explicit Kernel(Options options);
    ~Kernel();
    // Loads the program and runs it to its end. False when it did not get
    // there; Failure says why.
    bool Run();
    const std::string &Failure() const { return failure; }
    unsigned ExitStatus() const { return exit_status; }
    unsigned long long Calls() const { return calls; }
    const std::unordered_map<std::string, unsigned long long> &Missing() const { return missing; }

  private:
    using Service = unsigned (Kernel::*)(Thread &, const unsigned *);
    struct Entry { std::string name; Service body = nullptr; unsigned words = 0; };
    static Service Body(std::string_view name);

    bool Start();
    bool LoadSystem();
    unsigned NewPeb(const Image &program);
    void RefreshSharedData();
    std::shared_ptr<Thread> NewThread(unsigned eip, unsigned esp, unsigned stack_base, unsigned stack_limit,
                                      unsigned stack_allocation, unsigned eax, unsigned ebx);
    void EndThread(Thread &thread, unsigned status);
    void Schedule();
    void SwitchTo(Thread &thread);
    void Call(Thread &thread);
    void Trap(Thread &thread, unsigned error);
    bool Raise(Thread &thread, const Record &record, unsigned context = 0);
    bool DeliverApc(Thread &thread);
    bool SaveContext(unsigned address, unsigned eax);
    bool LoadContext(unsigned address);
    bool GrowStack(Thread &thread, unsigned address);
    void Fail(const std::string &text);
    void Log(const std::string &text) { if (options.log) options.log(text); }

    // Waits
    bool TryWait(Thread &thread, unsigned &status);
    unsigned Wait(Thread &thread, std::vector<ObjectRef> objects, bool all, bool alertable, unsigned timeout);
    void Wake();

    // Handles and names
    unsigned NewHandle(ObjectRef object, unsigned access = 0x1f0fff);
    Handle *FindHandle(unsigned handle);
    template <typename T> std::shared_ptr<T> Get(unsigned handle, Kind kind, unsigned &status);
    ObjectRef Referenced(Thread &thread, unsigned handle);
    bool ReadString(unsigned address, std::u16string &text);    // UNICODE_STRING
    unsigned ReadName(unsigned attributes, std::u16string &name);
    template <typename T> unsigned Create(unsigned out, unsigned attributes, unsigned access, std::shared_ptr<T> made);
    unsigned Open(unsigned out, unsigned attributes, unsigned access, Kind kind);
    unsigned ReadWhole(const File &file, std::vector<unsigned char> &bytes);
    unsigned OpenFile(unsigned out, unsigned access, unsigned attributes, unsigned block, unsigned disposition,
                      unsigned choices);
    unsigned CopyMemory(const unsigned *arguments, bool write);
    void StartRegistry();
    unsigned FindKey(unsigned attributes, bool create, std::shared_ptr<KeyNode> &node, bool &made, bool is_volatile);
    std::shared_ptr<KeyNode> KeyOf(unsigned handle, unsigned &status);
    unsigned Answer(unsigned buffer, unsigned bytes, unsigned returned, const std::vector<unsigned char> &block, unsigned head);
    unsigned Transfer(const unsigned *arguments, bool write);
    std::string HostPath(const std::u16string &name, bool &exists, bool &parent);

    unsigned Get(int reg) const { unsigned value = 0; cpu->Get(reg, value); return value; }
    void Set(int reg, unsigned value) { cpu->Set(reg, value); }

    static void OnInterrupt(X86::Cpu &, unsigned number, void *context);
    static bool OnFault(X86::Cpu &, unsigned kind, unsigned address, unsigned size, void *context);
    static void OnBudget(X86::Cpu &cpu, unsigned address, void *context);
    static void OnBlock(X86::Cpu &cpu, unsigned address, void *context);

#define NT_SERVICE(name) unsigned name(Thread &, const unsigned *);
#include "nt_services.inc"
#undef NT_SERVICE

    Options options;
    std::string failure;
    X86::Cpu *cpu = nullptr;
    std::unique_ptr<AddressSpace> memory;
    std::shared_ptr<HostMemory> shared_data;    // of every process, written here only
    std::shared_ptr<Image> ntdll, program;
    std::unordered_map<unsigned, Entry> services;
    std::unordered_map<unsigned, Handle> handles;
    std::unordered_map<std::u16string, std::weak_ptr<Object>> names;
    std::vector<std::shared_ptr<Thread>> threads;
    std::unordered_map<std::string, unsigned long long> missing;
    std::shared_ptr<Object> process;
    std::shared_ptr<KeyNode> registry;
    Thread *current = nullptr;
    unsigned ntdll_base = 0, program_base = 0, peb = 0, next_handle = 4, next_id = 0x104, execute_flags = 2, cookie = 0;
    unsigned apc_entry = 0, exception_entry = 0, thunk_entry = 0;
    unsigned exit_status = 0;
    unsigned long long calls = 0;
    size_t turn = 0;
    bool ended = false, no_result = false, counted = false, turn_over = false;
    // What ended the last run of the processor.
    int interrupt = -1;
    bool faulted = false, slice_over = false;
    int blocks = 0;    // left of the slice, where the engine does not count
    unsigned fault_kind = 0, fault_address = 0;
};
template <typename T> std::shared_ptr<T> Kernel::Get(unsigned handle, Kind kind, unsigned &status)
{
    Handle *found = FindHandle(handle);
    status = !found ? InvalidHandle : found->object->kind != kind ? ObjectTypeMismatch : Success;
    return status ? nullptr : std::static_pointer_cast<T>(found->object);
}
unsigned long long SystemTime();       // 100 ns since 1601
unsigned long long InterruptTime();    // 100 ns since the start
} // namespace Nt
