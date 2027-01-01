// SPDX-License-Identifier: GPL-2.0-or-later
// PE files as the kernel sees them: what NtCreateSection checks and what a
// view of an image section looks like. Imports and relocations are NTDLL's.
#pragma once
#include <memory>
#include <string>
#include <vector>
namespace Nt
{
class AddressSpace;
struct Image
{
    std::vector<unsigned char> bytes;
    unsigned base = 0, size = 0, entry = 0, headers = 0, stack_reserve = 0, stack_commit = 0, checksum = 0, exports = 0;
    unsigned short subsystem = 0, major = 0, minor = 0, characteristics = 0, dll_characteristics = 0, machine = 0;
    struct Section { unsigned rva, size, offset, raw, flags; };
    std::vector<Section> sections;
    std::string file;
    static std::shared_ptr<Image> Parse(std::vector<unsigned char> bytes, const std::string &file);
    // Answers ImageNotAtBase when it had to go elsewhere; NTDLL relocates then.
    unsigned Map(AddressSpace &space, unsigned &address) const;
    unsigned Offset(unsigned rva) const;    // in the file, 0 when the file has no such bytes
    unsigned Word(unsigned rva) const;
    unsigned Export(const char *name) const;
    std::vector<std::pair<std::string, unsigned>> Exports() const;
};
} // namespace Nt
