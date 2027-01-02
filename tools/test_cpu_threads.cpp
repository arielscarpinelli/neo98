// SPDX-License-Identifier: GPL-2.0-or-later
// Several host threads in one guest process (X86::Cpu::NewThread): atomics,
// the order of stores, code that changes, memory that comes and goes, and the
// switch of the x87 to 80 bits while others compute (tools/test_cpu_threads.py).
#include "../src/x86_cpu.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <vector>
using namespace X86;
namespace
{
constexpr unsigned Code = 0x400000, Data = 0x500000, Mixed = 0x600000, Churn = 0x700000, Stacks = 0x800000;
unsigned failures = 0;
void Check(bool good, const char *text)
{
    printf("  %s  %s\n", good ? "ok " : "BAD", text);
    failures += !good;
}
void Put(Cpu &cpu, unsigned at, std::vector<unsigned char> code)
{
    if (cpu.Write(at, code.data(), unsigned(code.size())))
        Check(false, "code is written");
}
std::vector<unsigned char> With(std::vector<unsigned char> code, std::initializer_list<std::pair<unsigned, unsigned>> words)
{
    for (const auto &[at, value] : words)
        memcpy(&code[at], &value, 4);
    return code;
}
void OnBudget(Cpu &cpu, unsigned, void *) { cpu.Budget(5000); }
void OnInterrupt(Cpu &cpu, unsigned, void *) { cpu.Stop(); }
struct Machine
{
    explicit Machine(unsigned count)
    {
        Cpu *first = nullptr;
        if (CreateCpu(CpuBackend::Fex, first))
            return;
        cpus.emplace_back(first);
        bool counted = true;
        first->SetBudgetHook(OnBudget, nullptr, counted);
        first->SetInterruptHook(OnInterrupt, nullptr);
        first->Map(Code, 0x10000, Prot::All);
        first->Map(Data, 0x10000, Prot::Read | Prot::Write);
        // Of these four pages of one host page the first is not writable.
        first->Map(Mixed, 0x1000, Prot::Read);
        first->Map(Mixed + 0x1000, 0x3000, Prot::Read | Prot::Write);
        first->Map(Stacks, 0x40000, Prot::Read | Prot::Write);
        while (cpus.size() < count)
        {
            Cpu *more = nullptr;
            if (first->NewThread(more))
                return;
            cpus.emplace_back(more);
        }
        good = true;
    }
    ~Machine()
    {
        while (!cpus.empty())
            cpus.pop_back();
    }
    // Each processor on a host thread, all from the same moment on.
    bool Run(const std::function<unsigned(unsigned)> &entry, const std::function<void(unsigned, Cpu &)> &prepare = {})
    {
        std::vector<std::thread> threads;
        std::atomic<unsigned> ready {0}, errors {0};
        for (unsigned i = 0; i < cpus.size(); ++i)
            threads.emplace_back([&, i] {
                Cpu &cpu = *cpus[i];
                cpu.Set(Reg::Esp, Stacks + (i + 1) * 0x4000);
                cpu.Set(Reg::Eflags, 0x202);
                if (prepare)
                    prepare(i, cpu);
                cpu.Budget(5000);
                ++ready;
                while (ready < cpus.size())
                    ;
                if (const unsigned error = cpu.Run(entry(i), 0))
                {
                    unsigned eip = 0;
                    cpu.Get(Reg::Eip, eip);
                    printf("       thread %u: %s at %08x\n", i, CpuErrorText(error), eip);
                    ++errors;
                }
            });
        for (auto &thread : threads)
            thread.join();
        return !errors;
    }
    unsigned Word(unsigned at)
    {
        unsigned value = 0;
        cpus[0]->Read(at, &value, 4);
        return value;
    }
    std::vector<std::unique_ptr<Cpu>> cpus;
    bool good = false;
};
// mov ecx, COUNT / again: lock add dword [AT], 1 / dec ecx / jnz again / int 2e
std::vector<unsigned char> Adder(unsigned count, unsigned at)
{
    return With({0xb9, 0, 0, 0, 0, 0xf0, 0x83, 0x05, 0, 0, 0, 0, 1, 0x49, 0x75, 0xf5, 0xcd, 0x2e}, {{1, count}, {8, at}});
}
void Atomics(Machine &m)
{
    const unsigned threads = unsigned(m.cpus.size());
    Put(*m.cpus[0], Code, Adder(1000000, Data));
    Check(m.Run([](unsigned) { return Code; }) && m.Word(Data) == threads * 1000000, "LOCK ADD loses nothing");
    Put(*m.cpus[0], Code + 0x100, Adder(20000, Mixed + 0x1000));
    Check(m.Run([](unsigned) { return Code + 0x100; }) && m.Word(Mixed + 0x1000) == threads * 20000,
          "nor where the host page is closed and the access emulated");
    // mov ecx, N / again: mov eax, 1 / xchg [lock], eax / test eax, eax / jz in / pause / jmp again
    // in: inc dword [count] / mov dword [lock], 0 / dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0x200,
        With({0xb9, 0, 0, 0, 0, 0xb8, 1, 0, 0, 0, 0x87, 0x05, 0, 0, 0, 0, 0x85, 0xc0, 0x74, 4, 0xf3, 0x90, 0xeb, 0xed,
              0xff, 0x05, 0, 0, 0, 0, 0xc7, 0x05, 0, 0, 0, 0, 0, 0, 0, 0, 0x49, 0x75, 0xda, 0xcd, 0x2e},
             {{1, 200000}, {12, Data + 0x40}, {26, Data + 0x80}, {32, Data + 0x40}}));
    Check(m.Run([](unsigned) { return Code + 0x200; }) && m.Word(Data + 0x80) == threads * 200000,
          "a lock that is given back with a plain MOV holds");
}
void Order(Machine &m)
{
    // Writer: mov ecx, N / again: inc eax / mov [data], eax / mov [flag], eax / dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0x300,
        With({0xb9, 0, 0, 0, 0, 0x40, 0xa3, 0, 0, 0, 0, 0xa3, 0, 0, 0, 0, 0x49, 0x75, 0xf2, 0xcd, 0x2e},
             {{1, 3000000}, {7, Data + 0x1000}, {12, Data + 0x2000}}));
    // Reader: mov ecx, N / again: mov eax, [flag] / mov edx, [data] / cmp edx, eax / jae fine / inc ebx
    // fine: dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0x400,
        With({0xb9, 0, 0, 0, 0, 0xa1, 0, 0, 0, 0, 0x8b, 0x15, 0, 0, 0, 0, 0x39, 0xc2, 0x73, 1, 0x43, 0x49, 0x75, 0xed, 0xcd, 0x2e},
             {{1, 3000000}, {6, Data + 0x2000}, {12, Data + 0x1000}}));
    const bool ran = m.Run([](unsigned i) { return i ? Code + 0x400 : Code + 0x300; }, [](unsigned, Cpu &cpu) {
        cpu.Set(Reg::Eax, 0);
        cpu.Set(Reg::Ebx, 0);
    });
    unsigned wrong = 0;
    for (size_t i = 1; i < m.cpus.size(); ++i)
    {
        unsigned seen = 0;
        m.cpus[i]->Get(Reg::Ebx, seen);
        wrong += seen;
    }
    Check(ran && !wrong, "others see the stores of a thread in their order");
}
void Changes(Machine &m)
{
    // A function that one thread rewrites while the others call it:
    // mov eax, 11111111 or 22222222 / ret, on a page of its own.
    constexpr unsigned Function = Code + 0x8000;
    Put(*m.cpus[0], Function, {0xb8, 0x11, 0x11, 0x11, 0x11, 0xc3});
    // Caller: mov ecx, N / again: call F / cmp eax, 1.. / je fine / cmp eax, 2.. / je fine / inc ebx / fine: dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0x500,
        With({0xb9, 0, 0, 0, 0, 0xe8, 0, 0, 0, 0, 0x3d, 0x11, 0x11, 0x11, 0x11, 0x74, 8, 0x3d, 0x22, 0x22, 0x22, 0x22, 0x74, 1, 0x43,
              0x49, 0x75, 0xe9, 0xcd, 0x2e},
             {{1, 2000000}, {6, Function - (Code + 0x50a)}}));
    // Writer: mov ecx, N / again: xor dword [F + 1], 33333333 / mov edx, 2000 / wait: dec edx / jnz wait / dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0x600,
        With({0xb9, 0, 0, 0, 0, 0x81, 0x35, 0, 0, 0, 0, 0x33, 0x33, 0x33, 0x33, 0xba, 0xd0, 7, 0, 0, 0x4a, 0x75, 0xfd, 0x49, 0x75, 0xeb,
              0xcd, 0x2e},
             {{1, 2001}, {7, Function + 1}}));
    std::atomic<bool> done {false};
    bool mapped = true;
    std::thread churn([&] {
        // The kernel changes the memory beside them.
        for (unsigned i = 0; !done; ++i)
        {
            const unsigned at = Churn + (i % 7) * 0x1000;
            mapped = mapped && !m.cpus[0]->Map(at, 0x5000, Prot::All) && !m.cpus[0]->Write(at, &i, 4) &&
                     !m.cpus[0]->Protect(at, 0x1000, Prot::Read) && !m.cpus[0]->Unmap(at, 0x5000);
        }
    });
    const bool ran = m.Run([](unsigned i) { return i ? Code + 0x500 : Code + 0x600; }, [](unsigned, Cpu &cpu) { cpu.Set(Reg::Ebx, 0); });
    done = true;
    churn.join();
    unsigned wrong = 0, value = 0;
    for (size_t i = 1; i < m.cpus.size(); ++i)
    {
        unsigned seen = 0;
        m.cpus[i]->Get(Reg::Ebx, seen);
        wrong += seen;
    }
    Check(ran && !wrong && mapped, "code is rewritten and memory mapped while others run");
    Put(*m.cpus[0], Code + 0x700, With({0xe8, 0, 0, 0, 0, 0xcd, 0x2e}, {{1, Function - (Code + 0x705)}}));
    bool fresh = m.Run([](unsigned) { return Code + 0x700; });
    for (const auto &cpu : m.cpus)
        fresh = !cpu->Get(Reg::Eax, value) && value == 0x22222222 && fresh;
    Check(fresh, "afterwards each thread runs the new code");
}
void Crooked(Machine &m)
{
    // mov ecx, N / again: inc dword [edi - 2] / mov eax, [edi - 2] / mov [edi + 0x42], eax / dec ecx / jnz again / int 2e
    Put(*m.cpus[0], Code + 0xb00,
        With({0xb9, 0, 0, 0, 0, 0xff, 0x47, 0xfe, 0x8b, 0x47, 0xfe, 0x89, 0x47, 0x42, 0x49, 0x75, 0xf4, 0xcd, 0x2e}, {{1, 1000000}}));
    // Across sixteen bytes, across two pages, and where the host page is closed.
    for (unsigned at : {Data + 0x5010, Data + 0x7000, Mixed + 0x2010})
    {
        const auto start = std::chrono::steady_clock::now();
        // A count of its own for each, but the same code.
        const unsigned count = at == Mixed + 0x2010 ? 10000 : 1000000;
        m.cpus[0]->Write(Code + 0xb01, &count, 4);
        bool good = m.Run([](unsigned) { return Code + 0xb00; }, [&](unsigned i, Cpu &cpu) { cpu.Set(Reg::Edi, at + i * 0x100 * (at != Data + 0x7000) + (at == Data + 0x7000 ? i * 0x1000 : 0)); });
        for (unsigned i = 0; i < m.cpus.size(); ++i)
        {
            const unsigned place = at + (at == Data + 0x7000 ? i * 0x1000 : i * 0x100);
            unsigned first = 0, second = 0;
            m.cpus[0]->Read(place - 2, &first, 4);
            m.cpus[0]->Read(place + 0x42, &second, 4);
            good = good && first == count && second == count;
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        Check(good && seconds < 2, "values that lie across sixteen bytes, two pages, a closed page");
    }
}
void Precision(Machine &m)
{
    // mov ecx, N / fld1 / fldz / again: fadd st, st(1) / dec ecx / jnz again / fstp qword [esi] / fstp st / int 2e
    std::vector<unsigned char> sum = {0xb9, 0, 0, 0, 0, 0xd9, 0xe8, 0xd9, 0xee, 0xd8, 0xc1, 0x49, 0x75, 0xfb, 0xdd, 0x1e, 0xdd, 0xd8, 0xcd, 0x2e};
    Put(*m.cpus[0], Code + 0x800, With(sum, {{1, 20000000}}));
    // The first asks for 64 bits in the middle of it: a wait, then fldcw [edi], and the sum.
    std::vector<unsigned char> full = {0xba, 0, 0, 0, 0, 0x4a, 0x75, 0xfd, 0xd9, 0x2f};
    memcpy(&full[1], "\x40\x42\x0f", 4);
    const auto rest = With(sum, {{1, 1000000}});
    full.insert(full.end(), rest.begin(), rest.end());
    Put(*m.cpus[0], Code + 0x900, full);
    const unsigned short word = 0x37f;
    m.cpus[0]->Write(Data + 0x3000, &word, 2);
    bool good = m.Run([](unsigned i) { return i ? Code + 0x800 : Code + 0x900; }, [](unsigned i, Cpu &cpu) {
        cpu.Set(Reg::Fpcw, 0x27f);
        cpu.Set(Reg::Fptag, 0xffff);
        cpu.Set(Reg::Fpsw, 0);
        cpu.Set(Reg::Esi, Data + 0x3100 + i * 8);
        cpu.Set(Reg::Edi, Data + 0x3000);
    });
    for (unsigned i = 0; i < m.cpus.size(); ++i)
    {
        double value = 0;
        m.cpus[0]->Read(Data + 0x3100 + i * 8, &value, 8);
        if (value != (i ? 20000000.0 : 1000000.0))
            printf("       thread %u has %f\n", i, value), good = false;
    }
    Check(good, "the x87 goes over to 80 bits under the others");
}
void Return(Machine &m)
{
    // fldcw [edi] / mov edx, N / again: dec edx / jnz again / fld1 / fidiv dword [3] / fstp tbyte [esi] / int 2e
    Put(*m.cpus[0], Code + 0xc00,
        With({0xd9, 0x2f, 0xba, 0, 0, 0, 0, 0x4a, 0x75, 0xfd, 0xd9, 0xe8, 0xda, 0x35, 0, 0, 0, 0, 0xdb, 0x3e, 0xcd, 0x2e}, {{3, 2000000000}, {14, Data + 0x3200}}));
    const unsigned three = 3;
    m.cpus[0]->Write(Data + 0x3200, &three, 4);
    const auto third = [&](const unsigned short (&words)[4], unsigned long long (&out)[4]) {
        m.cpus[0]->Write(Data + 0x3210, words, sizeof words);
        const bool good = m.Run([](unsigned) { return Code + 0xc00; }, [](unsigned i, Cpu &cpu) {
            cpu.Set(Reg::Fptag, 0xffff);
            cpu.Set(Reg::Fpsw, 0);
            cpu.Set(Reg::Esi, Data + 0x3220 + i * 16);
            cpu.Set(Reg::Edi, Data + 0x3210 + i * 2);
        });
        for (unsigned i = 0; i < 4; ++i)
            m.cpus[0]->Read(Data + 0x3220 + i * 16, &out[i], 8);
        return good;
    };
    // Near, down, up, to zero: each thread rounds its own way, by 53 bits again.
    unsigned long long out[4];
    bool good = third({0x27f, 0x67f, 0xa7f, 0xe7f}, out);
    for (unsigned i = 0; i < 4; ++i)
        if (out[i] != (i == 2 ? 0xaaaaaaaaaaaab000 : 0xaaaaaaaaaaaaa800))
            printf("       thread %u has %016llx\n", i, out[i]), good = false;
    Check(good, "it goes back to doubles when no thread needs more");
    good = third({0x37f, 0x27f, 0x27f, 0x27f}, out);
    if (out[0] != 0xaaaaaaaaaaaaaaab)
        printf("       the thread has %016llx\n", out[0]), good = false;
    Check(good, "it stays at 80 bits while one does");
}
double Seconds(Machine &m)
{
    // Work of their own: mov ecx, N / again: imul eax, eax, 1664525 / add eax, 1013904223 / xor edx, eax / mov [esi], edx / dec ecx / jnz again
    Put(*m.cpus[0], Code + 0xa00,
        With({0xb9, 0, 0, 0, 0, 0x69, 0xc0, 0x0d, 0x66, 0x19, 0, 5, 0x5f, 0xf3, 0x6e, 0x3c, 0x31, 0xc2, 0x89, 0x16, 0x49, 0x75, 0xee, 0xcd, 0x2e},
             {{1, 100000000}}));
    const auto start = std::chrono::steady_clock::now();
    m.Run([](unsigned) { return Code + 0xa00; }, [](unsigned i, Cpu &cpu) { cpu.Set(Reg::Esi, Data + 0x4000 + i * 0x100); });
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
} // namespace
int main()
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    HostThreads(true);
    {
        Machine m(4);
        Check(m.good, "a process gets four processors");
        if (!m.good)
            return 1;
        Atomics(m);
        Order(m);
        Changes(m);
        Crooked(m);
        Precision(m);
        Return(m);
    }
    Machine one(1), four(4);
    const double alone = Seconds(one), together = Seconds(four);
    printf("       the same work: one thread %.2f s, four times of it on four threads %.2f s\n", alone, together);
    Check(together < alone * 2.5, "threads run beside each other");
    printf("CPU THREADS %s\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
