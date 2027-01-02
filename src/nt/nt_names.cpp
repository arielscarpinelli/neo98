// SPDX-License-Identifier: GPL-2.0-or-later
// The names of objects: directories, symbolic links, and the services that
// look at them. A name is kept whole, in capital letters, and a directory is
// what its name begins with.
#include "nt_kernel.h"
#include <algorithm>
namespace Nt
{
static std::u16string Folded(std::u16string_view name)
{
    std::u16string text(name);
    for (auto &c : text)
        if (c >= u'a' && c <= u'z')
            c -= 32;
    return text;
}
std::u16string Kernel::Resolve(const std::u16string &name)
{
    std::u16string path = Folded(name);
    for (int depth = 0; depth < 16; ++depth)
    {
        bool changed = false;
        for (size_t end = path.find(u'\\', 1); end != std::u16string::npos && !changed; end = path.find(u'\\', end + 1))
        {
            const auto found = names.find(path.substr(0, end));
            const auto object = found == names.end() ? nullptr : found->second.lock();
            if (object && object->kind == Kind::Link)
            {
                path = Folded(static_cast<Link &>(*object).target) + path.substr(end);
                changed = true;
            }
        }
        if (!changed)
            break;
    }
    return path;
}
// The name of a device, where the last part may be a link too: \\??\\NUL.
std::u16string Kernel::DeviceName(const std::u16string &name)
{
    std::u16string path = Resolve(name);
    for (int depth = 0; depth < 16; ++depth)
    {
        const auto found = names.find(path);
        const auto object = found == names.end() ? nullptr : found->second.lock();
        if (!object || object->kind != Kind::Link)
            break;
        path = Resolve(static_cast<Link &>(*object).target);
    }
    return path;
}
ObjectRef Kernel::Named(const std::u16string &name, bool follow)
{
    std::u16string path = Resolve(name);
    for (int depth = 0; depth < 16; ++depth)
    {
        const auto found = names.find(path);
        const auto object = found == names.end() ? nullptr : found->second.lock();
        if (!object || object->kind != Kind::Link || !follow)
            return object;
        path = Resolve(static_cast<Link &>(*object).target);
    }
    return nullptr;
}
void Kernel::SetName(const ObjectRef &object, const std::u16string &name)
{
    object->name = name;
    names[Resolve(name)] = object;
}
void Kernel::MakeNames()
{
    auto directory = [&](const char16_t *name) {
        const auto made = std::make_shared<Object>(Kind::Directory);
        permanent.push_back(made);
        SetName(made, name);
    };
    for (const char16_t *name : {u"\\", u"\\??", u"\\Device", u"\\KernelObjects", u"\\Security", u"\\ObjectTypes", u"\\RPC Control"})
        directory(name);
    auto link = [&](const char16_t *name, const char16_t *target) {
        const auto made = std::make_shared<Link>();
        made->target = target;
        permanent.push_back(made);
        SetName(made, name);
    };
    link(u"\\DosDevices", u"\\??");
    link(u"\\??\\C:", u"\\Device\\HarddiskVolume1");
    link(u"\\??\\NeoSound", u"\\Device\\NeoSound");
    link(u"\\??\\NeoOpenGL", u"\\Device\\NeoOpenGL");
    link(u"\\??\\NeoGlide", u"\\Device\\NeoGlide");
    link(u"\\SystemRoot", u"\\Device\\HarddiskVolume1\\WINDOWS");
    StartSecurity();
}
unsigned Kernel::NtCreateDirectoryObject(Thread &, const unsigned *a) { return Create(a[0], a[2], a[1], std::make_shared<Object>(Kind::Directory)); }
unsigned Kernel::NtOpenDirectoryObject(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Directory); }
unsigned Kernel::NtQueryDirectoryObject(Thread &, const unsigned *a)
{
    // (directory, buffer, bytes, one entry, from the start, context, returned)
    unsigned status, index = 0;
    const auto directory = Get<Object>(a[0], Kind::Directory, status);
    if (!directory)
        return status;
    if (!(a[4] & 0xff) && !memory->Get(a[5], index))
        return AccessViolation;
    const std::u16string folder = Resolve(directory->name) + (directory->name == u"\\" ? u"" : u"\\");
    std::vector<ObjectRef> found;
    for (const auto &[name, weak] : names)
        if (name.size() > folder.size() && name.starts_with(folder) && name.find(u'\\', folder.size()) == std::u16string::npos)
            if (auto object = weak.lock())
                found.push_back(object);
    std::sort(found.begin(), found.end(), [](const auto &one, const auto &other) { return one->name < other->name; });
    if (index >= found.size())
        return 0x8000001a;    // STATUS_NO_MORE_ENTRIES
    // Entries of two strings, an empty one behind them, then the texts.
    std::vector<std::u16string> texts;
    unsigned used = 16;
    for (; index < found.size(); ++index)
    {
        const std::u16string name = found[index]->name.substr(found[index]->name.rfind(u'\\') + 1), type = KindName(*found[index]);
        const unsigned need = 16 + unsigned(name.size() + type.size() + 2) * 2;
        if (used + need > a[2])
            break;
        used += need;
        texts.push_back(name);
        texts.push_back(type);
        if (a[3] & 0xff)
        {
            ++index;
            break;
        }
    }
    if (texts.empty())
        return BufferTooSmall;
    unsigned at = a[1] + unsigned(texts.size()) * 8 + 16, entry = a[1];
    for (const auto &text : texts)
    {
        const unsigned bytes = unsigned(text.size() * 2), head[2] = {bytes | (bytes + 2) << 16, at};
        if (!memory->Put(entry, head) || !memory->Write(at, text.c_str(), bytes + 2))
            return AccessViolation;
        entry += 8;
        at += bytes + 2;
    }
    memory->Put(entry, 0ull);
    memory->Put(entry + 8, 0ull);
    if (a[6])
        memory->Put(a[6], used);
    return !memory->Put(a[5], index) ? AccessViolation : index < found.size() && !(a[3] & 0xff) ? 0x105 : Success;    // STATUS_MORE_ENTRIES
}
std::u16string Kernel::KindName(const Object &object)
{
    static const std::pair<Kind, const char16_t *> all[] = {
        {Kind::Event, u"Event"}, {Kind::Mutant, u"Mutant"}, {Kind::Semaphore, u"Semaphore"}, {Kind::Section, u"Section"},
        {Kind::Directory, u"Directory"}, {Kind::Link, u"SymbolicLink"}, {Kind::Port, u"Port"}, {Kind::KeyedEvent, u"KeyedEvent"},
        {Kind::Thread, u"Thread"}, {Kind::Process, u"Process"}, {Kind::File, u"File"}, {Kind::Pipe, u"File"},
        {Kind::Key, u"Key"}, {Kind::Completion, u"IoCompletion"}, {Kind::Timer, u"Timer"}};
    if (object.kind == Kind::Other)
        for (const auto &[name, type] : types)
            if (type == static_cast<const KernelObject &>(object).type)
                return std::u16string(name.begin(), name.end());
    for (const auto &[kind, name] : all)
        if (kind == object.kind)
            return name;
    return u"Object";
}
unsigned Kernel::NtCreateSymbolicLinkObject(Thread &, const unsigned *a)
{
    auto link = std::make_shared<Link>();
    unsigned attributes = 0;
    if (!ReadString(a[3], link->target) || (a[2] && !memory->Get(a[2] + 12, attributes)))
        return AccessViolation;
    const unsigned status = Create(a[0], a[2], a[1], link);
    // OBJ_PERMANENT: CSRSS makes Global and Local so, and closes them.
    if (status == Success && (attributes & 0x10))
        permanent.push_back(link);
    return status;
}
unsigned Kernel::NtOpenSymbolicLinkObject(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Link); }
unsigned Kernel::NtQuerySymbolicLinkObject(Thread &, const unsigned *a)
{
    unsigned status, string[2];
    const auto link = Get<Link>(a[0], Kind::Link, status);
    if (!link)
        return status;
    const unsigned bytes = unsigned(link->target.size() * 2);
    if (!memory->Get(a[1], string))
        return AccessViolation;
    if (a[2])
        memory->Put(a[2], bytes + 2);
    if (string[0] >> 16 < bytes)
        return BufferTooSmall;
    const bool ends = string[0] >> 16 >= bytes + 2;
    return memory->Write(string[1], link->target.c_str(), bytes + (ends ? 2 : 0)) && memory->Put(a[1], (unsigned short)bytes) ? Success : AccessViolation;
}
unsigned Kernel::NtMakePermanentObject(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object)
        return InvalidHandle;
    permanent.push_back(object);
    return Success;
}
unsigned Kernel::NtMakeTemporaryObject(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    std::erase(permanent, object);
    return object ? Success : InvalidHandle;
}
} // namespace Nt
