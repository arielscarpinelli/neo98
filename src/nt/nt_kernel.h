// SPDX-License-Identifier: GPL-2.0-or-later
// NeoXP's own kernel under the original NTDLL of Windows XP (docs/NEOXP.md).
//
// Nothing here waits on the host's stack. Guest code runs in Kernel::Run until
// something ends the processor's run: a service call, a fault or the end of
// the time slice. The service then runs to its end, or it puts its thread to
// sleep and another thread goes on. So a thread is a set of registers and a
// state, and a kernel stack is not needed until original kernel code runs.
#pragma once
#include "nt_direct3d.h"
#include "nt_image.h"
#include "nt_memory.h"
#include "nt_registry.h"
#include "nt_status.h"
#include "nt_system.h"
#include <map>
#include <array>
#include <mutex>
#include <atomic>
#include <cstdio>
#include <condition_variable>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
namespace OpenGL { struct Picture; }
namespace Nt
{
struct Thread;
struct Process;
enum class Kind { Event, Mutant, Semaphore, Thread, Process, Section, File, KeyedEvent, Key, Directory, Link, Port, Pipe, Completion, Timer, Other };
struct Token;
struct Object
{
    explicit Object(Kind kind) : kind(kind) {}
    virtual ~Object() = default;
    const Kind kind;
    std::u16string name;
    // What original kernel code sees of it: an object body in the system half,
    // made when such code first asks (Kernel::Body). Its dispatcher header is
    // the state of an event or a semaphore from then on.
    unsigned body = 0, references = 0;
    unsigned *header = nullptr;
    // Objects to wait for.
    virtual bool Signaled(const Thread &) const { return true; }
    virtual void Take(Thread &) {}
};
using ObjectRef = std::shared_ptr<Object>;
struct Event : Object
{
    Event() : Object(Kind::Event) {}
    bool manual = false;
    unsigned local[4] = {};
    bool IsSet() const { return (header ? header : local)[1]; }
    void Set(bool value) { (header ? header : local)[1] = value; }
    bool Signaled(const Thread &) const override { return IsSet(); }
    void Take(Thread &) override { Set(IsSet() && manual); }
};
struct Mutant : Object
{
    Mutant() : Object(Kind::Mutant) {}
    Thread *owner = nullptr;
    unsigned count = 0;
    bool abandoned = false;
    bool Signaled(const Thread &thread) const override { return !owner || owner == &thread; }
    void Take(Thread &thread) override { owner = &thread; ++count; }
};
struct Semaphore : Object
{
    Semaphore() : Object(Kind::Semaphore) {}
    int count = 0, limit = 0;
    bool Signaled(const Thread &) const override { return count > 0; }
    void Take(Thread &) override { --count; }
};
struct Section : Object
{
    Section() : Object(Kind::Section) {}
    std::shared_ptr<Image> image;
    std::shared_ptr<HostMemory> memory;
    unsigned size = 0, protect = 0, attributes = 0;
    std::string file;
};
struct File : Object
{
    File() : Object(Kind::File) {}
    ~File() override;
    int descriptor = -1;
    bool directory = false, remove = false;
    bool watched = false;    // somebody waits for it to tell of a change
    std::string path;
    long long position = 0;
    // Of a folder being listed: names still to come, and whether it began.
    std::deque<std::string> names;
    bool listed = false;
    std::shared_ptr<struct Completion> completion;    // told of each read and write
    unsigned completion_key = 0;
    bool Signaled(const Thread &) const override { return !watched; }
};
struct Link : Object
{
    Link() : Object(Kind::Link) {}
    std::u16string target;
};
std::string Format(const char *format, ...);
struct Letter    // a message on its way, and what the server calls its sender
{
    std::vector<unsigned char> bytes;
    unsigned context = 0;
};
struct Port : Object
{
    Port() : Object(Kind::Port) {}
    ~Port() override
    {
        if (closed)
            closed(*this);
    }
    std::function<void(Port &)> closed;    // of a client's end: tells the server
    std::deque<Letter> queue;
    std::shared_ptr<Port> server, own;    // the port with the name; what the client keeps alive
    std::weak_ptr<Port> peer;
    unsigned context = 0, client = 0;
    bool Signaled(const Thread &) const override;
    void Take(Thread &) override;
};
struct Apc
{
    unsigned routine, context, first, second;
};
struct Completion : Object    // packets of key, context, status and bytes
{
    Completion() : Object(Kind::Completion) {}
    std::deque<std::array<unsigned, 4>> packets;
    bool Signaled(const Thread &) const override { return !packets.empty(); }
    void Take(Thread &) override;
};
struct UserTimer : Object    // one that user mode made
{
    UserTimer() : Object(Kind::Timer) {}
    bool manual = false, set = false;
    unsigned long long due = 0;    // 0: not running
    unsigned period = 0, thread = 0;
    Apc apc = {};
    bool Signaled(const Thread &) const override { return set; }
    void Take(Thread &) override { set = manual; }
};
// A pipe is a name with instances, each the server's end of a connection.
class Kernel;
struct PipeEnd;
struct PipeRequest : Object, std::enable_shared_from_this<PipeRequest>    // what an end was asked and has not done yet
{
    PipeRequest() : Object(Kind::Other) {}
    unsigned thread = 0, buffer = 0, bytes = 0, status = Pending;
    Process *process = nullptr;
    std::shared_ptr<Event> event;
    Apc apc = {};    // its first word is the status block
    bool done = false;
    bool Signaled(const Thread &) const override { return done; }
};
struct Endpoint;       // a socket
struct NetRequest;
struct Echo;
struct PipeName : Object
{
    PipeName() : Object(Kind::Other) {}
    std::vector<PipeEnd *> ends;
    bool messages = false;
    unsigned most = 0, share = 0;
    std::array<unsigned, 2> quotas = {};
    bool Signaled(const Thread &) const override;    // one of them listens
};
struct PipeEnd : Object
{
    explicit PipeEnd(Kernel &kernel) : Object(Kind::Pipe), kernel(kernel) {}
    ~PipeEnd() override;
    Kernel &kernel;
    enum class State { Disconnected = 1, Listening, Connected } state = State::Disconnected;
    std::shared_ptr<PipeName> pipe;    // none: the device itself
    PipeEnd *peer = nullptr;
    bool server = false, by_message = false, no_wait = false, synchronous = false, idle = true;
    std::deque<std::vector<unsigned char>> inbox;
    std::deque<std::shared_ptr<PipeRequest>> reads;
    std::shared_ptr<PipeRequest> listen;
    std::shared_ptr<Completion> completion;
    std::shared_ptr<Token> token;
    unsigned completion_key = 0, opened_by = 0;    // opened_by: the process, of a client
    bool Signaled(const Thread &) const override { return idle; }
};
// A function the kernel called in guest code, on the kernel stack of the
// thread: where the stack stood before, and what to do with the answer.
struct Return
{
    unsigned stack;
    std::function<void(unsigned)> done;
    bool callback = false;    // user mode was called; NtCallbackReturn ends it
};
struct UserState
{
    unsigned general[8], eip, flags, exceptions;
};
struct Thread : Object
{
    Thread() : Object(Kind::Thread) {}
    enum class State { Ready, Waiting, Ended } state = State::Ready;
    unsigned id = 0, teb = 0, start = 0, exit_status = Pending, suspended = 0;
    X86::CpuContext *registers = nullptr;
    // The wait of a sleeping thread. deadline in units of 100 ns, 0 for none.
    std::vector<ObjectRef> wait;
    bool wait_all = false, alertable = false;
    bool alerted = false;    // the next alertable wait for user mode ends at once
    unsigned long long deadline = 0;
    // What the thread finds when it goes on.
    bool has_result = false, has_apc = false;
    unsigned result = 0, success = 0;    // success: what stands for status 0
    Process *process = nullptr;
    // With host threads: the processor of its process while its registers are
    // there, and whether it is in code of user mode, where it has no lock.
    X86::Cpu *view = nullptr;
    bool in_user = false;
    bool finish = false;                  // it ends as soon as it is back from user mode
    unsigned slot = 0;                    // of its descriptor table
    std::shared_ptr<Token> token;         // while it acts for somebody else
    std::vector<Process *> attached;    // kernel code of this thread works in their memory
    Process *Space() const { return attached.empty() ? process : attached.back(); }
    // For original kernel code: a stack of its own and the calls under way.
    bool in_kernel = false;
    bool user_wait = false;               // kernel code waits in the name of user mode
    bool dying = false, leaving = false;  // it is to end; it runs its last kernel code
    unsigned kernel_stack = 0, kernel_top = 0, exceptions = 0xffffffff;
    std::vector<Return> returns;
    Letter letter;                        // taken from a port
    std::array<unsigned, 4> packet = {};  // taken from a completion port
    ObjectRef answer_to;                  // what it asked and has no answer to yet
    std::function<unsigned(unsigned)> resume;    // the rest of a service that waited
    std::vector<std::shared_ptr<Port>> end_ports;    // told when it ends
    unsigned long long created = 0;
    unsigned user_stack = 0;              // where user mode stood when it entered
    std::array<unsigned, 2> answer = {};  // of a callback: where, and how many bytes
    std::deque<Apc> apcs;
    std::deque<Apc> kernel_apcs;    // run between two looks at a wait of kernel code
    bool Signaled(const Thread &) const override { return state == State::Ended; }
};
struct Handle
{
    ObjectRef object;
    unsigned access = 0;
    bool inherit = false;
};
struct KernelObject : Object    // made by a driver, or known only by its body
{
    explicit KernelObject(unsigned type) : Object(Kind::Other), type(type) {}
    const unsigned type;
    bool open_if = false;    // OBJ_OPENIF: one of the same name does as well
    bool Signaled(const Thread &) const override { return false; }
};
struct Job : KernelObject    // processes that are counted together
{
    using KernelObject::KernelObject;
    std::vector<unsigned> active;
    unsigned total = 0, completion_key = 0;
    std::shared_ptr<Completion> completion;    // told of each that comes and goes
};
struct Token : KernelObject
{
    using KernelObject::KernelObject;
    struct Group
    {
        std::vector<unsigned char> sid;
        unsigned attributes = 0;
    };
    void CopyFrom(const Token &other);
    unsigned long long id = 0, modified = 0, session_id = 0, expires = 0x7fffffffffffffffull;
    Group user;
    std::vector<Group> groups;
    std::map<unsigned, unsigned> privileges;    // by number, with their attributes
    std::vector<unsigned char> owner, group, dacl;
    std::array<unsigned char, 16> source = {};
    bool primary = true;
    unsigned level = 0, session = 0;
};
// A keyboard or a mouse: what it has sent, and who waits for it.
struct InputDevice : KernelObject
{
    using KernelObject::KernelObject;
    struct Read
    {
        Thread *thread;
        unsigned event;
        Apc apc;    // first: the status block
        unsigned buffer, bytes;
        Process *process;
    };
    unsigned record = 0;
    std::deque<unsigned char> data;
    std::deque<Read> reads;
};
struct Process : Object
{
    Process() : Object(Kind::Process) {}
    ~Process() override;
    std::unique_ptr<AddressSpace> memory;
    std::shared_ptr<Token> token;
    X86::Cpu *cpu = nullptr;
    SystemSpace *system = nullptr;
    std::unordered_map<unsigned, Handle> handles;
    std::shared_ptr<Image> program;
    std::shared_ptr<Job> job;
    std::string image, command_line;
    unsigned id = 0, parent = 0, program_base = 0, peb = 0, next_handle = 4, execute_flags = 2, cookie = 0, exit_status = Pending;
    bool counted = false, done = false, ending = false;
    unsigned long long created = 0;
    // With host threads: the processor of its own host thread (cpu serves the
    // threads of others that work in its memory), the thread whose registers
    // are in it, one that goes first, and the last one that had a turn.
    X86::Cpu *view = nullptr;
    Thread *standing = nullptr, *urgent = nullptr;
    unsigned last = 0;
    bool hosted = false, asleep = false;
    std::condition_variable awake;
    std::vector<std::function<void()>> arrivals;    // what its host thread writes into its memory for others
    bool Signaled(const Thread &) const override { return done; }
};
struct Record    // EXCEPTION_RECORD
{
    unsigned code, flags, next, address, count, information[15];
};

class Kernel
{
  public:
    struct Options
    {
        std::string drive_c;                 // the host folder behind C:
        std::string image, command_line;     // C:\... of the program
        bool trace = false;
        bool system = false;                 // start the system half, for SMSS
        bool win32k = false;                 // and WIN32K.SYS before the program
        std::string userinit;                // what the registry names as the first program of a user
        std::string setup;                   // WINLOGON runs this in the place of Setup, as at the first start
        bool window = false;                 // somebody sits in front of it: with nothing to do it waits for them
        // One thread of the host for each process, which its threads share;
        // otherwise one for all of them, which take turns. Only
        // an engine that can do it does (X86::Cpu::NewThread).
        bool threads = true;
        bool keep = false;                   // write the registry back at the end
        unsigned blocks = 0;                 // log 6000 blocks of code from this address on; 1: those before each exception
        unsigned long long limit = 0;        // most service calls before the run is given up
        std::function<void(const std::string &)> print;
        std::function<void(const std::string &)> log;
    };
    explicit Kernel(Options options);
    ~Kernel();
    // Loads the program and runs it to its end. False when it did not get
    // there; Failure says why.
    bool Run();
    const std::string &Failure() const { return failure; }
    bool LoadScript(const std::string &path);    // what to type and click, for tests
    void PressKey(unsigned scan, bool up, bool extended);
    void MoveMouse(unsigned x, unsigned y, unsigned buttons);
    // For a window in another thread of the host. Everything else here belongs
    // to the thread that runs the kernel.
    struct Input
    {
        enum class What { Key, Mouse, Stop } what = What::Stop;
        unsigned scan = 0;            // of a key
        bool up = false, extended = false;
        unsigned x = 0, y = 0, buttons = 0;    // as in MOUSE_INPUT_DATA: 1 2 left, 4 8 right, 10h 20h middle, 400h wheel
    };
    void Post(const Input &input);
    static constexpr unsigned VideoBytes = 128 << 20;
    bool CopyScreen(std::vector<unsigned> &pixels, unsigned &width, unsigned &height) const;    // as XRGB; false before there is one
    bool SaveScreen(const std::string &path) const;    // a BMP of what the screen shows
    unsigned ExitStatus() const { return exit_status; }
    unsigned long long Calls() const { return calls; }
    const std::unordered_map<std::string, unsigned long long> &Missing() const { return missing; }

  private:
    using Service = unsigned (Kernel::*)(Thread &, const unsigned *);
    struct Export { const char *name; Service body; unsigned words; bool fast; };
    static const Export *Exported(const std::string &name);
    struct Entry
    {
        std::string name;
        Service body = nullptr;
        unsigned words = 0;
        bool disk = false;    // files, devices and the registry: a real disk took its time
    };
    static Service Body(std::string_view name);

    bool Start();
    bool LoadSystem();
    std::shared_ptr<Process> NewProcess();
    bool StartProgram(const std::shared_ptr<Process> &process);
    bool LoadProgram(Process &process);
    Process *Target(Thread &thread, unsigned handle, unsigned &status, bool with_memory = false);
    unsigned NewPeb(const Image &program);
    void Reap();                     // the processors and the memory of ended processes
    void Enter(Process *process);    // whose processor and memory the kernel works with
    void EndProcess(Process &process, unsigned status);
    void RefreshSharedData();
    std::shared_ptr<Thread> NewThread(Process &owner, unsigned eip, unsigned esp, unsigned stack_base, unsigned stack_limit,
                                      unsigned stack_allocation, unsigned eax, unsigned ebx);
    void EndThread(Thread &thread, unsigned status);
    void Leave(Thread &thread);
    void FinishThread(Thread &thread);
    void FinishProcess(Process &process);
    bool HasWindows(const ObjectRef &object) const;
    void TellPorts(Thread &thread);
    void Schedule();
    void Prepare(Thread &thread);               // for its next stretch of code
    bool Finish(Thread &thread, unsigned error);    // what ended the stretch; true: its turn is over
    // Host threads (nt_threads.cpp)
    void Supervise();
    void Host(const std::shared_ptr<Thread> &thread);
    void Live(Process &process);
    void Sleep(Process &process);
    Thread *NextOf(Process &process, bool &over);
    void Stand(Process &process, Thread *thread);
    void Hurry(Thread &thread);
    void Claim();
    void Release();
    void Vacate();
    void Kick();
    void StirSupervisor();
    bool Runnable(const Thread &thread) const;
    void Rouse(Thread &thread);
    void StandStill(Thread &thread, Thread &target);
    static void OnPause(bool waiting, void *context);
    void SwitchTo(Thread &thread);
    void SetThreadBlock(Thread &thread);
    void PointTable(Thread &thread);    // its processor to its own descriptor table
    void Call(Thread &thread);
    void Trap(Thread &thread, unsigned error);
    bool Raise(Thread &thread, const Record &record, unsigned context = 0);
    bool DeliverApc(Thread &thread);
    bool SaveContext(unsigned address, unsigned eax);
    bool LoadContext(unsigned address);
    bool GrowStack(Thread &thread, unsigned address);
    void Fail(const std::string &text);
    void Log(const std::string &text) { if (options.log) options.log(text); }

    // Waits
    unsigned WaitThen(Thread &thread, std::vector<ObjectRef> objects, unsigned timeout, std::function<unsigned(unsigned)> then);
    bool TryWait(Thread &thread, unsigned &status);
    unsigned Wait(Thread &thread, std::vector<ObjectRef> objects, bool all, bool alertable, unsigned timeout);
    void Wake();

    // Handles and names
    unsigned NewHandle(ObjectRef object, unsigned access = 0x1f0fff);
    std::u16string Resolve(const std::u16string &name);
    std::u16string DeviceName(const std::u16string &name);
    ObjectRef Named(const std::u16string &name, bool follow);
    void SetName(const ObjectRef &object, const std::u16string &name);
    void MakeNames();
    std::u16string KindName(const Object &object);
    std::shared_ptr<Thread> ThreadById(unsigned id);
    bool ReadMessage(unsigned address, std::vector<unsigned char> &bytes);
    unsigned Connect(Thread &thread, unsigned out, unsigned name, unsigned view, unsigned server_view, unsigned maximum,
                     unsigned info, unsigned info_size);
    unsigned Reply(unsigned message);
    unsigned Send(Thread &thread, const std::shared_ptr<Port> &port, unsigned message, unsigned type, unsigned &id);
    unsigned SendAndWait(Thread &thread, const std::shared_ptr<Port> &port, unsigned message, unsigned reply);
    Handle *FindHandle(unsigned handle);
    bool CloseHandle(unsigned handle);
    template <typename T> std::shared_ptr<T> Get(unsigned handle, Kind kind, unsigned &status);
    ObjectRef Referenced(Thread &thread, unsigned handle);
    bool ReadString(unsigned address, std::u16string &text);    // UNICODE_STRING
    unsigned ReadName(unsigned attributes, std::u16string &name);
    template <typename T> unsigned Create(unsigned out, unsigned attributes, unsigned access, std::shared_ptr<T> made);
    unsigned Open(unsigned out, unsigned attributes, unsigned access, Kind kind);
    unsigned Inform(const unsigned *a, const std::vector<unsigned char> &out, unsigned least);
    unsigned ReadWhole(const File &file, std::vector<unsigned char> &bytes);
    bool Runs(const std::string &path) const;
    unsigned OpenFile(unsigned out, unsigned access, unsigned attributes, unsigned block, unsigned disposition,
                      unsigned choices, unsigned wanted = 0);
    unsigned CopyMemory(Thread &thread, const unsigned *arguments, bool write);
    void StartRegistry();
    void ReadRegistry();
    bool WriteRegistry();
    bool ReadHive(const std::string &path, const std::shared_ptr<KeyNode> &root);
    void WriteHives();
    void LeaveJob(Process &process);
    unsigned FindKey(unsigned attributes, bool create, std::shared_ptr<KeyNode> &node, bool &made, bool is_volatile);
    std::shared_ptr<KeyNode> KeyOf(unsigned handle, unsigned &status);
    unsigned Answer(unsigned buffer, unsigned bytes, unsigned returned, const std::vector<unsigned char> &block, unsigned head);
    std::shared_ptr<HostMemory> MappedFile(const File &file, unsigned size, bool make);
    unsigned Transfer(Thread &thread, const unsigned *arguments, bool write);
    unsigned TransferPages(Thread &thread, const unsigned *arguments, bool write);
    unsigned Transferred(Thread &thread, File &file, const unsigned *arguments, unsigned status, unsigned done);
    std::string HostPath(const std::u16string &name, bool &exists, bool &parent);

    unsigned Get(int reg) const { unsigned value = 0; cpu->Get(reg, value); return value; }
    void Set(int reg, unsigned value) { cpu->Set(reg, value); }

    static void OnInterrupt(X86::Cpu &, unsigned number, void *context);
    static bool OnFault(X86::Cpu &, unsigned kind, unsigned address, unsigned size, void *context);
    static void OnBudget(X86::Cpu &cpu, unsigned address, void *context);
    static void OnBlock(X86::Cpu &cpu, unsigned address, void *context);

    // Original kernel code (nt_driver.cpp, nt_executive.cpp)
    struct Gate { std::string name; Service body = nullptr; unsigned words = 0; bool fast = false, service = false; };
    struct Module { std::string name; std::shared_ptr<Image> image; unsigned base = 0, object = 0; };
    bool StartSystem();
    // DirectDraw: nt_display.cpp.
    unsigned DisplayEntry(unsigned original);
    void MakeDisplayCalls();
    Direct3DDriver *Graphics(Thread &thread);
    template <unsigned Call> unsigned XDdDirect3D(Thread &, const unsigned *);
    template <unsigned... Call> void MakeDirect3DCalls(std::integer_sequence<unsigned, Call...>);
    std::shared_ptr<Direct3DDriver::Shared> direct3d;
    std::unordered_map<unsigned, std::shared_ptr<Direct3DDriver>> graphics;    // by process
    void SleepUntil(Thread &thread, unsigned long long time);
    // OpenGL: nt_opengl.cpp.
    bool OpenGLThere();
    ObjectRef NewOpenGLProgram();
    unsigned OpenGLControl(Thread &thread, const ObjectRef &program, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned);
    void ShowOpenGL(const OpenGL::Picture &picture);
    unsigned XDrvEscape(Thread &, const unsigned *), XDrvSetGammaRamp(Thread &, const unsigned *), XDrvEnableDevice(Thread &, const unsigned *);
    // Glide: nt_glide.cpp.
    friend class GlideMachine;
    ObjectRef NewGlideProgram();    // null without a GPU
    unsigned GlideControl(Thread &thread, const ObjectRef &program, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned);
    std::function<void()> unshown;    // shows the last picture of OpenGL or Glide, which came too soon after another
    unsigned XDrvEnableDriver(Thread &, const unsigned *), XDrvGetDirectDrawInfo(Thread &, const unsigned *), XDrvEnableDirectDraw(Thread &, const unsigned *),
        XDrvDisableDirectDraw(Thread &, const unsigned *), XDdGetDriverInfo(Thread &, const unsigned *), XDdWaitForVerticalBlank(Thread &, const unsigned *),
        XDdCanCreateSurface(Thread &, const unsigned *), XDdMapMemory(Thread &, const unsigned *), XDdFlip(Thread &, const unsigned *),
        XDdLock(Thread &, const unsigned *), XDdGetFlipStatus(Thread &, const unsigned *);
    unsigned driver_entry = 0, device_entry = 0, display_table = 0;
    std::vector<unsigned> display_calls;
    unsigned long long flip_done = 0;    // when the last flip is seen
    unsigned early_flips = 0;            // asked for since then, and refused
    unsigned long long picture_time = 0, unseen_time = 0;    // when the screen got its picture, and when the last of the others came
    std::vector<unsigned> unseen;    // places of pictures that are with the GPU alone
    unsigned newest = 0;             // the place of the last one, shown or not
    void ShowPicture(unsigned place);
    bool ShowFromGpu(unsigned place);
    void KeepPicture(unsigned place);
    void DropPicture();
    std::vector<unsigned> next_picture;
    void FetchPicture(unsigned place);
    void SettlePictures();
    unsigned long long RunPictures();    // when it wants to be asked again
    void StartWin32k(Thread &thread);
    void MakeSecurityExports();
    Module *LoadModule(const std::string &name, unsigned &status);
    unsigned Bind(const std::string &module, const std::string &name);
    unsigned Stub(Gate gate);
    void Patch(unsigned address, Gate gate);
    unsigned Symbol(const char *name);    // an export of NTOSKRNL.EXE
    std::string Where(unsigned address);
    void PassGate(Thread &thread, unsigned address);
    void CallGuest(Thread &thread, unsigned address, std::initializer_list<unsigned> arguments,
                   std::function<void(unsigned)> done);
    void EnterKernel(Thread &thread, UserState &state);
    void Attach(Thread &thread, Process *process);
    void Detach(Thread &thread);
    void MoveTo(Thread &thread);
    void LeaveKernel(Thread &thread, const UserState &state, unsigned result);
    void CallDriverService(Thread &thread, unsigned number, unsigned arguments);
    void NeedKernelStack(Thread &thread);
    std::shared_ptr<Thread> NewSystemThread(Process &owner, std::function<void(Thread &)> first);
    void RaiseKernel(Thread &thread, const Record &record);
    void Dispatch(Thread &thread, unsigned record, unsigned context, unsigned frame);
    void Unwind(Thread &thread, unsigned target, unsigned record, std::function<void()> done);
    unsigned Body(const ObjectRef &object);
    unsigned Hold(const ObjectRef &object);    // its body, with one more reference
    unsigned AcquireResource(Thread &thread, const unsigned *arguments, bool exclusive);
    unsigned SetSignal(unsigned address, unsigned value);
    unsigned StartTimer(unsigned timer, long long due, unsigned period, unsigned dpc);
    unsigned long long RunTimers();
    unsigned long long RunUserTimers();
    std::shared_ptr<PipeRequest> NewRequest(Thread &thread, const unsigned *arguments, unsigned buffer, unsigned bytes);
    void FinishRequest(PipeEnd &end, PipeRequest &request, unsigned status, const std::vector<unsigned char> &bytes, unsigned count);
    unsigned AwaitRequest(Thread &thread, PipeEnd &end, const std::shared_ptr<PipeRequest> &request);
    void FinishPipeReads(PipeEnd &end);
    unsigned CheckPipe(const PipeEnd &end, bool write) const;
    unsigned ReadPipe(Thread &thread, PipeEnd &end, const unsigned *arguments);
    unsigned WritePipe(Thread &thread, PipeEnd &end, const unsigned *arguments);
    void LeavePipe(PipeEnd &end);
    std::shared_ptr<PipeEnd> NewEnd(unsigned choices);
    bool IsPipe(const std::u16string &name);
    std::shared_ptr<PipeName> FindPipe(const std::u16string &path);
    unsigned OpenPipe(const std::u16string &name, unsigned choices, std::shared_ptr<PipeEnd> &end);
    unsigned ControlPipe(Thread &thread, const std::shared_ptr<PipeEnd> &end, const unsigned *arguments);
    unsigned QueryPipe(const PipeEnd &end, const unsigned *arguments);
    unsigned SetPipe(PipeEnd &end, const unsigned *arguments);
    void CancelPipe(const Thread &thread, PipeEnd &end);
    friend struct PipeEnd;
    void StartSecurity();
    void ConnectToSecurity();
    unsigned RequestData(const unsigned *a, bool write);
    unsigned AskSecurity(unsigned message, unsigned reply);
    std::shared_ptr<Token> SystemToken();
    std::shared_ptr<Token> TokenOf(Process &process);
    std::shared_ptr<Token> TokenOf(Thread &thread);
    std::shared_ptr<Token> CopyToken(const Token &token, bool primary, unsigned level);
    std::shared_ptr<Token> GetToken(Thread &thread, unsigned handle, unsigned &status);
    unsigned TokenInformation(const Token &token, unsigned type, std::vector<unsigned char> &block, unsigned base);
    bool ReadSid(unsigned address, std::vector<unsigned char> &sid);
    bool ReadAcl(unsigned address, std::vector<unsigned char> &acl);
    bool ReadGroups(unsigned address, std::vector<Token::Group> &groups);
    bool ReadPrivileges(unsigned address, std::vector<std::array<unsigned, 3>> &privileges);
    unsigned LevelAt(unsigned attributes);
    unsigned SetThreadToken(Thread &thread, const unsigned *arguments);
    unsigned SetProcessToken(Thread &thread, const unsigned *arguments);
    void Impersonate(Thread &thread, const std::shared_ptr<Token> &token, unsigned level);
    unsigned Granted(unsigned descriptor, const Token &token, unsigned access, unsigned map, unsigned &granted, unsigned &verdict, unsigned self = 0);
    unsigned long long NewLuid();
    unsigned SecurityControl(unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned);
    void Prepare(PipeRequest &request, Thread &thread, const unsigned *arguments, unsigned buffer, unsigned bytes);
    void CompleteRequest(PipeRequest &request, unsigned status, const std::vector<unsigned char> &bytes, unsigned count,
                         const std::shared_ptr<Completion> &completion, unsigned key);
    // The devices (nt_devices.cpp)
    struct DeviceNode
    {
        std::u16string id, parent;
    };
    std::vector<DeviceNode> devices;
    void DescribeDevices(bool sound, bool network);
    // The network (nt_net.cpp)
    std::vector<std::weak_ptr<Endpoint>> endpoints;
    std::vector<std::shared_ptr<NetRequest>> polls;
    unsigned OpenNetwork(const std::u16string &name, const unsigned *arguments);
    unsigned NetworkControl(Thread &thread, const ObjectRef &object, const unsigned *arguments);
    unsigned ProtocolControl(Endpoint *end, unsigned code, unsigned in, unsigned in_size, unsigned room, std::vector<unsigned char> &out);
    unsigned TransferSocket(Thread &thread, KernelObject &object, const unsigned *arguments, bool write);
    std::shared_ptr<NetRequest> NewNetRequest(Thread &thread, const unsigned *arguments);
    void FinishNet(Endpoint &end, NetRequest &request, unsigned status, unsigned count, const std::vector<unsigned char> &bytes = {});
    bool ReadAddress(unsigned at, unsigned &host, unsigned &port);
    bool ReadPieces(NetRequest &request, unsigned at, unsigned count);
    bool Gather(NetRequest &request);
    bool Scatter(NetRequest &request, const std::vector<unsigned char> &bytes, const unsigned char *from);
    unsigned BindSocket(Endpoint &end, unsigned address, unsigned port);
    unsigned SendDatagram(Endpoint &end, NetRequest &request, unsigned address, unsigned port);
    bool TryReceive(Endpoint &end, NetRequest &request);
    bool TrySend(Endpoint &end, NetRequest &request);
    bool TryAccept(Endpoint &end, NetRequest &request);
    bool TryPoll(NetRequest &request);
    bool PollNetwork();
    bool WatchNetwork(unsigned long long &next);    // the host tells when a socket is ready
    unsigned CardControl(unsigned code, unsigned in, unsigned in_size, std::vector<unsigned char> &out);
    bool DescribeNetwork();    // whether there is a card
    std::vector<std::shared_ptr<Echo>> echoes;
    unsigned SendEcho(Thread &thread, const unsigned *arguments);
    bool TryEcho(Echo &echo);
    void CancelNetwork(const Thread *thread, KernelObject &object);
    void LeaveNetwork(const Process &process);
    bool SetSocketCompletion(Object &object, std::shared_ptr<Completion> port, unsigned key);
    std::vector<std::weak_ptr<Object>> streams;    // of sound
    ObjectRef NewSoundStream();
    bool PollSound();
    unsigned SoundControl(Object &stream, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned);
    unsigned DeviceControl(const std::u16string &device, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned);
    ObjectRef FromBody(unsigned body);
    ObjectRef Waitable(unsigned address);
    unsigned TypeOf(const Object &object);
    unsigned NewType(const char *symbol, const char16_t *name);

#define NT_EXPORT(name, words, fast) unsigned X##name(Thread &, const unsigned *);
#include "nt_exports.inc"
#undef NT_EXPORT
unsigned ListProcesses(const unsigned *);
#define NT_SERVICE(name) unsigned name(Thread &, const unsigned *);
#include "nt_services.inc"
#undef NT_SERVICE

    Options options;
    std::string failure;
    // Of the process whose thread runs.
    X86::Cpu *cpu = nullptr;
    AddressSpace *memory = nullptr;
    Process *now = nullptr;
    std::vector<std::shared_ptr<Process>> spent;    // ended, and Reap has not seen them yet
    std::unique_ptr<SystemSpace> system;
    std::vector<std::shared_ptr<Process>> processes;
    std::shared_ptr<Process> first;    // the run ends with it
    std::unordered_map<unsigned, Gate> gates;
    std::vector<std::unique_ptr<Module>> modules;
    std::unordered_map<unsigned, std::weak_ptr<Object>> bodies;
    std::unordered_map<unsigned, ObjectRef> held;       // by pointers of kernel code
    std::unordered_map<unsigned, ObjectRef> raw;        // dispatcher objects inside drivers' memory
    std::unordered_map<unsigned, Handle> system_handles;
    std::unordered_map<std::string, unsigned> types;
    struct Screen
    {
        std::shared_ptr<HostMemory> memory;
        unsigned base = 0, mode = 0, width = 0, height = 0, stride = 0, bits = 0;
        unsigned start = 0;    // where in the memory the picture begins
    } screen;
    std::vector<unsigned> shown_picture;    // what the monitor shows when it came straight from the GPU
    unsigned red_ramp[256], green_ramp[256], blue_ramp[256];    // of the monitor, each in its place of a point
    bool ramp_set = false;
    void Ramp(std::vector<unsigned> &pixels) const;
    mutable std::mutex screen_lock;      // for its size and its memory; the points themselves may change while they are read
    std::mutex inbox_lock;
    std::condition_variable inbox_filled;
    std::deque<Input> inbox;
    void TakeInput();
    std::shared_ptr<InputDevice> keys, mouse;
    ObjectRef shutdown_event;
    struct Step { unsigned delay = 0; std::string action, rest; };
    std::deque<Step> script;
    unsigned long long script_time = 0;
    std::shared_ptr<InputDevice> InputNamed(const std::u16string &name);
    unsigned ReadInput(Thread &thread, InputDevice &device, const unsigned *a);
    void FinishReads(InputDevice &device);
    unsigned InputControl(const InputDevice &device, unsigned code, unsigned out, unsigned out_size, unsigned &returned);
    void Type(const std::string &text);
    unsigned long long RunScript();
    void RunKernelApc(Thread &thread);
    void OpenedHandle(Thread &thread, const ObjectRef &object, unsigned reason, unsigned access, std::function<void(unsigned)> then);
    unsigned ParseStation(Thread &thread, const ObjectRef &station, const std::u16string &name, const unsigned *a);
    struct Request { std::u16string device; unsigned words[9]; };
    std::unordered_map<unsigned, Request> requests;    // IRPs under way
    struct Timer { unsigned long long due; unsigned period, dpc; };
    std::unordered_map<unsigned, Timer> timers;
    std::shared_ptr<Token> system_token;
    std::shared_ptr<Port> security_port, authority_port;    // the kernel's, and its end of LSASS's
    ObjectRef kernel_call;    // its own request to connect
    unsigned long long next_luid = 0x10000, uuid_time = 0;
    unsigned uuid_sequence = 0;
    std::array<unsigned char, 6> uuid_seed = {};
    std::vector<ObjectRef> permanent;
    std::unordered_map<Port *, ObjectRef> accepting;
    unsigned next_message = 0;
    unsigned stub_page = 0, stub_used = 0, return_gate = 0, callouts[16] = {}, next_stack = 0;
    unsigned service_table = 0, service_count = 0, service_bytes = 0;
    std::shared_ptr<HostMemory> shared_data;    // of every process, written here only
    std::shared_ptr<Image> ntdll;
    std::unordered_map<unsigned, Entry> services;
    std::unordered_map<std::u16string, std::weak_ptr<Object>> names;
    std::vector<std::shared_ptr<Thread>> threads;
    std::unordered_map<std::string, unsigned long long> missing;
    std::shared_ptr<KeyNode> registry;
    Thread *current = nullptr;
    unsigned ntdll_base = 0, next_id = 0x100, next_system_handle = 0x80000004;
    unsigned tick_count = 0, apc_entry = 0, exception_entry = 0, callback_entry = 0, thunk_entry = 0;
    unsigned exit_status = 0;
    unsigned long long calls = 0;
    size_t turn = 0;
    std::atomic<bool> ended {false};
    bool no_result = false, turn_over = false, kernel_handle = false, inherit_handle = false;
    // What ended the last run of the processor.
    struct Outcome
    {
        int interrupt = -1;
        bool faulted = false, slice_over = false;
        unsigned fault_kind = 0, fault_address = 0;
        int blocks = 0;    // left of the slice, where the engine does not count
    };
    static thread_local Outcome outcome;
    // With host threads everything here belongs to who holds this lock, and
    // current, cpu, memory and now are the holder's.
    std::mutex big;
    static thread_local Thread *own;      // of the host thread
    static thread_local bool holding;
    unsigned hosts = 0;
    bool hosting = false, deep = false, kicked = false, watching = false;    // deep: the supervisor sleeps for long
    struct Atom
    {
        std::u16string name;
        unsigned uses = 0;
    };
    std::map<unsigned, Atom> atoms;    // the global ones, which all programs share
    std::map<unsigned, Atom>::iterator AtomNamed(const std::u16string &name);
    unsigned logged_blocks = 0;
    std::array<unsigned, 8> memory_key = {};    // of what programs hide in their memory
    std::map<std::pair<unsigned long long, unsigned long long>, std::weak_ptr<HostMemory>> mapped_files;    // by device and number
    std::map<std::u16string, std::weak_ptr<PipeName>> pipes;
    std::vector<std::weak_ptr<UserTimer>> user_timers;
    std::array<unsigned, 256> last_blocks{};
};
template <typename T> std::shared_ptr<T> Kernel::Get(unsigned handle, Kind kind, unsigned &status)
{
    Handle *found = FindHandle(handle);
    status = !found ? InvalidHandle : found->object->kind != kind ? ObjectTypeMismatch : Success;
    return status ? nullptr : std::static_pointer_cast<T>(found->object);
}
template <typename T>
unsigned Kernel::Create(unsigned out, unsigned attributes, unsigned access, std::shared_ptr<T> made)
{
    std::u16string name;
    unsigned status = ReadName(attributes, name), flags = 0, probe = 0;
    if (status)
        return status;
    if (!memory->Get(out, probe))
        return AccessViolation;
    if (attributes)
        memory->Get(attributes + 12, flags);
    ObjectRef object = made;
    if (!name.empty())
    {
        if (auto existing = Named(name, false))
        {
            if (!(flags & 0x80))    // OBJ_OPENIF
                return ObjectNameCollision;
            if (existing->kind != made->kind)
                return ObjectTypeMismatch;
            object = existing;
            status = ObjectNameExists;
        }
        else
        {
            SetName(made, name);
        }
    }
    memory->Put(out, NewHandle(object, access));
    return status;
}
unsigned long long SystemTime();       // 100 ns since 1601
unsigned long long InterruptTime();    // 100 ns since the start
void SetClock(unsigned long long time);    // of this Windows only; the host keeps its own
long long TimeLeft(long long time);    // until a time a caller wrote; 0 or less when it is over
} // namespace Nt
