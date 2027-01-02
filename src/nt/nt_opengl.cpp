// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL: \Device\NeoOpenGL. The original OPENGL32.DLL asks the display driver
// for the name of an installable client driver and loads NEOGL32.DLL
// (tools/nt_opengl_driver.cpp) into the program. That one gathers the calls of
// each thread and hands them over here, where they end in the contexts Neo98
// has too (src/opengl_context.h). An open file is one program with its contexts.
#include "nt_kernel.h"
#include "nt_opengl.h"
#include "../gpu_backend.h"
#include "../opengl_context.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
namespace Nt
{
constexpr unsigned long long Frame = 166667;    // 60 Hz, in units of 100 ns
struct OpenGLProgram : KernelObject
{
    using KernelObject::KernelObject;
    struct Made { std::unique_ptr<OpenGL::Context> context; unsigned window = 0; };
    std::vector<Made> contexts;    // a number is the place, from 1
    unsigned owner = 0, texts = 0;
    OpenGL::Context *Find(unsigned number) const { return number - 1 < contexts.size() ? contexts[number - 1].context.get() : nullptr; }
};
namespace
{
class ProgramMemory final : public OpenGL::Guest
{
  public:
    ProgramMemory(AddressSpace &memory, unsigned texts) : memory(memory), texts(texts) {}
    bool Read(unsigned address, void *out, unsigned bytes) override
    {
        if (!bytes || memory.Read(address, out, bytes))
            return true;
        memset(out, 0, bytes);
        for (unsigned i = 0; i < bytes; ++i)
            memory.Read(address + i, static_cast<char *>(out) + i, 1);
        return false;
    }
    bool Write(unsigned address, const void *in, unsigned bytes) override { return !bytes || memory.Write(address, in, bytes); }
    const unsigned char *Span(unsigned address, unsigned bytes) override
    {
        const auto *readable = memory.cpu.page_read;
        if (!bytes || !readable || (unsigned long long)address + bytes > AddressSpace::Highest)
            return nullptr;
        for (unsigned page = address >> 12; page <= (address + bytes - 1) >> 12; ++page)
            if (!readable[page])
                return nullptr;
        return memory.cpu.memory + address;
    }
    unsigned String(unsigned name) override { return texts && name - 0x1f00 < NeoOpenGL::Strings ? texts + (name - 0x1f00) * NeoOpenGL::StringBytes : 0; }

  private:
    AddressSpace &memory;
    unsigned texts;
};
} // namespace
bool Kernel::OpenGLThere()
{
    bool there, folder;
    HostPath(u"\\SystemRoot\\system32\\neogl32.dll", there, folder);
    return there && Direct3DDriver::gpu_backend && !getenv("NEO98_NO_OPENGL");
}
std::shared_ptr<Object> Kernel::NewOpenGLProgram()
{
    const auto program = std::make_shared<OpenGLProgram>(types["File"]);
    program->name = u"\\Device\\NeoOpenGL";
    // Apart from the Direct3D surfaces of the same program.
    program->owner = now->id | 0x80000000u;
    return program;
}
// ------------------------------------------------ the display driver's part
unsigned Kernel::XDrvEscape(Thread &, const unsigned *a)
{
    // (surface, escape, bytes, in, bytes, out)
    constexpr unsigned QuerySupport = 8, GetInformation = 0x1101;
    unsigned asked = 0;
    if (a[2] >= 4 && a[3] && system->Host(a[3], 4))
        asked = system->Get<unsigned>(a[3]);
    if (a[1] == QuerySupport)
        return asked == GetInformation && OpenGLThere();
    // The version of the interface, that of the driver, and its name in the registry.
    struct { unsigned version = 2, driver = NeoOpenGL::DriverVersion; char16_t name[6] = u"NeoXP"; } information;
    if (a[1] != GetInformation || asked || a[4] < sizeof information || !system->Host(a[5], a[4]) || !OpenGLThere())
        return 0;
    memset(system->Host(a[5], a[4]), 0, a[4]);
    memcpy(system->Host(a[5], a[4]), &information, sizeof information);
    return 1;
}
// ----------------------------------------------------- what the driver asks
// A window that covers the screen: the monitor gets the picture as it is, and
// the memory of the screen the colors it can hold.
void Kernel::ShowOpenGL(const OpenGL::Picture &picture)
{
    if (!screen.memory || picture.width != int(screen.width) || picture.height != int(screen.height))
        return;
    const auto row = [&](unsigned y) { return reinterpret_cast<const unsigned *>(picture.bits + size_t(y) * picture.pitch); };
    unsigned char *to = screen.memory->bytes + screen.start;
    for (unsigned y = 0; y < screen.height; ++y, to += screen.stride)
        if (screen.bits == 32)
            memcpy(to, row(y), size_t(screen.width) * 4);
        else
        {
            const unsigned *from = row(y);
            auto *points = reinterpret_cast<unsigned short *>(to);
            for (unsigned x = 0; x < screen.width; ++x)
                points[x] = (unsigned short)((from[x] >> 8 & 0xf800) | (from[x] >> 5 & 0x7e0) | (from[x] >> 3 & 0x1f));
        }
    if (screen.bits == 32 || !picture.dither)
        return DropPicture();
    next_picture.resize(size_t(screen.width) * screen.height);
    for (unsigned y = 0; y < screen.height; ++y)
        memcpy(&next_picture[size_t(y) * screen.width], row(y), size_t(screen.width) * 4);
    {
        const std::lock_guard guard(screen_lock);
        shown_picture.swap(next_picture);
    }
    KeepPicture(newest);
}
unsigned Kernel::OpenGLControl(Thread &thread, const ObjectRef &object, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size,
                               unsigned &returned)
{
    auto &program = static_cast<OpenGLProgram &>(*object);
    if (!Direct3DDriver::gpu_backend)
        return NotSupported;
    unsigned words[8] = {};
    if (in_size > sizeof words || !memory->Read(in, words, in_size))
        return InvalidParameter;
    const auto answer = [&](std::initializer_list<unsigned> values) -> unsigned {
        const unsigned bytes = unsigned(values.size() * 4);
        if (out_size < bytes)
            return BufferTooSmall;
        returned = bytes;
        return memory->Write(out, values.begin(), bytes) ? Success : AccessViolation;
    };
    OpenGL::Context *const context = program.Find(words[0]);
    switch ((code >> 2 & 0xfff) - 0x800)
    {
    case NeoOpenGL::Describe:
    {
        const NeoOpenGL::PixelFormat format(words[0], screen.bits);
        if (out_size < sizeof format)
            return BufferTooSmall;
        returned = sizeof format;
        return memory->Put(out, format) ? Success : AccessViolation;
    }
    case NeoOpenGL::Texts:
    {
        const std::string texts[] = {OpenGL::Vendor, std::string("NEO98 ICD on ") + Direct3DDriver::gpu_backend->Name(), OpenGL::Version, OpenGL::ExtensionNames};
        for (unsigned i = 0; i < NeoOpenGL::Strings; ++i)
            if (!memory->Write(words[0] + i * NeoOpenGL::StringBytes, texts[i].c_str(), std::min(unsigned(texts[i].size()) + 1, NeoOpenGL::StringBytes)))
                return AccessViolation;
        program.texts = words[0];
        return Success;
    }
    case NeoOpenGL::Create:
    {
        if (words[0] < 1 || words[0] > NeoOpenGL::Formats)
            return InvalidParameter;
        OpenGL::Format format;
        format.double_buffer = NeoOpenGL::DoubleBuffer(words[0]);
        format.depth_bits = NeoOpenGL::DepthBits(words[0]);
        format.stencil_bits = NeoOpenGL::StencilBits(words[0]);
        program.contexts.push_back({std::make_unique<OpenGL::Context>(*Direct3DDriver::gpu_backend, program.owner, format), words[1]});
        return answer({unsigned(program.contexts.size())});
    }
    case NeoOpenGL::Share:
    {
        OpenGL::Context *const second = program.Find(words[1]);
        return context && second && second->ShareWith(*context) ? Success : InvalidParameter;
    }
    }
    if (!context)
        return InvalidParameter;
    auto &made = program.contexts[words[0] - 1];
    switch ((code >> 2 & 0xfff) - 0x800)
    {
    case NeoOpenGL::Delete: made.context.reset(); return Success;
    case NeoOpenGL::Current:
    {
        // The buffers belong to the window: two contexts of one have the same.
        made.window = words[1];
        OpenGL::Context *beside = nullptr;
        bool shared = false;    // with a context of the window it leaves
        for (const auto &other : program.contexts)
        {
            if (!other.context || other.context.get() == context)
                continue;
            shared = shared || context->SameWindow(*other.context);
            if (!beside && other.window == made.window && other.context->PixelFormat().double_buffer == context->PixelFormat().double_buffer)
                beside = other.context.get();
        }
        if (beside || shared)
            context->JoinWindow(beside);
        context->Drawable(int(words[2]), int(words[3]));
        return Success;
    }
    case NeoOpenGL::Call:
    {
        NeoOpenGL::CallBlock block;
        memcpy(&block, words, sizeof block);
        static thread_local std::vector<OpenGLBatch::Command> commands;
        commands.resize(std::min(block.count, NeoOpenGL::Capacity));
        if (!memory->Read(block.commands, commands.data(), unsigned(commands.size() * sizeof commands[0])))
            return AccessViolation;
        ProgramMemory guest(*memory, program.texts);
        for (auto &command : commands)
        {
            if (!OpenGLBatch::Eligible(command.slot))
                return InvalidParameter;
            if (OpenGLBatch::FourBytes(command.slot))
            {
                const unsigned bytes = command.args[0];
                for (unsigned i = 0; i < 4; ++i)
                    command.args[i] = bytes >> i * 8 & 255;
                command.slot = Win98OpenGL::Slot::Color4ub;
            }
            context->Call(command.slot, command.args, guest);
        }
        unsigned value = 0;
        if (block.slot != ~0u)
        {
            unsigned arguments[16] = {};
            const unsigned bytes = OpenGL::ArgumentBytes(block.slot);
            if (bytes > sizeof arguments || !memory->Read(block.arguments, arguments, bytes))
                return AccessViolation;
            value = context->Call(block.slot, arguments, guest);
        }
        return answer({value, context->TakePresent()});
    }
    case NeoOpenGL::Show:
    {
        NeoOpenGL::ShowBlock block;
        memcpy(&block, words, sizeof block);
        OpenGL::Picture picture;
        const auto time = InterruptTime();
        if (block.swap && !block.points && time / Frame == picture_time / Frame)
        {
            // The monitor never gets to show it, unless it is the last one; see XDdFlip.
            if (!context->Swap(picture, false))
                return answer({0, 0});
            Direct3DDriver::gpu_backend->Flush();
            unshown = [this, weak = std::weak_ptr(object), number = block.context] {
                const auto program = std::static_pointer_cast<OpenGLProgram>(weak.lock());
                OpenGL::Context *const last = program ? program->Find(number) : nullptr;
                if (OpenGL::Picture picture; last && last->Front(picture))
                    ShowOpenGL(picture);
            };
            KeepPicture(newest);
        }
        else if (!(block.swap ? context->Swap(picture) : context->Front(picture)) || !picture.bits)
            return answer({0, 0});
        else if (!block.points)
        {
            unshown = nullptr;
            picture_time = time;
            ShowOpenGL(picture);
        }
        else
        {
            const unsigned across = std::min(block.across, unsigned(picture.width)), down = std::min(block.down, unsigned(picture.height));
            for (unsigned y = 0; y < down; ++y)
                if (!memory->Write(block.points + y * block.across * 4, picture.bits + size_t(y) * picture.pitch, across * 4))
                    return AccessViolation;
        }
        const unsigned status = answer({unsigned(picture.width), unsigned(picture.height)});
        context->Drawable(int(block.width), int(block.height));
        // One picture for each blank of the screen, which is what WGL starts with.
        static const bool uncapped = getenv("NEO98_UNCAPPED") != nullptr;
        if (block.swap && !uncapped && status == Success)
        {
            SleepUntil(thread, (InterruptTime() / Frame + 1) * Frame);
            thread.success = Success;
        }
        return status;
    }
    }
    return InvalidDeviceRequest;
}
} // namespace Nt
