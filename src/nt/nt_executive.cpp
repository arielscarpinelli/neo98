// SPDX-License-Identifier: GPL-2.0-or-later
// The functions of the kernel that original kernel code calls
// (nt_exports.inc), and the bodies objects have for it.
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
namespace Nt
{
using X86::Reg;
// ------------------------------------------------------------ object bodies
unsigned Kernel::NewType(const char *symbol, const char16_t *name)
{
    // OBJECT_TYPE: WIN32K.SYS writes access rights into it at 60h to 88h.
    const unsigned type = system->Allocate(0x190);
    memset(system->Host(type, 0x190), 0, 0x190);
    if (const unsigned address = Symbol(symbol))
        system->Put(address, type);
    const std::u16string text = name;
    types[std::string(text.begin(), text.end())] = type;
    return type;
}
unsigned Kernel::TypeOf(const Object &object)
{
    static const std::pair<Kind, const char *> names[] = {
        {Kind::Event, "Event"}, {Kind::Semaphore, "Semaphore"}, {Kind::Thread, "Thread"}, {Kind::Process, "Process"},
        {Kind::Section, "Section"}, {Kind::File, "File"}, {Kind::Port, "Port"}};
    if (object.kind == Kind::Other)
        return static_cast<const KernelObject &>(object).type;
    for (const auto &[kind, name] : names)
        if (kind == object.kind)
            return types[name];
    return 0;
}
unsigned Kernel::Body(const ObjectRef &object)
{
    if (object->body)
        return object->body;
    // Behind a header of 18h bytes, whose type is at 8.
    constexpr unsigned Head = 0x18, Bytes = 0x280;
    const unsigned at = system->Allocate(Head + Bytes);
    if (!at)
        return 0;
    memset(system->Host(at, Head + Bytes), 0, Head + Bytes);
    system->Put(at + 8, TypeOf(*object));
    const unsigned body = at + Head;
    object->body = body;
    bodies[body] = object;
    auto *header = reinterpret_cast<unsigned *>(system->Host(body, 16));
    auto list = [&](unsigned offset) {
        system->Put(body + offset, body + offset);
        system->Put(body + offset + 4, body + offset);
    };
    list(8);
    switch (object->kind)
    {
    case Kind::Event:
    {
        auto &event = static_cast<Event &>(*object);
        header[0] = 0x40000 | (event.manual ? 0 : 1);
        header[1] = event.IsSet();
        event.header = header;
        break;
    }
    case Kind::File:
        header[0] = 0x00700005;
        list(0x60);
        break;
    case Kind::Process:
    {
        const auto &process = static_cast<Process &>(*object);
        header[0] = 0x1b0003;
        system->Put(body + 0x70, SystemTime());
        system->Put(body + 0x84, process.id);
        system->Put(body + 0x13c, process.program_base);
        system->Put(body + 0x14c, process.parent);
        system->Put(body + 0x1b0, process.peb);
        system->Put(body + 0x24c, unsigned(Pending));
        system->Put<unsigned char>(body + 0x254, 2);    // normal priority
        const std::string name = process.image.substr(process.image.rfind('\\') + 1).substr(0, 15);
        memcpy(system->Host(body + 0x174, 16), name.c_str(), name.size() + 1);
        break;
    }
    case Kind::Thread:
    {
        auto &thread = static_cast<Thread &>(*object);
        unsigned owner = thread.process->body;
        for (const auto &one : processes)
            if (one.get() == thread.process)
                owner = Body(one);
        header[0] = 0x700006;
        system->Put(body + 0x20, thread.teb);
        list(0x34);
        list(0x3c);
        system->Put(body + 0x44, owner);
        system->Put(body + 0x1ec, thread.process->id);
        system->Put(body + 0x1f0, thread.id);
        system->Put(body + 0x220, owner);
        system->Put<unsigned char>(body + 0x33, 8);
        break;
    }
    default:
        break;
    }
    return body;
}
ObjectRef Kernel::FromBody(unsigned body)
{
    const auto found = bodies.find(body);
    return found == bodies.end() ? nullptr : found->second.lock();
}
struct RawObject : Object    // a dispatcher object inside a driver's memory
{
    RawObject(Kind kind, unsigned *at) : Object(kind) { header = at; }
    unsigned Type() const { return header[0] & 0xff; }
    bool Signaled(const Thread &) const override { return int(header[1]) > 0; }
    void Take(Thread &) override
    {
        if (Type() == 1 || Type() == 9)    // synchronization events and timers
            header[1] = 0;
        else if (Type() == 5 || Type() == 2)
            --header[1];
    }
};
ObjectRef Kernel::Waitable(unsigned address)
{
    if (auto object = FromBody(address))
        return object;
    auto *header = reinterpret_cast<unsigned *>(system->Host(address, 16));
    return header ? std::make_shared<RawObject>(Kind::Other, header) : nullptr;
}
// --------------------------------------------------------------------- pool
unsigned Kernel::XExAllocatePoolWithTag(Thread &, const unsigned *a) { return system->Allocate(a[1]); }
unsigned Kernel::XExAllocatePool(Thread &thread, const unsigned *a) { return XExAllocatePoolWithTag(thread, a); }
unsigned Kernel::XExAllocatePoolWithQuotaTag(Thread &thread, const unsigned *a) { return XExAllocatePoolWithTag(thread, a); }
unsigned Kernel::XExAllocatePoolWithTagPriority(Thread &thread, const unsigned *a) { return XExAllocatePoolWithTag(thread, a); }
unsigned Kernel::XExFreePoolWithTag(Thread &, const unsigned *a)
{
    if (!system->Free(a[0]))
        Log("freed, but never allocated: " + Where(a[0]));
    return 0;
}
unsigned Kernel::XExFreePool(Thread &thread, const unsigned *a) { return XExFreePoolWithTag(thread, a); }
unsigned Kernel::XExfInterlockedInsertTailList(Thread &, const unsigned *a)
{
    // (head, entry, lock). NTOSKRNL.EXE never started, so the heads of its
    // own lists are still clear.
    if (!system->Get<unsigned>(a[0]))
        system->Put(a[0], (unsigned long long)a[0] << 32 | a[0]);
    const unsigned last = system->Get<unsigned>(a[0] + 4);
    system->Put(a[1], a[0]);
    system->Put(a[1] + 4, last);
    system->Put(last, a[1]);
    system->Put(a[0] + 4, a[1]);
    return last == a[0] ? 0 : last;
}
unsigned Kernel::XExDeletePagedLookasideList(Thread &, const unsigned *a)
{
    // The free entries hang on a list at the head of the structure.
    for (unsigned entry = system->Get<unsigned>(a[0]); entry;)
    {
        const unsigned next = system->Get<unsigned>(entry);
        system->Free(entry);
        entry = next;
    }
    system->Put(a[0], 0ull);
    return 0;
}
// ---------------------------------------------------------------- resources
struct Resource : Object
{
    Resource() : Object(Kind::Other) {}
    Thread *owner = nullptr;
    unsigned depth = 0;
    std::unordered_map<Thread *, unsigned> readers;
};
struct ResourceWait : Object    // what a thread sleeps on: the resource, one way
{
    ResourceWait(std::shared_ptr<Resource> resource, bool exclusive) : Object(Kind::Other), resource(std::move(resource)), exclusive(exclusive) {}
    std::shared_ptr<Resource> resource;
    bool exclusive;
    bool Signaled(const Thread &thread) const override
    {
        if (resource->owner)
            return resource->owner == &thread;
        return !exclusive || resource->readers.empty();
    }
    void Take(Thread &thread) override
    {
        if (exclusive || resource->owner)
        {
            resource->owner = &thread;
            ++resource->depth;
        }
        else
            ++resource->readers[&thread];
    }
};
static std::shared_ptr<Resource> ResourceAt(std::unordered_map<unsigned, ObjectRef> &raw, unsigned address)
{
    auto &slot = raw[address];
    if (!slot)
        slot = std::make_shared<Resource>();
    return std::static_pointer_cast<Resource>(slot);
}
unsigned Kernel::XExInitializeResourceLite(Thread &, const unsigned *a)
{
    memset(system->Host(a[0], 0x38), 0, 0x38);
    raw[a[0]] = std::make_shared<Resource>();
    return Success;
}
unsigned Kernel::XExDeleteResourceLite(Thread &, const unsigned *a)
{
    raw.erase(a[0]);
    return Success;
}
unsigned Kernel::AcquireResource(Thread &thread, const unsigned *a, bool exclusive)
{
    const auto wait = std::make_shared<ResourceWait>(ResourceAt(raw, a[0]), exclusive);
    if (wait->Signaled(thread))
        return wait->Take(thread), 1;
    if (!(a[1] & 0xff))
        return 0;
    thread.success = 1;
    return Wait(thread, {wait}, false, false, 0);
}
unsigned Kernel::XExAcquireResourceExclusiveLite(Thread &thread, const unsigned *a) { return AcquireResource(thread, a, true); }
unsigned Kernel::XExAcquireResourceSharedLite(Thread &thread, const unsigned *a) { return AcquireResource(thread, a, false); }
unsigned Kernel::XExReleaseResourceLite(Thread &thread, const unsigned *a)
{
    const auto resource = ResourceAt(raw, a[0]);
    if (resource->owner == &thread)
    {
        if (!--resource->depth)
            resource->owner = nullptr;
    }
    else if (auto reader = resource->readers.find(&thread); reader != resource->readers.end())
    {
        if (!--reader->second)
            resource->readers.erase(reader);
    }
    else
        Log("released, but not held: a resource at " + Where(Get(Reg::Eip)));
    Wake();
    return 0;
}
unsigned Kernel::XExIsResourceAcquiredExclusiveLite(Thread &thread, const unsigned *a) { return ResourceAt(raw, a[0])->owner == &thread; }
unsigned Kernel::XExIsResourceAcquiredSharedLite(Thread &thread, const unsigned *a)
{
    const auto resource = ResourceAt(raw, a[0]);
    const auto reader = resource->readers.find(&thread);
    return resource->owner == &thread ? resource->depth : reader == resource->readers.end() ? 0 : reader->second;
}
// --------------------------------------------------------------- exceptions
unsigned Kernel::XExRaiseStatus(Thread &thread, const unsigned *a)
{
    Record record = {};
    record.code = a[0];
    record.flags = 1;
    record.address = Get(Reg::Eip);
    no_result = true;
    RaiseKernel(thread, record);
    return 0;
}
unsigned Kernel::XRtlRaiseException(Thread &thread, const unsigned *a)
{
    Record record = system->Get<Record>(a[0]);
    record.address = Get(Reg::Eip);
    no_result = true;
    RaiseKernel(thread, record);
    return 0;
}
unsigned Kernel::XRtlUnwind(Thread &thread, const unsigned *a)
{
    // (target frame, target address, record, value)
    const unsigned stack = Get(Reg::Esp);
    Record record = {};
    record.code = 0xc0000027;    // STATUS_UNWIND
    record.address = Get(Reg::Eip);
    if (a[2])
        record = system->Get<Record>(a[2]);
    record.flags |= a[0] ? 2 : 6;
    const unsigned at = stack - 0x40 - sizeof record, value = a[3], target = a[0];
    memory->Put(at, record);
    if (a[2])
        system->Put(a[2] + 4, record.flags);
    Set(Reg::Esp, at - 16);
    no_result = true;
    const unsigned back = Get(Reg::Eip);
    Unwind(thread, target, at, [this, stack, back, value] {
        Set(Reg::Esp, stack);
        Set(Reg::Eip, back);
        Set(Reg::Eax, value);
    });
    return 0;
}
unsigned Kernel::XKeBugCheckEx(Thread &, const unsigned *a)
{
    char text[128];
    snprintf(text, sizeof text, "STOP %08x (%08x, %08x, %08x, %08x) at ", a[0], a[1], a[2], a[3], a[4]);
    Fail(text + Where(Get(Reg::Eip)));
    return 0;
}
unsigned Kernel::XKeBugCheck(Thread &thread, const unsigned *a)
{
    const unsigned all[5] = {a[0]};
    return XKeBugCheckEx(thread, all);
}
// -------------------------------------------------------- events and waits
unsigned Kernel::SetSignal(unsigned address, unsigned value)
{
    auto *header = reinterpret_cast<unsigned *>(system->Host(address, 16));
    if (!header)
        return 0;
    const unsigned old = header[1];
    header[1] = value;
    if (value)
        Wake();
    return old;
}
unsigned Kernel::XKeSetEvent(Thread &, const unsigned *a) { return SetSignal(a[0], 1); }
unsigned Kernel::XKeResetEvent(Thread &, const unsigned *a) { return SetSignal(a[0], 0); }
unsigned Kernel::XKePulseEvent(Thread &, const unsigned *a)
{
    const unsigned old = SetSignal(a[0], 1);
    SetSignal(a[0], 0);
    return old;
}
unsigned Kernel::XKeSetEventBoostPriority(Thread &, const unsigned *a)
{
    SetSignal(a[0], 1);
    return 0;
}
unsigned Kernel::XKeWaitForSingleObject(Thread &thread, const unsigned *a)
{
    // (object, reason, mode, alertable, timeout)
    const auto object = Waitable(a[0]);
    if (!object)
        return Fail("A wait for no object at " + Where(Get(Reg::Eip))), 0;
    thread.user_wait = a[2] & 0xff;
    if (thread.user_wait && thread.dying && !thread.leaving)
        return UserApc;
    return Wait(thread, {object}, false, a[3] & 0xff, a[4]);
}
unsigned Kernel::XKeWaitForMultipleObjects(Thread &thread, const unsigned *a)
{
    // (count, objects, type: 0 all, reason, mode, alertable, timeout, blocks)
    std::vector<ObjectRef> objects;
    for (unsigned i = 0; i < a[0]; ++i)
        if (auto object = Waitable(system->Get<unsigned>(a[1] + 4 * i)))
            objects.push_back(object);
        else
            return Fail("A wait for no object, number " + std::to_string(i) + ", at " + Where(Get(Reg::Eip))), 0;
    thread.user_wait = a[4] & 0xff;
    if (thread.user_wait && thread.dying && !thread.leaving)
        return UserApc;
    return Wait(thread, std::move(objects), a[2] == 0, a[5] & 0xff, a[6]);
}
unsigned Kernel::XKeDelayExecutionThread(Thread &thread, const unsigned *a) { return Wait(thread, {}, false, a[1] & 0xff, a[2]); }
unsigned Kernel::XKeSetPriorityThread(Thread &, const unsigned *a)
{
    const auto old = system->Get<unsigned char>(a[0] + 0x33);
    system->Put(a[0] + 0x33, (unsigned char)a[1]);
    return old;
}
unsigned Kernel::StartTimer(unsigned timer, long long due, unsigned period, unsigned dpc)
{
    const bool was = timers.contains(timer);
    system->Put(timer + 4, 0u);
    const unsigned long long wait = due < 0 ? -due : std::max(due - (long long)SystemTime(), 0ll);
    timers[timer] = {InterruptTime() + wait, period, dpc};
    return was;
}
unsigned Kernel::XKeSetTimer(Thread &, const unsigned *a) { return StartTimer(a[0], (long long)((unsigned long long)a[2] << 32 | a[1]), 0, a[3]); }
unsigned Kernel::XKeSetTimerEx(Thread &, const unsigned *a) { return StartTimer(a[0], (long long)((unsigned long long)a[2] << 32 | a[1]), a[3], a[4]); }
unsigned Kernel::XKeCancelTimer(Thread &, const unsigned *a) { return unsigned(timers.erase(a[0])); }
unsigned long long Kernel::RunTimers()
{
    // Sets what is due and says when the next one is.
    const auto time = InterruptTime();
    unsigned long long next = ~0ull;
    for (auto one = timers.begin(); one != timers.end();)
    {
        auto &[address, timer] = *one;
        if (timer.due > time)
        {
            next = std::min(next, timer.due);
            ++one;
            continue;
        }
        system->Put(address + 4, 1u);
        if (timer.dpc)
            Log("a timer wants a DPC, which is not there yet: " + Where(system->Get<unsigned>(timer.dpc + 12)));
        if (timer.period)
        {
            timer.due = time + timer.period * 10000ull;
            next = std::min(next, timer.due);
            ++one;
        }
        else
            one = timers.erase(one);
    }
    return next;
}
// ------------------------------------------------------------ the processor
unsigned Kernel::XKeQueryPerformanceCounter(Thread &, const unsigned *a)
{
    if (a[0])
        system->Put(a[0], 10000000ull);
    const auto time = InterruptTime();
    Set(Reg::Edx, unsigned(time >> 32));
    return unsigned(time);
}
unsigned Kernel::XKeSaveFloatingPointState(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XKeRestoreFloatingPointState(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XKeGetCurrentIrql(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XKeRaiseIrqlToDpcLevel(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XKfRaiseIrql(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XKfLowerIrql(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XHalRequestSoftwareInterrupt(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XKeAddSystemServiceTable(Thread &, const unsigned *a)
{
    // (functions, counters, count, bytes of arguments, index)
    service_table = a[0];
    service_count = a[2];
    service_bytes = a[3];
    return 1;
}
// ------------------------------------------------------------------- memory
unsigned Kernel::XMmPageEntireDriver(Thread &, const unsigned *a)
{
    for (const auto &module : modules)
        if (a[0] - module->base < module->image->size)
            return module->base;
    return 0;
}
unsigned Kernel::XMmQuerySystemSize(Thread &, const unsigned *) { return 2; }    // a large system
unsigned Kernel::XMmIsVerifierEnabled(Thread &, const unsigned *a)
{
    system->Put(a[0], 0u);
    return 0xc0000002;
}
unsigned Kernel::Hold(const ObjectRef &object)
{
    const unsigned body = Body(object);
    ++object->references;
    held[body] = object;
    return body;
}
unsigned Kernel::XMmCreateSection(Thread &, const unsigned *a)
{
    // (out, access, attributes, size, protection, kind, file, file object)
    auto section = std::make_shared<Section>();
    auto size = a[3] ? system->Get<unsigned long long>(a[3]) : 0ull;
    std::vector<unsigned char> bytes;
    if (a[6] || a[7])
    {
        unsigned status = InvalidHandle;
        const auto object = a[7] ? FromBody(a[7]) : Get<File>(a[6], Kind::File, status);
        if (!object || object->kind != Kind::File)
            return status;
        if (const unsigned error = ReadWhole(static_cast<File &>(*object), bytes))
            return error;
        section->file = static_cast<File &>(*object).path;
        if (!size)
            size = bytes.size();
    }
    if (!size || size >> 31)
        return SectionTooBig;
    section->size = unsigned(size);
    section->protect = a[4];
    section->attributes = a[5];
    section->memory = std::make_shared<HostMemory>(unsigned(size));
    if (!section->memory->bytes)
        return NoMemory;
    memcpy(section->memory->bytes, bytes.data(), std::min<size_t>(bytes.size(), size));
    system->Put(a[0], Hold(section));
    return Success;
}
unsigned Kernel::XMmMapViewInSessionSpace(Thread &, const unsigned *a)
{
    // (section, base, size)
    const auto object = FromBody(a[0]);
    if (!object || object->kind != Kind::Section)
        return InvalidHandle;
    const auto &section = static_cast<Section &>(*object);
    unsigned size = system->Get<unsigned>(a[2]);
    if (!size)
        size = section.size;
    const unsigned base = section.memory ? system->MapView(size, section.memory) : 0;
    if (!base)
        return NoMemory;
    system->Put(a[1], base);
    system->Put(a[2], (size + 0xfff) & ~0xfffu);
    return Success;
}
unsigned Kernel::XMmUnmapViewInSessionSpace(Thread &, const unsigned *a) { return system->Unmap(a[0]) ? Success : NotMappedView; }
unsigned Kernel::XMmCommitSessionMappedView(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XMmMapViewOfSection(Thread &, const unsigned *a)
{
    // (section, process, base, zero bits, commit, offset, size, inherit, type, protection)
    const auto object = FromBody(a[0]), owner = FromBody(a[1]);
    if (!object || object->kind != Kind::Section || !owner || owner->kind != Kind::Process)
        return InvalidHandle;
    const auto &section = static_cast<Section &>(*object);
    auto &space = *static_cast<Process &>(*owner).memory;
    unsigned base = system->Get<unsigned>(a[2]), size = system->Get<unsigned>(a[6]);
    const unsigned offset = unsigned(system->Get<unsigned long long>(a[5])) & ~0xffffu;
    if (!section.memory)
        return Fail("An image for kernel code to map is not there yet"), 0;
    if (!size)
        size = section.size - offset;
    size = (size + 0xfff) & ~0xfffu;
    if (size > section.memory->size - offset)
        return 0xc000001f;
    const unsigned status = space.Map(base, size, a[9], Mem::Mapped, section.memory, section.file, offset);
    if (Good(status))
    {
        system->Put(a[2], base);
        system->Put(a[6], size);
    }
    return status;
}
unsigned Kernel::XMmUnmapViewOfSection(Thread &, const unsigned *a)
{
    const auto owner = FromBody(a[0]);
    return owner && owner->kind == Kind::Process ? static_cast<Process &>(*owner).memory->Unmap(a[1]) : unsigned(InvalidHandle);
}
unsigned Kernel::XMmSecureVirtualMemory(Thread &, const unsigned *a) { return a[0] ? a[0] : 1; }
unsigned Kernel::XMmUnsecureVirtualMemory(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XMmAdjustWorkingSetSize(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XMmGrowKernelStack(Thread &, const unsigned *) { return Success; }    // it is large from the start
// ---------------------------------------------------- processes and threads
unsigned Kernel::XPsEstablishWin32Callouts(Thread &, const unsigned *a)
{
    for (unsigned i = 0; i < 16; ++i)
        callouts[i] = system->Get<unsigned>(a[0] + 4 * i);
    return 0;
}
unsigned Kernel::XPsGetProcessSessionId(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XPsSetProcessWin32Process(Thread &, const unsigned *a)
{
    // (process, value, the value before): nothing, or taken away again
    const unsigned old = system->Get<unsigned>(a[0] + 0x130);
    if (a[1] ? old != 0 : old != a[2])
        return Unsuccessful;
    system->Put(a[0] + 0x130, a[1]);
    return Success;
}
unsigned Kernel::XPsLookupProcessByProcessId(Thread &, const unsigned *a)
{
    for (const auto &process : processes)
        if (process->id == a[0] && !process->done)
            return system->Put(a[1], Hold(process)), Success;
    return InvalidParameter;
}
unsigned Kernel::XPsLookupThreadByThreadId(Thread &, const unsigned *a)
{
    for (const auto &thread : threads)
        if (thread->id == a[0] && thread->state != Thread::State::Ended)
            return system->Put(a[1], Hold(thread)), Success;
    return InvalidParameter;
}
unsigned Kernel::XPsCreateSystemThread(Thread &thread, const unsigned *a)
{
    // (out, access, attributes, process, client id, start, context)
    Process *owner = processes.front().get();
    if (a[3])
        if (const auto object = Referenced(thread, a[3]); object && object->kind == Kind::Process)
            owner = static_cast<Process *>(object.get());
    const unsigned start = a[5], context = a[6];
    const auto made = NewSystemThread(*owner, [&](Thread &self) {
        CallGuest(self, start, {context}, [this, &self](unsigned) {
            self.in_kernel = false;    // nothing to go back to
            EndThread(self, Success);
        });
    });
    if (a[4])
    {
        system->Put(a[4], owner->id);
        system->Put(a[4] + 4, made->id);
    }
    system->Put(a[0], NewHandle(made, a[1]));
    return Success;
}
unsigned Kernel::XPsTerminateSystemThread(Thread &thread, const unsigned *a)
{
    thread.in_kernel = false;
    EndThread(thread, a[0]);
    return Success;
}
// ------------------------------------------------------------------ objects
unsigned Kernel::XObfReferenceObject(Thread &, const unsigned *a)
{
    const auto object = FromBody(a[0]);
    if (!object)
        return Log("no object at " + Where(a[0])), 0;
    Hold(object);
    return object->references;
}
unsigned Kernel::XObfDereferenceObject(Thread &, const unsigned *a)
{
    const auto object = FromBody(a[0]);
    if (!object || !object->references)
        return Log("no reference to an object at " + Where(a[0])), 0;
    if (!--object->references)
        held.erase(a[0]);
    return object->references;
}
unsigned Kernel::XObReferenceObjectByPointer(Thread &thread, const unsigned *a)
{
    // (object, access, type, mode)
    const auto object = FromBody(a[0]);
    if (!object)
        return InvalidHandle;
    if (a[2] && TypeOf(*object) != a[2])
        return ObjectTypeMismatch;
    XObfReferenceObject(thread, a);
    return Success;
}
unsigned Kernel::XObReferenceObjectByHandle(Thread &thread, const unsigned *a)
{
    // (handle, access, type, mode, out, information)
    const auto object = Referenced(thread, a[0]);
    system->Put(a[4], 0u);
    if (!object)
        return InvalidHandle;
    const unsigned body = Body(object);
    if (a[2] && TypeOf(*object) != a[2])
        return ObjectTypeMismatch;
    system->Put(a[4], body);
    Hold(object);
    if (a[5])
    {
        const Handle *handle = FindHandle(a[0]);
        system->Put(a[5], 0u);
        system->Put(a[5] + 4, handle ? handle->access : 0x1f0fff);
    }
    return Success;
}
unsigned Kernel::XObOpenObjectByPointer(Thread &thread, const unsigned *a)
{
    // (object, attributes, access state, access, type, mode, out)
    const auto object = FromBody(a[0]);
    if (!object)
        return InvalidHandle;
    if (a[4] && TypeOf(*object) != a[4])
        return ObjectTypeMismatch;
    kernel_handle = a[1] & 0x200;
    memory->Put(a[6], NewHandle(object, a[3]));
    if (TypeOf(*object) != types["Desktop"] || !callouts[7])
        return Success;
    const unsigned back = Get(Reg::Eip);
    no_result = true;
    OpenedHandle(thread, object, 1, a[3], [this, back](unsigned status) {
        Set(Reg::Eip, back);
        Set(Reg::Eax, status);
    });
    return Success;
}
// What WIN32K.SYS gave PsEstablishWin32Callouts: 7 is told of every new handle
// to a desktop and maps its heap into the process, 14 finds or makes the
// desktop a name behind a window station means. The ones for closing (8 to 13)
// are not called yet: desktops and stations stay until the machine stops.
void Kernel::OpenedHandle(Thread &thread, const ObjectRef &object, unsigned reason, unsigned access, std::function<void(unsigned)> then)
{
    // WIN32_OPENMETHOD_PARAMETERS: reason, process, object, access, handles
    const unsigned block = system->Allocate(20), process = Body(Referenced(thread, 0xffffffff));    // of the current process
    const unsigned words[5] = {reason, process, object->body, access, 1};
    system->Put(block, words);
    CallGuest(thread, callouts[7], {block}, [this, block, then](unsigned status) {
        system->Free(block);
        then(status);
    });
}
unsigned Kernel::ParseStation(Thread &thread, const ObjectRef &station, const std::u16string &name, const unsigned *a)
{
    // WIN32_PARSEMETHOD_PARAMETERS: station, type, access state, mode,
    // attributes, whole name, rest of the name, context, quality, object
    constexpr unsigned Words = 40, Strings = Words + 4, State = Strings + 8, Aux = State + 0x74, Text = Aux + 0xc8;
    const unsigned bytes = unsigned(name.size() * 2), size = Text + bytes + 2;
    const unsigned block = system->Allocate(size);
    if (!block)
        return NoMemory;
    memset(system->Host(block, size), 0, size);
    memcpy(system->Host(block + Text, bytes + 2), name.c_str(), bytes + 2);
    system->Put(block + Strings, bytes | (bytes + 2) << 16);
    system->Put(block + Strings + 4, block + Text);
    unsigned state = a[3];
    const bool own = !state;
    if (own)
    {
        state = block + State;
        const unsigned arguments[4] = {state, block + Aux, a[4], 0};
        XSeCreateAccessState(thread, arguments);
    }
    unsigned attributes = 0;
    memory->Get(a[0] + 12, attributes);
    const unsigned words[10] = {station->body, a[1], state, a[2] & 0xff, attributes, block + Strings, block + Strings, a[5], 0, block + Words};
    system->Put(block, words);
    const unsigned back = Get(Reg::Eip), access = a[4], out = a[6];
    auto finish = [this, &thread, back, block, state, own](unsigned status) {
        if (own)
            XSeDeleteAccessState(thread, &state);
        system->Free(block);
        Set(Reg::Eip, back);
        Set(Reg::Eax, status);
    };
    no_result = true;
    CallGuest(thread, callouts[14], {block}, [=, this, &thread](unsigned status) {
        const unsigned body = system->Get<unsigned>(block + Words);
        const auto object = Good(status) && body ? FromBody(body) : nullptr;
        if (!object)
            return finish(Good(status) ? ObjectNameNotFound : status);
        kernel_handle = false;
        const unsigned handle = NewHandle(object, access);
        XObfDereferenceObject(thread, &body);    // the handle keeps it now
        // The status tells a desktop that was there from a new one.
        OpenedHandle(thread, object, status ? 1 : 0, access, [=, this](unsigned opened) {
            if (Good(opened))
                memory->Put(out, handle);
            else
                CloseHandle(handle);
            finish(Good(opened) ? status : opened);
        });
    });
    return Success;
}
unsigned Kernel::XObCreateObject(Thread &, const unsigned *a)
{
    // (probe mode, type, attributes, mode, parse context, bytes, paged, nonpaged, out)
    auto object = std::make_shared<KernelObject>(a[1]);
    std::u16string name;
    if (const unsigned status = ReadName(a[2], name))
        return status;
    kernel_handle = false;
    object->name = name;
    // In front of a header may stand OBJECT_HEADER_NAME_INFO: the directory
    // (none here, so nothing is inherited from it), then the last part of the
    // name. WIN32K.SYS reads the names of its stations and desktops there.
    const std::u16string leaf = name.substr(name.rfind(u'\\') + 1);
    const unsigned extra = name.empty() ? 0 : 0x10, length = unsigned(leaf.size() * 2);
    const unsigned block = system->Allocate(extra + 0x18 + a[5]);
    const unsigned text = extra ? system->Allocate(length + 2) : 0;
    if (!block || (extra && !text))
        return NoMemory;
    memset(system->Host(block, extra + 0x18 + a[5]), 0, extra + 0x18 + a[5]);
    const unsigned at = block + extra;
    if (extra)
    {
        memcpy(system->Host(text, length + 2), leaf.c_str(), length + 2);
        system->Put(block + 4, length | (length + 2) << 16);
        system->Put(block + 8, text);
        system->Put(at + 0xc, (unsigned char)extra);
    }
    system->Put(at + 8, a[1]);
    object->body = at + 0x18;
    bodies[object->body] = object;
    system->Put(a[8], Hold(object));
    return Success;
}
unsigned Kernel::XObInsertObject(Thread &, const unsigned *a)
{
    // (object, access state, access, references, out object, out handle)
    const auto object = FromBody(a[0]);
    if (!object)
        return InvalidHandle;
    if (!object->name.empty())
    {
        if (Named(object->name, false))
            return ObjectNameCollision;
        SetName(object, object->name);
    }
    if (a[5])
        memory->Put(a[5], NewHandle(object, a[2]));
    for (unsigned i = 0; i < a[3]; ++i)
        Hold(object);
    if (a[4])
        system->Put(a[4], a[0]);
    // The reference of its maker goes over to the handle.
    if (!--object->references)
        held.erase(a[0]);
    return Success;
}
unsigned Kernel::XObOpenObjectByName(Thread &thread, const unsigned *a)
{
    // (attributes, type, mode, access state, access, parse context, out)
    std::u16string name;
    if (const unsigned status = ReadName(a[0], name))
        return status;
    const auto object = Named(name, true);
    if (const auto slash = name.rfind(u'\\'); !object && callouts[14] && slash != std::u16string::npos && slash)
        if (const auto station = Named(name.substr(0, slash), true); station && TypeOf(*station) == types["WindowStation"])
            return ParseStation(thread, station, name.substr(slash + 1), a);
    if (!object)
        return ObjectNameNotFound;
    if (a[1] && TypeOf(*object) != a[1])
        return ObjectTypeMismatch;
    memory->Put(a[6], NewHandle(object, a[4]));
    return Success;
}
unsigned Kernel::XObReferenceObjectByName(Thread &, const unsigned *a)
{
    // (name, attributes, access state, access, type, mode, parse context, out)
    std::u16string name;
    if (!ReadString(a[0], name))
        return AccessViolation;
    const auto object = Named(name, true);
    if (!object)
        return ObjectNameNotFound;
    if (a[4] && TypeOf(*object) != a[4])
        return ObjectTypeMismatch;
    system->Put(a[7], Hold(object));
    return Success;
}
unsigned Kernel::XObCloseHandle(Thread &, const unsigned *a) { return CloseHandle(a[0]) ? Success : InvalidHandle; }
unsigned Kernel::XObSetHandleAttributes(Thread &, const unsigned *a) { return FindHandle(a[0]) ? Success : InvalidHandle; }
// ----------------------------------------------- security: all is granted
unsigned Kernel::XObCheckCreateObjectAccess(Thread &, const unsigned *a)
{
    system->Put(a[6], 0u);
    return 1;
}
unsigned Kernel::XObCheckObjectAccess(Thread &, const unsigned *a)
{
    // (object, access state, locked, mode, status)
    const unsigned state = a[1];
    system->Put(state + 0x14, system->Get<unsigned>(state + 0x14) | system->Get<unsigned>(state + 0x10));
    system->Put(state + 0x10, 0u);
    system->Put(a[4], 0u);
    return 1;
}
unsigned Kernel::XObSetSecurityDescriptorInfo(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XObAssignSecurity(Thread &, const unsigned *) { return Success; }
ObjectRef Kernel::SystemToken()
{
    if (!token)
    {
        token = std::make_shared<KernelObject>(types["Token"]);
        const unsigned body = Body(token);
        system->Put(body + 0x18, 0x3e7ull);    // the logon session of the system
        system->Put(body + 0x80, 1u);          // a primary token
    }
    return token;
}
unsigned Kernel::XPsReferencePrimaryToken(Thread &, const unsigned *) { return Hold(SystemToken()); }
unsigned Kernel::XPsReferenceImpersonationToken(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XSeCaptureSubjectContext(Thread &thread, const unsigned *a)
{
    // SECURITY_SUBJECT_CONTEXT: client token, level, primary token, process
    system->Put(a[0], 0u);
    system->Put(a[0] + 4, 0u);
    system->Put(a[0] + 8, Hold(SystemToken()));
    system->Put(a[0] + 12, thread.process->id);
    return 0;
}
unsigned Kernel::XSeReleaseSubjectContext(Thread &thread, const unsigned *a)
{
    const unsigned primary = system->Get<unsigned>(a[0] + 8);
    if (primary)
        XObfDereferenceObject(thread, &primary);
    system->Put(a[0] + 8, 0u);
    return 0;
}
unsigned Kernel::XSeLockSubjectContext(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XSeUnlockSubjectContext(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XSePrivilegeCheck(Thread &, const unsigned *) { return 1; }
unsigned Kernel::XSePrivilegeObjectAuditAlarm(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XSeCaptureSecurityDescriptor(Thread &, const unsigned *a)
{
    system->Put(a[4], a[0]);
    return Success;
}
unsigned Kernel::XSeAssignSecurity(Thread &, const unsigned *a)
{
    // (parent, explicit, new, ...): an empty descriptor lets everybody in
    const unsigned made = system->Allocate(20);
    memset(system->Host(made, 20), 0, 20);
    system->Put(made, 0x80000001u);
    system->Put(a[2], made);
    return Success;
}
unsigned Kernel::XSeQueryAuthenticationIdToken(Thread &, const unsigned *a)
{
    system->Put(a[1], system->Get<unsigned long long>(a[0] + 0x18));
    return Success;
}
// ------------------------------------------------------------------ devices
unsigned Kernel::XIoRegisterPlugPlayNotification(Thread &, const unsigned *a)
{
    if (a[6])
        system->Put(a[6], 0u);
    return Success;    // and nothing is ever plugged in
}
unsigned Kernel::XIoGetStackLimits(Thread &thread, const unsigned *a)
{
    system->Put(a[0], thread.kernel_stack);
    system->Put(a[1], thread.kernel_top);
    return 0;
}
unsigned Kernel::XDxApiGetVersion(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XIoSetThreadHardErrorMode(Thread &, const unsigned *) { return 1; }
unsigned Kernel::XIoCreateFile(Thread &, const unsigned *a) { return OpenFile(a[0], a[1], a[2], a[3], a[7], a[8]); }
unsigned Kernel::XExRaiseHardError(Thread &thread, const unsigned *a) { return NtRaiseHardError(thread, a); }
// The watchdog bounds how long a display driver may take. Nobody waits here.
unsigned Kernel::XWdAllocateDeferredWatchdog(Thread &, const unsigned *) { return system->Allocate(0x100); }
unsigned Kernel::XWdFreeDeferredWatchdog(Thread &, const unsigned *a) { return system->Free(a[0]); }
unsigned Kernel::XWdStartDeferredWatch(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XWdStopDeferredWatch(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XWdSuspendDeferredWatch(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XWdResumeDeferredWatch(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XWdEnterMonitoredSection(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XWdExitMonitoredSection(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XIoGetDeviceInterfaces(Thread &, const unsigned *a)
{
    // (class, device, flags, out): a list with no names
    const unsigned list = system->Allocate(4);
    system->Put(list, 0u);
    system->Put(a[3], list);
    return Success;
}
unsigned Kernel::XIoCreateDriver(Thread &thread, const unsigned *a)
{
    // (name, entry): a driver without a file
    const unsigned driver = system->Allocate(0xa8), path = system->Allocate(8), back = Get(Reg::Eip);
    memset(system->Host(driver, 0xa8), 0, 0xa8);
    system->Put(driver, 0x00a80004u);
    system->Put(path, 0ull);
    no_result = true;
    CallGuest(thread, a[1], {driver, path}, [this, back](unsigned status) {
        Set(Reg::Eip, back);
        Set(Reg::Eax, status);
    });
    return 0;
}
void Kernel::RunKernelApc(Thread &thread)
{
    // The wait is put aside while the function runs, and looked at again.
    const Apc apc = thread.kernel_apcs.front();
    thread.kernel_apcs.pop_front();
    const unsigned back = Get(Reg::Eip);
    const auto wait = thread.wait;
    const bool all = thread.wait_all, alertable = thread.alertable;
    const auto deadline = thread.deadline;
    const auto resume = thread.resume;
    thread.resume = nullptr;
    thread.state = Thread::State::Ready;
    CallGuest(thread, apc.routine, {apc.context, apc.first, 0}, [=, this, &thread](unsigned) {
        Set(Reg::Eip, back);
        thread.wait = wait;
        thread.wait_all = all;
        thread.alertable = alertable;
        thread.deadline = deadline;
        thread.resume = resume;
        thread.state = Thread::State::Waiting;
        Wake();
    });
}
// The firmware's list of controllers: there is none.
unsigned Kernel::XIoQueryDeviceDescription(Thread &, const unsigned *) { return ObjectNameNotFound; }
unsigned Kernel::XIoUnregisterPlugPlayNotification(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XIoWMIOpenBlock(Thread &, const unsigned *) { return 0xc0000295; }    // STATUS_WMI_GUID_NOT_FOUND
unsigned Kernel::XIoGetDeviceObjectPointer(Thread &, const unsigned *a)
{
    // (name, access, file object, device object)
    std::u16string name;
    if (!ReadString(a[0], name))
        return AccessViolation;
    Log("a device is opened: " + std::string(name.begin(), name.end()));
    if (name.compare(0, 13, u"\\Device\\Video"))
        return ObjectNameNotFound;
    auto device = std::make_shared<KernelObject>(types["Device"]);
    device->name = name;
    const unsigned body = Hold(device);
    system->Put(body, 0x00b80003u);
    system->Put<unsigned char>(body + 0x30, 1);    // StackSize
    system->Put(a[2], body);
    system->Put(a[3], body);
    return Success;
}
unsigned Kernel::XIoGetRelatedDeviceObject(Thread &, const unsigned *a) { return a[0]; }
unsigned Kernel::XIoBuildDeviceIoControlRequest(Thread &, const unsigned *a)
{
    // (code, device, in, bytes, out, bytes, internal, event, status block)
    const auto device = FromBody(a[1]);
    const unsigned irp = system->Allocate(0x100);
    if (!device || !irp)
        return 0;
    memset(system->Host(irp, 0x100), 0, 0x100);
    system->Put(irp + 0x60, irp + 0x94);    // the stack location behind the head
    Request request{device->name, {}};
    std::copy(a, a + 9, request.words);
    requests[irp] = request;
    return irp;
}
unsigned Kernel::XIoBuildSynchronousFsdRequest(Thread &thread, const unsigned *a)
{
    // (function, device, buffer, bytes, offset, event, status block). They ask
    // which plug and play device stands behind; none does.
    const unsigned words[9] = {0, a[1], 0, 0, 0, 0, 0, a[5], a[6]};
    return XIoBuildDeviceIoControlRequest(thread, words);
}
unsigned Kernel::XIofCallDriver(Thread &, const unsigned *a)
{
    // (device, IRP)
    const auto found = requests.find(a[1]);
    if (found == requests.end())
        return Fail("An IRP the kernel did not build, from " + Where(Get(Reg::Eip))), 0;
    const Request request = found->second;
    requests.erase(found);
    system->Free(a[1]);
    const unsigned *w = request.words;
    unsigned returned = 0;
    const unsigned status = DeviceControl(request.device, w[0], w[2], w[3], w[4], w[5], returned);
    if (w[8])
        system->Put(w[8], (unsigned long long)returned << 32 | status);
    if (w[7])
        SetSignal(w[7], 1);
    return status;
}
unsigned Kernel::XMmAddVerifierThunks(Thread &, const unsigned *) { return NotImplemented; }
unsigned Kernel::XKeRemoveSystemServiceTable(Thread &, const unsigned *)
{
    service_table = service_count = 0;
    return 1;
}
// ------------------------------------------------- the memory of a process
void Kernel::Attach(Thread &thread, Process *process)
{
    thread.attached.push_back(process);
    MoveTo(thread);
}
void Kernel::Detach(Thread &thread)
{
    if (!thread.attached.empty())
        thread.attached.pop_back();
    MoveTo(thread);
}
void Kernel::MoveTo(Thread &thread)
{
    // The registers go over to the processor of the other process.
    Process *to = thread.Space();
    for (const auto &process : processes)
        if (process.get() == to)
            system->Put(thread.body + 0x44, Body(process));
    system->Put<unsigned char>(thread.body + 0x165, thread.attached.empty() ? 0 : 1);
    if (to == now)
        return;
    cpu->Save(thread.registers);
    Enter(to);
    cpu->Restore(thread.registers);
    memory->kernel = true;
    thread.exceptions = system->Get<unsigned>(0xffdff000);
    SetThreadBlock(thread);
}
unsigned Kernel::XKeAttachProcess(Thread &thread, const unsigned *a)
{
    const auto object = FromBody(a[0]);
    if (!object || object->kind != Kind::Process)
        return Fail("No process to attach to"), 0;
    Attach(thread, static_cast<Process *>(object.get()));
    return 0;
}
unsigned Kernel::XKeDetachProcess(Thread &thread, const unsigned *) { return Detach(thread), 0; }
unsigned Kernel::XKeStackAttachProcess(Thread &thread, const unsigned *a) { return XKeAttachProcess(thread, a); }
unsigned Kernel::XKeUnstackDetachProcess(Thread &thread, const unsigned *) { return Detach(thread), 0; }
// --------------------------------------------------- calls into user mode
unsigned Kernel::XKeUserModeCallback(Thread &thread, const unsigned *a)
{
    // (function, in, bytes, out, out bytes). USER32 answers through
    // NtCallbackReturn, with any number of services in between.
    UserState inner;
    for (int i = 0; i < 8; ++i)
        inner.general[i] = Get(i);
    inner.eip = Get(Reg::Eip);
    inner.flags = Get(Reg::Eflags);
    inner.exceptions = system->Get<unsigned>(0xffdff000);
    const unsigned out = a[3], out_size = a[4], stack = thread.user_stack, size = (a[2] + 3) & ~3u;
    const unsigned data = (stack - size) & ~3u, frame = data - 16;
    std::vector<unsigned char> bytes(a[2]);
    const unsigned head[4] = {0, a[0], data, a[2]};
    if (!memory->Read(a[1], bytes.data(), a[2]) || !memory->Write(data, bytes.data(), a[2]) || !memory->Write(frame, head, 16))
        return AccessViolation;
    unsigned chain = 0;
    memory->Get(thread.teb, chain);
    Return back;
    back.stack = inner.general[Reg::Esp];
    back.callback = true;
    back.done = [this, &thread, inner, out, out_size, stack, chain](unsigned status) {
        const auto answer = thread.answer;
        memory->Put(thread.teb, chain);
        thread.user_stack = stack;
        thread.in_kernel = true;
        thread.exceptions = inner.exceptions;
        SetThreadBlock(thread);
        for (int i = 0; i < 8; ++i)
            Set(i, inner.general[i]);
        Set(Reg::Eip, inner.eip);
        Set(Reg::Eflags, inner.flags);
        Set(Reg::Eax, status);
        system->Put(out, answer[0]);
        system->Put(out_size, answer[1]);
    };
    thread.returns.push_back(std::move(back));
    no_result = true;
    thread.in_kernel = false;
    SetThreadBlock(thread);
    Set(Reg::Esp, frame);
    Set(Reg::Eip, callback_entry);
    return 0;
}
unsigned Kernel::NtCallbackReturn(Thread &thread, const unsigned *a)
{
    // (answer, bytes, status)
    while (!thread.returns.empty() && !thread.returns.back().callback)
        thread.returns.pop_back();
    if (thread.returns.empty())
        return 0xc0000258;    // STATUS_NO_CALLBACK_ACTIVE
    const Return back = std::move(thread.returns.back());
    thread.returns.pop_back();
    thread.answer = {a[0], a[1]};
    no_result = true;
    memory->kernel = true;
    back.done(a[2]);
    return 0;
}
// ------------------------------------------------- names, handles, tokens
unsigned Kernel::XObQueryNameString(Thread &, const unsigned *a)
{
    // (object, UNICODE_STRING and its text, bytes, returned)
    const auto object = FromBody(a[0]);
    const std::u16string name = object ? object->name : u"";
    const unsigned bytes = unsigned(name.size() * 2), need = name.empty() ? 8 : 8 + bytes + 2;
    system->Put(a[3], need);
    if (a[2] < need)
        return InfoLengthMismatch;
    const unsigned head[2] = {name.empty() ? 0 : bytes | (bytes + 2) << 16, name.empty() ? 0 : a[1] + 8};
    memory->Put(a[1], head);
    if (!name.empty())
        memory->Write(a[1] + 8, name.c_str(), bytes + 2);
    return Success;
}
unsigned Kernel::XObFindHandleForObject(Thread &, const unsigned *a)
{
    // (process, object, type, attributes, out)
    const auto owner = FromBody(a[0]);
    if (owner && owner->kind == Kind::Process)
        for (const auto &[handle, entry] : static_cast<Process &>(*owner).handles)
            if (entry.object->body == a[1])
                return system->Put(a[4], handle), 1;
    return 0;
}
unsigned Kernel::XObGetObjectSecurity(Thread &, const unsigned *a)
{
    system->Put(a[1], 0u);
    system->Put<unsigned char>(a[2], 0);
    return Success;
}
unsigned Kernel::XObReleaseObjectSecurity(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XPsRevertToSelf(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XPsSetProcessPriorityByClass(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XPoRequestShutdownEvent(Thread &, const unsigned *a)
{
    // Set when the machine shuts down, which nobody does yet.
    if (!shutdown_event)
    {
        const auto event = std::make_shared<Event>();
        event->manual = true;
        shutdown_event = event;
    }
    system->Put(a[0], Hold(shutdown_event));
    return Success;
}
unsigned Kernel::XPoSetSystemState(Thread &, const unsigned *) { return 0; }
unsigned Kernel::XSeCreateAccessState(Thread &thread, const unsigned *a)
{
    // (state, more, access, mapping): what is wanted counts as granted later
    memset(system->Host(a[0], 0x74), 0, 0x74);
    system->Put(a[0] + 0x10, a[2]);
    system->Put(a[0] + 0x18, a[2]);
    system->Put(a[0] + 0x30, a[1]);
    const unsigned subject = a[0] + 0x1c;
    return XSeCaptureSubjectContext(thread, &subject);
}
unsigned Kernel::XSeDeleteAccessState(Thread &thread, const unsigned *a)
{
    const unsigned subject = a[0] + 0x1c;
    return XSeReleaseSubjectContext(thread, &subject);
}
unsigned Kernel::XSeCreateClientSecurity(Thread &, const unsigned *a)
{
    memset(system->Host(a[3], 0x3c), 0, 0x3c);
    system->Put(a[3] + 0x0c, Hold(SystemToken()));
    return Success;
}
unsigned Kernel::XSeDeassignSecurity(Thread &, const unsigned *a)
{
    if (const unsigned descriptor = system->Get<unsigned>(a[0]))
        system->Free(descriptor);
    system->Put(a[0], 0u);
    return Success;
}
unsigned Kernel::XSeImpersonateClientEx(Thread &, const unsigned *) { return Success; }
unsigned Kernel::XSeReleaseSecurityDescriptor(Thread &, const unsigned *) { return 0; }
unsigned Kernel::TokenInformation(unsigned type, std::vector<unsigned char> &block, unsigned base)
{
    auto add = [&](std::initializer_list<unsigned> words) {
        for (const unsigned word : words)
            block.insert(block.end(), reinterpret_cast<const unsigned char *>(&word), reinterpret_cast<const unsigned char *>(&word) + 4);
    };
    // S-1-5-18, the system itself; S-1-5-32-544, the administrators
    switch (type)
    {
    case 1: add({base + 8, 0, 0x101, 0x05000000, 18}); break;                                       // TokenUser
    case 2: add({1, base + 12, 0xf, 0x201, 0x05000000, 32, 544}); break;                            // TokenGroups
    case 3: add({0}); break;                                                                        // TokenPrivileges
    case 4: case 5: add({base + 4, 0x101, 0x05000000, 18}); break;                                  // owner, group
    case 8: add({1}); break;                                                                        // TokenType: primary
    case 10: add({0x3e8, 0, 0x3e7, 0, 0xffffffff, 0x7fffffff, 1, 0, 0, 0, 1, 0, 0x3e9, 0}); break;   // TokenStatistics
    case 12: add({0}); break;                                                                       // TokenSessionId
    default: return InvalidInfoClass;
    }
    return Success;
}
unsigned Kernel::XSeQueryInformationToken(Thread &, const unsigned *a)
{
    // (token, class, out): a block of pool, or the session id itself
    std::vector<unsigned char> block;
    if (a[1] == 12)
        return system->Put(a[2], 0u), Success;
    const unsigned at = system->Allocate(64);
    if (const unsigned status = TokenInformation(a[1], block, at))
        return system->Free(at), status;
    memcpy(system->Host(at, 64), block.data(), block.size());
    system->Put(a[2], at);
    return Success;
}
unsigned Kernel::OpenToken(unsigned out, unsigned access) { return memory->Put(out, NewHandle(SystemToken(), access)) ? Success : AccessViolation; }
unsigned Kernel::NtOpenProcessToken(Thread &, const unsigned *a) { return OpenToken(a[2], a[1]); }
unsigned Kernel::NtOpenProcessTokenEx(Thread &, const unsigned *a)
{
    kernel_handle = memory->kernel && a[2] & 0x200;
    return OpenToken(a[3], a[1]);
}
unsigned Kernel::NtOpenThreadToken(Thread &, const unsigned *) { return 0xc000007c; }    // STATUS_NO_TOKEN
unsigned Kernel::NtOpenThreadTokenEx(Thread &, const unsigned *) { return 0xc000007c; }
unsigned Kernel::NtQueryInformationToken(Thread &, const unsigned *a)
{
    // (token, class, buffer, bytes, returned)
    if (!FindHandle(a[0]))
        return InvalidHandle;
    std::vector<unsigned char> block;
    if (const unsigned status = TokenInformation(a[1], block, a[2]))
        return status;
    if (a[4])
        memory->Put(a[4], unsigned(block.size()));
    if (a[3] < block.size())
        return BufferTooSmall;
    return memory->Write(a[2], block.data(), unsigned(block.size())) ? Success : AccessViolation;
}
unsigned Kernel::NtAdjustPrivilegesToken(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtQueryObject(Thread &thread, const unsigned *a)
{
    // (handle, class, buffer, bytes, returned)
    const auto object = Referenced(thread, a[0]);
    if (!object)
        return InvalidHandle;
    if (a[1] == 0)    // ObjectBasicInformation
    {
        const Handle *handle = FindHandle(a[0]);
        unsigned out[14] = {0, handle ? handle->access : 0x1f0fff, 1, 1};
        if (a[4])
            memory->Put(a[4], 56u);
        return a[3] != 56 ? InfoLengthMismatch : memory->Put(a[2], out) ? Success : AccessViolation;
    }
    if (a[1] == 4)    // ObjectHandleFlagInformation
        return memory->Put(a[2], (unsigned short)0) ? Success : AccessViolation;
    if (a[1] != 1)
        return InvalidInfoClass;
    const unsigned bytes = unsigned(object->name.size() * 2), need = 8 + (bytes ? bytes + 2 : 0);
    if (a[4])
        memory->Put(a[4], need);
    if (a[3] < need)
        return InfoLengthMismatch;
    const unsigned head[2] = {bytes ? bytes | (bytes + 2) << 16 : 0, bytes ? a[2] + 8 : 0};
    return memory->Put(a[2], head) && (!bytes || memory->Write(a[2] + 8, object->name.c_str(), bytes + 2)) ? Success : AccessViolation;
}
unsigned Kernel::NtSetInformationObject(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtSetSecurityObject(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtQueryDefaultUILanguage(Thread &, const unsigned *a) { return memory->Put(a[0], (unsigned short)0x409) ? Success : AccessViolation; }
unsigned Kernel::NtSetDefaultUILanguage(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtSetDefaultLocale(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtSetSystemInformation(Thread &thread, const unsigned *a)
{
    // (class, buffer, bytes)
    if (a[0] == 38 && (options.system || options.win32k))    // SystemExtendServiceTableInformation
    {
        // SMSS loads WIN32K.SYS for the session. A thread of the system runs
        // its entry, and SMSS waits for it.
        if (service_table)
            return Success;
        for (const auto &process : processes)
            if (process->id == 4)
                return WaitThen(thread, {NewSystemThread(*process, [this](Thread &self) { StartWin32k(self); })}, 0,
                                [](unsigned status) { return status; });
    }
    if (a[0] == 47)    // SystemSessionCreate: the one session there is
        return memory->Put(a[1], 0u) ? Success : AccessViolation;
    if (a[0] == 39 || a[0] == 48)    // SystemPrioritySeparation, SystemSessionDetach
        return Success;
    if (a[0] != 26 || !memory->kernel)    // SystemLoadGdiDriverInformation
    {
        Log("NtSetSystemInformation class " + std::to_string(a[0]) + " is not there yet");
        return InvalidInfoClass;
    }
    // name, base, section, entry, exports
    std::u16string path;
    if (!ReadString(a[1], path))
        return AccessViolation;
    const std::u16string file = path.substr(path.rfind(u'\\') + 1);
    unsigned status;
    Module *module = LoadModule(std::string(file.begin(), file.end()), status);
    if (!module)
        return status;
    { char at[16]; snprintf(at, sizeof at, "%08x", module->base); Log("driver " + module->name + " at " + at); }
    const Image &image = *module->image;
    system->Put(a[1] + 8, module->base);
    system->Put(a[1] + 12, module->base);
    system->Put(a[1] + 16, module->base + image.entry);
    system->Put(a[1] + 20, module->base + image.exports);
    return status;
}
unsigned Kernel::NtDeviceIoControlFile(Thread &thread, const unsigned *a)
{
    // (file, event, apc, context, status block, code, in, bytes, out, bytes)
    const auto object = Referenced(thread, a[0]);
    if (!object)
        return InvalidHandle;
    unsigned returned = 0;
    const auto input = std::dynamic_pointer_cast<InputDevice>(object);
    const unsigned status = input ? InputControl(*input, a[5], a[8], a[9], returned)
                                  : DeviceControl(object->name, a[5], a[6], a[7], a[8], a[9], returned);
    const unsigned result[2] = {status, returned};
    return memory->Put(a[4], result) ? status : unsigned(AccessViolation);
}
unsigned Kernel::NtCancelIoFile(Thread &, const unsigned *a)
{
    const unsigned result[2] = {};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
} // namespace Nt
