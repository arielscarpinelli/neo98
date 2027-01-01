// SPDX-License-Identifier: GPL-2.0-or-later
// Local procedure calls: how programs of Windows XP talk to CSRSS and to one
// another. A server has a port with a name; each client that connects gets a
// pair of ports, and all messages to the server lie in the queue of the named
// one. A client that waits for an answer is known by its thread.
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
namespace Nt
{
enum : unsigned { RequestType = 1, ReplyType = 2, Datagram = 3, PortClosed = 5, ClientDied = 6, ConnectionRequest = 10 };
struct Header    // PORT_MESSAGE
{
    unsigned short data, total, type, data_offset;
    unsigned process, thread, id, view;
};
static Header &HeadOf(std::vector<unsigned char> &bytes) { return *reinterpret_cast<Header *>(bytes.data()); }
// The answer a client waits for.
struct Awaited : Object
{
    Awaited() : Object(Kind::Other) {}
    bool ready = false;
    unsigned status = Success, id = 0;
    std::vector<unsigned char> bytes;
    std::shared_ptr<Port> port, asked;    // of a connection: the client's end, the server's name
    std::shared_ptr<Section> section;
    unsigned view[6] = {};
    bool Signaled(const Thread &) const override { return ready; }
};
bool Port::Signaled(const Thread &) const { return !queue.empty(); }
void Port::Take(Thread &thread)
{
    thread.letter = std::move(queue.front());
    queue.pop_front();
}
unsigned Kernel::WaitThen(Thread &thread, std::vector<ObjectRef> objects, unsigned timeout, std::function<unsigned(unsigned)> then)
{
    const unsigned status = Wait(thread, std::move(objects), false, false, timeout);
    if (thread.state == Thread::State::Waiting)
        return thread.resume = std::move(then), Success;
    return then(status);
}
bool Kernel::ReadMessage(unsigned address, std::vector<unsigned char> &bytes)
{
    Header head;
    if (!memory->Get(address, head) || head.total < sizeof head)
        return false;
    bytes.resize(head.total);
    return memory->Read(address, bytes.data(), head.total);
}
unsigned Kernel::NtCreatePort(Thread &, const unsigned *a) { return Create(a[0], a[1], 0x1f0001, std::make_shared<Port>()); }
unsigned Kernel::NtCreateWaitablePort(Thread &thread, const unsigned *a) { return NtCreatePort(thread, a); }
unsigned Kernel::Connect(Thread &thread, unsigned out, unsigned name_at, unsigned view_at, unsigned server_view, unsigned maximum,
                         unsigned info, unsigned info_size)
{
    std::u16string name;
    if (!ReadString(name_at, name))
        return AccessViolation;
    const auto object = Named(name, true);
    if (!object)
        return ObjectNameNotFound;
    if (object->kind != Kind::Port)
        return ObjectTypeMismatch;
    const auto server = std::static_pointer_cast<Port>(object);
    const auto answer = std::make_shared<Awaited>();
    answer->asked = server;
    answer->port = std::make_shared<Port>();
    answer->port->server = server;
    if (server == security_port)
    {
        answer->port->own = std::make_shared<Port>();
        answer->port->peer = answer->port->own;
        if (!memory->Put(out, NewHandle(answer->port, 0x1f0001)))
            return AccessViolation;
        ConnectToSecurity();
        return Success;
    }
    unsigned size = 0;
    if (info_size && !memory->Get(info_size, size))
        return AccessViolation;
    if (view_at)
    {
        unsigned status;
        if (!memory->Get(view_at, answer->view))
            return AccessViolation;
        answer->section = Get<Section>(answer->view[1], Kind::Section, status);
        if (!answer->section)
            return status;
        unsigned &bytes = answer->view[3], &base = answer->view[4];
        base = 0;
        if (!bytes)
            bytes = answer->section->size - answer->view[2];
        if (const unsigned error = memory->Map(base, bytes, Page::ReadWrite, Mem::Mapped, answer->section->memory, "", answer->view[2]))
            return error;
    }
    Letter letter;
    letter.bytes.resize(sizeof(Header) + size);
    if (size && !memory->Read(info, letter.bytes.data() + sizeof(Header), size))
        return AccessViolation;
    HeadOf(letter.bytes) = {(unsigned short)size, (unsigned short)letter.bytes.size(), ConnectionRequest, 0,
                            thread.process->id, thread.id, answer->id = ++next_message, answer->view[3]};
    server->queue.push_back(std::move(letter));
    thread.answer_to = answer;
    return WaitThen(thread, {answer}, 0, [=, this](unsigned status) -> unsigned {
        if (status)
            return status;
        const unsigned given = std::min<unsigned>(size, answer->bytes.size() > sizeof(Header) ? unsigned(answer->bytes.size() - sizeof(Header)) : 0);
        if (given)
            memory->Write(info, answer->bytes.data() + sizeof(Header), given);
        if (info_size)
            memory->Put(info_size, given);
        if (answer->status)
            return answer->status;
        if (maximum)
            memory->Put(maximum, 0x148u);
        if (view_at)
            memory->Put(view_at, answer->view);
        if (server_view)
        {
            const unsigned none[3] = {12, 0, 0};
            memory->Put(server_view, none);
        }
        return memory->Put(out, NewHandle(answer->port, 0x1f0001)) ? Success : AccessViolation;
    });
}
// What SeRmInitPhase1 and its thread do in Windows: LSASS says that it is
// there, connects to the kernel's port, and the kernel connects to LSASS's.
void Kernel::StartSecurity()
{
    for (const char16_t *name : {u"\\SECURITY\\LSA_AUTHENTICATION_INITIALIZED", u"\\SeLsaInitEvent"})
    {
        const auto event = std::make_shared<Event>();
        event->manual = true;
        SetName(event, name);
        permanent.push_back(event);
    }
    security_port = std::make_shared<Port>();
    SetName(security_port, u"\\SeRmCommandPort");
    permanent.push_back(security_port);
}
void Kernel::ConnectToSecurity()
{
    const auto object = Named(u"\\SeLsaCommandPort", true);
    if (!object || object->kind != Kind::Port)
        return;
    const auto server = std::static_pointer_cast<Port>(object);
    const auto answer = std::make_shared<Awaited>();
    answer->asked = server;
    answer->port = authority_port = std::make_shared<Port>();
    answer->port->server = server;
    Letter letter;
    letter.bytes.resize(sizeof(Header));
    HeadOf(letter.bytes) = {0, sizeof(Header), ConnectionRequest, 0, 4, 0, answer->id = ++next_message, 0};
    kernel_call = answer;
    server->queue.push_back(std::move(letter));
    Wake();
}
unsigned Kernel::AskSecurity(unsigned message, unsigned reply)
{
    // The number of the command, in whose place the status goes back: audit
    // settings, and logon sessions that come and go. The kernel keeps none
    // of them, so there is nothing that could fail.
    std::vector<unsigned char> bytes;
    if (!ReadMessage(message, bytes))
        return AccessViolation;
    HeadOf(bytes).type = ReplyType;
    if (bytes.size() >= sizeof(Header) + 4)
        memset(bytes.data() + sizeof(Header), 0, 4);
    return memory->Write(reply, bytes.data(), unsigned(bytes.size())) ? Success : AccessViolation;
}
unsigned Kernel::NtConnectPort(Thread &thread, const unsigned *a) { return Connect(thread, a[0], a[1], a[3], a[4], a[5], a[6], a[7]); }
unsigned Kernel::NtSecureConnectPort(Thread &thread, const unsigned *a) { return Connect(thread, a[0], a[1], a[3], a[5], a[6], a[7], a[8]); }
unsigned Kernel::NtAcceptConnectPort(Thread &, const unsigned *a)
{
    // (out, context, answer, accept, view of the server, view of the client)
    std::vector<unsigned char> bytes;
    if (!ReadMessage(a[2], bytes))
        return AccessViolation;
    const Header head = HeadOf(bytes);
    const auto client = ThreadById(head.thread);
    const auto answer = std::static_pointer_cast<Awaited>(client ? client->answer_to : kernel_call);
    if (!answer || answer->id != head.id)
        return 0xc000022f;    // STATUS_REPLY_MESSAGE_MISMATCH
    answer->bytes = bytes;
    if (!(a[3] & 0xff))
    {
        answer->status = 0xc0000041;    // STATUS_PORT_CONNECTION_REFUSED
        answer->ready = true;
        Wake();
        return Success;
    }
    const auto port = std::make_shared<Port>();
    port->server = answer->asked;
    port->peer = answer->port;
    port->client = client ? client->id : 0;
    port->context = a[1];
    answer->port->peer = port;
    answer->port->own = port;
    answer->port->closed = [this](Port &self) {
        if (ended)
            return;
        Letter letter;
        letter.bytes.resize(sizeof(Header) + 8);
        HeadOf(letter.bytes) = {8, (unsigned short)(sizeof(Header) + 8), PortClosed, 0, now ? now->id : 0, current ? current->id : 0, ++next_message, 0};
        letter.context = self.own->context;
        self.server->queue.push_back(std::move(letter));
        Wake();
    };
    if (answer->section)
    {
        unsigned base = 0;
        if (const unsigned error = memory->Map(base, answer->view[3], Page::ReadWrite, Mem::Mapped, answer->section->memory, "", answer->view[2]))
            return error;
        answer->view[5] = base;
        if (a[5])
        {
            const unsigned view[3] = {12, answer->view[3], base};
            memory->Put(a[5], view);
        }
    }
    if (a[4])
    {
        // A view the server gives of its own section.
        unsigned view[6];
        memory->Get(a[4], view);
        Log("a server gives a view, which is not there yet");
    }
    const unsigned handle = NewHandle(port, 0x1f0001);
    if (!port->context)
        port->context = handle;
    accepting[port.get()] = answer;
    return memory->Put(a[0], handle) ? Success : AccessViolation;
}
unsigned Kernel::NtCompleteConnectPort(Thread &, const unsigned *a)
{
    unsigned status;
    const auto port = Get<Port>(a[0], Kind::Port, status);
    if (!port)
        return status;
    const auto found = accepting.find(port.get());
    if (found == accepting.end())
        return InvalidParameter;
    std::static_pointer_cast<Awaited>(found->second)->ready = true;
    accepting.erase(found);
    Wake();
    return Success;
}
unsigned Kernel::Reply(unsigned message)
{
    std::vector<unsigned char> bytes;
    if (!ReadMessage(message, bytes))
        return AccessViolation;
    Header &head = HeadOf(bytes);
    const auto client = ThreadById(head.thread);
    const auto answer = client ? std::static_pointer_cast<Awaited>(client->answer_to) : nullptr;
    if (!answer || answer->id != head.id || answer->ready)
        return 0xc000022f;
    head.type = ReplyType;
    answer->bytes = std::move(bytes);
    answer->ready = true;
    Wake();
    return Success;
}
unsigned Kernel::NtReplyPort(Thread &, const unsigned *a) { return Reply(a[1]); }
unsigned Kernel::NtReplyWaitReceivePortEx(Thread &thread, const unsigned *a)
{
    // (port, context, reply, received, timeout)
    unsigned status;
    auto port = Get<Port>(a[0], Kind::Port, status);
    if (!port)
        return status;
    if (a[2])
        if (const unsigned error = Reply(a[2]); error && error != 0xc000022f)
            return error;
    if (port->server)
        port = port->server;
    const unsigned context = a[1], out = a[3];
    return WaitThen(thread, {port}, a[4], [=, this, &thread](unsigned result) -> unsigned {
        if (result)
            return result;
        const Letter letter = std::move(thread.letter);
        if (context)
            memory->Put(context, letter.context);
        return memory->Write(out, letter.bytes.data(), unsigned(letter.bytes.size())) ? Success : AccessViolation;
    });
}
unsigned Kernel::NtReplyWaitReceivePort(Thread &thread, const unsigned *a)
{
    const unsigned all[5] = {a[0], a[1], a[2], a[3], 0};
    return NtReplyWaitReceivePortEx(thread, all);
}
unsigned Kernel::NtListenPort(Thread &thread, const unsigned *a)    // (port, the request to connect)
{
    const unsigned all[5] = {a[0], 0, 0, a[1], 0};
    return NtReplyWaitReceivePortEx(thread, all);
}
unsigned Kernel::Send(Thread &thread, const std::shared_ptr<Port> &port, unsigned message, unsigned type, unsigned &id)
{
    Letter letter;
    if (!ReadMessage(message, letter.bytes))
        return AccessViolation;
    Header &head = HeadOf(letter.bytes);
    head.type = (unsigned short)type;
    head.process = thread.process->id;
    head.thread = thread.id;
    head.id = id = ++next_message;
    // A port with a name is written to by the kernel itself.
    const auto peer = port->peer.lock();
    if (port->server && !peer)
        return 0xc0000037;    // STATUS_PORT_DISCONNECTED
    letter.context = peer ? peer->context : 0;
    (port->server ? port->server : port)->queue.push_back(std::move(letter));
    Wake();
    return Success;
}
unsigned Kernel::SendAndWait(Thread &thread, const std::shared_ptr<Port> &port, unsigned message, unsigned reply)
{
    if (port->server && port->server == security_port)
        return AskSecurity(message, reply);
    const auto answer = std::make_shared<Awaited>();
    thread.answer_to = answer;
    if (const unsigned error = Send(thread, port, message, RequestType, answer->id))
        return error;
    return WaitThen(thread, {answer}, 0, [=, this](unsigned status) -> unsigned {
        if (status)
            return status;
        return memory->Write(reply, answer->bytes.data(), unsigned(answer->bytes.size())) ? answer->status : unsigned(AccessViolation);
    });
}
// What does not fit into a message stays with the client, and the message says
// where: a count and that many pairs of address and size.
unsigned Kernel::RequestData(const unsigned *a, bool write)
{
    // (port, message, which, buffer, bytes, done)
    Header head;
    unsigned count, place[2];
    if (!memory->Get(a[1], head))
        return AccessViolation;
    const auto client = ThreadById(head.thread);
    if (!client || !client->process->memory || !head.data_offset)
        return InvalidParameter;
    if (!memory->Get(a[1] + head.data_offset, count))
        return AccessViolation;
    if (a[2] >= count || !memory->Get(a[1] + head.data_offset + 4 + a[2] * 8, place) || a[4] > place[1])
        return InvalidParameter;
    std::vector<unsigned char> bytes(a[4]);
    AddressSpace &from = write ? *memory : *client->process->memory, &to = write ? *client->process->memory : *memory;
    if (!from.Read(write ? a[3] : place[0], bytes.data(), a[4]) || !to.Write(write ? place[0] : a[3], bytes.data(), a[4]))
        return AccessViolation;
    return a[5] && !memory->Put(a[5], a[4]) ? AccessViolation : Success;
}
unsigned Kernel::NtReadRequestData(Thread &, const unsigned *a) { return RequestData(a, false); }
unsigned Kernel::NtWriteRequestData(Thread &, const unsigned *a) { return RequestData(a, true); }
unsigned Kernel::NtRequestPort(Thread &thread, const unsigned *a)
{
    unsigned status, id;
    const auto port = Get<Port>(a[0], Kind::Port, status);
    return port ? Send(thread, port, a[1], Datagram, id) : status;
}
unsigned Kernel::NtRequestWaitReplyPort(Thread &thread, const unsigned *a)
{
    unsigned status;
    const auto port = Get<Port>(a[0], Kind::Port, status);
    return port ? SendAndWait(thread, port, a[1], a[2]) : status;
}
unsigned Kernel::XLpcRequestPort(Thread &thread, const unsigned *a)
{
    unsigned id;
    const auto object = FromBody(a[0]);
    return object && object->kind == Kind::Port ? Send(thread, std::static_pointer_cast<Port>(object), a[1], Datagram, id) : unsigned(InvalidHandle);
}
unsigned Kernel::XLpcRequestWaitReplyPort(Thread &thread, const unsigned *a)
{
    const auto object = FromBody(a[0]);
    return object && object->kind == Kind::Port ? SendAndWait(thread, std::static_pointer_cast<Port>(object), a[1], a[2]) : unsigned(InvalidHandle);
}
unsigned Kernel::NtRegisterThreadTerminatePort(Thread &thread, const unsigned *a)
{
    unsigned status;
    const auto port = Get<Port>(a[0], Kind::Port, status);
    if (port)
        thread.end_ports.push_back(port);
    return status;
}
void Kernel::TellPorts(Thread &thread)
{
    // LPC_CLIENT_DIED with the time the thread was made, from which CSRSS
    // knows it even when its number is used again.
    for (const auto &port : thread.end_ports)
    {
        const auto peer = port->peer.lock();
        if (port->server && !peer)
            continue;
        Letter letter;
        letter.bytes.resize(sizeof(Header) + 8);
        Header &head = HeadOf(letter.bytes);
        head = {8, (unsigned short)(sizeof(Header) + 8), ClientDied, 0, thread.process->id, thread.id, ++next_message, 0};
        memcpy(letter.bytes.data() + sizeof(Header), &thread.created, 8);
        letter.context = peer ? peer->context : 0;
        (port->server ? port->server : port)->queue.push_back(std::move(letter));
    }
    thread.end_ports.clear();
}
std::shared_ptr<Thread> Kernel::ThreadById(unsigned id)
{
    for (const auto &thread : threads)
        if (thread->id == id && thread->state != Thread::State::Ended)
            return thread;
    return nullptr;
}
} // namespace Nt
