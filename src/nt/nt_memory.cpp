// SPDX-License-Identifier: GPL-2.0-or-later
#include "nt_memory.h"
#include "nt_status.h"
#include "nt_system.h"
#include <cstring>
#include <sys/mman.h>
namespace Nt
{
static constexpr unsigned PageSize = 0x1000, Granularity = 0x10000;
HostMemory::HostMemory(unsigned wanted) : size((wanted + Granularity - 1) & ~(Granularity - 1))
{
    // Cleared pages that cost nothing until they are used.
    void *pages = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    bytes = pages == MAP_FAILED ? nullptr : static_cast<unsigned char *>(pages);
}
HostMemory::HostMemory(unsigned wanted, int descriptor) : size((wanted + Granularity - 1) & ~(Granularity - 1))
{
    void *pages = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
    bytes = pages == MAP_FAILED ? nullptr : static_cast<unsigned char *>(pages);
}
HostMemory::~HostMemory()
{
    if (bytes)
        munmap(bytes, size);
}
bool AddressSpace::ValidProtect(unsigned protect)
{
    const unsigned rights = protect & 0xff;
    return rights && !(rights & (rights - 1)) && !(protect & ~0x7ffu) && !((protect & Page::Guard) && rights == Page::NoAccess);
}
unsigned AddressSpace::CpuRights(unsigned protect)
{
    using X86::Prot;
    if (protect & Page::Guard)
        return Prot::None;
    switch (protect & 0xff)
    {
    case Page::ReadOnly: return Prot::Read;
    case Page::ReadWrite: case Page::WriteCopy: return Prot::Read | Prot::Write;
    // The processors of the time read what they may execute, and without the
    // no-execute bit they execute what they may read. The kernel opens a page
    // of data for that when a program first jumps into it (Kernel::Trap).
    case Page::Execute: case Page::ExecuteRead: return Prot::Read | Prot::Exec;
    case Page::ExecuteReadWrite: case Page::ExecuteWriteCopy: return Prot::All;
    default: return Prot::None;
    }
}
Region *AddressSpace::Find(unsigned address)
{
    auto next = regions.upper_bound(address);
    if (next == regions.begin())
        return nullptr;
    Region &region = std::prev(next)->second;
    return address - region.base < region.size ? &region : nullptr;
}
bool AddressSpace::Room(unsigned base, unsigned size) const
{
    // A program may take the first 64 KB when it asks for them by address.
    if (!size || (base && base < Lowest) || base > Highest || size - 1 > Highest - base)
        return false;
    auto next = regions.lower_bound(base);
    if (next != regions.end() && next->first - base < size)
        return false;
    return next == regions.begin() || base - std::prev(next)->first >= std::prev(next)->second.size;
}
unsigned AddressSpace::Hole(unsigned size, bool top) const
{
    if (top)
    {
        // Below the blocks of the threads and the shared data.
        for (unsigned long long at = (0x7ffb0000ull - size) & ~0xffffull; at >= Lowest && at < Highest; at -= Granularity)
            if (Room(unsigned(at), size))
                return unsigned(at);
        return 0;
    }
    unsigned long long at = Lowest;
    for (const auto &[base, region] : regions)
    {
        if (base >= at && base - at >= size)
            break;
        const unsigned long long end = ((unsigned long long)base + region.size + Granularity - 1) & ~0xffffull;
        if (end > at)
            at = end;
    }
    return at < Highest && Room(unsigned(at), size) ? unsigned(at) : 0;
}
unsigned AddressSpace::Allocate(unsigned &base, unsigned &size, unsigned type, unsigned protect)
{
    if (!size || !(type & (Mem::Commit | Mem::Reserve)))
        return InvalidParameter;
    if (!ValidProtect(protect))
        return InvalidPageProtection;
    Region *region = nullptr;
    if (!base || (type & Mem::Reserve))
    {
        const unsigned start = base & ~(Granularity - 1);
        const unsigned long long end = ((unsigned long long)base + size + PageSize - 1) & ~0xfffull;
        const unsigned long long bytes = base ? end - start : ((unsigned long long)size + PageSize - 1) & ~0xfffull;
        if (bytes > Highest)
            return NoMemory;
        const unsigned at = base ? start : Hole(unsigned(bytes), type & Mem::TopDown);
        if (!at && !base)
            return NoMemory;
        if (!Room(at, unsigned(bytes)))
            return ConflictingAddresses;
        Region made;
        made.base = at;
        made.size = unsigned(bytes);
        made.allocation_protect = protect;
        made.type = Mem::Private;
        made.pages.assign(made.size / PageSize, 0);
        made.used.assign(made.size / PageSize, false);
        region = &regions.emplace(at, std::move(made)).first->second;
        base = at;
        size = unsigned(bytes);
    }
    else
    {
        const unsigned start = base & ~(PageSize - 1);
        const unsigned long long end = ((unsigned long long)base + size + PageSize - 1) & ~0xfffull;
        region = Find(start);
        if (!region || end > (unsigned long long)region->base + region->size)
            return ConflictingAddresses;
        base = start;
        size = unsigned(end - start);
    }
    if (type & Mem::Commit && region->shared && !region->shared->committed.empty())
        for (unsigned at = base - region->base; at < base - region->base + size; at += PageSize)
            region->shared->committed.at((region->offset + at) / PageSize) = true;
    if (type & Mem::Commit)
        for (unsigned at = base; at - base < size;)
        {
            // Runs of fresh pages go to the processor in one call.
            unsigned index = (at - region->base) / PageSize, count = 0;
            const unsigned left = (base + size - at) / PageSize;
            if (region->pages[index])
            {
                SetPage(at, protect);
                at += PageSize;
                continue;
            }
            bool dirty = false;
            for (; count < left && !region->pages[index + count]; ++count)
            {
                dirty = dirty || region->used[index + count];
                region->pages[index + count] = protect;
                region->used[index + count] = true;
            }
            if (cpu.Map(at, count * PageSize, CpuRights(protect)))
                return NoMemory;
            if (dirty)
            {
                const std::vector<unsigned char> zero(count * PageSize);
                cpu.Write(at, zero.data(), unsigned(zero.size()));
            }
            at += count * PageSize;
        }
    return Success;
}
bool AddressSpace::Committed(const Region &region, size_t page)
{
    return region.pages[page] && (!region.shared || region.shared->committed.empty() || region.shared->committed.at(region.offset / PageSize + page));
}
unsigned AddressSpace::Free(unsigned &base, unsigned &size, unsigned type)
{
    if (type != Mem::Decommit && type != Mem::Release)
        return InvalidParameter;
    const unsigned start = base & ~(PageSize - 1);
    Region *region = Find(start);
    if (!region || region->type != Mem::Private)
        return MemoryNotAllocated;
    unsigned bytes = unsigned((((unsigned long long)base + size + PageSize - 1) & ~0xfffull) - start);
    if (!size)
    {
        if (start != region->base)
            return FreeVmNotAtBase;
        bytes = region->size;
    }
    if (bytes > region->size - (start - region->base))
        return InvalidParameter;
    for (unsigned at = start; at - start < bytes; at += PageSize)
    {
        unsigned &rights = region->pages[(at - region->base) / PageSize];
        if (rights)
            cpu.Unmap(at, PageSize);
        rights = 0;
    }
    base = start;
    size = bytes;
    if (type == Mem::Release)
    {
        // A part may go; what is before and behind it stays as it is.
        Region whole = std::move(*region);
        regions.erase(whole.base);
        auto keep = [&](unsigned from, unsigned count) {
            if (!count)
                return;
            Region part;
            part.base = from;
            part.size = count;
            part.allocation_protect = whole.allocation_protect;
            part.type = whole.type;
            const unsigned first = (from - whole.base) / PageSize;
            part.pages.assign(whole.pages.begin() + first, whole.pages.begin() + first + count / PageSize);
            part.used.assign(whole.used.begin() + first, whole.used.begin() + first + count / PageSize);
            regions.emplace(from, std::move(part));
        };
        keep(whole.base, start - whole.base);
        keep(start + bytes, whole.base + whole.size - start - bytes);
    }
    return Success;
}
unsigned AddressSpace::Protect(unsigned &base, unsigned &size, unsigned protect, unsigned &old)
{
    if (!ValidProtect(protect))
        return InvalidPageProtection;
    const unsigned start = base & ~(PageSize - 1);
    const unsigned long long end = ((unsigned long long)base + size + PageSize - 1) & ~0xfffull;
    Region *region = Find(start);
    if (!size || !region || end > (unsigned long long)region->base + region->size)
        return size ? ConflictingAddresses : InvalidParameter;
    for (unsigned at = start; at < end; at += PageSize)
        if (!region->pages[(at - region->base) / PageSize])
            return NotCommitted;
    old = region->pages[(start - region->base) / PageSize];
    SetPage(start, protect, unsigned(end - start));
    base = start;
    size = unsigned(end - start);
    return Success;
}
unsigned AddressSpace::Map(unsigned &base, unsigned size, unsigned protect, unsigned type,
                           std::shared_ptr<HostMemory> shared, const std::string &file, unsigned offset, bool top)
{
    size = (size + PageSize - 1) & ~(PageSize - 1);
    const unsigned at = base ? base & ~(Granularity - 1) : Hole(size, type == Mem::Mapped && top);
    if (!at)
        return NoMemory;
    if (!Room(at, size))
        return ConflictingAddresses;
    const unsigned error = shared ? cpu.MapHost(at, size, CpuRights(protect), shared->bytes + offset)
                                  : cpu.Map(at, size, CpuRights(protect));
    if (error)
        return NoMemory;
    Region made;
    made.base = at;
    made.size = size;
    made.allocation_protect = protect;
    made.type = type;
    made.pages.assign(size / PageSize, protect);
    made.used.assign(size / PageSize, true);
    made.shared = std::move(shared);
    made.offset = offset;
    made.file = file;
    regions.emplace(at, std::move(made));
    base = at;
    return Success;
}
bool AddressSpace::Place(unsigned base, unsigned size, unsigned protect, std::shared_ptr<HostMemory> shared)
{
    if (!Room(base, size) || (shared ? cpu.MapHost(base, size, CpuRights(protect), shared->bytes)
                                     : cpu.Map(base, size, CpuRights(protect))))
        return false;
    Region made;
    made.base = base;
    made.size = size;
    made.allocation_protect = protect;
    made.type = Mem::Private;
    made.pages.assign(size / PageSize, protect);
    made.used.assign(size / PageSize, true);
    made.shared = std::move(shared);
    regions.emplace(base, std::move(made));
    return true;
}
unsigned AddressSpace::Unmap(unsigned base)
{
    Region *region = Find(base);
    if (!region || region->type == Mem::Private)
        return NotMappedView;
    cpu.Unmap(region->base, region->size);
    regions.erase(region->base);
    return Success;
}
unsigned AddressSpace::Rights(unsigned address)
{
    const Region *region = Find(address);
    return region ? region->pages[(address - region->base) / PageSize] : 0;
}
void AddressSpace::SetPage(unsigned address, unsigned protect, unsigned size)
{
    Region *region = Find(address);
    if (!region)
        return;
    // Runs go to the processor in one call: each call costs Unicorn the more,
    // the more pieces the memory is in.
    const unsigned first = address & ~(PageSize - 1);
    unsigned from = first;
    for (unsigned at = first;; at += PageSize)
    {
        const bool end = at - first >= size;
        unsigned *rights = end ? nullptr : &region->pages[(at - region->base) / PageSize];
        if (end || CpuRights(*rights) == CpuRights(protect))
        {
            if (at != from)
                cpu.Protect(from, at - from, CpuRights(protect));
            from = at + PageSize;
        }
        if (end)
            return;
        *rights = protect;
    }
}
bool AddressSpace::Check(unsigned address, unsigned size, unsigned need)
{
    if (!size)
        return true;
    const unsigned long long end = (unsigned long long)address + size;
    if (end > 0x7fff0000ull)
        return false;
    for (unsigned long long at = address & ~(PageSize - 1); at < end; at += PageSize)
        if ((CpuRights(Rights(unsigned(at))) & need) != need)
            return false;
    return true;
}
bool AddressSpace::Read(unsigned address, void *out, unsigned size)
{
    if (address >= SystemSpace::Lowest && size)
    {
        const auto *bytes = kernel && system ? system->Host(address, size) : nullptr;
        return bytes && memcpy(out, bytes, size);
    }
    return Check(address, size, X86::Prot::Read) && (!size || !cpu.Read(address, out, size));
}
bool AddressSpace::Write(unsigned address, const void *data, unsigned size)
{
    if (address >= SystemSpace::Lowest && size)
    {
        auto *bytes = kernel && system ? system->Host(address, size) : nullptr;
        return bytes && memcpy(bytes, data, size);
    }
    if (!Check(address, size, X86::Prot::Write) || (size && cpu.Write(address, data, size)))
        return false;
    for (unsigned long long at = address & ~(PageSize - 1); at < (unsigned long long)address + size; at += PageSize)
        if (CpuRights(Rights(unsigned(at))) & X86::Prot::Exec)
            cpu.InvalidateCode(unsigned(at), PageSize);
    return true;
}
} // namespace Nt
