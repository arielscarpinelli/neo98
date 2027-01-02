// SPDX-License-Identifier: GPL-2.0-or-later
// The network: what AFD.SYS and TCPIP.SYS answer, over the sockets of the host
// (src/net_host.h). WS2_32.DLL and MSWSOCK.DLL above it are the original ones.
//
// What Windows listens on is reached from this host only, unless the host's
// policy names another address (Sockets::ListenAddress): this is a Windows
// nobody mends any more. So a datagram socket has two of the host. One is
// bound to the address of the policy; the other one talks to the network and
// is made with the first datagram that goes there.
#include "nt_kernel.h"
#include "../net_host.h"
#include <algorithm>
#include <cstring>
namespace NetHost
{
static Sockets *installed = nullptr;
Sockets *Current() { return installed; }
void Install(Sockets *sockets) { installed = sockets; }
} // namespace NetHost
namespace Nt
{
enum : unsigned    // what AFD calls its events
{
    CanReceive = 1, CanReceiveUrgent = 2, CanSend = 4, PeerClosed = 8, Aborted = 0x10, ClosedHere = 0x20, IsConnected = 0x40,
    CanAccept = 0x80, ConnectFailed = 0x100
};
enum : unsigned
{
    NotReady = 0xc00000a3, NotConnected = 0xc0000140, NoResources = 0xc000009a, WasCancelled = 0xc0000120, PortInUse = 0xc000020a
};
static constexpr unsigned Loopback = 0x7f000001, NameServer = 0x0a000203;    // 10.0.2.3: the resolver of the host
struct Address
{
    unsigned host = 0, port = 0;
};
struct Arrived
{
    Address from;
    std::vector<unsigned char> bytes;
};
struct Endpoint : KernelObject
{
    using KernelObject::KernelObject;
    ~Endpoint() override
    {
        for (const int one : {id, outside})
            if (one >= 0)
                NetHost::Current()->Close(one);
    }
    enum class State { Open, Bound, Listening, Connecting, Connected, Failed } state = State::Open;
    bool stream = false, no_wait = false, peer_closed = false, aborted = false;
    unsigned failure = 0;        // why it is not connected
    int id = -1, outside = -1;
    Address local, peer;
    std::vector<unsigned char> context;    // what MSWSOCK keeps here
    std::deque<std::shared_ptr<NetRequest>> receives, sends, accepts, forever;
    std::shared_ptr<NetRequest> connect;
    struct Waiting { int id; Address from; };
    std::map<unsigned, Waiting> accepted;    // told to the listener, and not taken yet
    unsigned next = 1;
    std::deque<Arrived> inbox;               // answers of the name server
    std::deque<std::pair<int, std::vector<unsigned char>>> questions;
    std::shared_ptr<Event> event;            // of WSAEventSelect
    unsigned wanted = 0, told = 0, happened = 0;
    std::shared_ptr<Completion> completion;
    unsigned completion_key = 0;
    bool Signaled(const Thread &) const override { return true; }
};
struct NetRequest : PipeRequest
{
    struct Piece { unsigned at, bytes; };
    std::vector<Piece> pieces;
    std::vector<unsigned char> data;    // still to send
    unsigned sent = 0, flags = 0, from = 0, from_bytes = 0;
    bool whole = false;    // as many bytes as fit (MSG_WAITALL)
    std::shared_ptr<Endpoint> self;     // the one it was asked of; for connects and polls through a helper
    struct Look { std::weak_ptr<Endpoint> end; unsigned handle, events; };
    std::vector<Look> looks;
    unsigned long long deadline = 0;
};
struct Echo    // what PING.EXE sends, and waits for
{
    ~Echo()
    {
        if (id >= 0)
            NetHost::Current()->Close(id);
    }
    std::shared_ptr<NetRequest> request;
    int id = -1;
    unsigned address = 0, number = 0;
    unsigned long long start = 0, end = 0;
};
static unsigned StatusOf(int error)
{
    switch (-error)
    {
    case NetHost::Ok: return Success;
    case NetHost::WouldBlock: case NetHost::InProgress: case NetHost::Already: return NotReady;
    case NetHost::NotConnected: return NotConnected;
    case NetHost::IsConnected: return 0xc000023b;           // STATUS_CONNECTION_ACTIVE
    case NetHost::ConnectionRefused: return 0xc0000236;
    case NetHost::ConnectionReset: return 0xc000020d;
    case NetHost::ConnectionAborted: case NetHost::Shutdown: return 0xc0000241;
    case NetHost::TimedOut: return 0xc00000b5;
    case NetHost::NetworkUnreachable: return 0xc000023c;
    case NetHost::HostUnreachable: return 0xc000023d;
    case NetHost::AddressInUse: return PortInUse;
    case NetHost::AddressNotAvailable: return 0xc0000141;    // STATUS_INVALID_ADDRESS
    case NetHost::Access: return AccessDenied;
    case NetHost::Invalid: return InvalidParameter;
    case NetHost::MessageSize: return 0xc0000206;            // STATUS_INVALID_BUFFER_SIZE
    case NetHost::NoBuffers: return NoResources;
    case NetHost::NotSupported: return NotSupported;
    default: return Unsuccessful;
    }
}
static unsigned Swap(unsigned v) { return __builtin_bswap32(v); }
static void PutAddress(unsigned char *out, const Address &address)    // a sockaddr_in
{
    memset(out, 0, 16);
    out[0] = 2, out[2] = (unsigned char)(address.port >> 8), out[3] = (unsigned char)address.port;
    const unsigned host = Swap(address.host);
    memcpy(out + 4, &host, 4);
}
static Address GetAddress(const unsigned char *in)
{
    unsigned host;
    memcpy(&host, in + 4, 4);
    return {Swap(host), unsigned(in[2] << 8 | in[3])};
}
// The card of the guest: that of the host by which its traffic leaves.
static bool Card(NetHost::Interface &card)
{
    NetHost::Interface list[32];
    const unsigned count = NetHost::Current()->Interfaces(list, 32);
    for (const bool routed : {true, false})
        for (unsigned i = 0; i < count; ++i)
            if (!list[i].loopback && list[i].address && (!routed || list[i].gateway))
                return card = list[i], true;
    return false;
}
// A TRANSPORT_ADDRESS: how many, then length, family and what follows the
// family in a sockaddr.
bool Kernel::ReadAddress(unsigned at, unsigned &host, unsigned &port)
{
    unsigned char bytes[22];
    if (!memory->Get(at, bytes) || bytes[6] != 2)
        return false;
    const Address address = GetAddress(bytes + 6);
    host = address.host, port = address.port;
    return true;
}
static std::vector<unsigned char> TransportAddress(const Address &address)
{
    std::vector<unsigned char> bytes(22);
    bytes[0] = 1, bytes[4] = 14;
    PutAddress(&bytes[6], address);
    return bytes;
}
unsigned Kernel::OpenNetwork(const std::u16string &name, const unsigned *a)
{
    // name: folded, with its links followed; a: as NtCreateFile has it
    if (!NetHost::Current())
        return ObjectNameNotFound;
    ObjectRef made;
    if (name.starts_with(u"\\DEVICE\\AFD"))
    {
        const auto end = std::make_shared<Endpoint>(types["File"]);
        end->name = u"\\Device\\Afd";
        // FILE_FULL_EA_INFORMATION of the name AfdOpenPacketXX: flags, group,
        // and the device of the protocol.
        unsigned char head[8];
        if (a && a[9] && a[10] > 24 && memory->Get(a[9], head))
        {
            unsigned packet[3];
            const unsigned at = a[9] + 8 + head[5] + 1;
            if (!memory->Get(at, packet) || packet[2] > 512)
                return InvalidParameter;
            std::u16string protocol(packet[2] / 2, 0);
            if (!memory->Read(at + 12, protocol.data(), packet[2] & ~1u))
                return AccessViolation;
            while (!protocol.empty() && !protocol.back())
                protocol.pop_back();
            protocol = DeviceName(protocol);
            end->stream = protocol == u"\\DEVICE\\TCP";
            if (!end->stream && protocol != u"\\DEVICE\\UDP")
            {
                Log("no sockets for the protocol " + std::string(protocol.begin(), protocol.end()));
                return ObjectNameNotFound;
            }
            if ((end->id = NetHost::Current()->Open(end->stream)) < 0)
                return StatusOf(end->id);
            std::erase_if(endpoints, [](const auto &one) { return one.expired(); });
            endpoints.push_back(end);
        }
        made = end;
    }
    else
    {
        made = std::make_shared<KernelObject>(types["File"]);
        made->name = name == u"\\DEVICE\\IP" ? u"\\Device\\Ip" : name.starts_with(u"\\DEVICE\\{") ? u"\\Device\\Card" : u"\\Device\\Tcp";
    }
    const unsigned opened[2] = {Success, 1};
    return memory->Put(a[3], opened) && memory->Put(a[0], NewHandle(made, a[1])) ? Success : AccessViolation;
}
// ------------------------------------------------------------------- requests
std::shared_ptr<NetRequest> Kernel::NewNetRequest(Thread &thread, const unsigned *a)
{
    const auto request = std::make_shared<NetRequest>();
    Prepare(*request, thread, a, a[8], a[9]);
    return request;
}
void Kernel::FinishNet(Endpoint &end, NetRequest &request, unsigned status, unsigned count, const std::vector<unsigned char> &bytes)
{
    CompleteRequest(request, status, bytes, count, end.completion, end.completion_key);
}
bool Kernel::Scatter(NetRequest &request, const std::vector<unsigned char> &bytes, const unsigned char *from)
{
    Process *const before = now;
    const bool was = memory->kernel;
    Enter(request.process);
    memory->kernel = true;
    bool good = true;
    size_t at = 0;
    for (auto &piece : request.pieces)
    {
        const unsigned part = unsigned(std::min<size_t>(piece.bytes, bytes.size() - at));
        good &= !part || memory->Write(piece.at, bytes.data() + at, part);
        piece.at += part, piece.bytes -= part, at += part;
    }
    if (from && request.from)
    {
        unsigned room = 0;
        good &= memory->Get(request.from_bytes, room) && memory->Write(request.from, from, std::min(room, 16u)) && memory->Put(request.from_bytes, 16u);
    }
    Enter(before);
    memory->kernel = was;
    return good;
}
bool Kernel::ReadPieces(NetRequest &request, unsigned at, unsigned count)
{
    if (count > 1024)
        return false;
    request.pieces.resize(count);
    for (auto &piece : request.pieces)    // WSABUF: how many, and where
    {
        unsigned words[2];
        if (!memory->Get(at, words))
            return false;
        piece = {words[1], words[0]};
        at += 8;
    }
    return true;
}
bool Kernel::Gather(NetRequest &request)
{
    for (const auto &piece : request.pieces)
    {
        const size_t at = request.data.size();
        if (piece.bytes > 64u << 20)
            return false;
        request.data.resize(at + piece.bytes);
        if (piece.bytes && !memory->Read(piece.at, &request.data[at], piece.bytes))
            return false;
    }
    return true;
}
// ------------------------------------------------------------------ addresses
// Where the host finds what the guest listens on. Ports below 1024 are not
// always to be had there, and another program may have one.
static Address Route(const std::vector<std::weak_ptr<Endpoint>> &endpoints, const Address &to, bool stream)
{
    NetHost::Interface card;
    if (to.host >> 24 != 127 && !(Card(card) && card.address == to.host))
        return to;
    for (const auto &weak : endpoints)
        if (const auto end = weak.lock())
            if (end->stream == stream && end->local.port == to.port && end->state == (stream ? Endpoint::State::Listening : Endpoint::State::Bound))
            {
                Address real;
                if (!NetHost::Current()->Name(end->id, false, real.host, real.port))
                    return {real.host ? real.host : Loopback, real.port};
            }
    return to;
}
static unsigned BindHere(Endpoint &end, const Address &wanted)    // as the policy has it, on another port if need be
{
    auto &host = *NetHost::Current();
    const unsigned address = host.ListenAddress(wanted.host);
    int error = host.Bind(end.id, address, wanted.port);
    if ((error == -NetHost::Access || error == -NetHost::AddressInUse) && wanted.port)
        error = host.Bind(end.id, address, 0);
    return StatusOf(error);
}
unsigned Kernel::BindSocket(Endpoint &end, unsigned address, unsigned port)
{
    auto &host = *NetHost::Current();
    if (end.state != Endpoint::State::Open)
        return InvalidParameter;
    NetHost::Interface card;
    if (address && address >> 24 != 127 && !(Card(card) && card.address == address))
        return 0xc0000141;
    if (port)
        for (const auto &weak : endpoints)
            if (const auto other = weak.lock())
                if (other.get() != &end && other->stream == end.stream && other->local.port == port && other->state != Endpoint::State::Connected)
                    return PortInUse;
    end.local = {address, port};
    unsigned real = 0;
    if (end.stream)
    {
        // Whether it will listen or connect is not known yet. Until then the
        // port of the host stands for it, and nobody can connect to it.
        int error = host.Bind(end.id, address >> 24 == 127 ? address : 0, port);
        if (error == -NetHost::Access || error == -NetHost::AddressInUse)
            error = 0;    // Listen looks for another one
        if (error)
            return StatusOf(error);
    }
    else if (const unsigned status = BindHere(end, end.local))
        return status;
    if (!port)
        host.Name(end.id, false, real, end.local.port);
    end.state = Endpoint::State::Bound;
    return Success;
}
// ---------------------------------------------------------------- name server
// A question that goes to NameServer is answered by the resolver of the host,
// with its hosts file and its private networks.
static std::vector<unsigned char> NameAnswer(const std::vector<unsigned char> &question, unsigned code, const unsigned *addresses, unsigned count,
                                             const char *name)
{
    size_t at = 12;
    while (at < question.size() && question[at])
        at += question[at] + 1u;
    std::vector<unsigned char> out(question.begin(), question.begin() + long(at + 5));
    out[2] = (unsigned char)(0x80 | (out[2] & 0x79)), out[3] = (unsigned char)(0x80 | code);
    std::fill(&out[6], &out[12], 0);
    auto record = [&](unsigned char type, const std::vector<unsigned char> &data) {
        const unsigned char head[12] = {0xc0, 12, 0, type, 0, 1, 0, 0, 0, 60, (unsigned char)(data.size() >> 8), (unsigned char)data.size()};
        if (out.size() + sizeof head + data.size() > 512)
            return;
        out.insert(out.end(), head, head + sizeof head);
        out.insert(out.end(), data.begin(), data.end());
        ++out[7];
    };
    for (unsigned i = 0; i < count; ++i)
        record(1, {(unsigned char)(addresses[i] >> 24), (unsigned char)(addresses[i] >> 16), (unsigned char)(addresses[i] >> 8), (unsigned char)addresses[i]});
    if (name)
    {
        std::vector<unsigned char> labels;
        for (std::string_view rest = name; !rest.empty();)
        {
            const size_t end = std::min(rest.find('.'), rest.size());
            if (!end || end > 63)
                break;
            labels.push_back((unsigned char)end);
            labels.insert(labels.end(), rest.begin(), rest.begin() + long(end));
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
        labels.push_back(0);
        record(12, labels);
    }
    return out;
}
static void AskNames(Endpoint &end, const std::vector<unsigned char> &question)
{
    // One question, its name in labels. Anything else is lost on the way.
    auto &host = *NetHost::Current();
    if (question.size() < 17 || question[4] || question[5] != 1 || !host.Online())
        return;
    std::string name;
    size_t at = 12;
    while (at < question.size() && question[at])
    {
        const size_t length = question[at++];
        if (length > 63 || at + length > question.size())
            return;
        name += (name.empty() ? "" : ".") + std::string(question.begin() + long(at), question.begin() + long(at + length));
        at += length;
    }
    if (at + 5 > question.size())
        return;
    const unsigned type = question[at + 1] << 8 | question[at + 2];
    unsigned part[4];
    char rest = 0;
    int ticket;
    if (type == 1)
        ticket = host.Query(name.c_str(), 0);
    else if (type == 12 && sscanf(name.c_str(), "%u.%u.%u.%u.in-addr.arp%c", &part[3], &part[2], &part[1], &part[0], &rest) == 5)
        ticket = host.Query(nullptr, part[0] << 24 | (part[1] & 255) << 16 | (part[2] & 255) << 8 | (part[3] & 255));
    else
    {
        // No such record, though the name may exist.
        end.inbox.push_back({{NameServer, 53}, NameAnswer(question, 0, nullptr, 0, nullptr)});
        return;
    }
    if (ticket < 0)
        end.inbox.push_back({{NameServer, 53}, NameAnswer(question, 2, nullptr, 0, nullptr)});
    else
        end.questions.push_back({ticket, question});
}
static void TakeAnswers(Endpoint &end)
{
    std::erase_if(end.questions, [&](const auto &open) {
        unsigned addresses[16], count = 0;
        char text[256] = "";
        const int got = NetHost::Current()->Answer(open.first, addresses, 16, count, text, sizeof text);
        if (!got)
            return false;
        const auto &question = open.second;
        size_t at = 12;
        while (question[at])
            at += question[at] + 1u;
        const bool forward = question[at + 2] == 1;
        end.inbox.push_back({{NameServer, 53}, NameAnswer(question, got < 0 ? 3 : 0, addresses, got > 0 && forward ? count : 0, got > 0 && !forward ? text : nullptr)});
        return true;
    });
}
// ---------------------------------------------------------------- what happens
static void CheckConnect(Endpoint &end)
{
    if (end.state != Endpoint::State::Connecting)
        return;
    const unsigned bits = NetHost::Current()->Poll(end.id);
    if (!(bits & (NetHost::Writable | NetHost::Failed | NetHost::HungUp)))
        return;
    int error = 0;
    NetHost::Current()->GetOption(end.id, NetHost::PendingError, error);
    if (!error && bits & (NetHost::Failed | NetHost::HungUp) && !(bits & NetHost::Writable))
        error = NetHost::ConnectionRefused;
    end.failure = StatusOf(-error);
    end.state = error ? Endpoint::State::Failed : Endpoint::State::Connected;
    if (!error)
        NetHost::Current()->Name(end.id, false, end.local.host, end.local.port);
}
static unsigned EventsOf(Endpoint &end)
{
    auto &host = *NetHost::Current();
    CheckConnect(end);
    if (end.state == Endpoint::State::Connecting || (end.stream && end.state < Endpoint::State::Listening))
        return 0;
    if (end.state == Endpoint::State::Failed)
        return ConnectFailed;
    const unsigned bits = host.Poll(end.id);
    if (end.state == Endpoint::State::Listening)
        return bits & NetHost::Readable ? CanAccept : 0u;
    if (!end.stream)
    {
        const bool there = !end.inbox.empty() || bits & NetHost::Readable || (end.outside >= 0 && host.Poll(end.outside) & NetHost::Readable);
        return CanSend | (there ? CanReceive : 0u);
    }
    unsigned events = IsConnected;
    if (bits & NetHost::Writable)
        events |= CanSend;
    if (bits & NetHost::Exception)
        events |= CanReceiveUrgent;
    if (bits & NetHost::Readable && !end.aborted)
    {
        char one;
        const int got = host.Receive(end.id, &one, 1, NetHost::ReceivePeek, nullptr, nullptr);
        if (got > 0)
            events |= CanReceive;
        else if (!got)
            end.peer_closed = true;
        else if (got != -NetHost::WouldBlock)
            end.aborted = true;
    }
    return events | (end.peer_closed ? PeerClosed : 0u) | (end.aborted ? Aborted : 0u);
}
// Tries to do what was asked; true when it is done, for better or worse.
bool Kernel::TryReceive(Endpoint &end, NetRequest &request)
{
    auto &host = *NetHost::Current();
    unsigned room = 0;
    for (const auto &piece : request.pieces)
        room += piece.bytes;
    std::vector<unsigned char> bytes(end.stream ? std::min(room, 1u << 20) : 65536);
    const int flags = (request.flags & 0x80 ? NetHost::ReceivePeek : 0) | (request.flags & 0x40 ? NetHost::ReceiveOutOfBand : 0);
    Address from;
    int got = -NetHost::WouldBlock;
    if (!end.stream)
    {
        TakeAnswers(end);
        if (!end.inbox.empty())
        {
            from = end.inbox.front().from;
            bytes = end.inbox.front().bytes;
            got = int(bytes.size());
            if (!(flags & NetHost::ReceivePeek))
                end.inbox.pop_front();
        }
        for (const int one : {end.id, end.outside})
            if (got < 0 && one >= 0)
                // A port that did not answer earlier is no business of a receive.
                if ((got = host.Receive(one, bytes.data(), unsigned(bytes.size()), flags, &from.host, &from.port)) < 0 && got != -NetHost::WouldBlock)
                    got = host.Receive(one, bytes.data(), unsigned(bytes.size()), flags, &from.host, &from.port);
    }
    else if (end.peer_closed && !(host.Poll(end.id) & NetHost::Readable))
        got = 0;
    else
        got = host.Receive(end.id, bytes.data(), unsigned(bytes.size()), flags, nullptr, nullptr);
    if (got == -NetHost::WouldBlock)
        return false;
    end.told &= ~(CanReceive | CanReceiveUrgent);
    if (got < 0)
    {
        end.aborted |= end.stream;
        FinishNet(end, request, StatusOf(got), 0);
        return true;
    }
    bytes.resize(size_t(got));
    unsigned char address[16];
    PutAddress(address, from);
    const bool cut = bytes.size() > room;
    if (cut)
        bytes.resize(room);
    if (!Scatter(request, bytes, end.stream ? nullptr : address))
    {
        FinishNet(end, request, AccessViolation, 0);
        return true;
    }
    request.sent += unsigned(bytes.size());
    if (request.whole && got && bytes.size() < room)
        return TryReceive(end, request);
    FinishNet(end, request, cut ? BufferOverflow : Success, request.sent);
    return true;
}
bool Kernel::TrySend(Endpoint &end, NetRequest &request)
{
    while (!request.data.empty())
    {
        const int sent = NetHost::Current()->Send(end.id, request.data.data(), unsigned(request.data.size()), request.flags & 0x20 ? NetHost::SendOutOfBand : 0);
        if (sent == -NetHost::WouldBlock || sent == -NetHost::NoBuffers)
        {
            end.told &= ~CanSend;
            return false;
        }
        if (sent < 0)
        {
            end.aborted = true;
            FinishNet(end, request, StatusOf(sent), request.sent);
            return true;
        }
        request.sent += unsigned(sent);
        request.data.erase(request.data.begin(), request.data.begin() + sent);
    }
    FinishNet(end, request, Success, request.sent);
    return true;
}
bool Kernel::TryAccept(Endpoint &end, NetRequest &request)
{
    Address from;
    const int made = NetHost::Current()->Accept(end.id, from.host, from.port);
    if (made < 0)
        return false;
    end.told &= ~CanAccept;
    const unsigned number = end.next++;
    end.accepted[number] = {made, from};
    std::vector<unsigned char> out(4);
    memcpy(out.data(), &number, 4);
    const auto address = TransportAddress(from);
    out.insert(out.end(), address.begin(), address.end());
    out.resize(std::min<size_t>(out.size(), request.bytes));
    FinishNet(end, request, Success, unsigned(out.size()), out);
    return true;
}
bool Kernel::TryPoll(NetRequest &request)
{
    unsigned head[4] = {}, found = 0;
    std::vector<unsigned char> out(16);
    for (const auto &look : request.looks)
    {
        const auto end = look.end.lock();
        unsigned events = end ? EventsOf(*end) : unsigned(ClosedHere);
        if (events & CanAccept)    // select asks a listener whether it can be read
            events |= CanReceive;
        events &= (look.events | (look.events & CanReceive ? PeerClosed | Aborted : 0u));
        if (!events)
            continue;
        const unsigned entry[3] = {look.handle, events, events & ConnectFailed ? end->failure : 0};
        const auto *bytes = reinterpret_cast<const unsigned char *>(entry);
        out.insert(out.end(), bytes, bytes + sizeof entry);
        ++found;
    }
    if (!found && InterruptTime() < request.deadline)
        return false;
    head[2] = found;
    memcpy(out.data(), head, sizeof head);
    FinishNet(*request.self, request, found ? unsigned(Success) : unsigned(Timeout), unsigned(out.size()), out);
    return true;
}
// Looks what the host has for us. True while somebody waits for something.
bool Kernel::PollNetwork()
{
    bool busy = false, told = false;
    for (size_t i = 0; i < endpoints.size(); ++i)
    {
        const auto end = endpoints[i].lock();
        if (!end)
            continue;
        CheckConnect(*end);
        if (end->connect && end->state != Endpoint::State::Connecting)
        {
            const auto request = std::move(end->connect);
            end->connect = nullptr;
            FinishNet(*request->self, *request, end->failure, 0);
        }
        while (!end->receives.empty() && TryReceive(*end, *end->receives.front()))
            end->receives.pop_front();
        while (!end->sends.empty() && TrySend(*end, *end->sends.front()))
            end->sends.pop_front();
        while (!end->accepts.empty() && TryAccept(*end, *end->accepts.front()))
            end->accepts.pop_front();
        TakeAnswers(*end);
        if (end->event)
        {
            const unsigned fresh = EventsOf(*end) & end->wanted & ~end->told;
            end->told |= fresh, end->happened |= fresh;
            if (fresh)
                end->event->Set(true), told = true;
        }
        busy |= end->event || end->connect || !end->receives.empty() || !end->sends.empty() || !end->accepts.empty() || !end->questions.empty();
    }
    std::erase_if(polls, [this](const auto &request) { return TryPoll(*request); });
    std::erase_if(echoes, [this](const auto &echo) { return TryEcho(*echo); });
    if (told)
        Wake();
    return busy || !polls.empty() || !echoes.empty();
}
// Everything PollNetwork would find, as sockets the host watches. False where
// only looking again helps: the resolver of the host has no socket.
bool Kernel::WatchNetwork(unsigned long long &next)
{
    std::vector<NetHost::Sockets::Watched> list;
    bool whole = true;
    auto add = [&](const Endpoint &end, unsigned bits) {
        if (!bits)
            return;
        list.push_back({end.id, bits});
        if (end.outside >= 0)
            list.push_back({end.outside, bits});
    };
    auto bits_of = [](const Endpoint &end, unsigned events) {
        if (end.state == Endpoint::State::Connecting)
            return unsigned(NetHost::Writable);
        if (end.stream && end.state < Endpoint::State::Listening)
            return 0u;
        return (events & (CanReceive | CanReceiveUrgent | PeerClosed | Aborted | CanAccept) ? NetHost::Readable : 0u) |
               (events & (CanSend | IsConnected | ConnectFailed) ? NetHost::Writable : 0u);
    };
    for (const auto &weak : endpoints)
        if (const auto end = weak.lock())
        {
            whole &= end->questions.empty();
            add(*end, (end->receives.empty() && end->accepts.empty() ? 0u : NetHost::Readable) |
                          (end->sends.empty() && !end->connect ? 0u : NetHost::Writable) |
                          (end->event ? bits_of(*end, end->wanted & ~end->told) : 0u));
        }
    for (const auto &request : polls)
    {
        next = std::min(next, request->deadline);
        for (const auto &look : request->looks)
            if (const auto end = look.end.lock())
                add(*end, bits_of(*end, look.events));
    }
    for (const auto &echo : echoes)
    {
        next = std::min(next, echo->end);
        list.push_back({echo->id, NetHost::Readable});
    }
    return whole && NetHost::Current()->Watch(list.data(), unsigned(list.size()));
}
void Kernel::CancelNetwork(const Thread *thread, KernelObject &object)
{
    const auto end = dynamic_cast<Endpoint *>(&object);
    if (!end)
        return;
    auto cancel = [&](const std::shared_ptr<NetRequest> &request) {
        if (thread && request->thread != thread->id)
            return false;
        FinishNet(*end, *request, WasCancelled, 0);
        return true;
    };
    for (auto *queue : {&end->receives, &end->sends, &end->accepts, &end->forever})
        std::erase_if(*queue, cancel);
    if (end->connect && cancel(end->connect))
        end->connect = nullptr;
    std::erase_if(polls, [&](const auto &request) { return request->self.get() == end && cancel(request); });
}
// Nobody is left to tell.
void Kernel::LeaveNetwork(const Process &process)
{
    auto gone = [&](const std::shared_ptr<NetRequest> &request) { return request->process == &process; };
    std::erase_if(polls, gone);
    std::erase_if(echoes, [&](const auto &echo) { return gone(echo->request); });
    for (const auto &weak : endpoints)
        if (const auto end = weak.lock())
        {
            for (auto *queue : {&end->receives, &end->sends, &end->accepts, &end->forever})
                std::erase_if(*queue, gone);
            if (end->connect && gone(end->connect))
                end->connect = nullptr;
        }
}
unsigned Kernel::TransferSocket(Thread &thread, KernelObject &object, const unsigned *a, bool write)
{
    // ReadFile and WriteFile: (file, event, apc, context, status block, buffer, bytes)
    auto &end = static_cast<Endpoint &>(object);
    if (end.id < 0 || (end.stream && end.state != Endpoint::State::Connected))
        return NotConnected;
    const unsigned words[10] = {a[0], a[1], a[2], a[3], a[4]};
    const auto request = NewNetRequest(thread, words);
    request->pieces = {{a[5], a[6]}};
    if (write && !Gather(*request))
        return AccessViolation;
    if (write && !end.stream)
        return SendDatagram(end, *request, end.peer.host, end.peer.port);
    auto &queue = write ? end.sends : end.receives;
    if (queue.empty() && (write ? TrySend(end, *request) : TryReceive(end, *request)))
        return request->status;
    queue.push_back(request);
    return Pending;
}
bool Kernel::SetSocketCompletion(Object &object, std::shared_ptr<Completion> port, unsigned key)
{
    const auto end = dynamic_cast<Endpoint *>(&object);
    if (end)
        end->completion = std::move(port), end->completion_key = key;
    return end;
}
// ------------------------------------------------------------------- control
unsigned Kernel::NetworkControl(Thread &thread, const ObjectRef &object, const unsigned *a)
{
    // (file, event, apc, context, status block, code, in, bytes, out, bytes)
    auto &host = *NetHost::Current();
    auto answer = [&](unsigned status, const void *data = nullptr, unsigned bytes = 0) -> unsigned {
        const auto request = NewNetRequest(thread, a);
        const auto *from = static_cast<const unsigned char *>(data);
        std::vector<unsigned char> out(from, from + std::min(bytes, a[9]));
        if (bytes > a[9] && Good(status))
            status = BufferOverflow;
        const auto end = std::dynamic_pointer_cast<Endpoint>(object);
        if (int(status) < 0 && status != BufferOverflow)    // an error at once ends no request
            return memory->Put(a[4], std::array<unsigned, 2>{status, 0}) ? status : unsigned(AccessViolation);
        CompleteRequest(*request, status, out, unsigned(out.size()), end ? end->completion : nullptr, end ? end->completion_key : 0);
        return status;
    };
    unsigned words[16] = {};
    if (a[6] && a[7] && !memory->Read(a[6], words, std::min<unsigned>(a[7], sizeof words)))
        return AccessViolation;
    if (options.trace)
    {
        std::string text = Format("  network %x, %u in, %u out:", a[5], a[7], a[9]);
        for (unsigned i = 0; i < std::min<size_t>(a[7] / 4, std::size(words)); ++i)
            text += Format(" %x", words[i]);
        Log(text);
    }
    const auto end = std::dynamic_pointer_cast<Endpoint>(object);
    if (a[5] == 0x120000)
        return SendEcho(thread, a);
    if (object->name == u"\\Device\\Card")
    {
        std::vector<unsigned char> out;
        const unsigned status = CardControl(a[5], a[6], a[7], out);
        return answer(status, out.data(), unsigned(out.size()));
    }
    if (!end || a[5] >> 12 == 0x120 || a[5] >> 12 == 0x128)    // of TCPIP.SYS
    {
        std::vector<unsigned char> out;
        const unsigned status = ProtocolControl(end.get(), a[5], a[6], a[7], a[9], out);
        return answer(status, out.data(), unsigned(out.size()));
    }
    // What a full queue means: wait, or come again.
    auto queue = [&](std::deque<std::shared_ptr<NetRequest>> &requests, const std::shared_ptr<NetRequest> &request, bool overlapped, bool done) -> unsigned {
        if (done)
            return request->status;
        if (end->no_wait && !overlapped)
            return NotReady;
        requests.push_back(request);
        return Pending;
    };
    switch (a[5])
    {
    case 0x12003:    // bind: how to share, address
    {
        unsigned address, port;
        if (!ReadAddress(a[6] + 4, address, port))
            return answer(InvalidParameter);
        if (const unsigned status = BindSocket(*end, address, port))
            return answer(status);
        auto out = TransportAddress(end->local);
        out.insert(out.begin(), {1, 0, 0, 0});    // a count of users
        return answer(Success, out.data(), unsigned(out.size()));
    }
    case 0x12007:    // connect: with SAN, root, the socket if this is the helper, address
    {
        Address to;
        if (!ReadAddress(a[6] + 12, to.host, to.port))
            return answer(InvalidParameter);
        auto socket = end;
        if (end->id < 0)
            socket = std::dynamic_pointer_cast<Endpoint>(Referenced(thread, words[2]));
        if (!socket || socket->id < 0)
            return answer(InvalidHandle);
        socket->peer = to;
        if (!socket->stream)
        {
            socket->peer_closed = false;
            return answer(Success);
        }
        if (socket->state == Endpoint::State::Connected || socket->state == Endpoint::State::Listening)
            return answer(0xc000023b);
        if (socket->state == Endpoint::State::Failed)    // the host wants a new one for each try
        {
            host.Close(socket->id);
            if ((socket->id = host.Open(true)) < 0)
                return answer(StatusOf(socket->id));
        }
        if (!to.host)
            to.host = Loopback;
        const Address real = Route(endpoints, to, true);
        const int error = host.Connect(socket->id, real.host, real.port);
        socket->told &= ~(IsConnected | ConnectFailed | CanSend);
        socket->failure = 0;
        if (error && error != -NetHost::InProgress && error != -NetHost::WouldBlock)
        {
            socket->failure = StatusOf(error);
            socket->state = Endpoint::State::Failed;
            return answer(socket->failure);
        }
        socket->state = Endpoint::State::Connecting;
        const auto request = NewNetRequest(thread, a);
        request->self = end;
        socket->connect = request;
        PollNetwork();
        return request->done ? request->status : unsigned(Pending);
    }
    case 0x1200b:    // listen: with SAN, how many may wait
    {
        if (!end->stream || (end->state != Endpoint::State::Bound && end->state != Endpoint::State::Listening))
            return answer(InvalidParameter);
        if (end->state == Endpoint::State::Bound)
        {
            // From now on it is reachable, so it moves to the address of the policy.
            host.Close(end->id);
            if ((end->id = host.Open(true)) < 0)
                return answer(StatusOf(end->id));
            host.SetOption(end->id, NetHost::ReuseAddress, 1);
            if (const unsigned status = BindHere(*end, end->local))
                return answer(status);
        }
        const int error = host.Listen(end->id, int(words[1]));
        if (!error)
            end->state = Endpoint::State::Listening;
        return answer(StatusOf(error));
    }
    case 0x1200c: case 0x12090:    // wait for a connection
    {
        if (end->state != Endpoint::State::Listening)
            return answer(InvalidParameter);
        const auto request = NewNetRequest(thread, a);
        return queue(end->accepts, request, false, TryAccept(*end, *request));
    }
    case 0x12010:    // accept: with SAN, number, the socket it goes to
    {
        const auto into = std::dynamic_pointer_cast<Endpoint>(Referenced(thread, words[2]));
        const auto found = end->accepted.find(words[1]);
        if (!into || found == end->accepted.end())
            return answer(InvalidParameter);
        host.Close(into->id);
        into->id = found->second.id;
        into->peer = found->second.from;
        into->state = Endpoint::State::Connected;
        host.Name(into->id, false, into->local.host, into->local.port);
        into->local.port = end->local.port;    // the host may have another one
        end->accepted.erase(found);
        return answer(Success);
    }
    case 0x1208f:    // a connection is given back (1: refused)
        if (const auto found = end->accepted.find(words[0]); found != end->accepted.end())
        {
            if (!(words[1] & 0xff))
                Log("a connection that is given back to its queue is closed");
            host.Close(found->second.id);
            end->accepted.erase(found);
        }
        return answer(Success);
    case 0x12017: case 0x1201b:    // receive: buffers, count, flags of AFD and of TDI, and the sender
    {
        if (end->stream && end->state != Endpoint::State::Connected)
            return answer(NotConnected);
        const auto request = NewNetRequest(thread, a);
        if (!ReadPieces(*request, words[0], words[1]))
            return AccessViolation;
        request->flags = words[3];
        request->whole = end->stream && !(words[3] & 0x90) && !end->no_wait && words[3] & 0x4000;
        if (a[5] == 0x1201b)
            request->from = words[4], request->from_bytes = words[5];
        return queue(end->receives, request, words[2] & 2, end->receives.empty() && TryReceive(*end, *request));
    }
    case 0x1201f:    // send
    {
        const auto request = NewNetRequest(thread, a);
        if (!ReadPieces(*request, words[0], words[1]) || !Gather(*request))
            return AccessViolation;
        request->flags = words[3];
        if (!end->stream)
            return SendDatagram(*end, *request, end->peer.host, end->peer.port);
        if (end->state != Endpoint::State::Connected)
            return answer(NotConnected);
        const bool done = end->sends.empty() && TrySend(*end, *request);
        if (!done && end->no_wait && !(words[2] & 2) && request->sent)    // a part is a success too
        {
            FinishNet(*end, *request, Success, request->sent);
            return Success;
        }
        return queue(end->sends, request, words[2] & 2, done);
    }
    case 0x12023:    // send a datagram: buffers, count, flags, a TDI_REQUEST of 16 bytes, where its address is described
    {
        const auto request = NewNetRequest(thread, a);
        Address to;
        if (!ReadPieces(*request, words[0], words[1]) || !Gather(*request))
            return AccessViolation;
        if (!ReadAddress(words[13], to.host, to.port))
            return answer(InvalidParameter);
        return SendDatagram(*end, *request, to.host, to.port);
    }
    case 0x12024:    // select: how long, how many, alone, then handle, events, status of each
    {
        const auto request = NewNetRequest(thread, a);
        long long time;
        memcpy(&time, words, 8);
        if (words[2] > 4096)
            return InvalidParameter;
        for (unsigned i = 0; i < words[2]; ++i)
        {
            unsigned entry[3];
            if (!memory->Get(a[6] + 16 + i * 12, entry))
                return AccessViolation;
            const auto one = std::dynamic_pointer_cast<Endpoint>(Referenced(thread, entry[0]));
            if (!one)
                return answer(InvalidHandle);
            request->looks.push_back({one, entry[0], entry[1]});
        }
        const long long left = time == 0x7fffffffffffffffll ? time : std::max(0ll, TimeLeft(time));
        request->deadline = left == 0x7fffffffffffffffll ? ~0ull : InterruptTime() + (unsigned long long)left;
        request->self = end;
        if (TryPoll(*request))
            return request->status;
        polls.push_back(request);
        return Pending;
    }
    case 0x1202b:    // shut down: 1 sending, 2 receiving, 4 at once
        if (end->stream && end->state == Endpoint::State::Connected)
            host.Shutdown(end->id, words[0] & 4 || (words[0] & 3) == 3 ? 2 : words[0] & 1 ? 1 : 0);
        return answer(Success);
    case 0x1202f:    // its address, behind a count of users
    {
        Address local = end->local;
        if (end->stream && end->state == Endpoint::State::Connected)
            host.Name(end->id, false, local.host, local.port), local.port = end->local.port;
        auto out = TransportAddress(local);
        out.insert(out.begin(), {1, 0, 0, 0});
        return answer(Success, out.data(), unsigned(out.size()));
    }
    case 0x1203f:    // the other one's
    {
        if (!end->peer.port)
            return answer(NotConnected);
        const auto out = TransportAddress(end->peer);
        return answer(Success, out.data(), unsigned(out.size()));
    }
    case 0x12033:    // how much there is to read, urgent or not
    {
        unsigned out[2] = {end->inbox.empty() ? unsigned(std::max(0, host.Pending(end->id))) : unsigned(end->inbox.front().bytes.size()), 0};
        if (!out[0] && end->outside >= 0)
            out[0] = unsigned(std::max(0, host.Pending(end->outside)));
        return answer(Success, out, sizeof out);
    }
    case 0x12037:    // handles of the address and the connection, for options of the protocol
    {
        const bool connection = words[0] & 2 && end->stream && end->state == Endpoint::State::Connected;
        const unsigned out[2] = {words[0] & 1 ? NewHandle(end) : 0, connection ? NewHandle(end) : 0};
        return answer(Success, out, sizeof out);
    }
    case 0x1203b:    // set: what, its value
        if (words[0] == 2)
            end->no_wait = words[2] & 0xff;
        else if (words[0] == 1)
            host.SetOption(end->id, NetHost::OutOfBandInline, words[2] & 0xff);
        else if (words[0] == 6 || words[0] == 7)
            host.SetOption(end->id, words[0] == 6 ? NetHost::ReceiveBuffer : NetHost::SendBuffer, int(words[2]));
        return answer(Success);
    case 0x1207b:
    {
        int value = 0;
        if (words[0] == 6 || words[0] == 7)
            host.GetOption(end->id, words[0] == 6 ? NetHost::ReceiveBuffer : NetHost::SendBuffer, value);
        const unsigned out[4] = {words[0], 0, words[0] == 3 ? 65507u : words[0] == 8 ? (end->state == Endpoint::State::Connected ? 0u : ~0u) : unsigned(value), 0};
        return answer(Success, out, sizeof out);
    }
    case 0x12043:
        return answer(Success, end->context.data(), unsigned(end->context.size()));
    case 0x12047:
        if (a[7] > 4096)
            return InvalidParameter;
        end->context.resize(a[7]);
        return a[7] && !memory->Read(a[6], end->context.data(), a[7]) ? unsigned(AccessViolation) : answer(Success);
    case 0x12087:    // tell this event of these
    {
        unsigned status = Success;
        end->event = words[0] ? Get<Event>(words[0], Kind::Event, status) : nullptr;
        if (status)
            return answer(status);
        end->wanted = words[1];
        end->told = end->happened = 0;
        end->no_wait = true;
        PollNetwork();
        return answer(Success);
    }
    case 0x1208b:    // what has happened; the event to reset stands in the place of the input
    {
        unsigned out[11] = {end->happened}, status;
        if (end->happened & ConnectFailed)
            out[1 + 8] = end->failure;
        if (end->happened & Aborted)
            out[1 + 4] = 0xc000020d;
        end->happened = 0;
        if (a[6] && !a[7])
            if (const auto event = Get<Event>(a[6], Kind::Event, status))
                event->Set(false);
        return answer(Success, out, sizeof out);
    }
    case 0x120b3:    // the addresses of this computer: a list of TRANSPORT_ADDRESS without the padding
    {
        NetHost::Interface card;
        const bool up = Card(card);
        const unsigned size = up ? 4 + 18 : 4;
        auto out = TransportAddress({up ? card.address : 0, 0});
        if (!up)
            out = {0, 0, 0, 0};
        return a[9] < size ? memory->Put(a[8], size) ? answer(BufferOverflow, out.data(), 4) : unsigned(AccessViolation) : answer(Success, out.data(), unsigned(out.size()));
    }
    case 0x120b4:    // tell when they change, which they do not while Windows runs: flags are the fifth word
        if (!(words[4] & 2))
            return NotReady;
        {
            const auto request = NewNetRequest(thread, a);
            end->forever.push_back(request);
            return Pending;
        }
    case 0x1210c:    // comes with the first datagram, for no need we know of
        return NotSupported;
    }
    Log(Format("AFD is asked %x, %u bytes in, %u out, which is not there yet", a[5], a[7], a[9]));
    return answer(NotSupported);
}
unsigned Kernel::SendDatagram(Endpoint &end, NetRequest &request, unsigned address, unsigned port)
{
    auto &host = *NetHost::Current();
    const unsigned size = unsigned(request.data.size());
    int sent = int(size);
    if (!port)
        sent = -NetHost::NotConnected;
    else if (address == NameServer && port == 53)
        AskNames(end, request.data);
    else
    {
        if (end.state == Endpoint::State::Open)
            BindSocket(end, 0, 0);
        const Address real = Route(endpoints, {address, port}, false);
        const bool here = real.host >> 24 == 127;
        if (!here && end.outside < 0)
            end.outside = host.Open(false);
        sent = host.SendTo(here ? end.id : end.outside, request.data.data(), size, 0, real.host, real.port);
        // What an earlier one met comes back with this one.
        if (sent == -NetHost::ConnectionRefused)
            sent = host.SendTo(here ? end.id : end.outside, request.data.data(), size, 0, real.host, real.port);
    }
    if (sent < 0)
    {
        FinishNet(end, request, StatusOf(sent), 0);
        return request.status;
    }
    FinishNet(end, request, Success, size);
    return Success;
}
// ------------------------------------------------------------------ TCPIP.SYS
static constexpr char16_t CardId[] = u"{4E454F58-5000-4E45-5400-000000000001}";
static constexpr char CardName[] = "NeoXP network adapter";
static void Add(std::vector<unsigned char> &out, std::initializer_list<unsigned> words)
{
    for (const unsigned word : words)
        for (int shift = 0; shift < 32; shift += 8)
            out.push_back((unsigned char)(word >> shift));
}
// What IPHLPAPI.DLL and others ask about the protocols: a TDIObjectID (kind of
// entity, which one, class, type, number) and a context behind it. Addresses
// are in the order of the network. Interface 1 is the loopback, 2 the card.
static unsigned QueryProtocol(const unsigned *id, std::vector<unsigned char> &out)
{
    NetHost::Interface card;
    const bool up = Card(card);
    const unsigned entity = id[0], which = id[1], number = id[4];
    if (id[2] == 0x100 && !entity && !number)    // all entities
        return Add(out, {0x400, 0, 0x401, 0, 0x301, 0, 0x200, 0}), up ? Add(out, {0x200, 1}) : void(), Success;
    if (id[2] == 0x100 && number == 1)    // what an entity is
        return Add(out, {entity == 0x200 ? 0x202u : entity == 0x301 ? 0x303u : entity == 0x400 ? 0x404u : entity == 0x401 ? 0x403u : 1u}), Success;
    if (entity == 0x301 && number == 1)    // IPSNMPInfo: no forwarding, TTL 128, at the end interfaces, addresses, routes
    {
        Add(out, {2, 128});
        out.resize(0x50);
        return Add(out, {up ? 2u : 1u, up ? 2u : 1u, up ? 5u : 2u}), Success;
    }
    if (entity == 0x301 && number == 0x102)    // IPAddrEntry: address, interface, mask, broadcast, reassembly, context
    {
        Add(out, {Swap(Loopback), 1, Swap(0xff000000), 1, 0xffff, 1});
        if (up)
            Add(out, {Swap(card.address), 2, Swap(card.mask), 1, 0xffff, 2});
        return Success;
    }
    if (entity == 0x301 && number == 0x101)    // IPRouteEntry
    {
        auto route = [&](unsigned to, unsigned mask, unsigned next, unsigned by, bool direct, unsigned metric) {
            Add(out, {Swap(to), by, metric, ~0u, ~0u, ~0u, Swap(next), direct ? 3u : 4u, 2, 0, Swap(mask), ~0u, 0});
        };
        if (up && card.gateway)
            route(0, 0, card.gateway, 2, false, 20);
        route(0x7f000000, 0xff000000, Loopback, 1, true, 1);
        if (up)
        {
            route(card.address & card.mask, card.mask, card.address, 2, true, 20);
            route(card.address, ~0u, Loopback, 1, true, 20);
            route(~0u, ~0u, card.address, 2, true, 1);
        }
        return Success;
    }
    if (entity == 0x200 && number == 1 && which < (up ? 2u : 1u))    // IFEntry
    {
        const std::string name = which ? CardName : "MS TCP Loopback interface";
        Add(out, {which + 1, which ? 6u : 24u, which ? card.mtu : 1520u, which ? 100000000u : 10000000u, which ? 6u : 0u, 0, 0, 1, 1, 0});
        if (which)
        {
            memcpy(&out[0x14], card.hardware, 6);
            Add(out, {card.in_octets, card.in_unicast, card.in_other, card.in_discards, card.in_errors, card.in_unknown,
                      card.out_octets, card.out_unicast, card.out_other, card.out_discards, card.out_errors});
        }
        out.resize(0x54);
        Add(out, {0, unsigned(name.size() + 1)});
        out.insert(out.end(), name.c_str(), name.c_str() + name.size() + 1);
        return Success;
    }
    if (number == 1 && (entity == 0x400 || entity == 0x401))    // TCPStats, UDPStats: nobody counts
        return out.resize(entity == 0x400 ? 0x3c : 0x14), Success;
    if (number == 0x101 && (entity == 0x400 || entity == 0x401))    // connections and listeners: none are shown
        return Success;
    return InvalidParameter;
}
static unsigned SetProtocol(Endpoint &end, const unsigned *id, unsigned value)
{
    auto &host = *NetHost::Current();
    using namespace NetHost;
    auto set = [&](Option option, unsigned to) {
        const int error = host.SetOption(end.id, option, int(to));
        if (end.outside >= 0)
            host.SetOption(end.outside, option, int(to));
        return error == -NotSupported ? unsigned(Nt::NotSupported) : StatusOf(error);
    };
    if (id[0] == 0x400)
        switch (id[4])
        {
        case 1: return set(NoDelay, value != 0);
        case 2: return set(KeepAlive, value != 0);
        case 3: return set(OutOfBandInline, value != 0);
        case 6: return Success;    // the window: the host knows better
        }
    return ~0u;
}
unsigned Kernel::ProtocolControl(Endpoint *end, unsigned code, unsigned in, unsigned in_size, unsigned room, std::vector<unsigned char> &out)
{
    unsigned words[10] = {};
    if (in_size && !memory->Read(in, words, std::min<unsigned>(in_size, sizeof words)))
        return AccessViolation;
    unsigned status = ~0u;
    if (code == 0x120003)
        status = QueryProtocol(words, out);
    else if (code == 0x120040)    // which interface belongs to which adapter: a count, then number and name of 128 letters
    {
        NetHost::Interface card;
        const bool up = Card(card);
        Add(out, {up ? 1u : 0u, 2});
        out.resize(4 + 260);
        const std::u16string name = u"\\DEVICE\\TCPIP_" + std::u16string(CardId);
        memcpy(&out[8], name.data(), name.size() * 2);
        status = Success;
    }
    else if (code == 0x12006c)    // IP_INTERFACE_NAME_INFO: where to go on and how many, then those of the loopback and the card
    {
        NetHost::Interface card;
        const bool up = Card(card);
        const unsigned count = up ? 2 : 1;
        if (room < 8 + count * 44)
            return BufferTooSmall;
        Add(out, {0, count, 1, 24, 1 | 1 << 8, 0, 0, 0, 0, 0, 0, 0, 0});    // number, type, dedicated and to itself, no GUID
        if (up)    // dedicated and with broadcasts; the GUID is CardId
            Add(out, {2, 6, 1 | 2 << 8, 0x4e454f58, 0x4e455000, 0x54, 0x01000000, 0, 0, 0, 0});
        status = Success;
    }
    else if (code == 0x120090)    // adapters of one direction: none
        Add(out, {0, 0}), status = Success;
    else if (code == 0x120028 && end)
        status = SetProtocol(*end, words, words[6]);
    if (status == ~0u || status == InvalidParameter)
    {
        std::string text = Format("TCPIP is asked %x, %u bytes in, %u out:", code, in_size, room);
        for (unsigned i = 0; i < std::min<size_t>((in_size + 3) / 4, std::size(words)); ++i)
            text += Format(" %x", words[i]);
        Log(text + ", which is not there yet");
    }
    return status == ~0u ? unsigned(NotSupported) : status;
}
// What NDIS.SYS tells of a card: for a list of numbers (OID_* of ntddndis.h)
// each number, the bytes of its value and the value.
unsigned Kernel::CardControl(unsigned code, unsigned in, unsigned in_size, std::vector<unsigned char> &out)
{
    NetHost::Interface card;
    if (!Card(card))
        return 0xc000000e;    // STATUS_NO_SUCH_DEVICE
    if (code != 0x17003e || in_size > 256)
    {
        Log(Format("the network card is asked %x, which is not there yet", code));
        return NotSupported;
    }
    for (unsigned at = 0; at + 4 <= in_size; at += 4)
    {
        unsigned number;
        if (!memory->Get(in + at, number))
            return AccessViolation;
        switch (number)
        {
        case 0x10107: Add(out, {number, 4, 1000000}); break;    // the speed in units of 100 bits: as IFEntry has it
        case 0x80010104: case 0x80010114: Add(out, {number, 4, 0}); break;    // Ethernet, and the cable is in
        case 0x20101: Add(out, {number, 8, card.out_unicast + card.out_other, 0}); break;
        case 0x20102: Add(out, {number, 8, card.in_unicast + card.in_other, 0}); break;
        case 0x20103: Add(out, {number, 8, card.out_errors, 0}); break;
        case 0x20104: Add(out, {number, 8, card.in_errors, 0}); break;
        default: Add(out, {number, 8, 0, 0});    // nobody counts
        }
    }
    return Success;
}
// An ICMP_ECHO_REQUEST: address, patience in ms, where its data is and how
// much, whether there are options, then TTL, service and flags.
unsigned Kernel::SendEcho(Thread &thread, const unsigned *a)
{
    auto &host = *NetHost::Current();
    unsigned char head[20];
    if (a[7] < sizeof head || a[9] < 28 || !memory->Get(a[6], head))
        return InvalidParameter;
    unsigned address, patience;
    memcpy(&address, head, 4), memcpy(&patience, head + 4, 4);
    const unsigned from = head[8] | head[9] << 8, size = head[10] | head[11] << 8;
    if (size > 65500 || from + size > a[7])
        return InvalidParameter;
    static unsigned numbers = 0;
    const auto echo = std::make_shared<Echo>();
    echo->request = NewNetRequest(thread, a);
    echo->address = Swap(address);
    echo->number = ++numbers & 0xffff;
    echo->start = InterruptTime();
    echo->end = echo->start + patience * 10000ull;
    std::vector<unsigned char> packet = {8, 0, 0, 0, 0x58, 0x50, (unsigned char)(echo->number >> 8), (unsigned char)echo->number};
    packet.resize(8 + size);
    if (size && !memory->Read(a[6] + from, &packet[8], size))
        return AccessViolation;
    unsigned sum = 0;
    for (size_t i = 0; i < packet.size(); ++i)
        sum += i & 1 ? packet[i] : packet[i] << 8;
    sum = (sum & 0xffff) + (sum >> 16);
    sum = ~(sum + (sum >> 16));
    packet[2] = (unsigned char)(sum >> 8), packet[3] = (unsigned char)sum;
    if ((echo->id = host.OpenIcmp()) >= 0)
    {
        if (head[12])
        {
            host.SetOption(echo->id, NetHost::Ttl, head[13] ? head[13] : 128);
            host.SetOption(echo->id, NetHost::DontFragment, head[15] >> 1 & 1);
        }
        if (host.SendTo(echo->id, packet.data(), unsigned(packet.size()), 0, echo->address, 0) < 0)
            echo->end = 0;
    }
    if (TryEcho(*echo))
        return echo->request->status;
    echoes.push_back(echo);
    return Pending;
}
bool Kernel::TryEcho(Echo &echo)
{
    // An ICMP_ECHO_REPLY: who, status, ms, bytes, replies, where the data is, TTL.
    auto done = [&](unsigned status, unsigned from, unsigned ttl, std::vector<unsigned char> data) {
        if (28 + data.size() > echo.request->bytes)
            status = status ? status : 11001, data.clear();    // IP_BUF_TOO_SMALL
        const bool came = status != 11010 && status != 11050;
        const unsigned reply[7] = {came ? Swap(from) : 0, status, unsigned((InterruptTime() - echo.start) / 10000),
                                   unsigned(data.size()) | (came ? 1u << 16 : 0), 28, ttl, 0};
        const auto *bytes = reinterpret_cast<const unsigned char *>(reply);
        data.insert(data.begin(), bytes, bytes + sizeof reply);
        CompleteRequest(*echo.request, Success, data, unsigned(data.size()), nullptr, 0);
        return true;
    };
    if (echo.id < 0 || !echo.end)
        return done(11050, 0, 0, {});    // IP_GENERAL_FAILURE
    for (;;)
    {
        std::vector<unsigned char> bytes(65536);
        Address from;
        const int got = NetHost::Current()->Receive(echo.id, bytes.data(), unsigned(bytes.size()), 0, &from.host, &from.port);
        if (got <= 0)
            break;
        // The header of IP comes first where the host hands it over.
        const bool whole = got >= 20 && bytes[0] >> 4 == 4;
        const unsigned skip = whole ? (bytes[0] & 15) * 4 : 0, ttl = whole ? bytes[8] : 0, length = unsigned(got) > skip ? unsigned(got) - skip : 0;
        const unsigned char *icmp = &bytes[skip];
        auto ours = [&](const unsigned char *at) { return unsigned(at[6] << 8 | at[7]) == echo.number; };
        if (length >= 8 && !icmp[0] && ours(icmp) && from.host == echo.address)
            return done(0, from.host, ttl, {icmp + 8, icmp + length});
        if (length >= 36 && (icmp[0] == 3 || icmp[0] == 11))    // an error, with the head of what we sent
        {
            const unsigned inner = 8 + (icmp[8] & 15) * 4;
            if (inner + 8 <= length && icmp[inner] == 8 && ours(icmp + inner))
                return done(icmp[0] == 11 ? 11013 : icmp[1] <= 3 ? 11002 + icmp[1] : icmp[1] == 4 ? 11009 : 11003, from.host, ttl, {});
        }
    }
    return InterruptTime() >= echo.end && done(11010, 0, 0, {});    // IP_REQ_TIMED_OUT
}
// What the settings of a network card say, as the host has them now.
bool Kernel::DescribeNetwork()
{
    NetHost::Interface card;
    if (!NetHost::Current() || !Card(card))
        return false;
    auto text_of = [](const std::string &text, bool list) {
        std::vector<unsigned char> bytes;
        for (const char letter : text + std::string(list ? 2 : 1, '\0'))
            bytes.push_back((unsigned char)letter), bytes.push_back(0);
        return bytes;
    };
    auto dotted = [](unsigned address) { return Format("%u.%u.%u.%u", address >> 24, address >> 16 & 255, address >> 8 & 255, address & 255); };
    auto key = [this](std::initializer_list<const char16_t *> path) {
        auto at = registry;
        for (const char16_t *part : {u"MACHINE", u"SYSTEM", u"CurrentControlSet"})
            at = at->AddKey(part);
        for (const char16_t *part : path)
            at = at->AddKey(part);
        return at;
    };
    const std::string id(std::begin(CardId), std::end(CardId) - 1);
    const auto place = key({u"Services", u"Tcpip", u"Parameters", u"Interfaces", CardId});
    place->SetValue(u"EnableDHCP", 4, {0, 0, 0, 0});
    place->SetValue(u"IPAddress", 7, text_of(dotted(card.address), true));
    place->SetValue(u"SubnetMask", 7, text_of(dotted(card.mask), true));
    place->SetValue(u"DefaultGateway", 7, text_of(card.gateway ? dotted(card.gateway) : "", true));
    place->SetValue(u"NameServer", 1, text_of(dotted(NameServer), false));
    key({u"Services", u"Tcpip", u"Parameters", u"Adapters", CardId})
        ->SetValue(u"IpConfig", 7, text_of("Tcpip\\Parameters\\Interfaces\\" + id, true));
    key({u"Control", u"Network", u"{4D36E972-E325-11CE-BFC1-08002BE10318}", CardId, u"Connection"})->SetValue(u"Name", 1, text_of("Local Area Connection", false));
    key({u"Services", u"Tcpip", u"Linkage"})->SetValue(u"Bind", 7, text_of("\\Device\\" + id, true));
    return true;
}
} // namespace Nt
