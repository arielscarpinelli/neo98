// SPDX-License-Identifier: GPL-2.0-or-later
// The devices Device Manager, SETUPAPI.DLL and the dialogs of Windows list:
// what NeoXP gives to Windows, described in the registry as plug and play would
// have left it. No chip and no bus is imitated, and no driver is loaded.
// UMPNPMGR.DLL reads the names there, and asks the kernel which are present and
// how they hang together (NtPlugPlayControl).
#include "nt_kernel.h"
#include <algorithm>
namespace Nt
{
namespace
{
struct Device
{
    const char16_t *id, *parent, *kind, *type, *text, *service;
};
constexpr char16_t Root[] = u"HTREE\\ROOT\\0", Bus[] = u"ROOT\\NEOXP\\0000";
// A parent comes before its children.
constexpr Device Devices[] = {
    {u"ROOT\\COMPUTER\\0000", Root, u"Computer", u"{4D36E966-E325-11CE-BFC1-08002BE10318}", u"NeoXP Computer", u""},
    {Bus, Root, u"System", u"{4D36E97D-E325-11CE-BFC1-08002BE10318}", u"NeoXP Kernel", u""},
    {u"NEOXP\\PROCESSOR\\0000", Bus, u"Processor", u"{50127DC3-0F36-415E-A6CC-4CB3BE910B65}", u"NeoXP x86 Processor", u""},
    {u"NEOXP\\DISPLAY\\0000", Bus, u"Display", u"{4D36E968-E325-11CE-BFC1-08002BE10318}", u"NeoXP Display Adapter", u"VgaSave"},
    {u"NEOXP\\MONITOR\\0000", u"NEOXP\\DISPLAY\\0000", u"Monitor", u"{4D36E96E-E325-11CE-BFC1-08002BE10318}", u"NeoXP Window", u""},
    {u"NEOXP\\SOUND\\0000", Bus, u"MEDIA", u"{4D36E96C-E325-11CE-BFC1-08002BE10318}", u"NeoXP Sound", u""},
    {u"NEOXP\\NETWORK\\0000", Bus, u"Net", u"{4D36E972-E325-11CE-BFC1-08002BE10318}", u"NeoXP Network Adapter", u""},
    {u"NEOXP\\DISK\\0000", Bus, u"DiskDrive", u"{4D36E967-E325-11CE-BFC1-08002BE10318}", u"NeoXP Host Folder", u""},
    {u"NEOXP\\KEYBOARD\\0000", Bus, u"Keyboard", u"{4D36E96B-E325-11CE-BFC1-08002BE10318}", u"NeoXP Keyboard", u""},
    {u"NEOXP\\MOUSE\\0000", Bus, u"Mouse", u"{4D36E96F-E325-11CE-BFC1-08002BE10318}", u"NeoXP Mouse", u""},
};
bool Same(std::u16string_view one, std::u16string_view other) { return !CompareNames(one, other); }
} // namespace
void Kernel::DescribeDevices(bool sound, bool network)
{
    auto text_of = [](std::u16string text, bool list = false) {
        text.append(list ? 2 : 1, 0);
        const auto *bytes = reinterpret_cast<const unsigned char *>(text.data());
        return std::vector<unsigned char>(bytes, bytes + text.size() * 2);
    };
    auto key = [this](const std::u16string &path) {
        auto at = registry->AddKey(u"MACHINE")->AddKey(u"SYSTEM")->AddKey(u"CurrentControlSet");
        for (size_t from = 0; from != std::u16string::npos;)
        {
            const size_t to = path.find(u'\\', from);
            at = at->AddKey(path.substr(from, to == std::u16string::npos ? to : to - from));
            from = to == std::u16string::npos ? to : to + 1;
        }
        return at;
    };
    devices = {{Root, u""}};
    for (const Device &device : Devices)
    {
        if ((device.kind == std::u16string_view(u"Net") && !network) || (!sound && device.kind == std::u16string_view(u"MEDIA")))
            continue;
        devices.push_back({device.id, device.parent});
        const std::u16string id = device.id, driver = std::u16string(device.type) + u"\\0900";
        // They are found again at each start, so none of it is written to the disk.
        const auto node = key(u"Enum\\" + id);
        node->is_volatile = true;
        node->SetValue(u"Class", 1, text_of(device.kind));
        node->SetValue(u"ClassGUID", 1, text_of(device.type));
        node->SetValue(u"DeviceDesc", 1, text_of(device.text));
        node->SetValue(u"Mfg", 1, text_of(u"NeoXP"));
        node->SetValue(u"HardwareID", 7, text_of(id.substr(0, id.rfind(u'\\')), true));
        node->SetValue(u"Driver", 1, text_of(driver));
        node->SetValue(u"ConfigFlags", 4, {0, 0, 0, 0});
        node->SetValue(u"Capabilities", 4, {0, 0, 0, 0});
        if (*device.service)
            node->SetValue(u"Service", 1, text_of(device.service));
        const auto software = key(u"Control\\Class\\" + driver);
        software->is_volatile = true;
        software->SetValue(u"DriverDesc", 1, text_of(device.text));
        software->SetValue(u"ProviderName", 1, text_of(u"NeoXP"));
    }
}
// What UMPNPMGR.DLL asks. Each question starts with the name of a device.
unsigned Kernel::NtPlugPlayControl(Thread &, const unsigned *a)
{
    constexpr unsigned NoSuchDevice = 0xc000000e;    // STATUS_NO_SUCH_DEVICE
    std::u16string name;
    unsigned words[3] = {};
    if (a[2] < 8 || !ReadString(a[1], name))
        return InvalidParameter;
    const auto found = std::find_if(devices.begin(), devices.end(), [&](const auto &device) { return Same(device.id, name); });
    if (found == devices.end())
        return NoSuchDevice;
    const unsigned at = a[1] + 8;
    switch (a[0])
    {
    case 10: return ObjectNameNotFound;    // what the driver of a bus knows: its number, its slot, its power
    case 12:    // a relative: 1 the parent, 2 the first child, 3 the next sibling; then the buffer and its letters
    {
        if (a[2] < 20 || !memory->Get(at, words))
            return InvalidParameter;
        auto next = devices.end();
        if (words[0] == 1)
            next = std::find_if(devices.begin(), devices.end(), [&](const auto &device) { return Same(device.id, found->parent); });
        else if (words[0] == 2)
            next = std::find_if(devices.begin(), devices.end(), [&](const auto &device) { return Same(device.parent, found->id); });
        else if (words[0] == 3)
            next = std::find_if(found + 1, devices.end(), [&](const auto &device) { return Same(device.parent, found->parent); });
        if (next == devices.end())
            return NoSuchDevice;
        const unsigned letters = unsigned(next->id.size());
        if (!memory->Put(a[1] + 16, letters))
            return AccessViolation;
        if (words[2] <= letters)
            return BufferTooSmall;
        return memory->Write(words[1], next->id.c_str(), letters * 2 + 2) ? Success : AccessViolation;
    }
    case 14:    // the state: 0 asks for it; then the state and the problem
        if (a[2] < 20 || !memory->Get(at, words))
            return InvalidParameter;
        if (words[0])
            return AccessDenied;    // nothing here can be stopped
        // There, with its driver, started (DN_* of cfg.h).
        words[1] = 0x01800000 | 2 | 8 | (found == devices.begin() || found->parent == Root ? 1 : 0);
        words[2] = 0;
        return memory->Put(at, words) ? Success : AccessViolation;
    case 15:    // how deep it hangs
    {
        unsigned depth = 0;
        for (auto device = found; !device->parent.empty(); ++depth)
            device = std::find_if(devices.begin(), devices.end(), [&](const auto &other) { return Same(other.id, device->parent); });
        return a[2] < 12 ? unsigned(InvalidParameter) : memory->Put(at, depth) ? Success : AccessViolation;
    }
    }
    Log(Format("plug and play is asked %u, %u bytes, about ", a[0], a[2]) + std::string(name.begin(), name.end()) + ", which is not there yet");
    return NotImplemented;
}
} // namespace Nt
