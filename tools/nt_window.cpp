// SPDX-License-Identifier: GPL-2.0-or-later
// A window for NeoXP: shows its screen and hands it the keyboard and the mouse.
//     nt-window [--one-thread] [--events FILE] FOLDER-OF-C
// The kernel runs in a thread of its own; the window stays in the first one,
// where macOS wants it. --events is for the tests: it reads lines of input
// (see Player), and can save what the window shows.
#include "host_gpu.h"
#include "../src/nt/nt_kernel.h"
#include "host_net.h"
#include "../src/usb_keys.h"
#include "host_audio.h"
#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <pthread.h>
#include <unistd.h>
namespace
{
using Input = Nt::Kernel::Input;
struct Machine
{
    Nt::Kernel::Options options;
    std::unique_ptr<Nt::Kernel> kernel;
    std::atomic<bool> ready = false, over = false;
    bool good = false;
    std::string failure;
};
void *RunMachine(void *context)
{
    Machine &machine = *static_cast<Machine *>(context);
    Nt::Direct3DDriver::gpu_backend = HostGpu::Install();
    machine.kernel = std::make_unique<Nt::Kernel>(machine.options);
    machine.ready = true;
    machine.good = machine.kernel->Run();
    machine.failure = machine.kernel->Failure();
    machine.over = true;
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    SDL_PushEvent(&event);
    return nullptr;
}
class Window
{
  public:
    explicit Window(Nt::Kernel &kernel) : kernel(kernel) {}
    ~Window()
    {
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
    }
    bool Open()
    {
        window = SDL_CreateWindow("NeoXP", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 800, 600, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : nullptr;
        return renderer != nullptr;
    }
    void Draw()
    {
        unsigned wide = 0, high = 0;
        if (kernel.CopyScreen(pixels, wide, high))
        {
            if (wide != width || high != height)
                Resize(wide, high);
            SDL_UpdateTexture(texture, nullptr, pixels.data(), int(width * 4));
        }
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        if (texture)
            SDL_RenderCopy(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
    }
    void Handle(const SDL_Event &event)
    {
        switch (event.type)
        {
        case SDL_KEYDOWN:
        case SDL_KEYUP: Key(unsigned(event.key.keysym.scancode), event.type == SDL_KEYUP); break;
        // With a logical size set, these are points of the guest's screen.
        case SDL_MOUSEMOTION: Mouse(event.motion.x, event.motion.y, 0); break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
        {
            const bool up = event.type == SDL_MOUSEBUTTONUP;
            const int button = event.button.button;
            const unsigned flag = button == SDL_BUTTON_LEFT ? 1 : button == SDL_BUTTON_RIGHT ? 4 : button == SDL_BUTTON_MIDDLE ? 0x10 : 0;
            if (flag)
            {
                SDL_CaptureMouse(up ? SDL_FALSE : SDL_TRUE);    // a drag may leave the window
                Mouse(event.button.x, event.button.y, up ? flag * 2 : flag);
            }
            break;
        }
        case SDL_MOUSEWHEEL:
        {
            wheel += event.wheel.preciseY * (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
            const int notches = int(wheel);
            wheel -= float(notches);
            if (notches)
                Mouse(at_x, at_y, 0x400u | unsigned(notches * 120) << 16);
            break;
        }
        case SDL_WINDOWEVENT:
            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                while (!held.empty())    // their way up would never be seen
                    Key(held.begin()->first, true);
            else if (event.window.event == SDL_WINDOWEVENT_ENTER)
                SDL_ShowCursor(texture ? SDL_DISABLE : SDL_ENABLE);    // Windows draws its own
            break;
        }
    }
    bool Save(const char *path) const
    {
        if (pixels.empty())
            return false;
        SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom(const_cast<unsigned *>(pixels.data()), int(width), int(height), 32, int(width * 4), SDL_PIXELFORMAT_RGB888);
        const bool saved = surface && SDL_SaveBMP(surface, path) == 0;
        SDL_FreeSurface(surface);
        return saved;
    }

  private:
    void Resize(unsigned wide, unsigned high)
    {
        width = wide, height = high;
        SDL_DestroyTexture(texture);
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, int(wide), int(high));
        const unsigned times = (640 + wide - 1) / wide;    // a small mode is not a small window
        SDL_SetWindowSize(window, int(wide * times), int(high * times));
        SDL_RenderSetLogicalSize(renderer, int(wide), int(high));
        SDL_ShowCursor(SDL_DISABLE);
    }
    void Key(unsigned usage, bool up)
    {
        // CTRL, SHIFT, ALT and the Windows key on the left, then on the right.
        static const UsbKeys::Key modifiers[] = {{0x11, 0x1d, false}, {0x10, 0x2a, false}, {0x12, 0x38, false}, {0x5b, 0x5b, true},
                                                 {0x11, 0x1d, true}, {0x10, 0x36, false}, {0x12, 0x38, true}, {0x5c, 0x5c, true}};
        const UsbKeys::Key key = usage >= 0xe0 && usage <= 0xe7 ? modifiers[usage - 0xe0] : UsbKeys::Map(usage, 0x409, true);
        if (!key.scan || (up && !held.count(usage)))
            return;
        if (up)
            held.erase(usage);
        else
            held[usage] = true;
        Input input;
        input.what = Input::What::Key;
        input.scan = key.scan, input.up = up, input.extended = key.extended;
        kernel.Post(input);
    }
    void Mouse(int x, int y, unsigned buttons)
    {
        if (!width)
            return;
        at_x = std::clamp(x, 0, int(width) - 1), at_y = std::clamp(y, 0, int(height) - 1);
        Input input;
        input.what = Input::What::Mouse;
        input.x = unsigned(at_x), input.y = unsigned(at_y), input.buttons = buttons;
        kernel.Post(input);
    }
    Nt::Kernel &kernel;
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    SDL_Texture *texture = nullptr;
    std::vector<unsigned> pixels;
    unsigned width = 0, height = 0;
    int at_x = 0, at_y = 0;
    float wheel = 0;
    std::map<unsigned, bool> held;
};
// Lines of the tests: milliseconds since the one before, and
//     key USAGE down|up    move X Y    down X Y    up X Y    save FILE.BMP    close
struct Player
{
    FILE *file = nullptr;
    unsigned delay = 0;
    Uint64 last = 0;
    char action[16] = "", rest[512] = "";
    bool have = false;
    void Step(Window &window)
    {
        while (file)
        {
            if (!have && fscanf(file, "%u %15s%511[^\n]", &delay, action, rest) < 2)
                return void(file = nullptr);
            have = true;
            if (SDL_GetTicks64() - last < delay)
                return;
            have = false;
            last = SDL_GetTicks64();
            SDL_Event event = {};
            unsigned usage = 0;
            char word[8] = "";
            if (!strcmp(action, "key") && sscanf(rest, "%x %7s", &usage, word) == 2)
            {
                event.type = strcmp(word, "up") ? SDL_KEYDOWN : SDL_KEYUP;
                event.key.keysym.scancode = SDL_Scancode(usage);
            }
            else if (!strcmp(action, "close"))
                event.type = SDL_QUIT;
            else if (!strcmp(action, "save"))
                window.Save(rest + strspn(rest, " "));
            else
            {
                int x = 0, y = 0;
                sscanf(rest, "%d %d", &x, &y);
                if (!strcmp(action, "move"))
                    event.type = SDL_MOUSEMOTION, event.motion.x = x, event.motion.y = y;
                else
                {
                    event.type = strcmp(action, "up") ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
                    event.button.button = SDL_BUTTON_LEFT, event.button.x = x, event.button.y = y;
                }
            }
            if (event.type == SDL_QUIT)
                SDL_PushEvent(&event);
            else if (event.type)
                window.Handle(event);
            rest[0] = 0;
        }
    }
};
} // namespace
int main(int count, char **arguments)
{
    Machine machine;
    Player player;
    int at = 1;
    if (at < count && !strcmp(arguments[at], "--one-thread"))
    {
        machine.options.threads = false;
        ++at;
    }
    if (at + 1 < count && !strcmp(arguments[at], "--events"))
    {
        player.file = fopen(arguments[at + 1], "r");
        at += 2;
    }
    if (count - at != 1)
    {
        fprintf(stderr, "nt-window [--one-thread] [--events FILE] FOLDER-OF-C\n");
        return 125;
    }
    machine.options.drive_c = arguments[at];
    machine.options.image = machine.options.command_line = "C:\\WINDOWS\\system32\\smss.exe";
    machine.options.system = machine.options.keep = machine.options.window = true;
    machine.options.log = [](const std::string &text) { fprintf(stderr, "| %s\n", text.c_str()); };
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (SDL_Init(SDL_INIT_VIDEO))
    {
        fprintf(stderr, "No window: %s\n", SDL_GetError());
        return 125;
    }
    static HostNet::PosixSockets sockets;
    NetHost::Install(&sockets);
    static HostAudio::Device loudspeaker;    // opened with the first sound
    loudspeaker.Install();
    // Other threads than the first get little stack; the kernel is used to more.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 16 << 20);
    pthread_t thread;
    if (pthread_create(&thread, &attributes, RunMachine, &machine))
        return 125;
    while (!machine.ready)
        SDL_Delay(1);
    {
        Window window(*machine.kernel);
        if (!window.Open())
        {
            fprintf(stderr, "No window: %s\n", SDL_GetError());
            _exit(125);
        }
        Uint64 closing = 0;
        while (!machine.over)
        {
            for (SDL_Event event; SDL_PollEvent(&event);)
                if (event.type == SDL_QUIT && !closing)
                {
                    closing = SDL_GetTicks64();
                    machine.kernel->Post({});
                }
                else
                    window.Handle(event);
            player.Step(window);
            window.Draw();
            SDL_Delay(5);
            if (closing && SDL_GetTicks64() - closing > 20000)
            {
                fprintf(stderr, "Windows does not stop; what it did since the start is not in its registry\n");
                _exit(125);
            }
        }
    }
    pthread_join(thread, nullptr);
    SDL_Quit();
    if (!machine.good)
        fprintf(stderr, "stopped: %s\n", machine.failure.c_str());
    return machine.good ? 0 : 125;
}
