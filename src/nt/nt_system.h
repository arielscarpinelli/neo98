// SPDX-License-Identifier: GPL-2.0-or-later
// The upper half of the address space: the same bytes in every process. Host
// memory carries it, so the kernel reads and writes it in place.
#pragma once
#include "nt_memory.h"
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
    unsigned char *Host(unsigned address, unsigned size = 1);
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
    std::vector<X86::Cpu *> processors;
    std::map<unsigned, unsigned> used, unused;    // pool blocks by address
};
} // namespace Nt
