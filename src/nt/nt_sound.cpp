// SPDX-License-Identifier: GPL-2.0-or-later
// The sound card: \Device\NeoSound. Each open file is one stream of waves or
// one synthesizer of the mixer that Neo98 has too (src/sound.h). Above it is
// NEOSOUND.DRV (tools/nt_sound_driver.c), a driver for the original WINMM.DLL.
#include "nt_kernel.h"
#include "../sound.h"
#include "../sound_synth.h"
#include <algorithm>
namespace Nt
{
struct SoundStream : KernelObject
{
    using KernelObject::KernelObject;
    ~SoundStream() override
    {
        // The mixer first: it calls the synthesizer from the host's thread.
        if (source)
            Sound::Shared().Close(source);
    }
    unsigned source = 0;
    std::unique_ptr<Sound::Synth> synth;
    std::shared_ptr<Event> played;     // set when a block is done
    std::deque<unsigned> done;         // their tags
};
static void Play(void *owner, short *out, unsigned frames) { static_cast<Sound::Synth *>(owner)->Render(out, frames); }
std::shared_ptr<Object> Kernel::NewSoundStream()
{
    const auto stream = std::make_shared<SoundStream>(types["File"]);
    stream->name = u"\\Device\\NeoSound";
    std::erase_if(streams, [](const auto &one) { return one.expired(); });
    streams.push_back(stream);
    return stream;
}
// Blocks that were played since the last look. True while there is something
// to look for, which is when the kernel must not sleep for long.
bool Kernel::PollSound()
{
    bool busy = false, told = false;
    for (const auto &weak : streams)
    {
        const auto stream = std::static_pointer_cast<SoundStream>(weak.lock());
        if (!stream || !stream->source)
            continue;
        Sound::Shared().Advance(InterruptTime() / 10);
        if (stream->synth)
        {
            busy = true;    // the clock of a mixer without a loudspeaker
            continue;
        }
        while (const unsigned tag = Sound::Shared().Complete(stream->source))
        {
            stream->done.push_back(tag);
            if (stream->played)
                stream->played->Set(true), told = true;
        }
        busy |= Sound::Shared().Busy(stream->source) && !Sound::Shared().Paused(stream->source);
    }
    if (told)
        Wake();
    return busy;
}
unsigned Kernel::SoundControl(Object &object, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned)
{
    auto &stream = static_cast<SoundStream &>(object);
    auto &mixer = Sound::Shared();
    unsigned words[5] = {};
    if (in_size > sizeof words || !memory->Read(in, words, in_size))
        return InvalidParameter;
    auto answer = [&](unsigned value) -> unsigned {
        if (out_size < 4)
            return BufferTooSmall;
        returned = 4;
        return memory->Put(out, value) ? Success : AccessViolation;
    };
    const unsigned what = code >> 2 & 0xfff;
    if (what == 0x801 || what == 0x802)    // open waves: rate, channels, bits, event, only ask; open a synthesizer
    {
        const Sound::Format format{words[0], words[1], words[2]};
        if (what == 0x801 && !Sound::Mixer::Supports(format))
            return NotSupported;
        if (words[4])
            return Success;
        if (stream.source)
            return InvalidParameter;
        if (what == 0x802)
        {
            stream.synth = std::make_unique<Sound::Synth>();
            stream.synth->Reset();
            stream.source = mixer.OpenGenerator(Play, stream.synth.get());
        }
        else
        {
            unsigned status;
            if (!(stream.played = Get<Event>(words[3], Kind::Event, status)))
                return status;
            stream.source = mixer.Open(format);
        }
        if (!stream.source)
            return 0xc000009a;    // STATUS_INSUFFICIENT_RESOURCES
        mixer.SetSourceGroup(stream.source, what == 0x802);
        return Success;
    }
    if (what == 0x80b)    // the volume of all waves (0) or all notes (1): which, set it, to what
    {
        if (words[1])
            mixer.SetGroupVolume(words[0] & 1, words[2]);
        return answer(mixer.GroupVolume(words[0] & 1));
    }
    if (!stream.source)
        return InvalidParameter;
    switch (what)
    {
    case 0x803:    // play: address, bytes, tag, flags, loops
    {
        struct Copy { AddressSpace *memory; unsigned from; } copy{memory, words[0]};
        const unsigned failed = mixer.Submit(stream.source, words[1], words[2], words[3], words[4],
            [](void *owner, unsigned char *into, unsigned bytes) {
                const auto &copy = *static_cast<Copy *>(owner);
                return copy.memory->Read(copy.from, into, bytes);
            }, &copy);
        return failed == 2 ? 0xc000009a : failed ? unsigned(InvalidParameter) : unsigned(Success);
    }
    case 0x804:    // the next block that is done, 0 for none
    {
        PollSound();
        const unsigned tag = stream.done.empty() ? 0 : stream.done.front();
        if (tag)
            stream.done.pop_front();
        return answer(tag);
    }
    case 0x805: mixer.Pause(stream.source); return Success;
    case 0x806: mixer.Restart(stream.source); return Success;
    case 0x807:
        if (stream.synth)
        {
            Sound::Lock();
            stream.synth->AllNotesOff();
            Sound::Unlock();
        }
        else
            mixer.Reset(stream.source);
        PollSound();
        return Success;
    case 0x808: mixer.BreakLoop(stream.source); return Success;
    case 0x809: return answer(unsigned(mixer.Played(stream.source)));
    case 0x80a:    // the volume of this one: set it, to what
        if (words[0])
            mixer.SetVolume(stream.source, words[1]);
        return answer(mixer.Volume(stream.source));
    case 0x80c:    // a message of three bytes
    case 0x80d:    // a long one: address, bytes
    {
        if (!stream.synth)
            return InvalidParameter;
        std::vector<unsigned char> bytes(what == 0x80d ? std::min(words[1], 0x10000u) : 0);
        if (!bytes.empty() && !memory->Read(words[0], bytes.data(), unsigned(bytes.size())))
            return AccessViolation;
        Sound::Lock();
        if (what == 0x80c)
            stream.synth->ShortMessage(words[0]);
        else
            stream.synth->LongMessage(bytes.data(), unsigned(bytes.size()));
        Sound::Unlock();
        return Success;
    }
    }
    return InvalidDeviceRequest;
}
} // namespace Nt
