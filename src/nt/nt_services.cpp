// SPDX-License-Identifier: GPL-2.0-or-later
// The services of NeoXP's kernel for memory, sections, objects, waits,
// threads and questions about the system. Those for files are in nt_files.cpp.
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
namespace Nt
{
using X86::Reg;
static constexpr unsigned CurrentProcess = 0xffffffff, CurrentThread = 0xfffffffe;
Kernel::Service Kernel::Body(std::string_view name)
{
#define NT_SERVICE(service) if (name == #service) return &Kernel::service;
#include "nt_services.inc"
#undef NT_SERVICE
    return nullptr;
}
// ------------------------------------------------------------------ handles
unsigned Kernel::NewHandle(ObjectRef object, unsigned access)
{
    const unsigned handle = next_handle;
    next_handle += 4;
    handles[handle] = {std::move(object), access};
    return handle;
}
Handle *Kernel::FindHandle(unsigned handle)
{
    auto found = handles.find(handle & ~3u);
    return found == handles.end() ? nullptr : &found->second;
}
ObjectRef Kernel::Referenced(Thread &thread, unsigned handle)
{
    if (handle == CurrentProcess)
        return process;
    if (handle == CurrentThread)
    {
        for (auto &one : threads)
            if (one.get() == &thread)
                return one;
        return nullptr;
    }
    Handle *found = FindHandle(handle);
    return found ? found->object : nullptr;
}
bool Kernel::ReadString(unsigned address, std::u16string &text)
{
    struct { unsigned short length, maximum; unsigned buffer; } string;
    text.clear();
    if (!memory->Get(address, string))
        return false;
    text.resize(string.length / 2);
    return memory->Read(string.buffer, text.data(), unsigned(text.size() * 2));
}
unsigned Kernel::ReadName(unsigned attributes, std::u16string &name)
{
    unsigned fields[4];    // Length, RootDirectory, ObjectName, Attributes
    name.clear();
    if (!attributes)
        return Success;
    if (!memory->Get(attributes, fields))
        return AccessViolation;
    if (fields[0] != 24)
        return InvalidParameter;
    if (fields[2] && !ReadString(fields[2], name))
        return AccessViolation;
    if (fields[1] && !name.empty())
    {
        Handle *root = FindHandle(fields[1]);
        if (!root)
            return InvalidHandle;
        name = root->object->name + (root->object->name.ends_with(u'\\') ? u"" : u"\\") + name;
    }
    return Success;
}
template <typename T>
unsigned Kernel::Create(unsigned out, unsigned attributes, unsigned access, std::shared_ptr<T> made)
{
    std::u16string name;
    unsigned status = ReadName(attributes, name), flags = 0, probe = 0;
    if (status)
        return status;
    if (!memory->Get(out, probe))
        return AccessViolation;
    if (attributes)
        memory->Get(attributes + 12, flags);
    ObjectRef object = made;
    if (!name.empty())
    {
        if (auto existing = names[name].lock())
        {
            if (!(flags & 0x80))    // OBJ_OPENIF
                return ObjectNameCollision;
            if (existing->kind != made->kind)
                return ObjectTypeMismatch;
            object = existing;
            status = ObjectNameExists;
        }
        else
        {
            made->name = name;
            names[name] = made;
        }
    }
    memory->Put(out, NewHandle(object, access));
    return status;
}
unsigned Kernel::Open(unsigned out, unsigned attributes, unsigned access, Kind kind)
{
    std::u16string name;
    if (const unsigned status = ReadName(attributes, name))
        return status;
    auto found = names.find(name);
    const auto object = found == names.end() ? nullptr : found->second.lock();
    if (!object)
        return ObjectNameNotFound;
    if (object->kind != kind)
        return ObjectTypeMismatch;
    return memory->Put(out, NewHandle(object, access)) ? Success : AccessViolation;
}
unsigned Kernel::NtClose(Thread &, const unsigned *a) { return handles.erase(a[0] & ~3u) ? Success : InvalidHandle; }
unsigned Kernel::NtDuplicateObject(Thread &thread, const unsigned *a)
{
    // (source process, source, target process, out, access, attributes, options)
    const auto object = Referenced(thread, a[1]);
    if (!object)
        return InvalidHandle;
    Handle *source = FindHandle(a[1]);
    const unsigned access = a[6] & 2 ? source ? source->access : 0x1f0fff : a[4];
    if (a[3] && !memory->Put(a[3], NewHandle(object, access)))
        return AccessViolation;
    if (a[6] & 1)
        handles.erase(a[1] & ~3u);
    return Success;
}
// ------------------------------------------------------------------- memory
unsigned Kernel::NtAllocateVirtualMemory(Thread &, const unsigned *a)
{
    unsigned base, size;
    if (!memory->Get(a[1], base) || !memory->Get(a[3], size))
        return AccessViolation;
    const unsigned status = memory->Allocate(base, size, a[4], a[5]);
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[3], size);
    return status;
}
unsigned Kernel::NtFreeVirtualMemory(Thread &, const unsigned *a)
{
    unsigned base, size;
    if (!memory->Get(a[1], base) || !memory->Get(a[2], size))
        return AccessViolation;
    const unsigned status = memory->Free(base, size, a[3]);
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[2], size);
    return status;
}
unsigned Kernel::NtProtectVirtualMemory(Thread &, const unsigned *a)
{
    unsigned base, size, old = 0;
    if (!memory->Get(a[1], base) || !memory->Get(a[2], size))
        return AccessViolation;
    const unsigned status = memory->Protect(base, size, a[3], old);
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[2], size), memory->Put(a[4], old);
    return status;
}
unsigned Kernel::NtQueryVirtualMemory(Thread &, const unsigned *a)
{
    // (process, address, class, buffer, bytes, returned)
    const unsigned address = a[1] & ~0xfffu;
    if (address > AddressSpace::Highest)
        return InvalidParameter;
    const Region *region = memory->Find(address);
    if (a[2] == 2)
    {
        if (!region || region->file.empty())
            return region ? 0xc0000098 : InvalidParameter;    // STATUS_FILE_INVALID
        const std::u16string name = u"\\Device\\HarddiskVolume1" + std::u16string(region->file.begin(), region->file.end());
        const unsigned bytes = unsigned(name.size() * 2), need = bytes + 10;
        if (a[5])
            memory->Put(a[5], need);
        if (a[4] < need)
            return InfoLengthMismatch;
        const unsigned head[2] = {bytes | (bytes + 2) << 16, a[3] + 8};
        return memory->Put(a[3], head) && memory->Write(a[3] + 8, name.c_str(), bytes + 2) ? Success : AccessViolation;
    }
    if (a[2])
        return InvalidInfoClass;
    if (a[4] < 28)
        return InfoLengthMismatch;
    unsigned out[7] = {address, 0, 0, 0, Mem::Free, Page::NoAccess, 0};
    if (region)
    {
        const size_t first = (address - region->base) >> 12;
        size_t last = first;
        while (last < region->pages.size() && region->pages[last] == region->pages[first])
            ++last;
        out[1] = region->base;
        out[2] = region->allocation_protect;
        out[3] = unsigned(last - first) << 12;
        out[4] = region->pages[first] ? Mem::Commit : Mem::Reserve;
        out[5] = region->pages[first];
        out[6] = region->type;
    }
    else
    {
        const auto next = memory->Regions().upper_bound(address);
        out[3] = (next == memory->Regions().end() ? AddressSpace::Highest + 1 : next->first) - address;
    }
    if (a[5])
        memory->Put(a[5], 28u);
    return memory->Put(a[3], out) ? Success : AccessViolation;
}
unsigned Kernel::CopyMemory(const unsigned *a, bool write)
{
    // (process, address there, buffer here, bytes, returned)
    std::vector<unsigned char> bytes(std::min(a[3], 0x7fff0000u));
    const unsigned from = write ? a[2] : a[1], to = write ? a[1] : a[2];
    if (!memory->Read(from, bytes.data(), unsigned(bytes.size())))
        return write ? AccessViolation : 0x8000000d;    // STATUS_PARTIAL_COPY
    if (!memory->Write(to, bytes.data(), unsigned(bytes.size())))
        return AccessViolation;
    return !a[4] || memory->Put(a[4], unsigned(bytes.size())) ? Success : AccessViolation;
}
unsigned Kernel::NtReadVirtualMemory(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    return object == process ? CopyMemory(a, false) : InvalidHandle;
}
unsigned Kernel::NtWriteVirtualMemory(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    return object == process ? CopyMemory(a, true) : InvalidHandle;
}
unsigned Kernel::NtFlushInstructionCache(Thread &, const unsigned *a)
{
    if (!a[1])
        cpu->FlushCode();
    else
        cpu->InvalidateCode(a[1] & ~0xfffu, ((a[1] & 0xfff) + a[2] + 0xfff) & ~0xfffu);
    return Success;
}
unsigned Kernel::NtCreateSection(Thread &, const unsigned *a)
{
    // (out, access, attributes, size, protection, kind, file)
    auto section = std::make_shared<Section>();
    section->protect = a[4];
    section->attributes = a[5];
    unsigned long long size = 0;
    if (a[3] && !memory->Get(a[3], size))
        return AccessViolation;
    if (size >> 31)
        return SectionTooBig;
    std::vector<unsigned char> bytes;
    if (a[6])
    {
        unsigned status;
        const auto file = Get<File>(a[6], Kind::File, status);
        if (!file)
            return status;
        const unsigned error = ReadWhole(*file, bytes);
        if (error)
            return error;
        section->file = file->path;
    }
    if (a[5] & Mem::Image)
    {
        if (!a[6])
            return InvalidParameter;
        section->image = Image::Parse(std::move(bytes), section->file);
        if (!section->image)
            return InvalidImage;
        section->size = section->image->size;
    }
    else
    {
        if (!size)
            size = bytes.size();
        if (!size)
            return a[6] ? 0xc000011e : InvalidParameter;    // STATUS_MAPPED_FILE_SIZE_ZERO
        // The pages are a copy of the file: what is written into a view does
        // not reach the file yet.
        section->size = unsigned(size);
        section->memory = std::make_shared<HostMemory>(unsigned(size));
        if (!section->memory->bytes)
            return NoMemory;
        memcpy(section->memory->bytes, bytes.data(), std::min<size_t>(bytes.size(), size));
    }
    return Create(a[0], a[2], a[1], section);
}
unsigned Kernel::NtOpenSection(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Section); }
unsigned Kernel::NtQuerySection(Thread &, const unsigned *a)
{
    unsigned status;
    const auto section = Get<Section>(a[0], Kind::Section, status);
    if (!section)
        return status;
    unsigned out[12] = {};
    unsigned bytes = 16;
    if (a[1] == 0)
    {
        out[1] = section->attributes;
        out[2] = section->size;
    }
    else if (a[1] == 1 && section->image)
    {
        const Image &image = *section->image;
        bytes = 48;
        out[0] = image.base + image.entry;
        out[2] = image.stack_reserve;
        out[3] = image.stack_commit;
        out[4] = image.subsystem;
        out[5] = image.minor | image.major << 16;
        out[7] = image.characteristics | image.dll_characteristics << 16;
        out[8] = image.machine | 1 << 16;
        out[10] = unsigned(image.bytes.size());
        out[11] = image.checksum;
    }
    else
        return a[1] == 1 ? 0xc0000049 : InvalidInfoClass;    // STATUS_SECTION_NOT_IMAGE
    if (a[3] < bytes)
        return InfoLengthMismatch;
    if (a[4])
        memory->Put(a[4], bytes);
    return memory->Write(a[2], out, bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtMapViewOfSection(Thread &, const unsigned *a)
{
    // (section, process, base, zero bits, commit, offset, size, inherit, type, protection)
    unsigned status, base, size;
    const auto section = Get<Section>(a[0], Kind::Section, status);
    if (!section)
        return status;
    unsigned long long offset = 0;
    if (!memory->Get(a[2], base) || !memory->Get(a[6], size) || (a[5] && !memory->Get(a[5], offset)))
        return AccessViolation;
    if (section->image)
    {
        status = section->image->Map(*memory, base);
        size = section->image->size;
    }
    else
    {
        if (!AddressSpace::ValidProtect(a[9]))
            return InvalidPageProtection;
        offset &= ~0xffffull;
        if (offset >= section->size)
            return 0xc000001f;    // STATUS_INVALID_VIEW_SIZE
        if (!size)
            size = section->size - unsigned(offset);
        if (size > section->memory->size - offset)
            return 0xc000001f;
        size = (size + 0xfff) & ~0xfffu;
        status = memory->Map(base, size, a[9], Mem::Mapped, section->memory, section->file, unsigned(offset));
    }
    if (Good(status))
        memory->Put(a[2], base), memory->Put(a[6], size);
    return status;
}
unsigned Kernel::NtUnmapViewOfSection(Thread &, const unsigned *a) { return memory->Unmap(a[1]); }
// -------------------------------------------------------- objects and waits
unsigned Kernel::NtCreateEvent(Thread &, const unsigned *a)
{
    auto event = std::make_shared<Event>();
    event->manual = a[3] == 0;    // NotificationEvent
    event->set = a[4] & 0xff;
    return Create(a[0], a[2], a[1], event);
}
unsigned Kernel::NtOpenEvent(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Event); }
unsigned Kernel::NtSetEvent(Thread &, const unsigned *a)
{
    unsigned status;
    const auto event = Get<Event>(a[0], Kind::Event, status);
    if (!event)
        return status;
    if (a[1] && !memory->Put(a[1], unsigned(event->set)))
        return AccessViolation;
    event->set = true;
    Wake();
    return Success;
}
unsigned Kernel::NtSetEventBoostPriority(Thread &thread, const unsigned *a)
{
    // For critical sections: the thread that waits longest goes on.
    const unsigned event[2] = {a[0], 0};
    return NtSetEvent(thread, event);
}
unsigned Kernel::NtResetEvent(Thread &, const unsigned *a)
{
    unsigned status;
    const auto event = Get<Event>(a[0], Kind::Event, status);
    if (!event)
        return status;
    if (a[1] && !memory->Put(a[1], unsigned(event->set)))
        return AccessViolation;
    event->set = false;
    return Success;
}
unsigned Kernel::NtClearEvent(Thread &thread, const unsigned *a)
{
    const unsigned both[2] = {a[0], 0};
    return NtResetEvent(thread, both);
}
unsigned Kernel::NtQueryEvent(Thread &, const unsigned *a)
{
    unsigned status;
    const auto event = Get<Event>(a[0], Kind::Event, status);
    if (!event)
        return status;
    if (a[1])
        return InvalidInfoClass;
    if (a[3] != 8)
        return InfoLengthMismatch;
    const unsigned out[2] = {event->manual ? 0u : 1u, event->set};
    if (a[4])
        memory->Put(a[4], 8u);
    return memory->Put(a[2], out) ? Success : AccessViolation;
}
unsigned Kernel::NtCreateMutant(Thread &thread, const unsigned *a)
{
    auto mutant = std::make_shared<Mutant>();
    if (a[3] & 0xff)
        mutant->Take(thread);
    return Create(a[0], a[2], a[1], mutant);
}
unsigned Kernel::NtOpenMutant(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Mutant); }
unsigned Kernel::NtReleaseMutant(Thread &thread, const unsigned *a)
{
    unsigned status;
    const auto mutant = Get<Mutant>(a[0], Kind::Mutant, status);
    if (!mutant)
        return status;
    if (mutant->owner != &thread)
        return MutantNotOwned;
    if (a[1] && !memory->Put(a[1], 1 - int(mutant->count)))
        return AccessViolation;
    if (!--mutant->count)
    {
        mutant->owner = nullptr;
        Wake();
    }
    return Success;
}
unsigned Kernel::NtCreateSemaphore(Thread &, const unsigned *a)
{
    auto semaphore = std::make_shared<Semaphore>();
    semaphore->count = int(a[3]);
    semaphore->limit = int(a[4]);
    if (semaphore->limit <= 0 || semaphore->count < 0 || semaphore->count > semaphore->limit)
        return InvalidParameter;
    return Create(a[0], a[2], a[1], semaphore);
}
unsigned Kernel::NtOpenSemaphore(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Semaphore); }
unsigned Kernel::NtReleaseSemaphore(Thread &, const unsigned *a)
{
    unsigned status;
    const auto semaphore = Get<Semaphore>(a[0], Kind::Semaphore, status);
    if (!semaphore)
        return status;
    if (int(a[1]) <= 0)
        return InvalidParameter;
    if (int(a[1]) > semaphore->limit - semaphore->count)
        return SemaphoreLimit;
    if (a[2] && !memory->Put(a[2], semaphore->count))
        return AccessViolation;
    semaphore->count += int(a[1]);
    Wake();
    return Success;
}
unsigned Kernel::NtCreateKeyedEvent(Thread &, const unsigned *a)
{
    return Create(a[0], a[2], a[1], std::make_shared<Object>(Kind::KeyedEvent));
}
unsigned Kernel::NtOpenKeyedEvent(Thread &, const unsigned *a)
{
    // \KernelObjects\CritSecOutOfMemoryEvent: what NTDLL waits with when it
    // can make no event for a critical section. The kernel makes it itself.
    std::u16string name;
    if (const unsigned status = ReadName(a[2], name))
        return status;
    if (name != u"\\KernelObjects\\CritSecOutOfMemoryEvent")
        return Open(a[0], a[2], a[1], Kind::KeyedEvent);
    return memory->Put(a[0], NewHandle(std::make_shared<Object>(Kind::KeyedEvent), a[1])) ? Success : AccessViolation;
}
bool Kernel::TryWait(Thread &thread, unsigned &status)
{
    auto take = [&](Object &object) {
        bool abandoned = false;
        if (object.kind == Kind::Mutant)
            std::swap(abandoned, static_cast<Mutant &>(object).abandoned);
        object.Take(thread);
        return abandoned;
    };
    if (thread.wait_all)
    {
        for (const auto &object : thread.wait)
            if (!object->Signaled(thread))
                return false;
        status = Success;
        for (const auto &object : thread.wait)
            if (take(*object))
                status = WaitAbandoned;
        return true;
    }
    for (unsigned i = 0; i < thread.wait.size(); ++i)
        if (thread.wait[i]->Signaled(thread))
        {
            status = take(*thread.wait[i]) ? WaitAbandoned + i : i;
            return true;
        }
    return false;
}
unsigned Kernel::Wait(Thread &thread, std::vector<ObjectRef> objects, bool all, bool alertable, unsigned timeout)
{
    thread.wait = std::move(objects);
    thread.wait_all = all && !thread.wait.empty();
    thread.alertable = alertable;
    thread.deadline = 0;
    long long time = 0;
    if (timeout && !memory->Get(timeout, time))
        return AccessViolation;
    unsigned status = Success;
    if (!thread.wait.empty() && TryWait(thread, status))
    {
        thread.wait.clear();
        return status;
    }
    if (alertable && !thread.apcs.empty())
    {
        thread.wait.clear();
        Set(Reg::Eax, UserApc);
        no_result = DeliverApc(thread);
        return UserApc;
    }
    if (timeout)
    {
        // Negative times count from now, others are times of the calendar.
        const long long left = time < 0 ? -time : time - (long long)SystemTime();
        if (left <= 0 || !time)
        {
            const bool delay = thread.wait.empty();
            thread.wait.clear();
            turn_over = true;
            return delay ? Success : Timeout;
        }
        // The longest wait a caller writes is the whole range.
        thread.deadline = left > (1ll << 62) ? 0 : InterruptTime() + (unsigned long long)left;
    }
    thread.state = Thread::State::Waiting;
    return Success;
}
void Kernel::Wake()
{
    const auto now = InterruptTime();
    for (size_t i = 0; i < threads.size(); ++i)
    {
        // The thread whose turn is next is asked first.
        Thread &thread = *threads[(turn + i) % threads.size()];
        if (thread.state != Thread::State::Waiting)
            continue;
        unsigned status = Success;
        if (!thread.wait.empty() && TryWait(thread, status))
            ;
        else if (thread.alertable && !thread.apcs.empty())
        {
            status = UserApc;
            thread.has_apc = true;
        }
        else if (thread.deadline && thread.deadline <= now)
            status = thread.wait.empty() ? Success : Timeout;
        else
            continue;
        thread.wait.clear();
        thread.deadline = 0;
        thread.result = status;
        thread.has_result = true;
        thread.state = Thread::State::Ready;
    }
}
unsigned Kernel::NtWaitForSingleObject(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    return object ? Wait(thread, {object}, false, a[1] & 0xff, a[2]) : InvalidHandle;
}
unsigned Kernel::NtWaitForMultipleObjects(Thread &thread, const unsigned *a)
{
    // (count, handles, type: 0 all, alertable, timeout)
    unsigned list[64];
    if (!a[0] || a[0] > 64)
        return 0xc00000ef;    // STATUS_INVALID_PARAMETER_1
    if (!memory->Read(a[1], list, a[0] * 4))
        return AccessViolation;
    std::vector<ObjectRef> objects;
    for (unsigned i = 0; i < a[0]; ++i)
        if (auto object = Referenced(thread, list[i]))
            objects.push_back(object);
        else
            return InvalidHandle;
    return Wait(thread, std::move(objects), a[2] == 0, a[3] & 0xff, a[4]);
}
unsigned Kernel::NtSignalAndWaitForSingleObject(Thread &thread, const unsigned *a)
{
    const auto signal = Referenced(thread, a[0]), object = Referenced(thread, a[1]);
    if (!signal || !object)
        return InvalidHandle;
    unsigned status = ObjectTypeMismatch;
    const unsigned event[2] = {a[0], 0}, semaphore[3] = {a[0], 1, 0};
    if (signal->kind == Kind::Event)
        status = NtSetEvent(thread, event);
    else if (signal->kind == Kind::Mutant)
        status = NtReleaseMutant(thread, event);
    else if (signal->kind == Kind::Semaphore)
        status = NtReleaseSemaphore(thread, semaphore);
    return status ? status : Wait(thread, {object}, false, a[2] & 0xff, a[3]);
}
unsigned Kernel::NtDelayExecution(Thread &thread, const unsigned *a) { return Wait(thread, {}, false, a[0] & 0xff, a[1]); }
unsigned Kernel::NtYieldExecution(Thread &thread, const unsigned *)
{
    turn_over = true;
    for (const auto &other : threads)
        if (other.get() != &thread && other->state == Thread::State::Ready && !other->suspended)
            return Success;
    return 0x40000024;    // STATUS_NO_YIELD_PERFORMED
}
// ------------------------------------------------------------------ threads
unsigned Kernel::NtCreateThread(Thread &, const unsigned *a)
{
    // (out, access, attributes, process, client id, context, initial teb, suspended)
    unsigned context[0xcc / 4], stack[5];
    if (!memory->Get(a[5], context) || !memory->Get(a[6], stack))
        return AccessViolation;
    auto thread = NewThread(context[0xb8 / 4], context[0xc4 / 4], stack[2], stack[3], stack[4], context[0xb0 / 4],
                            context[0xa4 / 4]);
    if (!thread)
        return NoMemory;
    thread->suspended = a[7] & 0xff ? 1 : 0;
    const unsigned id[2] = {0x100, thread->id};
    if (a[4])
        memory->Put(a[4], id);
    return memory->Put(a[0], NewHandle(thread, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtTerminateThread(Thread &thread, const unsigned *a)
{
    unsigned alive = 0;
    for (const auto &one : threads)
        alive += one->state != Thread::State::Ended;
    const auto object = a[0] ? Referenced(thread, a[0]) : Referenced(thread, CurrentThread);
    if (!object)
        return InvalidHandle;
    if (object->kind != Kind::Thread)
        return ObjectTypeMismatch;
    auto &target = static_cast<Thread &>(*object);
    if (!a[0] && alive == 1)
        return 0xc00000db;    // STATUS_CANT_TERMINATE_SELF
    if (target.state == Thread::State::Ended)
        return Success;
    EndThread(target, a[1]);
    if (alive == 1)
    {
        exit_status = a[1];
        ended = true;
    }
    return Success;
}
unsigned Kernel::NtSuspendThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    if (a[1] && !memory->Put(a[1], static_cast<Thread &>(*object).suspended))
        return AccessViolation;
    ++static_cast<Thread &>(*object).suspended;
    return Success;
}
unsigned Kernel::NtResumeThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    auto &target = static_cast<Thread &>(*object);
    if (a[1] && !memory->Put(a[1], target.suspended))
        return AccessViolation;
    target.suspended -= target.suspended ? 1 : 0;
    return Success;
}
unsigned Kernel::NtQueueApcThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    static_cast<Thread &>(*object).apcs.push_back({a[1], a[2], a[3], a[4]});
    Wake();
    return Success;
}
unsigned Kernel::NtTestAlert(Thread &thread, const unsigned *)
{
    if (!thread.apcs.empty())
    {
        Set(Reg::Eax, Success);
        no_result = DeliverApc(thread);
    }
    return Success;
}
unsigned Kernel::NtContinue(Thread &thread, const unsigned *a)
{
    if (!LoadContext(a[0]))
        return AccessViolation;
    no_result = true;
    if (a[1] & 0xff)
        DeliverApc(thread);
    return Success;
}
unsigned Kernel::NtRaiseException(Thread &thread, const unsigned *a)
{
    // (record, context, first chance)
    Record record = {};
    if (!memory->Read(a[0], &record, 20) || record.count > 15 ||
        !memory->Read(a[0] + 20, record.information, record.count * 4))
        return AccessViolation;
    if (!(a[2] & 0xff))
    {
        // Nobody took it: the process ends with the code of the exception.
        Log("unhandled exception");
        exit_status = record.code;
        ended = true;
        return Success;
    }
    if (!LoadContext(a[1]))
        return AccessViolation;
    no_result = true;
    Raise(thread, record, a[1]);
    return Success;
}
unsigned Kernel::NtRaiseHardError(Thread &, const unsigned *a)
{
    // (status, count, strings, parameters, options, response)
    char text[64];
    snprintf(text, sizeof text, "hard error %08x", a[0]);
    std::string line = text;
    for (unsigned i = 0; i < a[1] && i < 4; ++i)
    {
        unsigned value = 0;
        std::u16string word;
        memory->Get(a[3] + 4 * i, value);
        if ((a[2] >> i & 1) && ReadString(value, word))
            line += " \"" + std::string(word.begin(), word.end()) + "\"";
        else
        {
            snprintf(text, sizeof text, " %x", value);
            line += text;
        }
    }
    Log(line);
    if (a[5])
        memory->Put(a[5], 0u);    // ResponseReturnToCaller
    return Success;
}
unsigned Kernel::NtTerminateProcess(Thread &thread, const unsigned *a)
{
    if (!a[0])    // the other threads only
    {
        for (const auto &other : threads)
            if (other.get() != &thread && other->state != Thread::State::Ended)
                EndThread(*other, a[1]);
        return Success;
    }
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Process)
        return object ? ObjectTypeMismatch : InvalidHandle;
    exit_status = a[1];
    ended = true;
    return Success;
}
// ---------------------------------------------------------------- questions
unsigned Kernel::NtQueryInformationProcess(Thread &, const unsigned *a)
{
    unsigned out[6] = {}, bytes = 4;
    switch (a[1])
    {
    case 0:    // ProcessBasicInformation
        out[0] = Pending, out[1] = peb, out[2] = 1, out[3] = 8, out[4] = 0x100;
        bytes = 24;
        break;
    case 7: break;                          // ProcessDebugPort: no debugger
    case 0x0c: out[0] = 1; break;           // ProcessDefaultHardErrorMode
    case 0x18: break;                       // ProcessSessionInformation
    case 0x22: out[0] = execute_flags; break;
    case 0x24: out[0] = cookie; break;      // ProcessCookie, for RtlEncodePointer
    default: return InvalidInfoClass;
    }
    if (a[3] != bytes)
        return InfoLengthMismatch;
    if (a[4])
        memory->Put(a[4], bytes);
    return memory->Write(a[2], out, bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtSetInformationProcess(Thread &, const unsigned *a)
{
    if (a[1] == 0x22)
        return memory->Get(a[2], execute_flags) ? Success : AccessViolation;
    return a[1] == 0x0c || a[1] == 0x12 || a[1] == 5 ? Success : InvalidInfoClass;
}
unsigned Kernel::NtQueryInformationThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    const auto &target = static_cast<Thread &>(*object);
    unsigned out[7] = {}, bytes = 4, alive = 0;
    switch (a[1])
    {
    case 0:    // ThreadBasicInformation
        out[0] = target.exit_status, out[1] = target.teb, out[2] = 0x100, out[3] = target.id, out[4] = 1, out[5] = 8;
        bytes = 28;
        break;
    case 9: out[0] = target.start; break;    // ThreadQuerySetWin32StartAddress
    case 12:                                 // ThreadAmILastThread
        for (const auto &one : threads)
            alive += one->state != Thread::State::Ended;
        out[0] = alive == 1;
        break;
    default: return InvalidInfoClass;
    }
    if (a[3] != bytes)
        return InfoLengthMismatch;
    if (a[4])
        memory->Put(a[4], bytes);
    return memory->Write(a[2], out, bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtSetInformationThread(Thread &, const unsigned *a)
{
    // Priorities, the affinity and the start address: one processor and
    // turns of equal length have no use for them yet.
    return a[1] >= 2 && a[1] <= 4 ? Success : a[1] == 9 || a[1] == 13 || a[1] == 14 || a[1] == 17 ? Success : InvalidInfoClass;
}
unsigned Kernel::NtQuerySystemInformation(Thread &, const unsigned *a)
{
    unsigned out[12] = {}, bytes = 0;
    switch (a[0])
    {
    case 0:    // SystemBasicInformation
        out[1] = 156250, out[2] = 4096, out[3] = 0x1ff7c, out[4] = 1, out[5] = 0x1ffef, out[6] = 0x10000;
        out[7] = AddressSpace::Lowest, out[8] = AddressSpace::Highest, out[9] = 1, out[10] = 1;
        bytes = 44;
        break;
    case 1:    // SystemProcessorInformation: a Pentium III
        out[0] = 6 << 16, out[1] = 0x0800, out[2] = 0x3fff;
        bytes = 12;
        break;
    case 3:    // SystemTimeOfDayInformation
    {
        const unsigned long long now = SystemTime(), start = now - InterruptTime();
        memcpy(out, &start, 8);
        memcpy(out + 2, &now, 8);
        bytes = 32;
        break;
    }
    case 0x23: bytes = 2; break;    // SystemKernelDebuggerInformation: none
    default:
    {
        char text[64];
        snprintf(text, sizeof text, "NtQuerySystemInformation class %u is not there yet", a[0]);
        Log(text);
        return InvalidInfoClass;
    }
    }
    if (a[3])
        memory->Put(a[3], bytes);
    if (a[2] < bytes)
        return InfoLengthMismatch;
    return memory->Write(a[1], out, bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtQuerySystemTime(Thread &, const unsigned *a) { return memory->Put(a[0], SystemTime()) ? Success : AccessViolation; }
unsigned Kernel::NtQueryPerformanceCounter(Thread &, const unsigned *a)
{
    const unsigned long long frequency = 10000000;
    if (a[1] && !memory->Put(a[1], frequency))
        return AccessViolation;
    return memory->Put(a[0], InterruptTime()) ? Success : AccessViolation;
}
unsigned Kernel::NtQueryDefaultLocale(Thread &, const unsigned *a) { return memory->Put(a[1], 0x409u) ? Success : AccessViolation; }
unsigned Kernel::NtQueryDebugFilterState(Thread &, const unsigned *a) { return a[1] == 0; }    // errors only
unsigned Kernel::NtDisplayString(Thread &, const unsigned *a)
{
    std::u16string text;
    if (!ReadString(a[0], text))
        return AccessViolation;
    std::string narrow;
    for (const char16_t c : text)
        if (c != u'\r')
            narrow += c < 0x80 ? char(c) : '?';
    if (options.print)
        options.print(narrow);
    return Success;
}
// The directories of the object manager are not there yet: names of objects
// are whole paths, and no directory can be opened.
unsigned Kernel::NtOpenDirectoryObject(Thread &, const unsigned *) { return ObjectNameNotFound; }
unsigned Kernel::NtOpenSymbolicLinkObject(Thread &, const unsigned *) { return ObjectNameNotFound; }
} // namespace Nt
