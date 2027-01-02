// SPDX-License-Identifier: GPL-2.0-or-later
// The keyboard and the mouse: the devices the input thread of WIN32K.SYS reads
// from, and a script that types and clicks for the tests.
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
namespace Nt
{
enum : unsigned { Released = 1, Extended = 2 };    // flags of a key
std::shared_ptr<InputDevice> Kernel::InputNamed(const std::u16string &name)
{
    const bool pointer = name.starts_with(u"\\Device\\PointerClass"), keyboard = name.starts_with(u"\\Device\\KeyboardClass");
    if (!pointer && !keyboard)
        return nullptr;
    // One of each. WIN32K.SYS opens the "legacy" names itself; for the others
    // it waits to be told of a device that was plugged in.
    if (!name.ends_with(u"ClassLegacy0"))
        return nullptr;
    auto &device = pointer ? mouse : keys;
    if (!device)
    {
        device = std::make_shared<InputDevice>(types["File"]);
        device->name = name;
        device->record = pointer ? 24 : 12;
    }
    return device;
}
unsigned Kernel::ReadInput(Thread &thread, InputDevice &device, const unsigned *a)
{
    // (file, event, apc, context, status block, buffer, bytes, offset, key)
    device.reads.push_back({&thread, a[1], {a[2], a[3], a[4], 0}, a[5], a[6], now});
    FinishReads(device);
    return Pending;
}
void Kernel::FinishReads(InputDevice &device)
{
    while (!device.reads.empty() && !device.data.empty())
    {
        const auto read = device.reads.front();
        device.reads.pop_front();
        const unsigned count = std::min<unsigned>(read.bytes / device.record * device.record, unsigned(device.data.size()));
        const std::vector<unsigned char> bytes(device.data.begin(), device.data.begin() + count);
        device.data.erase(device.data.begin(), device.data.begin() + count);
        const unsigned result[2] = {Success, count};
        Process *const before = now;
        Enter(read.process);
        const bool was = memory->kernel;
        memory->kernel = true;
        memory->Write(read.buffer, bytes.data(), count);
        memory->Put(read.apc.first, result);
        memory->kernel = was;
        Enter(before);
        if (read.apc.routine)
            read.thread->kernel_apcs.push_back(read.apc);
    }
}
unsigned Kernel::InputControl(const InputDevice &device, unsigned code, unsigned out, unsigned out_size, unsigned &returned)
{
    unsigned char answer[28] = {};
    unsigned bytes = 0;
    auto put = [&](unsigned offset, unsigned value) { memcpy(answer + offset, &value, 2); };
    if (&device == mouse.get() && code == 0xf0000)    // MOUSE_ATTRIBUTES: two buttons and a wheel
    {
        put(0, 2), put(2, 3), put(4, 100), put(8, 100);
        bytes = 12;
    }
    else if (code == 0xb0000)    // KEYBOARD_ATTRIBUTES: an enhanced keyboard
    {
        put(0, 4), put(2, 1), put(4, 12), put(6, 3), put(8, 101), put(12, 100);
        put(18, 2), put(20, 250), put(24, 30), put(26, 1000);
        bytes = 28;
    }
    else if (code == 0xb0040)    // KEYBOARD_INDICATOR_PARAMETERS
        bytes = 4;
    if (out_size < bytes)
        return BufferTooSmall;
    returned = bytes;
    return !bytes || memory->Write(out, answer, bytes) ? Success : AccessViolation;
}
void Kernel::PressKey(unsigned scan, bool up, bool extended)
{
    if (!keys)
        return;
    const unsigned short record[6] = {0, (unsigned short)scan, (unsigned short)((up ? Released : 0) | (extended ? Extended : 0))};
    const auto *bytes = reinterpret_cast<const unsigned char *>(record);
    keys->data.insert(keys->data.end(), bytes, bytes + sizeof record);
    FinishReads(*keys);
}
void Kernel::MoveMouse(unsigned x, unsigned y, unsigned buttons)
{
    // Absolute positions run from 0 to 65535 over the screen.
    if (!mouse || !screen.width)
        return;
    const unsigned record[6] = {1u << 16, buttons, 0, (x * 65536 + 32768) / screen.width, (y * 65536 + 32768) / screen.height, 0};
    const auto *bytes = reinterpret_cast<const unsigned char *>(record);
    mouse->data.insert(mouse->data.end(), bytes, bytes + sizeof record);
    FinishReads(*mouse);
}
void Kernel::Post(const Input &input)
{
    {
        const std::lock_guard guard(inbox_lock);
        // Of moves nobody has looked at yet the last one is enough.
        if (input.what == Input::What::Mouse && !input.buttons && !inbox.empty() && inbox.back().what == input.what && !inbox.back().buttons)
            inbox.back() = input;
        else
            inbox.push_back(input);
    }
    StirSupervisor();
}
void Kernel::TakeInput()
{
    std::deque<Input> taken;
    {
        const std::lock_guard guard(inbox_lock);
        taken.swap(inbox);
    }
    for (const Input &input : taken)
        switch (input.what)
        {
        case Input::What::Key: PressKey(input.scan, input.up, input.extended); break;
        case Input::What::Mouse: MoveMouse(std::min(input.x, screen.width - 1), std::min(input.y, screen.height - 1), input.buttons); break;
        case Input::What::Stop: ended = true; break;
        }
}
void Kernel::Type(const std::string &text)
{
    // The keys of an American keyboard, by scan code.
    static const std::string plain = "\0331234567890-=\b\tqwertyuiop[]\n\001asdfghjkl;'`\002\\zxcvbnm,./";
    static const std::string shifted = "\0331234567890-=\b\tQWERTYUIOP{}\n\001ASDFGHJKL:\"~\002|ZXCVBNM<>?", digits = "!@#$%^&*()_+";
    for (const char letter : text)
    {
        unsigned scan = 0;
        bool shift = false;
        if (letter == ' ')
            scan = 0x39;
        else if (const auto at = plain.find(letter); at != std::string::npos)
            scan = unsigned(at) + 1;
        else if (const auto upper = shifted.find(letter); upper != std::string::npos)
            scan = unsigned(upper) + 1, shift = true;
        else if (const auto digit = digits.find(letter); digit != std::string::npos)
            scan = unsigned(digit) + 2, shift = true;
        if (!scan)
            continue;
        if (shift)
            PressKey(0x2a, false, false);
        PressKey(scan, false, false);
        PressKey(scan, true, false);
        if (shift)
            PressKey(0x2a, true, false);
    }
}
bool Kernel::LoadScript(const std::string &path)
{
    // Lines of "milliseconds action words", each counted from the one before:
    //   type TEXT          with \n for Enter
    //   key SCAN [e] [down | up]
    //   move X Y | click X Y | right X Y | double X Y
    //   screen FILE.BMP
    //   end
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream words(line);
        Step step;
        if (!(words >> step.delay >> step.action) || line[0] == '#')
            continue;
        std::getline(words >> std::ws, step.rest);
        script.push_back(step);
    }
    return !script.empty();
}
unsigned long long Kernel::RunScript()
{
    // Called when no thread has anything to do. Returns when to come back.
    if (script.empty())
        return ~0ull;
    if (!keys || !mouse)    // the input thread has not started
        return InterruptTime() + 100000;
    const auto now = InterruptTime();
    if (!script_time)
        script_time = now;
    const Step step = script.front();
    const auto due = script_time + step.delay * 10000ull;
    if (now < due)
        return due;
    script.pop_front();
    script_time = now;
    Log("script: " + step.action + " " + step.rest);
    std::istringstream words(step.rest);
    if (step.action == "type")
    {
        std::string text;
        for (size_t i = 0; i < step.rest.size(); ++i)
            if (step.rest[i] == '\\' && i + 1 < step.rest.size())
                text += step.rest[++i] == 'n' ? '\n' : step.rest[i] == 't' ? '\t' : step.rest[i];
            else
                text += step.rest[i];
        Type(text);
    }
    else if (step.action == "key")
    {
        unsigned scan = 0;
        bool extended = false, down = true, up = true;
        words >> std::hex >> scan;
        for (std::string word; words >> word;)
            if (word == "e")
                extended = true;
            else
                (word == "down" ? up : down) = false;
        if (down)
            PressKey(scan, false, extended);
        if (up)
            PressKey(scan, true, extended);
    }
    else if (step.action == "screen")
    {
        SettlePictures();    // the file is made from memory
        SaveScreen(step.rest);
    }
    else if (step.action == "end")
        ended = true;
    else
    {
        unsigned x = 0, y = 0;
        words >> x >> y;
        MoveMouse(x, y, 0);
        const unsigned down = step.action == "right" ? 4 : 1;
        for (int clicks = step.action == "move" ? 0 : step.action == "double" ? 2 : 1; clicks; --clicks)
        {
            MoveMouse(x, y, down);
            MoveMouse(x, y, down * 2);
        }
    }
    return InterruptTime();
}
} // namespace Nt
