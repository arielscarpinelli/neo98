// SPDX-License-Identifier: GPL-2.0-or-later
// Glide 2: \Device\NeoGlide. GLIDE2X.DLL (tools/nt_glide_driver.cpp) hands the
// calls of a program over here, and they end in the card Neo98 has too
// (src/glide_context.h). An open file is one program with its card.
#include "nt_kernel.h"
#include "nt_glide.h"
#include "../glide_context.h"
#include "../gpu_backend.h"
#include "../opengl_context.h"
#include <algorithm>
#include <cstdlib>
namespace Nt
{
constexpr unsigned long long Frame = 166667;    // 60 Hz, in units of 100 ns
struct GlideProgram : KernelObject
{
    GlideProgram(unsigned type, Kernel &kernel, unsigned owner) : KernelObject(type), kernel(kernel), owner(owner) {}
    ~GlideProgram() override;
    Kernel &kernel;
    unsigned owner;
    std::unique_ptr<Glide::Context> card;
    unsigned long long swapped = 0;    // the blank the last picture was for
};
// What the card wants of a machine, during one call.
class GlideMachine final : public Glide::Host
{
  public:
    GlideMachine(Kernel &kernel, const std::shared_ptr<GlideProgram> &program) : kernel(kernel), program(program) {}
    unsigned long long until = 0;    // when the program goes on
    bool Read(unsigned address, void *out, unsigned bytes) override { return !bytes || kernel.memory->Read(address, out, bytes); }
    bool Write(unsigned address, const void *in, unsigned bytes) override { return !bytes || kernel.memory->Write(address, in, bytes); }
    unsigned Allocate(unsigned bytes) override
    {
        unsigned base = 0;
        return kernel.memory->Allocate(base, bytes, Mem::Commit | Mem::Reserve, Page::ReadWrite) ? 0 : base;
    }
    // The driver has set the mode.
    bool OpenScreen(int width, int height) override { return kernel.screen.memory && width == int(kernel.screen.width) && height == int(kernel.screen.height); }
    void CloseScreen() override
    {
        if (program)
            kernel.unshown = nullptr;
    }
    int Scale(int, int) override { return 1; }
    // A picture the monitor never gets to show stays with the GPU, unless it is
    // the last one; see XDdFlip.
    bool Show(const Gpu::Surface &, int, int, float) override
    {
        const auto time = InterruptTime();
        if (!program || time / Frame != kernel.picture_time / Frame)
            return false;
        Direct3DDriver::gpu_backend->Flush();
        kernel.unshown = [&kernel = kernel, weak = std::weak_ptr(program)] {
            if (const auto last = weak.lock())
            {
                GlideMachine machine(kernel, last);
                last->card->ReadFront(machine);
            }
        };
        kernel.KeepPicture(kernel.newest);
        return true;
    }
    void Present(const unsigned *bits, int width, int height, const unsigned *, int, int) override
    {
        kernel.unshown = nullptr;
        kernel.picture_time = InterruptTime();
        Fill(bits, width, height);
    }
    void Fill(const unsigned *bits, int width, int height) override
    {
        OpenGL::Picture picture;
        picture.bits = reinterpret_cast<const unsigned char *>(bits);
        picture.width = width, picture.height = height, picture.pitch = width * 4;
        picture.dither = true;    // the monitor gets all the colors
        kernel.ShowOpenGL(picture);
    }
    void Pace(unsigned periods) override
    {
        static const bool uncapped = getenv("NEO98_UNCAPPED") != nullptr;
        const auto blank = InterruptTime() / Frame;
        if (uncapped || !program)
            return;
        program->swapped = std::max(program->swapped + periods, blank + 1);
        until = program->swapped * Frame;
    }
    unsigned long long Microseconds() override { return InterruptTime() / 10; }
    unsigned long long RefreshMicroseconds() override { return Frame / 10; }
    void Fail(const char *message) override { kernel.Log(message); }
    void Trace(const char *line) override { kernel.Log(line); }

  private:
    Kernel &kernel;
    std::shared_ptr<GlideProgram> program;
};
GlideProgram::~GlideProgram()
{
    if (!card || !card->Open())
        return;
    GlideMachine machine(kernel, nullptr);
    card->Close(machine);
}
std::shared_ptr<Object> Kernel::NewGlideProgram()
{
    auto *const gpu = Direct3DDriver::gpu_backend;
    if (!gpu || !gpu->Glide() || getenv("NEO98_NO_GLIDE"))
        return nullptr;
    // Apart from the Direct3D surfaces and the OpenGL of the same program.
    const auto program = std::make_shared<GlideProgram>(types["File"], *this, now->id | 0x40000000u);
    program->name = u"\\Device\\NeoGlide";
    program->card = std::make_unique<Glide::Context>(*gpu, program->owner);
    return program;
}
unsigned Kernel::GlideControl(Thread &thread, const ObjectRef &object, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size,
                              unsigned &returned)
{
    const auto program = std::static_pointer_cast<GlideProgram>(object);
    NeoGlide::CallBlock block;
    if (code != NeoGlide::Code)
        return InvalidDeviceRequest;
    if (in_size != sizeof block || out_size < 4 || !memory->Read(in, &block, sizeof block))
        return InvalidParameter;
    static thread_local std::vector<NeoGlide::Command> commands;
    commands.resize(std::min(block.count, NeoGlide::Capacity));
    if (!memory->Read(block.commands, commands.data(), unsigned(commands.size() * sizeof(NeoGlide::Command))))
        return AccessViolation;
    GlideMachine machine(*this, program);
    for (const auto &command : commands)
    {
        if (NeoGlide::Waits(command.ordinal) == NeoGlide::Wait::No)
            return InvalidParameter;
        program->card->Call(command.ordinal, command.args, machine);
    }
    unsigned value = 0;
    if (block.ordinal)
    {
        unsigned arguments[16] = {};
        if (!memory->Read(block.arguments, arguments, NeoGlide::ArgumentWords(block.ordinal) * 4))
            return AccessViolation;
        value = program->card->Call(block.ordinal, arguments, machine);
    }
    returned = 4;
    if (!memory->Put(out, value))
        return AccessViolation;
    if (machine.until)
    {
        SleepUntil(thread, machine.until);
        thread.success = Success;
    }
    return Success;
}
} // namespace Nt
