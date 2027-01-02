// SPDX-License-Identifier: GPL-2.0-or-later
#include "nt_registry.h"
#include "nt_kernel.h"
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <cstring>
namespace Nt
{
static constexpr unsigned NoMoreEntries = 0x8000001a, KeyDeleted = 0xc000017c, CannotDelete = 0xc0000121;
// Capital letters of Latin-1; the table of L_INTL.NLS takes this over when
// the kernel has strings of other scripts to compare.
static char16_t Upper(char16_t c)
{
    return (c >= u'a' && c <= u'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7) ? char16_t(c - 32) : c == 0xff ? char16_t(0x178) : c;
}
int CompareNames(std::u16string_view a, std::u16string_view b)
{
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
        if (Upper(a[i]) != Upper(b[i]))
            return Upper(a[i]) < Upper(b[i]) ? -1 : 1;
    return a.size() < b.size() ? -1 : a.size() > b.size();
}
std::shared_ptr<KeyNode> KeyNode::Key(std::u16string_view wanted) const
{
    for (const auto &key : keys)
        if (!CompareNames(key->name, wanted))
            return key;
    return nullptr;
}
std::shared_ptr<KeyNode> KeyNode::AddKey(const std::u16string &wanted)
{
    if (auto found = Key(wanted))
        return found;
    auto key = std::make_shared<KeyNode>();
    key->name = wanted;
    key->parent = this;
    key->written = written = SystemTime();
    const auto place = std::find_if(keys.begin(), keys.end(), [&](const auto &one) { return CompareNames(one->name, wanted) > 0; });
    keys.insert(place, key);
    return key;
}
KeyValue *KeyNode::Value(std::u16string_view wanted)
{
    for (auto &value : values)
        if (!CompareNames(value.name, wanted))
            return &value;
    return nullptr;
}
void KeyNode::SetValue(const std::u16string &wanted, unsigned type, std::vector<unsigned char> data)
{
    KeyValue *value = Value(wanted);
    if (!value)
    {
        values.push_back({wanted, 0, {}});
        value = &values.back();
    }
    value->type = type;
    value->data = std::move(data);
    written = SystemTime();
}
std::u16string KeyNode::Path() const { return parent ? parent->Path() + u"\\" + name : name; }

struct Key : Object
{
    Key() : Object(Kind::Key) {}
    std::shared_ptr<KeyNode> node;
};
void Kernel::StartRegistry()
{
    registry = std::make_shared<KeyNode>();
    registry->name = u"\\REGISTRY";
    auto make = [&](std::initializer_list<const char16_t *> path) {
        auto at = registry;
        for (const char16_t *part : path)
            at = at->AddKey(part);
        return at;
    };
    ReadRegistry();
    make({u"USER", u".DEFAULT"});
    // The text mode of Setup leaves these two empty, and LSASS fills them in
    // when it first runs.
    make({u"MACHINE", u"SECURITY"});
    make({u"MACHINE", u"SAM"});
    make({u"MACHINE", u"HARDWARE"})->is_volatile = true;
    make({u"MACHINE", u"SOFTWARE", u"Microsoft", u"Windows NT", u"CurrentVersion"});
    auto text_of = [](const std::u16string &text) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(text.c_str());
        return std::vector<unsigned char>(bytes, bytes + text.size() * 2 + 2);
    };
    if (!options.userinit.empty())
        make({u"MACHINE", u"SOFTWARE", u"Microsoft", u"Windows NT", u"CurrentVersion", u"Winlogon"})
            ->SetValue(u"Userinit", 1, text_of({options.userinit.begin(), options.userinit.end()}));
    if (!options.setup.empty())
    {
        const auto setup = make({u"MACHINE", u"SYSTEM", u"Setup"});
        setup->SetValue(u"SystemSetupInProgress", 4, {1, 0, 0, 0});
        setup->SetValue(u"SetupType", 4, {1, 0, 0, 0});
        setup->SetValue(u"CmdLine", 1, text_of({options.setup.begin(), options.setup.end()}));
    }
    // What the start of a computer finds out about it.
    const auto machine = make({u"MACHINE", u"HARDWARE", u"DESCRIPTION", u"System"});
    machine->SetValue(u"Identifier", 1, text_of(u"AT/AT COMPATIBLE"));
    const auto processor = make({u"MACHINE", u"HARDWARE", u"DESCRIPTION", u"System", u"CentralProcessor", u"0"});
    processor->SetValue(u"Identifier", 1, text_of(u"x86 Family 6 Model 8 Stepping 0"));
    processor->SetValue(u"VendorIdentifier", 1, text_of(u"GenuineIntel"));
    processor->SetValue(u"~MHz", 4, {0xe8, 3, 0, 0});
    // Where a driver of a screen has its settings.
    const std::u16string place = u"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\VgaSave\\Device0";
    const auto video = make({u"MACHINE", u"HARDWARE", u"DEVICEMAP", u"VIDEO"});
    video->SetValue(u"\\Device\\Video0", 1, text_of(place));
    video->SetValue(u"MaxObjectNumber", 4, {0, 0, 0, 0});
    const bool network = DescribeNetwork();
    // The driver for WINMM.DLL, where the tools have put it on the disk.
    bool there, folder;
    HostPath(u"\\SystemRoot\\system32\\neosound.drv", there, folder);
    if (there)
    {
        const auto drivers = make({u"MACHINE", u"SOFTWARE", u"Microsoft", u"Windows NT", u"CurrentVersion", u"Drivers32"});
        for (const char16_t *kind : {u"wave", u"midi"})
            drivers->SetValue(kind, 1, text_of(u"neosound.drv"));
    }
    if (OpenGLThere())
    {
        const auto driver = make({u"MACHINE", u"SOFTWARE", u"Microsoft", u"Windows NT", u"CurrentVersion", u"OpenGLDrivers", u"NeoXP"});
        driver->SetValue(u"Dll", 1, text_of(u"neogl32.dll"));
        driver->SetValue(u"Version", 4, {2, 0, 0, 0});
        driver->SetValue(u"DriverVersion", 4, {0, 0, 1, 0});
        driver->SetValue(u"Flags", 4, {1, 0, 0, 0});    // it looks after pixel formats itself
    }
    DescribeDevices(there, network);
    const auto session = make({u"MACHINE", u"SYSTEM", u"CurrentControlSet", u"Control", u"Session Manager"});
    const unsigned timeout = 2592000;    // the default of Windows XP, in seconds
    std::vector<unsigned char> data(4);
    memcpy(data.data(), &timeout, 4);
    if (!session->Value(u"CriticalSectionTimeout"))
        session->SetValue(u"CriticalSectionTimeout", 4, data);
}
void Kernel::ReadRegistry()
{
    bool exists, parent;
    const std::string path = HostPath(u"\\SystemRoot\\system32\\config\\neoxp.registry", exists, parent);
    if (exists)
        ReadHive(path, registry);
}
bool Kernel::ReadHive(const std::string &path, const std::shared_ptr<KeyNode> &root)
{
    // What tools/nt_hive.py made from the INF files of the disc: for each key
    // or value the lengths, then the texts and the data, or the class of a
    // key. The first part of each path stands for the root.
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> all{std::istreambuf_iterator<char>(file), {}};
    if (all.size() < 4 || memcmp(all.data(), "NXR1", 4))
        return false;
    std::u16string last;
    auto node = root;
    for (size_t at = 4; at + 12 <= all.size();)
    {
        unsigned short lengths[2];
        unsigned kind[2];
        memcpy(lengths, all.data() + at, 4);
        memcpy(kind, all.data() + at + 4, 8);
        at += 12;
        const bool value = lengths[1] != 0xffff;
        const size_t name_size = value ? lengths[1] * 2u : 0;
        if (at + lengths[0] * 2u + name_size + kind[1] > all.size())
            break;
        std::u16string key(lengths[0], 0), name(name_size / 2, 0);
        memcpy(key.data(), all.data() + at, key.size() * 2);
        memcpy(name.data(), all.data() + at + key.size() * 2, name_size);
        at += key.size() * 2 + name_size;
        if (key != last)
        {
            node = root;
            for (size_t from = key.find(u'\\', 1); from != std::u16string::npos;)
            {
                const size_t to = key.find(u'\\', from + 1);
                const std::u16string part = key.substr(from + 1, to == std::u16string::npos ? to : to - from - 1);
                const auto known = node->Key(part);
                node = known ? known : node->AddKey(part);
                from = to;
            }
            last = key;
        }
        if (value)
            node->SetValue(name, kind[0], {all.data() + at, all.data() + at + kind[1]});
        else if (kind[1])
            node->type.assign(all.data() + at, all.data() + at + kind[1]);
        at += kind[1];
    }
    return true;
}
// All but what is volatile, in the form ReadHive takes, and only then in the
// place of the file before.
static bool WriteHive(const KeyNode &root, const std::u16string &root_name, const std::string &path)
{
    std::vector<char> out = {'N', 'X', 'R', '1'};
    auto text = [&](const std::u16string &letters) {
        const auto *bytes = reinterpret_cast<const char *>(letters.data());
        out.insert(out.end(), bytes, bytes + letters.size() * 2);
    };
    auto head = [&](size_t key, unsigned name, unsigned type, size_t size) {
        const unsigned short lengths[2] = {(unsigned short)key, (unsigned short)name};
        const unsigned kind[2] = {type, unsigned(size)};
        out.insert(out.end(), reinterpret_cast<const char *>(lengths), reinterpret_cast<const char *>(lengths + 2));
        out.insert(out.end(), reinterpret_cast<const char *>(kind), reinterpret_cast<const char *>(kind + 2));
    };
    std::function<void(const KeyNode &, const std::u16string &)> write = [&](const KeyNode &node, const std::u16string &key) {
        head(key.size(), 0xffff, 0, node.type.size());
        text(key);
        out.insert(out.end(), node.type.begin(), node.type.end());
        for (const auto &value : node.values)
        {
            head(key.size(), unsigned(value.name.size()), value.type, value.data.size());
            text(key);
            text(value.name);
            out.insert(out.end(), value.data.begin(), value.data.end());
        }
        for (const auto &child : node.keys)
            if (!child->is_volatile && !child->deleted && child->hive.empty())
                write(*child, key + u"\\" + child->name);
    };
    write(root, root_name);
    const std::string fresh = path + ".new";
    std::ofstream file(fresh, std::ios::binary | std::ios::trunc);
    file.write(out.data(), std::streamsize(out.size()));
    file.close();
    std::error_code error;
    if (file)
        std::filesystem::rename(fresh, path, error);
    return file && !error;
}
bool Kernel::WriteRegistry()
{
    bool exists, parent;
    const std::string path = HostPath(u"\\SystemRoot\\system32\\config\\neoxp.registry", exists, parent);
    if (parent && WriteHive(*registry, u"\\Registry", path))
        return true;
    Log("the registry cannot be written to " + path);
    return false;
}
// The files of the users, when the machine stops with them in use.
void Kernel::WriteHives()
{
    std::function<void(const KeyNode &)> visit = [&](const KeyNode &node) {
        if (!node.hive.empty() && !WriteHive(node, u"\\Hive", node.hive))
            Log("the registry cannot be written to " + node.hive);
        for (const auto &child : node.keys)
            visit(*child);
    };
    visit(*registry);
}
unsigned Kernel::NtLoadKey(Thread &, const unsigned *a)
{
    // (the key to make, the file)
    std::u16string name;
    if (const unsigned status = ReadName(a[1], name))
        return status;
    bool exists, parent, made;
    const std::string path = HostPath(name, exists, parent);
    if (!exists && !parent)
        return 0xc000003a;    // STATUS_OBJECT_PATH_NOT_FOUND
    std::shared_ptr<KeyNode> node;
    if (const unsigned status = FindKey(a[0], true, node, made, false))
        return status;
    if (!node->hive.empty())
        return 0xc0000043;    // STATUS_SHARING_VIOLATION
    if (exists && !ReadHive(path, node))
    {
        if (made)
            std::erase(node->parent->keys, node);
        return 0xc000015c;    // STATUS_NOT_REGISTRY_FILE
    }
    node->hive = path;
    return Success;
}
unsigned Kernel::NtLoadKey2(Thread &thread, const unsigned *a) { return NtLoadKey(thread, a); }
unsigned Kernel::NtUnloadKey(Thread &, const unsigned *a)
{
    std::shared_ptr<KeyNode> node;
    bool made;
    if (const unsigned status = FindKey(a[0], false, node, made, false))
        return status;
    if (node->hive.empty())
        return InvalidParameter;
    // Not while somebody has one of its keys open.
    std::function<bool(const KeyNode &)> in_use = [&](const KeyNode &key) {
        return std::any_of(key.keys.begin(), key.keys.end(), [&](const auto &child) { return child.use_count() > 1 || in_use(*child); });
    };
    if (node.use_count() > 2 || in_use(*node))
        return CannotDelete;
    if (!WriteHive(*node, u"\\Hive", node->hive))
        return 0xc000014d;    // STATUS_REGISTRY_IO_FAILED
    std::erase(node->parent->keys, node);
    return Success;
}
unsigned Kernel::NtSaveKeyEx(Thread &thread, const unsigned *a) { return NtSaveKey(thread, a); }    // the third says which format
unsigned Kernel::NtSaveKey(Thread &, const unsigned *a)
{
    unsigned status;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    const auto file = Get<File>(a[1], Kind::File, status);
    if (!file)
        return status;
    return WriteHive(*node, u"\\Hive", file->path) ? Success : 0xc000014d;
}
// A key that only says where the real one is, as Software\Classes of each user
// does: its one value holds the path.
static bool IsLink(const KeyNode &node)
{
    return node.values.size() == 1 && node.values[0].type == 6 && !CompareNames(node.values[0].name, u"SymbolicLinkValue");
}
unsigned Kernel::FindKey(unsigned attributes, bool create, std::shared_ptr<KeyNode> &node, bool &made, bool is_volatile)
{
    unsigned fields[4];
    std::u16string path;
    made = false;
    if (!memory->Get(attributes, fields) || (fields[2] && !ReadString(fields[2], path)))
        return AccessViolation;
    if (fields[0] != 24)
        return InvalidParameter;
    std::u16string_view rest = path;
    unsigned links = 0;
    if (fields[1])
    {
        unsigned status;
        const auto root = Get<Key>(fields[1], Kind::Key, status);
        if (!root)
            return status;
        if (root->node->deleted)
            return KeyDeleted;
        if (rest.starts_with(u'\\'))
            return ObjectNameInvalid;
        node = root->node;
    }
    else
    {
        if (!rest.starts_with(u'\\'))
            return 0xc000003b;    // STATUS_OBJECT_PATH_SYNTAX_BAD
        if (rest.size() < 9 || CompareNames(rest.substr(0, 9), u"\\REGISTRY") || (rest.size() > 9 && rest[9] != u'\\'))
            return ObjectNameNotFound;
        rest.remove_prefix(std::min<size_t>(10, rest.size()));
        node = registry;
    }
    while (!rest.empty())
    {
        const size_t end = std::min(rest.find(u'\\'), rest.size());
        const std::u16string_view part = rest.substr(0, end);
        rest.remove_prefix(std::min(end + 1, rest.size()));
        if (part.empty())
            continue;
        if (part.size() > 255)
            return InvalidParameter;
        // The kernel makes SECURITY\SAM a link to SAM\SAM, where the accounts
        // database is. It leads nowhere until LSASS makes that one.
        if (node->parent && node->parent->parent == registry.get() && !CompareNames(part, u"SAM") && !CompareNames(node->name, u"SECURITY"))
            node = node->parent->Key(u"SAM");
        auto next = node->Key(part);
        if (!next)
        {
            // Only the last part is made, and nothing beside MACHINE and USER.
            if (!create || !rest.empty() || node == registry)
                return ObjectNameNotFound;
            if (node->is_volatile && !is_volatile)
                return 0xc0000181;    // STATUS_CHILD_MUST_BE_VOLATILE
            next = node->AddKey(std::u16string(part));
            next->is_volatile = is_volatile;
            made = true;
        }
        node = next;
        if (!made && IsLink(*node) && !(rest.empty() && fields[3] & 0x100))    // OBJ_OPENLINK wants the link itself
        {
            const auto &target = node->values[0].data;
            std::u16string whole(target.size() / 2, 0);
            memcpy(whole.data(), target.data(), whole.size() * 2);
            while (!whole.empty() && !whole.back())
                whole.pop_back();
            if (++links > 32 || whole.size() < 11 || CompareNames(std::u16string_view(whole).substr(0, 10), u"\\REGISTRY\\"))
                return ObjectNameNotFound;
            if (!rest.empty())
                whole += u"\\" + std::u16string(rest);
            path = whole.substr(10);
            rest = path;
            node = registry;
        }
    }
    return Success;
}
unsigned Kernel::NtCreateKey(Thread &, const unsigned *a)
{
    // (out, access, attributes, title, class, options, disposition)
    auto key = std::make_shared<Key>();
    bool made;
    if (const unsigned status = FindKey(a[2], true, key->node, made, a[5] & 1))
        return status;
    if (a[6] && !memory->Put(a[6], made ? 1u : 2u))
        return AccessViolation;
    std::u16string type;
    if (made && a[4])
    {
        if (!ReadString(a[4], type))
            return AccessViolation;
        const auto *bytes = reinterpret_cast<const unsigned char *>(type.data());
        key->node->type.assign(bytes, bytes + type.size() * 2);
    }
    return memory->Put(a[0], NewHandle(key, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtOpenKey(Thread &, const unsigned *a)
{
    auto key = std::make_shared<Key>();
    bool made;
    if (const unsigned status = FindKey(a[2], false, key->node, made, false))
        return status;
    return memory->Put(a[0], NewHandle(key, a[1])) ? Success : AccessViolation;
}
std::shared_ptr<KeyNode> Kernel::KeyOf(unsigned handle, unsigned &status)
{
    const auto key = Get<Key>(handle, Kind::Key, status);
    if (key && key->node->deleted)
        status = KeyDeleted;
    return status ? nullptr : key->node;
}
unsigned Kernel::NtDeleteKey(Thread &, const unsigned *a)
{
    unsigned status;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    if (!node->keys.empty() || !node->parent || node->parent == registry.get())
        return CannotDelete;
    node->deleted = true;
    KeyNode *parent = node->parent;
    parent->written = SystemTime();
    std::erase(parent->keys, node);
    return Success;
}
// The head of an information block and a name or data behind it. What fits is
// written; the caller learns how much there is.
unsigned Kernel::Answer(unsigned buffer, unsigned bytes, unsigned returned, const std::vector<unsigned char> &block, unsigned head)
{
    if (returned && !memory->Put(returned, unsigned(block.size())))
        return AccessViolation;
    if (bytes < head)
        return BufferTooSmall;
    if (!memory->Write(buffer, block.data(), unsigned(std::min<size_t>(bytes, block.size()))))
        return AccessViolation;
    return bytes < block.size() ? BufferOverflow : Success;
}
static void Add(std::vector<unsigned char> &block, const void *data, size_t size)
{
    const auto *bytes = static_cast<const unsigned char *>(data);
    block.insert(block.end(), bytes, bytes + size);
}
static void Add(std::vector<unsigned char> &block, std::initializer_list<unsigned> words)
{
    for (const unsigned word : words)
        Add(block, &word, 4);
}
static bool KeyBlock(const KeyNode &node, unsigned type, std::vector<unsigned char> &block, unsigned &head)
{
    const unsigned name = unsigned(node.name.size() * 2);
    const unsigned own = unsigned(node.type.size());
    unsigned key_name = 0, key_type = 0, value_name = 0, value_data = 0;
    for (const auto &key : node.keys)
    {
        key_name = std::max(key_name, unsigned(key->name.size() * 2));
        key_type = std::max(key_type, unsigned(key->type.size()));
    }
    for (const auto &value : node.values)
    {
        value_name = std::max(value_name, unsigned(value.name.size() * 2));
        value_data = std::max(value_data, unsigned(value.data.size()));
    }
    Add(block, &node.written, 8);
    const unsigned keys = unsigned(node.keys.size()), values = unsigned(node.values.size());
    switch (type)
    {
    case 0: Add(block, {0, name}); break;                      // KeyBasicInformation
    case 1:    // KeyNodeInformation
        Add(block, {0, own ? 24 + name : 0xffffffff, own, name});
        head = 24;
        Add(block, node.name.data(), name);
        Add(block, node.type.data(), own);
        return true;
    case 2:    // KeyFullInformation
        Add(block, {0, own ? 44 : 0xffffffff, own, keys, key_name, key_type, values, value_name, value_data});
        head = 44;
        Add(block, node.type.data(), own);
        return true;
    case 4:    // KeyCachedInformation: numbers only, in 28h bytes with the padding
        Add(block, {0, keys, key_name, values, value_name, value_data, name, 0});
        head = unsigned(block.size());
        return true;
    default: return false;
    }
    head = unsigned(block.size());
    Add(block, node.name.data(), name);
    return true;
}
static bool ValueBlock(const KeyValue &value, unsigned type, std::vector<unsigned char> &block, unsigned &head)
{
    const unsigned name = unsigned(value.name.size() * 2), size = unsigned(value.data.size());
    switch (type)
    {
    case 0:    // KeyValueBasicInformation
        Add(block, {0, value.type, name});
        head = 12;
        Add(block, value.name.data(), name);
        return true;
    case 1:    // KeyValueFullInformation
    {
        const unsigned offset = (20 + name + 3) & ~3u;
        Add(block, {0, value.type, offset, size, name});
        head = 20;
        Add(block, value.name.data(), name);
        block.resize(offset);
        Add(block, value.data.data(), size);
        return true;
    }
    case 2:    // KeyValuePartialInformation
        Add(block, {0, value.type, size});
        head = 12;
        Add(block, value.data.data(), size);
        return true;
    }
    return false;
}
unsigned Kernel::NtQueryKey(Thread &, const unsigned *a)
{
    // (key, class, buffer, bytes, returned)
    unsigned status, head = 0;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    std::vector<unsigned char> block;
    if (a[1] == 3)    // KeyNameInformation
    {
        const auto path = node->Path();
        Add(block, {unsigned(path.size() * 2)});
        Add(block, path.data(), path.size() * 2);
        return Answer(a[2], a[3], a[4], block, 4);
    }
    return KeyBlock(*node, a[1], block, head) ? Answer(a[2], a[3], a[4], block, head) : InvalidParameter;
}
unsigned Kernel::NtEnumerateKey(Thread &, const unsigned *a)
{
    // (key, index, class, buffer, bytes, returned)
    unsigned status, head = 0;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    if (a[1] >= node->keys.size())
        return NoMoreEntries;
    std::vector<unsigned char> block;
    return KeyBlock(*node->keys[a[1]], a[2], block, head) ? Answer(a[3], a[4], a[5], block, head) : InvalidParameter;
}
unsigned Kernel::NtEnumerateValueKey(Thread &, const unsigned *a)
{
    unsigned status, head = 0;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    if (a[1] >= node->values.size())
        return NoMoreEntries;
    std::vector<unsigned char> block;
    return ValueBlock(node->values[a[1]], a[2], block, head) ? Answer(a[3], a[4], a[5], block, head) : InvalidParameter;
}
unsigned Kernel::NtQueryValueKey(Thread &, const unsigned *a)
{
    // (key, name, class, buffer, bytes, returned)
    unsigned status, head = 0;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    std::u16string name;
    if (!ReadString(a[1], name))
        return AccessViolation;
    const KeyValue *value = node->Value(name);
    if (!value)
        return ObjectNameNotFound;
    std::vector<unsigned char> block;
    return ValueBlock(*value, a[2], block, head) ? Answer(a[3], a[4], a[5], block, head) : InvalidParameter;
}
unsigned Kernel::NtSetValueKey(Thread &, const unsigned *a)
{
    // (key, name, title, type, data, bytes)
    unsigned status;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    std::u16string name;
    if (!ReadString(a[1], name))
        return AccessViolation;
    if (a[5] > 0x1000000)
        return InvalidParameter;
    std::vector<unsigned char> data(a[5]);
    if (!memory->Read(a[4], data.data(), a[5]))
        return AccessViolation;
    node->SetValue(name, a[3], std::move(data));
    return Success;
}
unsigned Kernel::NtDeleteValueKey(Thread &, const unsigned *a)
{
    unsigned status;
    const auto node = KeyOf(a[0], status);
    if (!node)
        return status;
    std::u16string name;
    if (!ReadString(a[1], name))
        return AccessViolation;
    const KeyValue *value = node->Value(name);
    if (!value)
        return ObjectNameNotFound;
    node->values.erase(node->values.begin() + (value - node->values.data()));
    node->written = SystemTime();
    return Success;
}
unsigned Kernel::NtFlushKey(Thread &, const unsigned *a)
{
    unsigned status;
    KeyOf(a[0], status);
    return status;
}
} // namespace Nt
