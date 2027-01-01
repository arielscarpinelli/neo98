// SPDX-License-Identifier: GPL-2.0-or-later
// Sockets through the original WS2_32.DLL and MSWSOCK.DLL: with itself, with
// an echo server on the host, whose port is the last word of the command
// line, and questions for names (tools/test_nt_network.py).
#include "nt_gui.h"
typedef struct { unsigned short family, port; unsigned address; char zero[8]; } ADDRESS;
typedef struct { unsigned count, sockets[64]; } SET;
typedef struct { int seconds, microseconds; } TIME;
typedef struct { int events, errors[10]; } EVENTS;
typedef struct { unsigned status, bytes, offset, high, event; } OVERLAPPED;
typedef struct { unsigned length; char *data; } BUFFER;
enum { Loopback = 0x0100007f, NonBlocking = 0x8004667e, WouldBlock = 10035, Refused = 10061 };
static char data[600], big[200000], back[200000];
static unsigned short Swap(unsigned value) { return (unsigned short)(value >> 8 | value << 8); }
static int Same(const char *one, const char *two, int count)
{
    while (count && *one == *two)
        ++one, ++two, --count;
    return !count;
}
static int Ready(unsigned socket, int write, int milliseconds)
{
    SET set = {1, {socket}};
    const TIME time = {milliseconds / 1000, milliseconds % 1000 * 1000};
    return select(0, write ? 0 : &set, write ? &set : 0, 0, &time) == 1;
}
void Main(void)
{
    ADDRESS local = {2, 0, Loopback, {0}}, other;
    unsigned listener, client, server, one = 1, zero = 0, port = 0, done = 0, flags = 0;
    int size = sizeof local, sent, got, total;
    for (const WCHAR *at = GetCommandLineW(); *at; ++at)
        port = *at == ' ' ? 0 : port * 10 + *at - '0';
    Check(!WSAStartup(0x202, data), L"WSAStartup");

    // With itself.
    listener = socket(2, 1, 0);
    if (!Check(listener != ~0u, L"a socket"))
        ExitProcess(1);
    Check(!bind(listener, &local, sizeof local), L"bind");
    Check(!getsockname(listener, &local, &size) && local.port && local.address == Loopback, L"getsockname tells the port");
    Check(!listen(listener, 5), L"listen");
    Check(!Ready(listener, 0, 100), L"select waits in vain");
    client = socket(2, 1, 0);
    Check(!connect(client, &local, sizeof local), L"connect");
    Check(Ready(listener, 0, 2000), L"select sees it");
    server = accept(listener, &other, &size);
    Check(server != ~0u && other.address == Loopback && other.port, L"accept tells who");
    Check(send(client, "hello", 5, 0) == 5 && recv(server, data, sizeof data, 0) == 5 && Same(data, "hello", 5), L"five bytes arrive");
    Check(!ioctlsocket(server, NonBlocking, &one) && recv(server, data, 9, 0) == -1 && WSAGetLastError() == WouldBlock, L"nothing more: would block");
    for (int i = 0; i < (int)sizeof big; ++i)
        big[i] = (char)(i * 7 + (i >> 9));
    for (sent = got = 0, total = 0; got < (int)sizeof big && total < 20000; ++total)
    {
        int part = sent < (int)sizeof big ? send(server, big + sent, sizeof big - sent, 0) : 0;
        sent += part > 0 ? part : 0;
        if (Ready(client, 0, 100) && (part = recv(client, back + got, sizeof back - got, 0)) > 0)
            got += part;
    }
    Check(got == sizeof big && Same(big, back, sizeof big), L"200000 bytes arrive unchanged");
    Check(!setsockopt(client, 6, 1, &one, 4), L"TCP_NODELAY");
    Check(!closesocket(server) && Ready(client, 0, 2000) && recv(client, data, 9, 0) == 0, L"the end is seen");
    closesocket(client);
    closesocket(listener);
    client = socket(2, 1, 0);
    Check(connect(client, &local, sizeof local) == -1 && WSAGetLastError() == Refused, L"nobody listens: refused");
    closesocket(client);

    // Datagrams.
    server = socket(2, 2, 0), client = socket(2, 2, 0);
    local.port = 0, size = sizeof local;
    Check(!bind(server, &local, sizeof local) && !getsockname(server, &local, &size), L"a socket for datagrams");
    Check(sendto(client, "ping", 4, 0, &local, sizeof local) == 4 && Ready(server, 0, 2000), L"sendto");
    size = sizeof other;
    Check(recvfrom(server, data, sizeof data, 0, &other, &size) == 4 && Same(data, "ping", 4) && other.port, L"recvfrom tells who");
    Check(sendto(server, "pong!", 5, 0, &other, size) == 5 && recv(client, data, 3, 0) == -1 && WSAGetLastError() == 10040, L"one that is too long is cut");
    closesocket(server), closesocket(client);

    // With the host: events, and overlapped.
    {
        const HANDLE event = WSACreateEvent();
        EVENTS events = {0};
        OVERLAPPED wait = {0};
        BUFFER buffer = {9, data};
        client = socket(2, 1, 0);
        local.port = Swap(port), local.address = Loopback;
        Check(!WSAEventSelect(client, event, 0x33), L"WSAEventSelect");    // FD_READ, WRITE, CONNECT, CLOSE
        Check(connect(client, &local, sizeof local) == -1 && WSAGetLastError() == WouldBlock, L"connect does not wait");
        WaitForSingleObject(event, 3000);
        Check(!WSAEnumNetworkEvents(client, event, &events) && events.events & 0x10 && !events.errors[4], L"FD_CONNECT");
        send(client, "over there", 10, 0);
        for (int i = 0; i < 10 && !(events.events & 1); ++i)
            WaitForSingleObject(event, 1000), WSAEnumNetworkEvents(client, event, &events);
        Check(events.events & 1 && recv(client, data, sizeof data, 0) == 10 && Same(data, "over there", 10), L"FD_READ: the echo of the host");
        WSAEventSelect(client, 0, 0);
        ioctlsocket(client, NonBlocking, &zero);
        wait.event = (unsigned)WSACreateEvent();
        got = WSARecv(client, &buffer, 1, &done, &flags, &wait, 0);
        Check(got == -1 && WSAGetLastError() == 997, L"WSARecv is under way");
        send(client, "again", 5, 0);
        Check(WSAGetOverlappedResult(client, &wait, &done, 1, &flags) && done == 5 && Same(data, "again", 5), L"and ends with the echo");
        closesocket(client);
    }
    Check(gethostbyname("localhost") != 0, L"gethostbyname: localhost");
    Check(gethostbyname("neoxp.invalid") == 0, L"a name that nobody has");
    {
        // The name is the first word behind the program.
        char name[200];
        int at = 0;
        const WCHAR *word = GetCommandLineW();
        while (*word && *word++ != ' ')
            ;
        while (*word && *word != ' ' && at < 199)
            name[at++] = (char)*word++;
        name[at] = 0;
        if (name[0] != '-')
            Check(gethostbyname(name) != 0, L"a name that the host knows");
    }
    Check(!WSACleanup(), L"WSACleanup");
    Say(L"  ok   the sockets end\n");
    ExitProcess(0);
}
