// SPDX-License-Identifier: GPL-2.0-or-later
// Runs one native Windows program on NeoXP's kernel (src/nt):
//     nt-run [--one-thread] [--sound FILE.WAV] [--trace] [--win32k | --system] [--limit calls] [--screen FILE.BMP] FOLDER-OF-C C:\PROGRAM.EXE [command line]
// The text of NtDisplayString goes to the standard output, notes and the
// trace to the standard error. The exit status is the program's, 125 when it
// did not come to its end.
#include "host_gpu.h"
#include "../src/nt/nt_kernel.h"
#include "host_net.h"
#include "../src/sound.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
int main(int count, char **arguments)
{
    Nt::Kernel::Options options;
    const char *screen = nullptr, *script = nullptr, *sound = nullptr;
    int at = 1;
    for (; at < count && !strncmp(arguments[at], "--", 2); ++at)
        if (!strcmp(arguments[at], "--trace"))
            options.trace = true;
        else if (!strcmp(arguments[at], "--screen") && at + 1 < count)
            screen = arguments[++at];
        else if (!strcmp(arguments[at], "--script") && at + 1 < count)
            script = arguments[++at];
        else if (!strcmp(arguments[at], "--sound") && at + 1 < count)    // the first two minutes of it
            sound = arguments[++at];
        else if (!strcmp(arguments[at], "--userinit") && at + 1 < count)
            options.userinit = arguments[++at];
        else if (!strcmp(arguments[at], "--blocks") && at + 1 < count)    // where the engine reports them: Unicorn
            options.blocks = unsigned(strtoul(arguments[++at], nullptr, 16));
        else if (!strcmp(arguments[at], "--setup") && at + 1 < count)
            options.setup = arguments[++at];
        else if (!strcmp(arguments[at], "--one-thread"))    // all of Windows takes turns on one of the host
            options.threads = false;
        else if (!strcmp(arguments[at], "--keep"))
            options.keep = true;
        else if (!strcmp(arguments[at], "--system"))
            options.system = true;
        else if (!strcmp(arguments[at], "--win32k"))
            options.win32k = true;
        else if (!strcmp(arguments[at], "--limit") && at + 1 < count)
            options.limit = strtoull(arguments[++at], nullptr, 0);
    if (count - at < 2)
    {
        fprintf(stderr, "nt-run [--one-thread] [--userinit PROGRAM] [--setup PROGRAM] [--keep] [--script FILE] [--trace] [--limit calls] [--screen FILE.BMP] FOLDER-OF-C C:\\PROGRAM.EXE [command line]\n");
        return 125;
    }
    options.drive_c = arguments[at];
    options.image = options.command_line = arguments[at + 1];
    if (count - at > 2)
        options.command_line = arguments[at + 2];
    setvbuf(stdout, nullptr, _IONBF, 0);
    options.print = [](const std::string &text) { fputs(text.c_str(), stdout); };
    options.log = [](const std::string &text) { fprintf(stderr, "| %s\n", text.c_str()); };
    const auto start = std::chrono::steady_clock::now();
    static HostNet::PosixSockets sockets;
    NetHost::Install(&sockets);
    Nt::Direct3DDriver::gpu_backend = HostGpu::Install();
    if (!Nt::Direct3DDriver::gpu_backend)
        printf("| no GPU backend: no Direct3D\n");
    Nt::Kernel kernel(options);
    if (script && !kernel.LoadScript(script))
    {
        fprintf(stderr, "%s holds no steps\n", script);
        return 125;
    }
    std::vector<short> heard(sound ? 120 * Sound::OutputRate * 2 : 0);
    if (sound)
        Sound::SetCapture(heard.data(), unsigned(heard.size() / 2));
    const bool good = kernel.Run();
    if (sound)
    {
        const unsigned size = Sound::Captured() * 4, rate = Sound::OutputRate;
        const unsigned head[11] = {0x46464952, 36 + size, 0x45564157, 0x20746d66, 16, 0x20001, rate, rate * 4, 0x100004, 0x61746164, size};
        if (FILE *const file = fopen(sound, "wb"))
        {
            fwrite(head, 1, sizeof head, file);
            fwrite(heard.data(), 1, size, file);
            fclose(file);
        }
    }
    if (screen && !kernel.SaveScreen(screen))
        puts("| nothing was ever shown on the screen");
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (const auto &[name, times] : kernel.Missing())
        fprintf(stderr, "| missing: %s, asked %llu times\n", name.c_str(), times);
    fprintf(stderr, "| %llu service calls in %.3f s, ", kernel.Calls(), seconds);
    if (!good)
    {
        fprintf(stderr, "stopped: %s\n", kernel.Failure().c_str());
        return 125;
    }
    fprintf(stderr, "ended with status %08x\n", kernel.ExitStatus());
    return int(kernel.ExitStatus() & 0xff);
}
