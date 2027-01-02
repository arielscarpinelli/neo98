// SPDX-License-Identifier: GPL-2.0-or-later
// The services of NeoXP's kernel for memory, sections, objects, waits,
// threads and questions about the system. Those for files are in nt_files.cpp.
#include "nt_kernel.h"
#include <algorithm>
#include <sys/stat.h>
#include <cstring>
#include <limits>
#include <utility>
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
    // MAXIMUM_ALLOWED and the generic rights stand for rights of the type.
    // All is granted here, so a handle gets everything its type knows.
    if (access & 0xf2000000)
    {
        unsigned all = 0x1f0fff;
        if (object->kind == Kind::File)
            all = 0x1f01ff;
        else if (object->kind == Kind::Key)
            all = 0xf003f;
        else if (const auto known = std::dynamic_pointer_cast<KernelObject>(object))
            all = known->type == types["Desktop"] ? 0xf01ff : known->type == types["WindowStation"] ? 0xf037f : all;
        access = (access & 0x0dffffff) | all;
    }
    if (kernel_handle)
    {
        // OBJ_KERNEL_HANDLE: good in every process, for the kernel only.
        const unsigned handle = next_system_handle;
        next_system_handle += 4;
        kernel_handle = false;
        system_handles[handle] = {std::move(object), access};
        return handle;
    }
    const unsigned handle = now->next_handle;
    now->next_handle += 4;
    Handle &made = now->handles[handle] = {std::move(object), access};
    made.inherit = inherit_handle;
    inherit_handle = false;
    return handle;
}
Handle *Kernel::FindHandle(unsigned handle)
{
    auto &table = handle >> 31 && memory->kernel ? system_handles : now->handles;
    auto found = table.find(handle & ~3u);
    return found == table.end() ? nullptr : &found->second;
}
bool Kernel::CloseHandle(unsigned handle)
{
    auto &table = handle >> 31 && memory->kernel ? system_handles : now->handles;
    return table.erase(handle & ~3u);
}
ObjectRef Kernel::Referenced(Thread &thread, unsigned handle)
{
    if (handle == CurrentProcess)
    {
        for (auto &one : processes)
            if (one.get() == now)
                return one;
        return nullptr;
    }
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
    kernel_handle = false;
    if (!attributes)
        return Success;
    if (!memory->Get(attributes, fields))
        return AccessViolation;
    if (fields[0] != 24)
        return InvalidParameter;
    kernel_handle = memory->kernel && (fields[3] & 0x200);
    inherit_handle = fields[3] & 2;    // OBJ_INHERIT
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
unsigned Kernel::Open(unsigned out, unsigned attributes, unsigned access, Kind kind)
{
    std::u16string name;
    if (const unsigned status = ReadName(attributes, name))
        return status;
    const auto object = Named(name, kind != Kind::Link);
    if (!object)
        return ObjectNameNotFound;
    if (object->kind != kind)
        return ObjectTypeMismatch;
    return memory->Put(out, NewHandle(object, access)) ? Success : AccessViolation;
}
unsigned Kernel::NtClose(Thread &, const unsigned *a) { return CloseHandle(a[0]) ? Success : InvalidHandle; }
unsigned Kernel::NtDuplicateObject(Thread &thread, const unsigned *a)
{
    // (source process, source, target process, out, access, attributes, options)
    unsigned status;
    Process *const from = Target(thread, a[0], status);
    if (!from)
        return status;
    const auto found = from->handles.find(a[1] & ~3u);
    const auto source = a[1] >> 30 != 3 && found != from->handles.end() ? &found->second : nullptr;
    ObjectRef object = source ? source->object : a[1] >> 30 == 3 || memory->kernel ? Referenced(thread, a[1]) : nullptr;
    if (a[1] == CurrentProcess)    // the process the handle is taken from, whoever asks
        for (const auto &process : processes)
            if (process.get() == from)
                object = process;
    if (!object)
        return InvalidHandle;
    const unsigned access = a[6] & 2 ? source ? source->access : 0x1f0fff : a[4];
    if (a[3])
    {
        Process *const to = Target(thread, a[2], status);
        if (!to)
            return status;
        Process *const before = now;
        const bool inherit = a[6] & 4 ? source && source->inherit : a[5] & 2;
        kernel_handle = memory->kernel && a[5] & 0x200;
        Enter(to);
        const unsigned made = NewHandle(object, access);
        if (const auto entry = to->handles.find(made); entry != to->handles.end())
            entry->second.inherit = inherit;
        Enter(before);
        if (!memory->Put(a[3], made))
            return AccessViolation;
    }
    if (a[6] & 1 && source)
        from->handles.erase(a[1] & ~3u);
    return Success;
}
// ------------------------------------------------------------------- memory
unsigned Kernel::NtAllocateVirtualMemory(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    unsigned base, size;
    if (!memory->Get(a[1], base) || !memory->Get(a[3], size))
        return AccessViolation;
    const unsigned asked = base, asked_size = size;
    status = target->memory->Allocate(base, size, a[4], a[5]);
    if (options.trace && !Good(status))
        Log(Format("no memory at %08x for %x bytes", asked, asked_size));
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[3], size);
    return status;
}
unsigned Kernel::NtFreeVirtualMemory(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    unsigned base, size;
    if (!memory->Get(a[1], base) || !memory->Get(a[2], size))
        return AccessViolation;
    status = target->memory->Free(base, size, a[3]);
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[2], size);
    return status;
}
unsigned Kernel::NtProtectVirtualMemory(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    unsigned base, size, old = 0;
    if (!memory->Get(a[1], base) || !memory->Get(a[2], size))
        return AccessViolation;
    status = target->memory->Protect(base, size, a[3], old);
    if (Good(status))
        memory->Put(a[1], base), memory->Put(a[2], size), memory->Put(a[4], old);
    return status;
}
unsigned Kernel::NtQueryVirtualMemory(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    // (process, address, class, buffer, bytes, returned)
    const unsigned address = a[1] & ~0xfffu;
    if (address > AddressSpace::Highest)
        return InvalidParameter;
    const Region *region = target->memory->Find(address);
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
    if (a[2] == 3)    // the whole region: NTDLL looks for the image around an exception handler so
    {
        if (a[4] < 16)
            return InfoLengthMismatch;
        if (!region)
            return InvalidParameter;
        const unsigned whole[4] = {region->base, region->allocation_protect, region->type, region->size};
        if (a[5])
            memory->Put(a[5], 16u);
        return memory->Put(a[3], whole) ? Success : AccessViolation;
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
        const bool there = AddressSpace::Committed(*region, first);
        while (last < region->pages.size() && region->pages[last] == region->pages[first] && AddressSpace::Committed(*region, last) == there)
            ++last;
        out[1] = region->base;
        out[2] = region->allocation_protect;
        out[3] = unsigned(last - first) << 12;
        out[4] = there ? Mem::Commit : Mem::Reserve;
        out[5] = there ? region->pages[first] : 0;
        out[6] = region->type;
    }
    else
    {
        const auto next = target->memory->Regions().upper_bound(address);
        out[3] = (next == target->memory->Regions().end() ? AddressSpace::Highest + 1 : next->first) - address;
    }
    if (a[5])
        memory->Put(a[5], 28u);
    return memory->Put(a[3], out) ? Success : AccessViolation;
}
Process *Kernel::Target(Thread &thread, unsigned handle, unsigned &status, bool with_memory)
{
    const auto object = Referenced(thread, handle);
    status = !object ? InvalidHandle : object->kind != Kind::Process ? ObjectTypeMismatch : Success;
    Process *const process = status ? nullptr : static_cast<Process *>(object.get());
    if (process && with_memory && !process->memory)
        return status = 0xc000010a, nullptr;    // STATUS_PROCESS_IS_TERMINATING
    return process;
}
unsigned Kernel::CopyMemory(Thread &thread, const unsigned *a, bool write)
{
    // (process, address there, buffer here, bytes, returned)
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    std::vector<unsigned char> bytes(std::min(a[3], 0x7fff0000u));
    AddressSpace &from = write ? *memory : *target->memory, &to = write ? *target->memory : *memory;
    if (!from.Read(write ? a[2] : a[1], bytes.data(), unsigned(bytes.size())))
        return write ? AccessViolation : 0x8000000d;    // STATUS_PARTIAL_COPY
    if (!to.Write(write ? a[1] : a[2], bytes.data(), unsigned(bytes.size())))
        return AccessViolation;
    return !a[4] || memory->Put(a[4], unsigned(bytes.size())) ? Success : AccessViolation;
}
unsigned Kernel::NtReadVirtualMemory(Thread &thread, const unsigned *a) { return CopyMemory(thread, a, false); }
unsigned Kernel::NtWriteVirtualMemory(Thread &thread, const unsigned *a) { return CopyMemory(thread, a, true); }
unsigned Kernel::NtFlushInstructionCache(Thread &, const unsigned *a)
{
    if (!a[1])
        cpu->FlushCode();
    else
        cpu->InvalidateCode(a[1] & ~0xfffu, ((a[1] & 0xfff) + a[2] + 0xfff) & ~0xfffu);
    return Success;
}
// Why a file is no image. KERNEL32.DLL goes by it: batch files and programs for
// DOS and for Windows of 16 bits are started in other ways.
static unsigned NotAnImage(const std::vector<unsigned char> &bytes)
{
    if (bytes.size() < 2 || bytes[0] != 'M' || bytes[1] != 'Z')
        return 0xc000012f;    // STATUS_INVALID_IMAGE_NOT_MZ
    unsigned at = 0;
    if (bytes.size() >= 0x40)
        memcpy(&at, &bytes[0x3c], sizeof at);
    if (at < 0x40 || at >= bytes.size() - 1)
        return 0xc0000130;    // STATUS_INVALID_IMAGE_PROTECT: for DOS
    if (bytes[at] == 'N' && bytes[at + 1] == 'E')
        return 0xc0000131;    // STATUS_INVALID_IMAGE_WIN_16
    return bytes[at] == 'P' && bytes[at + 1] == 'E' ? unsigned(InvalidImage) : 0xc0000130;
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
        section->file = file->path;
        if (!(a[5] & Mem::Image))
        {
            struct stat info;
            if (!size && !fstat(file->descriptor, &info) && info.st_size >> 31 == 0)
                size = (unsigned long long)info.st_size;
            if (size)
                section->memory = MappedFile(*file, unsigned(size), a[4] & (Page::ReadWrite | Page::ExecuteReadWrite));
            section->size = unsigned(size);
            if (section->memory)
                return Create(a[0], a[2], a[1], section);
        }
        const unsigned error = ReadWhole(*file, bytes);
        if (error)
            return error;
    }
    if (a[5] & Mem::Image)
    {
        if (!a[6])
            return InvalidParameter;
        const unsigned wrong = NotAnImage(bytes);
        section->image = Image::Parse(std::move(bytes), section->file);
        if (!section->image)
            return wrong;
        section->size = section->image->size;
    }
    else
    {
        if (!size)
            size = bytes.size();
        if (!size)
            return a[6] ? 0xc000011e : InvalidParameter;    // STATUS_MAPPED_FILE_SIZE_ZERO
        // Nobody writes to these pages, or not to the file: a copy will do.
        section->size = unsigned(size);
        section->memory = std::make_shared<HostMemory>(unsigned(size));
        if (a[5] & 0x4000000)    // SEC_RESERVE
            section->memory->committed.assign((size + 0xfff) >> 12, false);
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
unsigned Kernel::NtMapViewOfSection(Thread &thread, const unsigned *a)
{
    // (section, process, base, zero bits, commit, offset, size, inherit, type, protection)
    unsigned status, base, size;
    const auto section = Get<Section>(a[0], Kind::Section, status);
    if (!section)
        return status;
    Process *const target = Target(thread, a[1], status, true);
    if (!target)
        return status;
    unsigned long long offset = 0;
    if (!memory->Get(a[2], base) || !memory->Get(a[6], size) || (a[5] && !memory->Get(a[5], offset)))
        return AccessViolation;
    if (section->image)
    {
        status = section->image->Map(*target->memory, base);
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
        if (size > ((section->size + 0xfff) & ~0xfffu) - offset)
            return 0xc000001f;
        size = (size + 0xfff) & ~0xfffu;
        status = target->memory->Map(base, size, a[9], Mem::Mapped, section->memory, section->file, unsigned(offset), a[8] & Mem::TopDown);
    }
    if (Good(status))
    {
        // So much of a reserved section is there from the start.
        if (section->memory && !section->memory->committed.empty())
            for (unsigned page = 0; page < (a[4] + 0xfff) >> 12 && page < size >> 12; ++page)
                section->memory->committed.at((offset >> 12) + page) = true;
        memory->Put(a[2], base), memory->Put(a[6], size);
    }
    return status;
}
unsigned Kernel::NtUnmapViewOfSection(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const target = Target(thread, a[0], status, true);
    if (!target)
        return status;
    return target->memory->Unmap(a[1]);
}
// -------------------------------------------------------- objects and waits
unsigned Kernel::NtCreateEvent(Thread &, const unsigned *a)
{
    auto event = std::make_shared<Event>();
    event->manual = a[3] == 0;    // NotificationEvent
    event->Set(a[4] & 0xff);
    return Create(a[0], a[2], a[1], event);
}
unsigned Kernel::NtOpenEvent(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Event); }
// Who waits now goes on, and nobody later.
unsigned Kernel::NtPulseEvent(Thread &thread, const unsigned *a)
{
    const unsigned status = NtSetEvent(thread, a);
    const unsigned all[2] = {a[0], 0};
    return status ? status : NtResetEvent(thread, all);
}
unsigned Kernel::NtSetEvent(Thread &, const unsigned *a)
{
    unsigned status;
    const auto event = Get<Event>(a[0], Kind::Event, status);
    if (!event)
        return status;
    if (a[1] && !memory->Put(a[1], unsigned(event->IsSet())))
        return AccessViolation;
    event->Set(true);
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
    if (a[1] && !memory->Put(a[1], unsigned(event->IsSet())))
        return AccessViolation;
    event->Set(false);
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
    const unsigned out[2] = {event->manual ? 0u : 1u, event->IsSet()};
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
long long TimeLeft(long long time)
{
    // Negative times count from now, others are times of the calendar. The
    // most negative one, which has no positive twin, stands for "for ever".
    return time == std::numeric_limits<long long>::min() ? std::numeric_limits<long long>::max()
           : time < 0 ? -time : time - (long long)SystemTime();
}
// Whether an alert ends this wait. It was meant for user mode: a wait of kernel
// code for itself leaves it alone.
static bool TakeAlert(Thread &thread)
{
    return thread.alertable && (!thread.in_kernel || thread.user_wait) && std::exchange(thread.alerted, false);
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
    if (TakeAlert(thread))
    {
        thread.wait.clear();
        return Alerted;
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
        const long long left = TimeLeft(time);
        if (left <= 0 || !time)
        {
            const bool delay = thread.wait.empty();
            thread.wait.clear();
            turn_over = true;
            thread.yields += delay;    // a look at an object gives nothing away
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
    if (hosting)
        ++turn;
    const auto now = InterruptTime();
    if (!timers.empty())
        RunTimers();
    RunUserTimers();
    for (size_t i = 0; i < threads.size(); ++i)
    {
        // The thread whose turn is next is asked first.
        Thread &thread = *threads[(turn + i) % threads.size()];
        if (thread.state != Thread::State::Waiting)
            continue;
        unsigned status = Success;
        if (!thread.wait.empty() && TryWait(thread, status))
            ;
        else if (TakeAlert(thread))
            status = Alerted;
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
        thread.result = status ? status : thread.success;
        thread.success = 0;
        thread.has_result = true;
        thread.state = Thread::State::Ready;
        Rouse(thread);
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
    ++thread.yields;
    for (const auto &other : threads)
        if (other.get() != &thread && other->state == Thread::State::Ready && !other->suspended)
            return Success;
    return 0x40000024;    // STATUS_NO_YIELD_PERFORMED
}
// ------------------------------------------------------------------ threads
unsigned Kernel::NtCreateThread(Thread &thread, const unsigned *a)
{
    // (out, access, attributes, process, client id, context, initial teb, suspended)
    unsigned status;
    Process *const target = Target(thread, a[3], status, true);
    if (!target)
        return status;
    unsigned context[0xcc / 4], stack[5];
    if (!memory->Get(a[5], context) || !memory->Get(a[6], stack))
        return AccessViolation;
    auto made = NewThread(*target, context[0xb8 / 4], context[0xc4 / 4], stack[2], stack[3], stack[4], context[0xb0 / 4],
                            context[0xa4 / 4]);
    if (!made)
        return NoMemory;
    made->suspended = a[7] & 0xff ? 1 : 0;
    const unsigned id[2] = {target->id, made->id};
    if (a[4])
        memory->Put(a[4], id);
    unsigned attributes = 0;
    inherit_handle = a[2] && memory->Get(a[2] + 12, attributes) && attributes & 2;
    return memory->Put(a[0], NewHandle(made, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtTerminateThread(Thread &thread, const unsigned *a)
{
    unsigned alive = 0;
    for (const auto &one : threads)
        alive += one->process == now && one->state != Thread::State::Ended;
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
    StandStill(thread, static_cast<Thread &>(*object));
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
    if (hosting && target.fresh && !target.suspended && target.process == thread.process)
        target.maker = std::static_pointer_cast<Thread>(Referenced(thread, CurrentThread));
    Rouse(target);
    return Success;
}
// RPC parks its spare threads in alertable sleeps of 30 s and calls them back
// with an alert.
unsigned Kernel::NtAlertThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    static_cast<Thread &>(*object).alerted = true;
    Wake();
    return Success;
}
unsigned Kernel::NtAlertResumeThread(Thread &thread, const unsigned *a)
{
    const unsigned status = NtAlertThread(thread, a);
    return status ? status : NtResumeThread(thread, a);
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
    if (std::exchange(thread.alerted, false))
        return Alerted;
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
        EndProcess(*thread.process, record.code);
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
unsigned Kernel::NtCreateProcess(Thread &thread, const unsigned *a)
{
    // (out, access, attributes, parent, inherit, section, debug port, exception port)
    const unsigned all[9] = {a[0], a[1], a[2], a[3], a[4] & 0xff ? 4u : 0u, a[5], a[6], a[7], 0};
    return NtCreateProcessEx(thread, all);
}
unsigned Kernel::NtCreateProcessEx(Thread &thread, const unsigned *a)
{
    // (out, access, attributes, parent, flags, section, debug port, exception port, job)
    unsigned status;
    Process *const parent = Target(thread, a[3], status, true);
    if (!parent)
        return status;
    const auto section = Get<Section>(a[5], Kind::Section, status);
    if (!section)
        return status;
    if (!section->image)
        return 0xc0000049;    // STATUS_SECTION_NOT_IMAGE
    const auto process = NewProcess();
    if (!process)
        return NoMemory;
    process->parent = parent->id;
    if ((process->job = parent->job))
    {
        parent->job->active.push_back(process->id), ++parent->job->total;
        if (parent->job->completion)
            parent->job->completion->packets.push_back({parent->job->completion_key, process->id, 6, 0});
    }
    process->program = section->image;
    process->image = "C:" + section->file.substr(std::min(section->file.size(), options.drive_c.size()));
    std::replace(process->image.begin(), process->image.end(), '/', '\\');
    process->command_line = process->image;
    if (a[4] & 4)
        for (const auto &[handle, entry] : parent->handles)
            if (entry.inherit)
            {
                process->handles[handle] = entry;
                process->next_handle = std::max(process->next_handle, handle + 4);
            }
    if (!LoadProgram(*process))
        return NoMemory;
    Log("process " + std::to_string(process->id) + " is " + process->image);
    unsigned attributes = 0;
    inherit_handle = a[2] && memory->Get(a[2] + 12, attributes) && attributes & 2;
    return memory->Put(a[0], NewHandle(process, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtTerminateProcess(Thread &thread, const unsigned *a)
{
    if (!a[0])    // the other threads only
    {
        for (const auto &other : threads)
            if (other.get() != &thread && other->process == now && other->state != Thread::State::Ended)
                EndThread(*other, a[1]);
        return Success;
    }
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Process)
        return object ? ObjectTypeMismatch : InvalidHandle;
    EndProcess(static_cast<Process &>(*object), a[1]);
    return Success;
}
// ---------------------------------------------------------------- questions
unsigned Kernel::NtQueryInformationProcess(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Process)
        return object ? ObjectTypeMismatch : InvalidHandle;
    const auto &process = static_cast<Process &>(*object);
    unsigned out[12] = {}, bytes = 4;
    switch (a[1])
    {
    case 0:    // ProcessBasicInformation
        out[0] = process.exit_status, out[1] = process.peb, out[2] = 1, out[3] = 8, out[4] = process.id, out[5] = process.parent;
        bytes = 24;
        break;
    case 1: bytes = 32; break;              // ProcessQuotaLimits
    case 2: bytes = 48; break;              // ProcessIoCounters
    case 3: bytes = 44; break;              // ProcessVmCounters
    case 4: memcpy(out, &process.created, 8), bytes = 32; break;    // ProcessTimes
    case 7: break;                          // ProcessDebugPort: no debugger
    case 0x0c: out[0] = 1; break;           // ProcessDefaultHardErrorMode
    case 0x12: out[0] = 0x0202; bytes = 2; break;   // ProcessPriorityClass: normal
    case 0x17:                              // ProcessDeviceMap: drive C:, a fixed disk
        out[0] = 4, out[1] = 0x00030000;
        bytes = 36;
        break;
    case 0x18: break;                       // ProcessSessionInformation
    case 0x1a: break;                       // ProcessWow64Information: 32 bits all through
    case 0x1c: break;                       // ProcessLUIDDeviceMapsEnabled
    case 0x22: out[0] = process.execute_flags; break;
    case 0x24: out[0] = process.cookie; break;      // ProcessCookie, for RtlEncodePointer
    default: return InvalidInfoClass;
    }
    if (a[3] != bytes)
        return InfoLengthMismatch;
    if (a[4])
        memory->Put(a[4], bytes);
    return memory->Write(a[2], out, bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtSetInformationProcess(Thread &thread, const unsigned *a)
{
    if (a[1] == 9)    // ProcessAccessToken
        return SetProcessToken(thread, a);
    if (a[1] == 0x22)
        return memory->Get(a[2], now->execute_flags) ? Success : AccessViolation;
    switch (a[1])
    {
    // The quotas, the priority, the hard errors, the ports for both and for the debugger,
    // rights to ports, the class, the boost and the session: nothing here depends on them yet.
    case 1: case 5: case 7: case 8: case 0x0c: case 0x10: case 0x12: case 0x16: case 0x18: case 0x1a: case 0x1c: case 0x1d: return Success;
    }
    return InvalidInfoClass;
}
unsigned Kernel::NtQueryInformationThread(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    const auto &target = static_cast<Thread &>(*object);
    unsigned out[8] = {}, bytes = 4, alive = 0;
    switch (a[1])
    {
    case 0:    // ThreadBasicInformation
        out[0] = target.exit_status, out[1] = target.teb, out[2] = target.process->id, out[3] = target.id, out[4] = 1, out[5] = 8;
        bytes = 28;
        break;
    case 1: memcpy(out, &target.created, 8), bytes = 32; break;    // ThreadTimes
    case 9: out[0] = target.start; break;    // ThreadQuerySetWin32StartAddress
    case 12:                                 // ThreadAmILastThread
        for (const auto &one : threads)
            alive += one->process == target.process && one->state != Thread::State::Ended;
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
unsigned Kernel::NtSetInformationThread(Thread &thread, const unsigned *a)
{
    if (a[1] == 5)    // ThreadImpersonationToken
        return SetThreadToken(thread, a);
    if (a[1] == 10)    // ThreadZeroTlsCell: a slot that is free again, in every thread of the process
    {
        unsigned slot, more;
        if (!memory->Get(a[2], slot))
            return AccessViolation;
        for (const auto &one : threads)
            if (one->process == thread.process && one->state != Thread::State::Ended && one->teb)
            {
                if (slot < 64)
                    memory->Put(one->teb + 0xe10 + slot * 4, 0u);
                else if (slot < 64 + 1024 && memory->Get(one->teb + 0xf94, more) && more)
                    memory->Put(more + (slot - 64) * 4, 0u);
            }
        return Success;
    }
    // Priorities, the affinity and the start address: the host shares out its
    // processors, only the first turn of a thread goes by its priority.
    if (unsigned above = 0; a[1] == 3 && memory->Get(a[2], above) && int(above) > 0)    // ThreadBasePriority
        if (const auto object = Referenced(thread, a[0]); object && object->kind == Kind::Thread)
            GiveWay(thread, static_cast<Thread &>(*object));
    return a[1] >= 2 && a[1] <= 4 ? Success : a[1] == 9 || a[1] == 13 || a[1] == 14 || a[1] == 17 ? Success : InvalidInfoClass;
}
// SystemProcessInformation: a record of 184 bytes for each process, with 64
// bytes for each of its threads and its name behind them.
unsigned Kernel::ListProcesses(const unsigned *a)
{
    std::vector<unsigned char> out;
    size_t last = 0;
    for (const auto &process : processes)
    {
        if (process->done)
            continue;
        const size_t at = out.size();
        if (at)
        {
            const unsigned step = unsigned(at - last);
            memcpy(out.data() + last, &step, 4);
        }
        last = at;
        unsigned count = 0;
        out.resize(at + 184);
        for (const auto &thread : threads)
        {
            if (thread->process != process.get() || thread->state == Thread::State::Ended)
                continue;
            unsigned record[16] = {};
            memcpy(record + 4, &thread->created, 8);
            record[7] = thread->start, record[8] = process->id, record[9] = thread->id, record[10] = record[11] = 8;
            record[13] = thread->state == Thread::State::Waiting ? 5 : 1, record[14] = 6;
            const auto *bytes = reinterpret_cast<const unsigned char *>(record);
            out.insert(out.end(), bytes, bytes + sizeof record);
            ++count;
        }
        const std::string file = process->id == 4 ? "System" : process->image.substr(process->image.rfind('\\') + 1);
        std::u16string name(file.begin(), file.end());
        unsigned head[46] = {};
        head[1] = count;
        memcpy(head + 8, &process->created, 8);
        head[14] = unsigned(name.size() * 2) | unsigned(name.size() * 2 + 2) << 16, head[15] = a[1] + unsigned(out.size());
        head[16] = 8, head[17] = process->id, head[18] = process->parent, head[19] = unsigned(process->handles.size());
        memcpy(out.data() + at, head, sizeof head);
        const size_t text = out.size();
        out.resize((text + name.size() * 2 + 2 + 7) & ~size_t(7));
        memcpy(out.data() + text, name.data(), name.size() * 2);
    }
    if (a[3] && !memory->Put(a[3], unsigned(out.size())))
        return AccessViolation;
    if (a[2] < out.size())
        return InfoLengthMismatch;
    return memory->Write(a[1], out.data(), unsigned(out.size())) ? Success : AccessViolation;
}
unsigned Kernel::NtSetSystemTime(Thread &, const unsigned *a)
{
    unsigned long long time;
    const unsigned long long before = SystemTime();
    if (!memory->Read(a[0], &time, 8) || (a[1] && !memory->Put(a[1], before)))
        return AccessViolation;
    SetClock(time);
    return Success;
}
// Nothing tells of changes in folders yet: who asks waits, for the event or for
// the folder itself.
unsigned Kernel::NtNotifyChangeDirectoryFile(Thread &thread, const unsigned *a)
{
    const auto folder = std::dynamic_pointer_cast<File>(Referenced(thread, a[0]));
    if (!folder)
        return InvalidHandle;
    if (!folder->directory)
        return InvalidParameter;
    folder->watched = true;
    if (a[1])
        NtClearEvent(thread, a + 1);
    return Pending;
}
unsigned Kernel::NtQuerySystemInformation(Thread &, const unsigned *a)
{
    if (a[0] == 5)
        return ListProcesses(a);
    unsigned out[78] = {}, bytes = 0;
    switch (a[0])
    {
    case 18:    // SystemPageFileInformation: one of 384 MB, hardly used
    {
        static const char16_t name[] = u"\\??\\C:\\pagefile.sys";
        out[1] = 0x18000, out[2] = out[3] = 0x100;
        out[4] = unsigned(sizeof name - 2) | unsigned(sizeof name) << 16, out[5] = a[1] + 24;
        memcpy(out + 6, name, sizeof name);
        bytes = (24 + unsigned(sizeof name) + 3) & ~3u;
        break;
    }
    case 44: bytes = 172; break;    // SystemCurrentTimeZoneInformation: none, the clock runs in UTC
    case 0:    // SystemBasicInformation
        out[1] = 156250, out[2] = 4096, out[3] = 0x1ff7c, out[4] = 1, out[5] = 0x1ffef, out[6] = 0x10000;
        out[7] = AddressSpace::Lowest, out[8] = AddressSpace::Highest, out[9] = unsigned((1ull << Processors()) - 1), out[10] = Processors();
        bytes = 44;
        break;
    case 1:    // SystemProcessorInformation: a Pentium III
        out[0] = 6 << 16, out[1] = 0x0800, out[2] = 0x3fff;
        bytes = 12;
        break;
    case 2:    // SystemPerformanceInformation: half of the 512 MB is free
        out[11] = 0x10000, out[12] = 0x8000, out[13] = 0x40000, out[14] = 0x8000;
        bytes = 312;
        break;
    case 3:    // SystemTimeOfDayInformation
    {
        const unsigned long long now = SystemTime(), start = now - InterruptTime();
        memcpy(out, &start, 8);
        memcpy(out + 2, &now, 8);
        bytes = 32;
        break;
    }
    case 9: bytes = 4; break;       // SystemFlagsInformation: NtGlobalFlag is 0
    case 50: out[0] = 0x80000000, bytes = 4; break;    // SystemRangeStartInformation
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
unsigned Kernel::NtQueryInstallUILanguage(Thread &, const unsigned *a) { return memory->Put(a[0], (unsigned short)0x409) ? Success : AccessViolation; }
unsigned Kernel::NtOpenProcess(Thread &, const unsigned *a)
{
    // (out, access, attributes, client id)
    unsigned id[2];
    if (!memory->Get(a[3], id))
        return AccessViolation;
    if (id[1])
    {
        const auto thread = ThreadById(id[1]);
        if (!thread)
            return 0xc000000b;    // STATUS_INVALID_CID
        id[0] = thread->process->id;
    }
    for (const auto &process : processes)
        if (process->id == id[0] && !process->done)
            return memory->Put(a[0], NewHandle(process, a[1])) ? Success : AccessViolation;
    return 0xc000000b;
}
unsigned Kernel::NtOpenThread(Thread &, const unsigned *a)
{
    unsigned id[2];
    if (!memory->Get(a[3], id))
        return AccessViolation;
    const auto thread = ThreadById(id[1]);
    return !thread ? 0xc000000b : memory->Put(a[0], NewHandle(thread, a[1])) ? Success : AccessViolation;
}
// SMSS asks for these; there is no paging file, and the registry is whole.
unsigned Kernel::NtCreatePagingFile(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtInitializeRegistry(Thread &, const unsigned *) { return Success; }
// Nothing is ever paged out.
unsigned Kernel::NtLockVirtualMemory(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtUnlockVirtualMemory(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtPowerInformation(Thread &, const unsigned *a)
{
    // (level, in, its bytes, out, its bytes)
    unsigned char out[0x4c] = {};
    const unsigned bytes = a[0] == 4 ? 0x4c : a[0] == 5 ? 0x20 : 0;    // SystemPowerCapabilities, SystemBatteryState
    if (!bytes)
        return 0xc0000002;    // STATUS_NOT_IMPLEMENTED
    out[0] = 1;    // a power button, or the mains
    return a[4] < bytes ? BufferTooSmall : memory->Write(a[3], out, bytes) ? Success : AccessViolation;
}
// No device comes or goes while Windows runs.
unsigned Kernel::NtGetPlugPlayEvent(Thread &thread, const unsigned *)
{
    return WaitThen(thread, {std::make_shared<Event>()}, 0, [](unsigned status) { return status; });
}
unsigned Kernel::NtFlushVirtualMemory(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtShutdownSystem(Thread &, const unsigned *)
{
    Log("the system shuts down");
    ended = true;
    return Success;
}
unsigned Kernel::NtSetDefaultHardErrorPort(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtPrivilegeObjectAuditAlarm(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtAreMappedFilesTheSame(Thread &, const unsigned *a)
{
    const Region *one = memory->Find(a[0]), *other = memory->Find(a[1]);
    if (!one || !other)
        return 0xc0000141;    // STATUS_INVALID_ADDRESS
    return !one->file.empty() && one->file == other->file ? unsigned(Success) : 0xc00000d4;    // STATUS_NOT_SAME_DEVICE
}
// Nothing tells of changes of keys yet either.
unsigned Kernel::NtNotifyChangeKey(Thread &thread, const unsigned *a)
{
    if (!a[9])    // not asynchronous: the call itself waits
        return WaitThen(thread, {std::make_shared<Event>()}, 0, [](unsigned status) { return status; });
    if (a[1])
        NtClearEvent(thread, a + 1);
    return Pending;
}
// ------------------------------------------------------------- global atoms
std::map<unsigned, Kernel::Atom>::iterator Kernel::AtomNamed(const std::u16string &name)
{
    auto same = [](char16_t a, char16_t b) {
        auto fold = [](char16_t c) { return c >= u'a' && c <= u'z' ? char16_t(c - 32) : c; };
        return fold(a) == fold(b);
    };
    return std::find_if(atoms.begin(), atoms.end(), [&](const auto &one) {
        return std::equal(name.begin(), name.end(), one.second.name.begin(), one.second.name.end(), same);
    });
}
unsigned Kernel::NtAddAtom(Thread &, const unsigned *a)    // (name, bytes, atom)
{
    std::u16string name(std::min(a[1], 512u) / 2, 0);
    if (a[1] > 510 || name.empty())
        return a[1] ? InvalidParameter : 0xc0000033;    // STATUS_OBJECT_NAME_INVALID
    if (!memory->Read(a[0], name.data(), unsigned(name.size() * 2)))
        return AccessViolation;
    auto found = AtomNamed(name);
    if (found == atoms.end())
    {
        unsigned number = 0xc000;
        while (atoms.count(number))
            ++number;
        if (number > 0xffff)
            return NoMemory;
        found = atoms.emplace(number, Atom{name, 0}).first;
    }
    ++found->second.uses;
    return !a[2] || memory->Put(a[2], (unsigned short)found->first) ? Success : AccessViolation;
}
unsigned Kernel::NtFindAtom(Thread &, const unsigned *a)
{
    std::u16string name(std::min(a[1], 512u) / 2, 0);
    if (!memory->Read(a[0], name.data(), unsigned(name.size() * 2)))
        return AccessViolation;
    const auto found = AtomNamed(name);
    if (found == atoms.end())
        return ObjectNameNotFound;
    return !a[2] || memory->Put(a[2], (unsigned short)found->first) ? Success : AccessViolation;
}
unsigned Kernel::NtDeleteAtom(Thread &, const unsigned *a)
{
    const unsigned number = a[0] & 0xffff;
    if (number && number < 0xc000)
        return Success;    // a number that stands for itself
    const auto found = atoms.find(number);
    if (found == atoms.end())
        return InvalidHandle;
    if (!--found->second.uses)
        atoms.erase(found);
    return Success;
}
unsigned Kernel::NtQueryInformationAtom(Thread &, const unsigned *a)    // (atom, class, out, size, needed)
{
    if (a[1])
        return 0xc0000003;    // STATUS_INVALID_INFO_CLASS
    const auto found = atoms.find(a[0] & 0xffff);
    if (found == atoms.end())
        return InvalidHandle;
    // Uses, flags, bytes, and the name with a zero.
    const auto &[name, uses] = found->second;
    std::vector<unsigned short> out{(unsigned short)uses, 0, (unsigned short)(name.size() * 2)};
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0);
    const unsigned bytes = unsigned(out.size() * 2);
    if (a[4] && !memory->Put(a[4], bytes))
        return AccessViolation;
    if (a[3] < bytes)
        return 0xc0000004;    // STATUS_INFO_LENGTH_MISMATCH
    return memory->Write(a[2], out.data(), bytes) ? Success : AccessViolation;
}
// --------------------------------------------------------- small questions
unsigned Kernel::NtQueryInformationJobObject(Thread &, const unsigned *a)
{
    // (job, class, buffer, bytes, returned)
    unsigned status = Success;
    const auto job = a[0] ? std::dynamic_pointer_cast<Job>(Get<Object>(a[0], Kind::Other, status)) : now->job;
    if (!job)
        return status ? status : a[0] ? unsigned(ObjectTypeMismatch) : 0xc0000022;    // STATUS_ACCESS_DENIED: the process is in no job
    std::vector<unsigned> out;
    switch (a[1])
    {
    case 1: out.assign(12, 0), out[9] = job->total, out[10] = unsigned(job->active.size()); break;    // accounting
    case 2: out.assign(12, 0); break;                                                                 // no limits
    case 3:                                                                                           // who is in it
        out = {unsigned(job->active.size()), unsigned(job->active.size())};
        out.insert(out.end(), job->active.begin(), job->active.end());
        break;
    case 4: out.assign(1, 0); break;     // windows without restrictions
    case 9: out.assign(28, 0); break;    // no limits either
    default: return InvalidInfoClass;
    }
    const unsigned bytes = unsigned(out.size() * 4);
    if (a[4] && !memory->Put(a[4], bytes))
        return AccessViolation;
    return a[3] < bytes ? InfoLengthMismatch : memory->Write(a[2], out.data(), bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtCreateJobObject(Thread &, const unsigned *a) { return Create(a[0], a[2], a[1], std::make_shared<Job>(types["Job"])); }
static void Tell(const Job &job, unsigned what, unsigned process)
{
    if (job.completion)
        job.completion->packets.push_back({job.completion_key, process, what, 0});
}
unsigned Kernel::NtAssignProcessToJobObject(Thread &thread, const unsigned *a)
{
    unsigned status;
    const auto job = std::dynamic_pointer_cast<Job>(Get<Object>(a[0], Kind::Other, status));
    if (!job)
        return status ? status : unsigned(ObjectTypeMismatch);
    Process *const process = Target(thread, a[1], status);
    if (!process)
        return status;
    if (process->job || process->done)
        return 0xc0000022;    // STATUS_ACCESS_DENIED
    process->job = job;
    job->active.push_back(process->id), ++job->total;
    Tell(*job, 6, process->id);    // JOB_OBJECT_MSG_NEW_PROCESS
    Wake();
    return Success;
}
void Kernel::LeaveJob(Process &process)
{
    if (const auto job = std::move(process.job))
    {
        process.job = nullptr;
        std::erase(job->active, process.id);
        Tell(*job, 7, process.id);    // JOB_OBJECT_MSG_EXIT_PROCESS
        if (job->active.empty())
            Tell(*job, 4, 0);    // JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO
        Wake();
    }
}
unsigned Kernel::NtSetInformationJobObject(Thread &, const unsigned *a)
{
    // (job, class, buffer, bytes): limits are taken and not kept to
    unsigned status, port[2];
    const auto job = std::dynamic_pointer_cast<Job>(Get<Object>(a[0], Kind::Other, status));
    if (!job)
        return status ? status : unsigned(ObjectTypeMismatch);
    if (a[1] != 7)    // JobObjectAssociateCompletionPortInformation
        return a[1] >= 2 && a[1] <= 9 ? Success : InvalidInfoClass;
    if (!memory->Get(a[2], port))
        return AccessViolation;
    job->completion = port[1] ? Get<Completion>(port[1], Kind::Completion, status) : nullptr;
    job->completion_key = port[0];
    if (!status)
        for (const unsigned id : job->active)
            Tell(*job, 6, id);
    Wake();
    return status;
}
unsigned Kernel::NtTerminateJobObject(Thread &, const unsigned *a)
{
    unsigned status;
    const auto job = std::dynamic_pointer_cast<Job>(Get<Object>(a[0], Kind::Other, status));
    if (!job)
        return status ? status : unsigned(ObjectTypeMismatch);
    for (const unsigned id : std::vector<unsigned>(job->active))
        for (size_t i = 0; i < processes.size(); ++i)
            if (const auto process = processes[i]; process->id == id)
                EndProcess(*process, a[1]);
    return Success;
}
unsigned Kernel::NtIsProcessInJob(Thread &thread, const unsigned *a)
{
    unsigned status;
    const Process *const process = Target(thread, a[0], status);
    if (!process)
        return status;
    const auto job = a[1] ? Get<Object>(a[1], Kind::Other, status) : process->job;
    return status ? status : process->job && process->job == job ? 0x124u : 0x123u;    // STATUS_PROCESS_IN_JOB, _NOT_IN_JOB
}
unsigned Kernel::NtLockProductActivationKeys(Thread &, const unsigned *a)
{
    // (version of the scheme, started in safe mode): says nothing about the
    // licence, which is for Windows itself to judge.
    if ((a[0] && !memory->Put(a[0], 7749u)) || (a[1] && !memory->Put(a[1], 0u)))
        return AccessViolation;
    return Success;
}
unsigned Kernel::NtSetThreadExecutionState(Thread &, const unsigned *a)    // the computer does not sleep by itself
{
    return memory->Put(a[1], 0x80000000u) ? Success : AccessViolation;    // ES_CONTINUOUS, as before
}
unsigned Kernel::NtQueryTimerResolution(Thread &, const unsigned *a)    // (coarsest, finest, now), 100 ns each
{
    return memory->Put(a[0], 156250u) && memory->Put(a[1], 10000u) && memory->Put(a[2], 10000u) ? Success : AccessViolation;
}
unsigned Kernel::NtSetTimerResolution(Thread &, const unsigned *a)    // (wanted, set, now): always the finest
{
    return memory->Put(a[2], 10000u) ? Success : AccessViolation;
}
} // namespace Nt
