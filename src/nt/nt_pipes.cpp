// SPDX-License-Identifier: GPL-2.0-or-later
// Named pipes, completion ports, timers and KSECDD.SYS: what RPC and the services of
// Windows XP wait on. Anonymous pipes are named ones too, made by KERNEL32.
//
// What is written waits without a limit in the end it is for, so a write
// never blocks. Windows makes a writer wait when the quota is used up.
#include "nt_registry.h"
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
#include <random>
namespace Nt
{
enum : unsigned
{
    InstanceNotAvailable = 0xc00000ab, InvalidPipeState = 0xc00000ad, PipeDisconnected = 0xc00000b0, PipeClosing = 0xc00000b1,
    PipeConnected = 0xc00000b2, PipeListening = 0xc00000b3, IoTimeout = 0xc00000b5, PipeEmpty = 0xc00000d9, Cancelled = 0xc0000120,
    PipeBroken = 0xc000014b
};
static constexpr char16_t Device[] = u"\\DEVICE\\NAMEDPIPE";
bool PipeName::Signaled(const Thread &) const
{
    return std::any_of(ends.begin(), ends.end(), [](const PipeEnd *end) { return end->state == PipeEnd::State::Listening; });
}
PipeEnd::~PipeEnd()
{
    if (pipe && server)
        std::erase(pipe->ends, this);
    if (!kernel.ended)
        kernel.LeavePipe(*this);
}
// ------------------------------------------------------- requests and answers
std::shared_ptr<PipeRequest> Kernel::NewRequest(Thread &thread, const unsigned *a, unsigned buffer, unsigned bytes)
{
    // a: (file, event, apc, context, status block, ...)
    const auto request = std::make_shared<PipeRequest>();
    Prepare(*request, thread, a, buffer, bytes);
    return request;
}
void Kernel::Prepare(PipeRequest &request, Thread &thread, const unsigned *a, unsigned buffer, unsigned bytes)
{
    request.thread = thread.id;
    request.process = now;
    request.apc = {a[2], a[3], a[4], 0};
    request.buffer = buffer;
    request.bytes = bytes;
    unsigned status;
    if (a[1] && (request.event = Get<Event>(a[1], Kind::Event, status)))
        request.event->Set(false);
}
void Kernel::FinishRequest(PipeEnd &end, PipeRequest &request, unsigned status, const std::vector<unsigned char> &bytes, unsigned count)
{
    end.idle = true;
    CompleteRequest(request, status, bytes, count, end.completion, end.completion_key);
}
void Kernel::CompleteRequest(PipeRequest &request, unsigned status, const std::vector<unsigned char> &bytes, unsigned count,
                             const std::shared_ptr<Completion> &completion, unsigned key)
{
    // Its program may look at the status block all the time and read the data
    // as soon as that changes. What another host thread writes meanwhile it may
    // see in another order, so its own does it.
    if (const auto *standing = request.process->standing; standing && standing->in_user)
        if (const auto kept = request.weak_from_this().lock())
        {
            request.process->arrivals.push_back([=, this] { CompleteRequest(*kept, status, bytes, count, completion, key); });
            return standing->view->RequestStop();
        }
    request.done = true;
    request.status = status;
    if (request.process->done)
        return;
    Process *const before = now;
    const bool was = memory->kernel;
    Enter(request.process);
    memory->kernel = true;
    if (!bytes.empty())
        memory->Write(request.buffer, bytes.data(), unsigned(bytes.size()));
    const unsigned result[2] = {status, count};
    memory->Put(request.apc.first, result);
    Enter(before);
    memory->kernel = was;
    if (request.event)
        request.event->Set(true);
    if (request.apc.routine)
    {
        if (const auto thread = ThreadById(request.thread))
            (thread->in_kernel ? thread->kernel_apcs : thread->apcs).push_back(request.apc);
    }
    else if (completion && request.apc.context)
        completion->packets.push_back({key, request.apc.context, status, count});
    Wake();
}
unsigned Kernel::AwaitRequest(Thread &thread, PipeEnd &end, const std::shared_ptr<PipeRequest> &request)
{
    if (!end.synchronous)
        return request->done ? request->status : unsigned(Pending);
    if (request->done)
        return request->status;
    return WaitThen(thread, {request}, 0, [request](unsigned status) { return status ? status : request->status; });
}
// ------------------------------------------------------------------ the data
void Kernel::FinishPipeReads(PipeEnd &end)
{
    while (!end.reads.empty())
    {
        const auto request = end.reads.front();
        if (end.inbox.empty())
        {
            if (end.peer)
                return;
            end.reads.pop_front();
            FinishRequest(end, *request, PipeBroken, {}, 0);
            continue;
        }
        end.reads.pop_front();
        std::vector<unsigned char> bytes;
        unsigned status = Success;
        do
        {
            auto &message = end.inbox.front();
            const size_t count = std::min<size_t>(message.size(), request->bytes - bytes.size());
            bytes.insert(bytes.end(), message.begin(), message.begin() + count);
            message.erase(message.begin(), message.begin() + count);
            if (!message.empty())
            {
                status = end.by_message ? unsigned(BufferOverflow) : unsigned(Success);
                break;
            }
            end.inbox.pop_front();
        } while (!end.by_message && !end.inbox.empty() && bytes.size() < request->bytes);
        FinishRequest(end, *request, status, bytes, unsigned(bytes.size()));
    }
}
unsigned Kernel::CheckPipe(const PipeEnd &end, bool write) const
{
    if (!end.pipe)
        return InvalidParameter;
    if (end.state == PipeEnd::State::Listening)
        return PipeListening;
    if (end.state == PipeEnd::State::Disconnected)
        return PipeDisconnected;
    if (!end.peer && (write || end.inbox.empty()))
        return write ? PipeClosing : PipeBroken;
    return Success;
}
unsigned Kernel::ReadPipe(Thread &thread, PipeEnd &end, const unsigned *a)
{
    if (const unsigned status = CheckPipe(end, false))
        return status;
    if (end.no_wait && end.inbox.empty())
        return PipeEmpty;
    const auto request = NewRequest(thread, a, a[5], a[6]);
    end.idle = false;
    end.reads.push_back(request);
    FinishPipeReads(end);
    return AwaitRequest(thread, end, request);
}
unsigned Kernel::WritePipe(Thread &thread, PipeEnd &end, const unsigned *a)
{
    if (const unsigned status = CheckPipe(end, true))
        return status;
    std::vector<unsigned char> bytes(a[6]);
    if (!memory->Read(a[5], bytes.data(), a[6]))
        return AccessViolation;
    end.token = TokenOf(thread);    // who spoke last is who may be impersonated
    const auto request = NewRequest(thread, a, 0, 0);
    if (!bytes.empty() || end.pipe->messages)
        end.peer->inbox.push_back(std::move(bytes));
    FinishPipeReads(*end.peer);
    FinishRequest(end, *request, Success, {}, a[6]);
    return Success;
}
void Kernel::LeavePipe(PipeEnd &end)
{
    PipeEnd *const other = end.peer;
    end.peer = nullptr;
    if (other)
    {
        other->peer = nullptr;
        FinishPipeReads(*other);
        other->idle = true;
    }
}
// ------------------------------------------------------------------ the names
std::shared_ptr<PipeEnd> Kernel::NewEnd(unsigned choices)
{
    const auto end = std::make_shared<PipeEnd>(*this);
    end->synchronous = choices & 0x30;    // FILE_SYNCHRONOUS_IO_ALERT, _NONALERT
    return end;
}
bool Kernel::IsPipe(const std::u16string &name) { return Resolve(name).starts_with(Device); }
std::shared_ptr<PipeName> Kernel::FindPipe(const std::u16string &path)
{
    if (const auto found = pipes.find(path); found != pipes.end())
        if (const auto pipe = found->second.lock())
            return pipe;
    // A pipe has other names too, which NPFS.SYS reads in the registry: each
    // value of this key is a pipe and holds them. \\samr is \\lsass, for one.
    std::shared_ptr<KeyNode> node = registry;
    for (const char16_t *const part : {u"MACHINE", u"SYSTEM", u"CurrentControlSet", u"Services", u"Npfs", u"Aliases"})
        if (node)
            node = node->Key(part);
    if (!node)
        return nullptr;
    for (const KeyValue &value : node->values)
    {
        std::u16string names(value.data.size() / 2, 0);
        memcpy(names.data(), value.data.data(), names.size() * 2);
        for (size_t at = 0; at < names.size();)
        {
            const size_t end = std::min(names.find(u'\0', at), names.size());
            if (end > at && !CompareNames(std::u16string_view(names).substr(at, end - at), path))
                for (const auto &[known, pipe] : pipes)
                    if (!CompareNames(known, value.name))
                        return pipe.lock();
            at = end + 1;
        }
    }
    return nullptr;
}
unsigned Kernel::OpenPipe(const std::u16string &name, unsigned choices, std::shared_ptr<PipeEnd> &end)
{
    std::u16string path = Resolve(name).substr(std::size(Device) - 1);
    while (path.starts_with(u'\\'))
        path.erase(0, 1);
    end = NewEnd(choices);
    end->name = name;
    end->opened_by = now->id;
    if (path.empty())    // the device itself, to wait for a pipe
        return Success;
    const auto pipe = FindPipe(path);
    if (!pipe)
        return ObjectNameNotFound;
    for (PipeEnd *const server : pipe->ends)
        if (server->state == PipeEnd::State::Listening)
        {
            end->pipe = pipe;
            end->state = server->state = PipeEnd::State::Connected;
            end->peer = server;
            server->peer = end.get();
            if (const auto listen = std::move(server->listen))
            {
                server->listen = nullptr;
                FinishRequest(*server, *listen, Success, {}, 0);
            }
            return Success;
        }
    return InstanceNotAvailable;
}
unsigned Kernel::NtCreateNamedPipeFile(Thread &, const unsigned *a)
{
    // (out, access, attributes, status block, share, disposition, choices,
    // type, read mode, completion mode, instances, in quota, out quota, timeout)
    std::u16string name;
    if (const unsigned status = ReadName(a[2], name))
        return status;
    if (!IsPipe(name))
        return 0xc0000033;    // STATUS_OBJECT_NAME_INVALID
    std::u16string path = Resolve(name).substr(std::size(Device) - 1);
    path.erase(0, path.starts_with(u'\\'));
    if (path.empty())
        return 0xc0000033;
    auto &known = pipes[path];
    auto pipe = known.lock();
    const bool made = !pipe;
    if (pipe && a[5] == 2)    // FILE_CREATE: this one or none
        return AccessDenied;
    if (!pipe && a[5] == 1)
        return ObjectNameNotFound;
    if (!pipe)
    {
        known = pipe = std::make_shared<PipeName>();
        pipe->messages = a[7] & 1;
        pipe->most = a[10];
        pipe->share = a[4];
        pipe->quotas = {a[11], a[12]};
    }
    if (pipe->ends.size() >= pipe->most)
        return InstanceNotAvailable;
    const auto end = NewEnd(a[6]);
    end->name = name;
    end->pipe = pipe;
    end->server = true;
    end->state = PipeEnd::State::Listening;
    end->by_message = a[8] & 1;
    end->no_wait = a[9] & 1;
    pipe->ends.push_back(end.get());
    Wake();
    const unsigned result[2] = {Success, made ? 2u : 1u};
    return memory->Put(a[3], result) && memory->Put(a[0], NewHandle(end, a[1])) ? Success : AccessViolation;
}
// ------------------------------------------------------------------- control
unsigned Kernel::ControlPipe(Thread &thread, const std::shared_ptr<PipeEnd> &self, const unsigned *a)
{
    // (file, event, apc, context, status block, code, in, bytes, out, bytes)
    PipeEnd &end = *self;
    auto answer = [&](unsigned status, unsigned bytes) {
        const auto request = NewRequest(thread, a, 0, 0);
        FinishRequest(end, *request, status, {}, bytes);
        return status;
    };
    switch (a[5])
    {
    case 0x110004:    // FSCTL_PIPE_DISCONNECT
        if (!end.server)
            return 0xc00000af;    // STATUS_ILLEGAL_FUNCTION
        LeavePipe(end);
        end.inbox.clear();
        end.state = PipeEnd::State::Disconnected;
        return answer(Success, 0);
    case 0x110008:    // FSCTL_PIPE_LISTEN
    {
        if (!end.server)
            return 0xc00000af;
        if (end.state == PipeEnd::State::Connected)
            return end.peer ? PipeConnected : PipeClosing;
        end.state = PipeEnd::State::Listening;
        Wake();
        if (end.no_wait)
            return PipeListening;
        end.listen = NewRequest(thread, a, 0, 0);
        end.idle = false;
        return AwaitRequest(thread, end, end.listen);
    }
    case 0x11400c:    // FSCTL_PIPE_PEEK
    {
        if (const unsigned status = CheckPipe(end, false))
            return status;
        if (a[9] < 16)
            return InfoLengthMismatch;
        unsigned waiting = 0;
        for (const auto &message : end.inbox)
            waiting += unsigned(message.size());
        const unsigned first = end.inbox.empty() ? 0 : unsigned(end.inbox.front().size());
        const unsigned head[4] = {3, waiting, end.pipe->messages ? unsigned(end.inbox.size()) : 0, end.pipe->messages ? first : 0};
        std::vector<unsigned char> bytes(reinterpret_cast<const unsigned char *>(head), reinterpret_cast<const unsigned char *>(head + 4));
        for (const auto &message : end.inbox)
        {
            bytes.insert(bytes.end(), message.begin(), message.end());
            if (end.by_message)
                break;
        }
        const bool cut = bytes.size() > a[9];
        bytes.resize(std::min<size_t>(bytes.size(), a[9]));
        if (!memory->Write(a[8], bytes.data(), unsigned(bytes.size())))
            return AccessViolation;
        return answer(cut ? BufferOverflow : Success, unsigned(bytes.size()));
    }
    case 0x11c017:    // FSCTL_PIPE_TRANSCEIVE: writes a message and waits for the next one
    {
        if (const unsigned status = CheckPipe(end, true))
            return status;
        std::vector<unsigned char> bytes(a[7]);
        if (!memory->Read(a[6], bytes.data(), a[7]))
            return AccessViolation;
        end.token = TokenOf(thread);
        const auto request = NewRequest(thread, a, a[8], a[9]);
        end.idle = false;
        end.reads.push_back(request);
        end.peer->inbox.push_back(std::move(bytes));
        FinishPipeReads(*end.peer);
        FinishPipeReads(end);
        return AwaitRequest(thread, end, request);
    }
    case 0x110018:    // FSCTL_PIPE_WAIT: until an instance of the named pipe listens
    {
        struct
        {
            long long timeout;
            unsigned bytes;
            unsigned short given;
        } wanted;
        unsigned char head[14];
        if (a[7] < sizeof head || !memory->Get(a[6], head))
            return InvalidParameter;
        memcpy(&wanted.timeout, head, 8), memcpy(&wanted.bytes, head + 8, 4);
        if (wanted.bytes > a[7] - sizeof head)
            return InvalidParameter;
        std::u16string name(wanted.bytes / 2, 0);
        if (!memory->Read(a[6] + 14, name.data(), unsigned(name.size() * 2)))
            return AccessViolation;
        const auto pipe = FindPipe(Resolve(name));
        if (!pipe)
            return ObjectNameNotFound;
        const unsigned status = WaitThen(thread, {pipe}, head[12] ? a[6] : 0, [](unsigned result) { return result == Timeout ? unsigned(IoTimeout) : result; });
        if (!head[12] && thread.state == Thread::State::Waiting)
            thread.deadline = InterruptTime() + 500000;    // 50 ms, the usual one of a pipe
        return status;
    }
    case 0x11001c:    // FSCTL_PIPE_IMPERSONATE: act for who is at the other end
        if (!end.peer || !end.peer->token)
            return 0xc0000099;    // STATUS_CANNOT_IMPERSONATE
        Impersonate(thread, end.peer->token, 2);
        return answer(Success, 0);
    case 0x110024:    // FSCTL_PIPE_QUERY_CLIENT_PROCESS: session, process and, if there is room, its computer
    {
        // No name of a computer: the client is on this one.
        const PipeEnd *const client = end.server ? end.peer : &end;
        if (!client)
            return PipeDisconnected;
        if (a[9] < 8)
            return InvalidParameter;
        unsigned out[11] = {0, client->opened_by};
        const unsigned bytes = a[9] < sizeof out ? 8 : unsigned(sizeof out);
        return memory->Write(a[8], out, bytes) ? answer(Success, bytes) : unsigned(AccessViolation);
    }
    default:
        Log(Format("a pipe is asked %x, which is not there yet", a[5]));
        return InvalidDeviceRequest;
    }
}
unsigned Kernel::QueryPipe(const PipeEnd &end, const unsigned *a)
{
    std::vector<unsigned> out;
    unsigned waiting = 0;
    for (const auto &message : end.inbox)
        waiting += unsigned(message.size());
    switch (a[4])
    {
    case 5:    // FileStandardInformation
        out = {0, 0, waiting, 0, 1, 0};
        break;
    case 14:
        out = {0, 0};
        break;
    case 16:    // FileModeInformation
        out = {end.synchronous ? 0x20u : 0u};
        break;
    case 23:    // FilePipeInformation
        out = {end.by_message, end.no_wait};
        break;
    case 24:    // FilePipeLocalInformation
        if (!end.pipe)
            return InvalidParameter;
        out = {end.pipe->messages, end.pipe->share == 2 ? 0u : end.pipe->share == 1 ? 1u : 2u, end.pipe->most, unsigned(end.pipe->ends.size()),
               end.pipe->quotas[0], waiting, end.pipe->quotas[1], end.pipe->quotas[1],
               end.state == PipeEnd::State::Connected && !end.peer ? 4u : unsigned(end.state), end.server};
        break;
    default:
        return InvalidInfoClass;
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(out.data());
    return Inform(a, std::vector<unsigned char>(bytes, bytes + out.size() * 4), unsigned(out.size() * 4));
}
unsigned Kernel::SetPipe(PipeEnd &end, const unsigned *a)
{
    unsigned words[2];
    if (!memory->Get(a[2], words))
        return AccessViolation;
    unsigned status = Success;
    if (a[4] == 23)    // FilePipeInformation
        end.by_message = words[0] & 1, end.no_wait = words[1] & 1;
    else if (a[4] == 30)    // FileCompletionInformation
    {
        end.completion = Get<Completion>(words[0], Kind::Completion, status);
        end.completion_key = words[1];
    }
    else
        return InvalidInfoClass;
    const unsigned result[2] = {status, 0};
    return status ? status : memory->Put(a[1], result) ? Success : AccessViolation;
}
void Kernel::CancelPipe(const Thread &thread, PipeEnd &end)
{
    const auto reads = end.reads;
    for (const auto &request : reads)
        if (request->thread == thread.id)
        {
            std::erase(end.reads, request);
            FinishRequest(end, *request, Cancelled, {}, 0);
        }
    if (const auto listen = end.listen; listen && listen->thread == thread.id)
    {
        end.listen = nullptr;
        FinishRequest(end, *listen, Cancelled, {}, 0);
    }
}
// ---------------------------------------------------------- completion ports
void Completion::Take(Thread &thread)
{
    thread.packet = packets.front();
    packets.pop_front();
}
unsigned Kernel::NtCreateIoCompletion(Thread &, const unsigned *a) { return Create(a[0], a[2], a[1], std::make_shared<Completion>()); }
unsigned Kernel::NtOpenIoCompletion(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Completion); }
unsigned Kernel::NtSetIoCompletion(Thread &, const unsigned *a)    // (port, key, context, status, bytes)
{
    unsigned status;
    const auto port = Get<Completion>(a[0], Kind::Completion, status);
    if (!port)
        return status;
    port->packets.push_back({a[1], a[2], a[3], a[4]});
    Wake();
    return Success;
}
unsigned Kernel::NtRemoveIoCompletion(Thread &thread, const unsigned *a)    // (port, key, context, status block, timeout)
{
    unsigned status;
    const auto port = Get<Completion>(a[0], Kind::Completion, status);
    if (!port)
        return status;
    const unsigned key = a[1], context = a[2], block = a[3];
    return WaitThen(thread, {port}, a[4], [=, this, &thread](unsigned result) -> unsigned {
        if (result)
            return result;
        const unsigned answer[2] = {thread.packet[2], thread.packet[3]};
        return memory->Put(key, thread.packet[0]) && memory->Put(context, thread.packet[1]) && memory->Put(block, answer) ? Success
                                                                                                                         : AccessViolation;
    });
}
// -------------------------------------------------------------------- timers
unsigned Kernel::NtCreateTimer(Thread &, const unsigned *a)    // (out, access, attributes, type)
{
    const auto timer = std::make_shared<UserTimer>();
    timer->manual = !a[3];    // NotificationTimer
    user_timers.push_back(timer);
    Kick();
    return Create(a[0], a[2], a[1], timer);
}
unsigned Kernel::NtOpenTimer(Thread &, const unsigned *a) { return Open(a[0], a[2], a[1], Kind::Timer); }
unsigned Kernel::NtSetTimer(Thread &thread, const unsigned *a)
{
    // (timer, due, apc, context, resume, period, before)
    unsigned status;
    const auto timer = Get<UserTimer>(a[0], Kind::Timer, status);
    long long due;
    if (!timer)
        return status;
    if (!memory->Get(a[1], due))
        return AccessViolation;
    if (a[6] && !memory->Put(a[6], (unsigned char)timer->set))
        return AccessViolation;
    const long long left = TimeLeft(due);
    timer->set = false;
    timer->due = left > (1ll << 62) ? 0 : InterruptTime() + (unsigned long long)std::max(left, 0ll);
    timer->period = a[5];
    timer->thread = a[2] ? thread.id : 0;
    timer->apc = {a[2], a[3], 0, 0};
    Wake();
    return Success;
}
unsigned Kernel::NtCancelTimer(Thread &, const unsigned *a)    // (timer, state)
{
    unsigned status;
    const auto timer = Get<UserTimer>(a[0], Kind::Timer, status);
    if (!timer)
        return status;
    timer->due = 0;
    return !a[1] || memory->Put(a[1], (unsigned char)timer->set) ? Success : AccessViolation;
}
unsigned Kernel::NtQueryTimer(Thread &, const unsigned *a)    // (timer, class, out, bytes, returned)
{
    unsigned status;
    const auto timer = Get<UserTimer>(a[0], Kind::Timer, status);
    if (!timer)
        return status;
    if (a[3] < 16)
        return InfoLengthMismatch;
    const auto time = InterruptTime();
    const long long out[2] = {timer->due > time ? (long long)(timer->due - time) : 0, timer->set};
    return memory->Put(a[2], out) && (!a[4] || memory->Put(a[4], 16u)) ? Success : AccessViolation;
}
unsigned long long Kernel::RunUserTimers()
{
    const auto time = InterruptTime();
    unsigned long long next = RunPictures();
    for (size_t i = 0; i < user_timers.size();)
    {
        const auto timer = user_timers[i].lock();
        if (!timer)
        {
            user_timers.erase(user_timers.begin() + i);
            continue;
        }
        ++i;
        if (timer->due && timer->due <= time)
        {
            timer->set = true;
            timer->due = timer->period ? time + timer->period * 10000ull : 0;
            if (const auto thread = timer->thread ? ThreadById(timer->thread) : nullptr)
            {
                // The routine gets its context and the time, low and high.
                const auto when = SystemTime();
                thread->apcs.push_back({timer->apc.routine, timer->apc.context, unsigned(when), unsigned(when >> 32)});
            }
        }
        if (timer->due)
            next = std::min(next, timer->due);
    }
    return next;
}
// ------------------------------------------------------------------ security
unsigned Kernel::SecurityControl(unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size, unsigned &returned)
{
    std::random_device random;
    std::vector<unsigned char> bytes(out_size);
    switch (code)
    {
    case 0x398000:    // IOCTL_KSEC_REGISTER_LSA_PROCESS: who LSASS is, for the security of the kernel's own programs
        return Success;
    case 0x390004:    // IOCTL_KSEC_RNG, and with a new key
    case 0x390008:
        for (auto &byte : bytes)
            byte = (unsigned char)random();
        break;
    // RtlEncryptMemory and RtlDecryptMemory: for this process, for all, for
    // this logon. They keep a secret out of a dump of the memory for as long
    // as the system runs; a mask does as much here, where the host sees all.
    case 0x39000e:
    case 0x390012:
    case 0x390016:
    case 0x39001a:
    case 0x39001e:
    case 0x390022:
        if (out_size % 8 || in_size < out_size)
            return InvalidParameter;
        if (!memory->Read(in, bytes.data(), out_size))
            return AccessViolation;
        while (!memory_key[0])
            for (auto &word : memory_key)
                word = random();
        for (unsigned i = 0; i < out_size; ++i)
            bytes[i] ^= (unsigned char)(memory_key[i / 4 % 8] >> i % 4 * 8);
        break;
    default:
        Log(Format("KsecDD is asked %x, which is not there yet", code));
        return InvalidDeviceRequest;
    }
    returned = out_size;
    return memory->Write(out, bytes.data(), out_size) ? Success : AccessViolation;
}
unsigned Kernel::NtQuerySecurityObject(Thread &thread, const unsigned *a)    // (object, what, out, bytes, needed)
{
    // Everything belongs to the system, and everybody may do everything.
    if (!Referenced(thread, a[0]))
        return InvalidHandle;
    static const unsigned char system_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
    static const unsigned char access[] = {2, 0, 28, 0, 1, 0, 0, 0, 0, 0, 20, 0, 0xff, 1, 0x1f, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    std::vector<unsigned char> out(20);
    out[0] = 1;
    out[3] = 0x80;    // SE_SELF_RELATIVE
    auto add = [&](unsigned offset, const unsigned char *bytes, size_t count) {
        const unsigned at = unsigned(out.size());
        memcpy(out.data() + offset, &at, 4);
        out.insert(out.end(), bytes, bytes + count);
    };
    if (a[1] & 1)
        add(4, system_sid, sizeof system_sid);
    if (a[1] & 2)
        add(8, system_sid, sizeof system_sid);
    if (a[1] & 4)
    {
        out[2] |= 4;    // SE_DACL_PRESENT
        add(16, access, sizeof access);
    }
    if (a[4] && !memory->Put(a[4], unsigned(out.size())))
        return AccessViolation;
    if (a[3] < out.size())
        return BufferTooSmall;
    return memory->Write(a[2], out.data(), unsigned(out.size())) ? Success : AccessViolation;
}
} // namespace Nt
