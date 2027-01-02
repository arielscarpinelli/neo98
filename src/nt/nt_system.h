// SPDX-License-Identifier: GPL-2.0-or-later
// The upper half of the address space: the same bytes in every process. Host
// memory carries it, so the kernel reads and writes it in place.
#pragma once
#include "nt_memory.h"
#include <atomic>
#include <cstring>
namespace Nt
{
class SystemSpace
{
  public:
    static constexpr unsigned Lowest = 0x80000000;
    SystemSpace();
    // A new process sees everything there is, and what comes later.
    void Attach(X86::Cpu &cpu);
    void Detach(X86::Cpu &cpu);
    bool Map(unsigned base, unsigned size, std::shared_ptr<HostMemory> memory, unsigned rights, unsigned offset = 0);
    void Protect(unsigned base, unsigned size, unsigned rights);
    bool Unmap(unsigned base);
    // Views of sections for drivers: MmMapViewInSessionSpace.
    unsigned MapView(unsigned size, std::shared_ptr<HostMemory> memory);
    unsigned char *Host(unsigned address, unsigned size = 1)
    {
        // Most questions are about the range of the one before.
        const unsigned at = address - last.start;
        if (last.state == state.load(std::memory_order_acquire) && at < last.size && size <= last.size - at)
            return last.bytes + at;
        return Find(address, size);
    }
    // Pool. Blocks are cleared only when the caller asks for it.
    unsigned Allocate(unsigned size);
    bool Free(unsigned address);
    unsigned Size(unsigned address) const;
    template <typename T> T Get(unsigned address)
    {
        T value = {};
        if (const auto *bytes = Host(address, sizeof value))
            __builtin_memcpy(&value, bytes, sizeof value);
        return value;
    }
    template <typename T> void Put(unsigned address, const T &value)
    {
        if (auto *bytes = Host(address, sizeof value))
            __builtin_memcpy(bytes, &value, sizeof value);
    }

  private:
    struct Range
    {
        unsigned size;
        std::shared_ptr<HostMemory> memory;
        unsigned offset;
        std::vector<unsigned char> rights;    // of each page
    };
    std::map<unsigned, Range> ranges;
    // The last answer a thread of the host got, and the state of the ranges it
    // is from. No two states have the same number, in all spaces.
    struct Last
    {
        unsigned long long state;
        unsigned start, size;
        unsigned char *bytes;
    };
    static inline thread_local Last last = {};
    static inline std::atomic<unsigned long long> states = 0;
    std::atomic<unsigned long long> state = ++states;
    unsigned char *Find(unsigned address, unsigned size);
    std::vector<X86::Cpu *> processors;
    std::map<unsigned, unsigned> used, unused;    // pool blocks by address
};
} // namespace Nt
