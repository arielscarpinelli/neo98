// SPDX-License-Identifier: GPL-2.0-or-later
#include "nt_image.h"
#include "nt_memory.h"
#include "nt_status.h"
#include <algorithm>
#include <cstring>
namespace Nt
{
template <typename T> static T At(const std::vector<unsigned char> &bytes, size_t offset)
{
    T value = 0;
    if (offset + sizeof value <= bytes.size())
        memcpy(&value, bytes.data() + offset, sizeof value);
    return value;
}
std::shared_ptr<Image> Image::Parse(std::vector<unsigned char> data, const std::string &file)
{
    auto image = std::make_shared<Image>();
    image->bytes = std::move(data);
    image->file = file;
    const auto &b = image->bytes;
    const unsigned pe = At<unsigned>(b, 60), optional = pe + 24;
    if (At<unsigned short>(b, 0) != 0x5a4d || At<unsigned>(b, pe) != 0x4550 || At<unsigned short>(b, optional) != 0x10b)
        return nullptr;
    image->machine = At<unsigned short>(b, pe + 4);
    image->characteristics = At<unsigned short>(b, pe + 22);
    image->entry = At<unsigned>(b, optional + 16);
    image->base = At<unsigned>(b, optional + 28);
    image->major = At<unsigned short>(b, optional + 48);
    image->minor = At<unsigned short>(b, optional + 50);
    image->size = (At<unsigned>(b, optional + 56) + 0xfff) & ~0xfffu;
    image->headers = At<unsigned>(b, optional + 60);
    image->checksum = At<unsigned>(b, optional + 64);
    image->subsystem = At<unsigned short>(b, optional + 68);
    image->dll_characteristics = At<unsigned short>(b, optional + 70);
    image->stack_reserve = At<unsigned>(b, optional + 72);
    image->stack_commit = At<unsigned>(b, optional + 76);
    image->exports = At<unsigned>(b, optional + 96);
    const unsigned table = optional + At<unsigned short>(b, pe + 20), count = At<unsigned short>(b, pe + 6);
    if (image->machine != 0x14c || !image->size || image->size > 0x40000000 || image->headers > b.size() ||
        image->headers > image->size || table + 40ull * count > b.size())
        return nullptr;
    for (unsigned i = 0; i < count; ++i)
    {
        const unsigned at = table + 40 * i;
        Section section{At<unsigned>(b, at + 12), At<unsigned>(b, at + 8), At<unsigned>(b, at + 20),
                        At<unsigned>(b, at + 16), At<unsigned>(b, at + 36)};
        if (!section.size)
            section.size = section.raw;
        if (!section.offset)    // no place in the file, whatever size it names: zeros (.bss of older linkers)
            section.raw = 0;
        // Drivers are laid out in the file as in memory, across page borders.
        if (((section.rva & 0xfff) && section.rva != section.offset) || section.rva > image->size || section.size > image->size - section.rva ||
            (section.raw && (section.offset > b.size() || section.raw > b.size() - section.offset)))
            return nullptr;
        image->sections.push_back(section);
    }
    return image;
}
unsigned Image::Offset(unsigned rva) const
{
    if (rva < headers)
        return rva;
    for (const auto &section : sections)
        if (rva >= section.rva && rva - section.rva < section.raw)
            return section.offset + rva - section.rva;
    return 0;
}
unsigned Image::Word(unsigned rva) const
{
    const unsigned offset = Offset(rva);
    return offset ? At<unsigned>(bytes, offset) : 0;
}
unsigned Image::Map(AddressSpace &space, unsigned &address) const
{
    unsigned at = address ? address : base;
    unsigned status = space.Map(at, size, Page::ExecuteWriteCopy, Mem::Image, nullptr, file);
    if (status == ConflictingAddresses && !address)
    {
        at = 0;
        status = space.Map(at, size, Page::ExecuteWriteCopy, Mem::Image, nullptr, file);
    }
    if (!Good(status))
        return status;
    space.cpu.Write(at, bytes.data(), headers);
    for (const auto &section : sections)
        if (const unsigned count = std::min(section.raw, (section.size + 0xfff) & ~0xfffu))
            space.cpu.Write(at + section.rva, bytes.data() + section.offset, count);
    space.cpu.InvalidateCode(at, size);
    unsigned from = 0, before = 0;
    for (unsigned page = 0; page < size; page += 0x1000)
    {
        unsigned rights = page < ((headers + 0xfff) & ~0xfffu) ? Page::ReadOnly : Page::NoAccess;
        for (const auto &section : sections)
            if (page >= section.rva && page - section.rva < ((section.size + 0xfff) & ~0xfffu))
            {
                const bool write = section.flags & 0x80000000, execute = section.flags & 0x20000000;
                rights = execute ? write ? Page::ExecuteWriteCopy : Page::ExecuteRead
                                 : write ? Page::WriteCopy : Page::ReadOnly;
            }
        if (page && rights != before)
        {
            space.SetPage(at + from, before, page - from);
            from = page;
        }
        before = rights;
    }
    space.SetPage(at + from, before, size - from);
    address = at;
    return at == base ? Success : ImageNotAtBase;
}
std::vector<std::pair<std::string, unsigned>> Image::Exports() const
{
    std::vector<std::pair<std::string, unsigned>> found;
    const unsigned pe = At<unsigned>(bytes, 60), table = At<unsigned>(bytes, pe + 24 + 96);
    if (!table)
        return found;
    const unsigned count = Word(table + 24), functions = Word(table + 28), names = Word(table + 32), ordinals = Word(table + 36);
    for (unsigned i = 0; i < count; ++i)
    {
        const unsigned name = Offset(Word(names + 4 * i)), ordinal = Word(ordinals + 2 * i) & 0xffff;
        if (!name)
            break;
        const auto end = std::find(bytes.begin() + name, bytes.end(), 0);
        found.emplace_back(std::string(bytes.begin() + name, end), Word(functions + 4 * ordinal));
    }
    return found;
}
unsigned Image::Export(const char *name) const
{
    for (const auto &[exported, rva] : Exports())
        if (exported == name)
            return rva;
    return 0;
}
} // namespace Nt
