// SPDX-License-Identifier: GPL-2.0-or-later
// The user half of the address space of one process: reservations of 64 KiB
// granularity, pages of 4 KiB with the rights NtProtectVirtualMemory gives
// them. The processor holds the bytes (X86::Cpu); this keeps what Windows
// knows about them.
#pragma once
#include "../x86_cpu.h"
#include <map>
#include <memory>
#include <string>
#include <vector>
namespace Nt
{
namespace Page
{
enum : unsigned { NoAccess = 1, ReadOnly = 2, ReadWrite = 4, WriteCopy = 8, Execute = 0x10, ExecuteRead = 0x20,
                  ExecuteReadWrite = 0x40, ExecuteWriteCopy = 0x80, Guard = 0x100, NoCache = 0x200 };
}
namespace Mem
{
enum : unsigned { Commit = 0x1000, Reserve = 0x2000, Decommit = 0x4000, Release = 0x8000, Free = 0x10000,
                  Private = 0x20000, Mapped = 0x40000, TopDown = 0x100000, Image = 0x1000000 };
}
struct HostMemory;
class SystemSpace;
struct Region
{
    unsigned base = 0, size = 0, allocation_protect = 0, type = 0;
    std::vector<unsigned> pages;    // rights of each page, 0 while it is only reserved
    std::vector<bool> used;         // was committed before: its bytes have to be cleared
    std::shared_ptr<HostMemory> shared;
    unsigned offset = 0;            // of the view in the shared bytes
    std::string file;               // what an image or a mapped file came from
};
// Bytes more than one process can have at once.
struct HostMemory
{
    unsigned char *bytes = nullptr;
    unsigned size = 0;
    // Of a section that is only reserved at first: the pages somebody asked
    // for since, through any view. They can be used before that all the same.
    std::vector<bool> committed;
    explicit HostMemory(unsigned size);
    HostMemory(unsigned size, int descriptor);    // the bytes of a file, which has as many
    ~HostMemory();
};
class AddressSpace
{
  public:
    static constexpr unsigned Lowest = 0x10000, Highest = 0x7ffeffff;
    explicit AddressSpace(X86::Cpu &cpu) : cpu(cpu) {}
    unsigned Allocate(unsigned &base, unsigned &size, unsigned type, unsigned protect);
    unsigned Free(unsigned &base, unsigned &size, unsigned type);
    unsigned Protect(unsigned &base, unsigned &size, unsigned protect, unsigned &old);
    // A view: shared bytes, or none, in which case the pages are private.
    unsigned Map(unsigned &base, unsigned size, unsigned protect, unsigned type, std::shared_ptr<HostMemory> shared,
                 const std::string &file, unsigned offset = 0, bool top = false);
    // A block of the kernel's own choice at any page: the PEB, the TEBs.
    // Whether a page is there, not only reserved.
    static bool Committed(const Region &region, size_t page);
    bool Place(unsigned base, unsigned size, unsigned protect, std::shared_ptr<HostMemory> shared = nullptr);
    unsigned Unmap(unsigned base);
    Region *Find(unsigned address);
    const std::map<unsigned, Region> &Regions() const { return regions; }
    unsigned Rights(unsigned address);
    void SetPage(unsigned address, unsigned protect, unsigned size = 0x1000);    // within one region
    // Guest memory for the kernel, with the rights user mode has. Write also
    // drops translated code.
    bool Read(unsigned address, void *out, unsigned size);
    bool Write(unsigned address, const void *data, unsigned size);
    template <typename T> bool Get(unsigned address, T &value) { return Read(address, &value, sizeof value); }
    template <typename T> bool Put(unsigned address, const T &value) { return Write(address, &value, sizeof value); }
    static bool ValidProtect(unsigned protect);
    static unsigned CpuRights(unsigned protect);
    X86::Cpu &cpu;
    // While original kernel code or a service it called runs, the system half
    // can be used too.
    SystemSpace *system = nullptr;
    bool kernel = false;

  private:
    bool Room(unsigned base, unsigned size) const;
    unsigned Hole(unsigned size, bool top) const;
    bool Check(unsigned address, unsigned size, unsigned need);
    std::map<unsigned, Region> regions;
};
} // namespace Nt
