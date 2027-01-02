// SPDX-License-Identifier: GPL-2.0-or-later
#include "nt_system.h"
#include <algorithm>
#include <cstring>
namespace Nt
{
static constexpr unsigned PoolBase = 0xe1000000, PoolBytes = 0x8000000, Views = 0xbc000000, ViewsEnd = 0xbf000000;
SystemSpace::SystemSpace()
{
    Map(PoolBase, PoolBytes, std::make_shared<HostMemory>(PoolBytes), X86::Prot::Read | X86::Prot::Write);
    unused[PoolBase] = PoolBytes;
}
void SystemSpace::Attach(X86::Cpu &cpu)
{
    processors.push_back(&cpu);
    for (auto &[base, range] : ranges)
    {
        // In one piece first: an engine maps host memory by whole host pages.
        cpu.MapHost(base, range.size, range.rights[0], range.memory->bytes + range.offset);
        for (unsigned page = 0; page < range.rights.size();)
        {
            unsigned count = 1;
            while (page + count < range.rights.size() && range.rights[page + count] == range.rights[page])
                ++count;
            if (range.rights[page] != range.rights[0])
                cpu.Protect(base + page * 0x1000, count * 0x1000, range.rights[page]);
            page += count;
        }
    }
}
void SystemSpace::Detach(X86::Cpu &cpu) { std::erase(processors, &cpu); }
bool SystemSpace::Map(unsigned base, unsigned size, std::shared_ptr<HostMemory> memory, unsigned rights, unsigned offset)
{
    size = (size + 0xfff) & ~0xfffu;
    // A page of the host is 16 KiB: guest and host have to agree within it.
    if (!memory->bytes || ((base ^ offset) & 0x3fff) || Host(base) || Host(base + size - 1))
        return false;
    for (auto *cpu : processors)
        if (cpu->MapHost(base, size, rights, memory->bytes + offset))
            return false;
    ranges[base] = {size, std::move(memory), offset, std::vector<unsigned char>(size / 0x1000, (unsigned char)rights)};
    state = ++states;
    return true;
}
void SystemSpace::Protect(unsigned base, unsigned size, unsigned rights)
{
    auto next = ranges.upper_bound(base);
    if (next == ranges.begin())
        return;
    auto &[start, range] = *std::prev(next);
    for (unsigned at = base & ~0xfffu; at < base + size && at - start < range.size; at += 0x1000)
        range.rights[(at - start) / 0x1000] = (unsigned char)rights;
    for (auto *cpu : processors)
        cpu->Protect(base & ~0xfffu, ((base & 0xfff) + size + 0xfff) & ~0xfffu, rights);
}
bool SystemSpace::Unmap(unsigned base)
{
    auto found = ranges.find(base);
    if (found == ranges.end())
        return false;
    state = ++states;
    for (auto *cpu : processors)
        cpu->Unmap(base, found->second.size);
    ranges.erase(found);
    return true;
}
unsigned SystemSpace::MapView(unsigned size, std::shared_ptr<HostMemory> memory)
{
    size = (size + 0xfff) & ~0xfffu;
    unsigned at = Views;
    for (auto one = ranges.lower_bound(Views); one != ranges.end() && one->first < ViewsEnd && one->first - at < size; ++one)
        at = (one->first + one->second.size + 0xffff) & ~0xffffu;
    return at < ViewsEnd && size <= ViewsEnd - at && Map(at, size, std::move(memory), X86::Prot::Read | X86::Prot::Write) ? at : 0;
}
unsigned char *SystemSpace::Find(unsigned address, unsigned size)
{
    const auto now = state.load();
    auto next = ranges.upper_bound(address);
    if (next == ranges.begin())
        return nullptr;
    auto &[start, range] = *std::prev(next);
    const unsigned at = address - start;
    if (at >= range.size || size > range.size - at)
        return nullptr;
    last = {now, start, range.size, range.memory->bytes + range.offset};
    return last.bytes + at;
}
unsigned SystemSpace::Allocate(unsigned size)
{
    // Whole pages lie on page borders, as drivers expect.
    const unsigned bytes = size >= 0x1000 ? (size + 0xfff) & ~0xfffu : (std::max(size, 1u) + 15) & ~15u;
    for (auto one = unused.begin(); one != unused.end(); ++one)
    {
        const auto [base, room] = *one;
        const unsigned at = size >= 0x1000 ? (base + 0xfff) & ~0xfffu : base;
        if (at - base > room || room - (at - base) < bytes)
            continue;
        unused.erase(one);
        if (at != base)
            unused[base] = at - base;
        if (base + room != at + bytes)
            unused[at + bytes] = base + room - at - bytes;
        used[at] = bytes;
        return at;
    }
    return 0;
}
bool SystemSpace::Free(unsigned address)
{
    auto found = used.find(address);
    if (found == used.end())
        return false;
    unsigned base = address, bytes = found->second;
    used.erase(found);
    auto next = unused.lower_bound(base);
    if (next != unused.end() && next->first == base + bytes)
    {
        bytes += next->second;
        next = unused.erase(next);
    }
    if (next != unused.begin() && std::prev(next)->first + std::prev(next)->second == base)
    {
        std::prev(next)->second += bytes;
        return true;
    }
    unused[base] = bytes;
    return true;
}
unsigned SystemSpace::Size(unsigned address) const
{
    auto found = used.find(address);
    return found == used.end() ? 0 : found->second;
}
} // namespace Nt
