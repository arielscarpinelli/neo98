// SPDX-License-Identifier: GPL-2.0-or-later
// A thread of the host for each process of Windows. The host shares out its
// processors; programs run at the same time on as many as there are. The
// threads of one process take turns on its host thread, as on a machine with
// one processor, which is what Windows sees. So they need no more than that
// from the memory: an x86 shows the stores of a thread to others in their
// order, an ARM host does it only with slower instructions, which cost
// Quake III a fifth of its pictures.
// The kernel, WIN32K.SYS included, has one lock: a thread holds it from the
// trap that brings it here until it goes back to user mode, and gives it away
// while it waits. Everything else in src/nt is written for the holder alone,
// as it is where all threads take turns on one thread of the host.
// The first host thread supervises: input, timers, sound and network.
#include "nt_kernel.h"
#include "../net_host.h"
#include <algorithm>
#include <chrono>
#include <pthread.h>
#include <sched.h>
#include <thread>
#include <unistd.h>
namespace Nt
{
using X86::Reg;
thread_local Thread *Kernel::own = nullptr;
thread_local bool Kernel::holding = false;

void Kernel::Claim()
{
    big.lock();
    holding = true;
}
void Kernel::Release()
{
    holding = false;
    big.unlock();
}
// Nobody's turn: what stands in a processor is put away.
void Kernel::Vacate()
{
    if (!current)
        return;
    if (current->state != Thread::State::Ended)
    {
        if (!current->view || current->view != cpu)
            cpu->Save(current->registers);
        if (current->in_kernel)
            current->exceptions = system->Get<unsigned>(0xffdff000);
    }
    current = nullptr;
    Enter(now);
}
// The supervisor looks around at once.
void Kernel::Kick()
{
    if (!hosting)
        return;
    {
        const std::lock_guard guard(inbox_lock);
        kicked = true;
    }
    StirSupervisor();
}
void Kernel::StirSupervisor()
{
    inbox_filled.notify_one();
    const std::lock_guard guard(inbox_lock);
    if (watching)
        NetHost::Current()->Interrupt();
}
bool Kernel::Runnable(const Thread &thread) const
{
    if (thread.state == Thread::State::Ended)
        return true;    // to go away
    if (thread.suspended)
        return false;
    if (thread.state == Thread::State::Waiting)    // it may hold off such calls (KernelApcDisable)
        return thread.in_kernel && !thread.kernel_apcs.empty() && !system->Get<unsigned>(thread.body + 0xd4);
    return true;
}
void Kernel::Rouse(Thread &thread)
{
    if (thread.process->asleep && Runnable(thread))
        thread.process->awake.notify_one();
}
// Somebody outside of the process ended a wait of the thread: it goes before
// the one whose turn it is, as Windows lifts a thread that waited.
void Kernel::Hurry(Thread &thread)
{
    if (!hosting || (own && own->process == thread.process))
        return;
    thread.process->urgent = &thread;
    if (const auto *standing = thread.process->standing; standing && standing->in_user)
        standing->view->RequestStop();
}
// Until the target is no longer in code of user mode.
void Kernel::StandStill(Thread &thread, Thread &target)
{
    const bool result = no_result, inherit = inherit_handle;
    while (target.in_user && !ended)
    {
        target.view->RequestStop();
        Release();
        usleep(20);
        Claim();
        SwitchTo(thread);
        memory->kernel = thread.in_kernel;
    }
    no_result = result;
    inherit_handle = inherit;
}
void Kernel::OnPause(bool waiting, void *context)
{
    static thread_local bool let_go;
    auto &kernel = *static_cast<Kernel *>(context);
    if (waiting)
    {
        if ((let_go = own && holding))
            kernel.Release();
    }
    else if (let_go)
    {
        kernel.Claim();
        kernel.SwitchTo(*own);
        kernel.memory->kernel = true;
    }
}
void Kernel::Host(const std::shared_ptr<Thread> &thread)
{
    if (!hosting)
        return;
    // The first descriptor table of a process is for threads of others that
    // work in its memory, and for those of the kernel, which show no block in FS.
    thread->slot = thread->teb ? 1 : 0;
    Process &process = *thread->process;
    if (process.hosted)
        return Rouse(*thread);
    struct Start { Kernel *kernel; Process *process; };
    auto *start = new Start{this, &process};
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 4 << 20);    // FEXCore compiles on it
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t made;
    process.hosted = true;
    ++hosts;
    const int error = pthread_create(&made, &attributes, [](void *given) -> void * {
        const std::unique_ptr<Start> start(static_cast<Start *>(given));
        start->kernel->Live(*start->process);
        return nullptr;
    }, start);
    pthread_attr_destroy(&attributes);
    if (!error)
        return;
    delete start;
    process.hosted = false;
    --hosts;
    Fail("The host gives no more threads");
}
// Whose turn it is in the process: who hurries, or the next one behind the
// last. Null when all of them wait; over when none is left.
Thread *Kernel::NextOf(Process &process, bool &over)
{
    over = true;
    Thread *behind = nullptr, *before = nullptr;
    Thread *const urgent = std::exchange(process.urgent, nullptr);
    bool passed = false;
    for (const auto &thread : threads)
    {
        if (thread->process != &process || thread->state == Thread::State::Ended)
            continue;
        over = false;
        if (Runnable(*thread))
        {
            if (thread.get() == urgent)
                return urgent;
            auto *&found = passed ? behind : before;
            if (!found && thread->id != process.last)
                found = thread.get();
        }
        passed = passed || thread->id == process.last;
    }
    if (behind || before)
        return behind ? behind : before;
    return process.standing && process.standing->state != Thread::State::Ended && Runnable(*process.standing) ? process.standing : nullptr;
}
// The registers of a thread go into the processor of the process, and those of
// the one before out of it.
void Kernel::Stand(Process &process, Thread *thread)
{
    Thread *const before = process.standing;
    if (before == thread)
        return;
    if (before)
    {
        if (current == before)
            Vacate();
        before->view = nullptr;
        // Attached to another process it has them in the processor there.
        if (before->state != Thread::State::Ended && before->Space() == &process)
            process.view->Save(before->registers);
    }
    process.standing = own = thread;
    if (!thread)
        return;
    process.last = thread->id;
    thread->view = process.view;
    if (thread->Space() == &process)
        process.view->Restore(thread->registers);
    PointTable(*thread);
}
void Kernel::Live(Process &process)
{
    Claim();
    if (!ended && process.cpu->NewThread(process.view))
        Fail("No processor for a process");
    bool next = true, over = false;
    unsigned long long turn_ends = 0;
    while (!ended)
    {
        // What came from outside while a thread was in user mode.
        for (auto &arrival : std::exchange(process.arrivals, {}))
            arrival();
        Thread *thread = process.standing;
        if (next || process.urgent || !thread || thread->state == Thread::State::Ended || !Runnable(*thread) ||
            (!thread->in_kernel && InterruptTime() >= turn_ends))
        {
            next = false;
            thread = NextOf(process, over);
            if (over)
                break;
            if (!thread)
            {
                Sleep(process);
                continue;
            }
            Stand(process, thread);
            turn_ends = InterruptTime() + 150000;    // 15 ms
        }
        SwitchTo(*thread);
        if (thread->state == Thread::State::Waiting)
        {
            memory->kernel = true;
            RunKernelApc(*thread);
            continue;
        }
        Prepare(*thread);
        if (ended || thread->state == Thread::State::Ended || !Runnable(*thread))    // the rest of a service waits again
            continue;
        const unsigned at = Get(Reg::Eip);
        unsigned error;
        if (thread->in_kernel)
            error = cpu->Run(at, 0);
        else
        {
            thread->in_user = true;
            Release();
            error = process.view->Run(at, 0);
            Claim();
            thread->in_user = false;
            SwitchTo(*thread);
        }
        if (ended)
            break;
        if (Finish(*thread, error))
        {
            // Kernel code that computes for long, or somebody who yields.
            next = true;
            Release();
            sched_yield();
            Claim();
        }
    }
    Stand(process, nullptr);
    process.urgent = nullptr;
    delete std::exchange(process.view, nullptr);
    process.hosted = false;
    --hosts;
    Release();
    Kick();
}
// Until one of its threads has something to do.
void Kernel::Sleep(Process &process)
{
    unsigned long long until = ~0ull;
    for (const auto &thread : threads)
        if (thread->process == &process && thread->state == Thread::State::Waiting && thread->deadline && !thread->suspended)
            until = std::min(until, thread->deadline);
    process.asleep = true;
    holding = false;
    std::unique_lock guard(big, std::adopt_lock);
    if (until != ~0ull)
    {
        const auto time = InterruptTime();
        const auto left = std::min<unsigned long long>(until > time ? until - time : 0, 36000000000);    // an hour
        process.awake.wait_for(guard, std::chrono::nanoseconds(left * 100));
    }
    else
        process.awake.wait(guard);
    guard.release();
    holding = true;
    process.asleep = false;
    if (until <= InterruptTime())
        Wake();
    if (deep)
        Kick();    // it may do something that has to be looked after
}
void Kernel::Supervise()
{
    Claim();
    hosting = true;
    for (size_t i = 0; i < threads.size(); ++i)
        if (threads[i]->state != Thread::State::Ended)
            Host(threads[i]);
    bool hasty = false;
    while (!ended)
    {
        Vacate();
        if (options.window)
            TakeInput();
        auto next = script.empty() ? ~0ull : RunScript();
        if (ended)
            break;
        if (!spent.empty())
            Reap();
        bool sleeping = PollSound();
        const bool network = PollNetwork();
        Wake();
        RefreshSharedData();
        const auto soon = InterruptTime() + 50000;    // 5 ms
        // A socket that ended the last wait at once may do so for ever, for
        // something the guest knows already: then a look every 5 ms.
        const bool watch = network && !hasty && WatchNetwork(next);
        if (sleeping || (network && !watch))
            next = std::min(next, soon);
        sleeping |= network || next != ~0ull;
        bool busy = false;
        for (const auto &thread : threads)
        {
            if (thread->state == Thread::State::Ended)
                continue;
            if (Runnable(*thread))
            {
                busy = true;
                Rouse(*thread);
            }
            else
                sleeping = sleeping || (thread->state == Thread::State::Waiting && thread->deadline);
        }
        if (!timers.empty())
            sleeping = true, next = std::min(next, RunTimers());
        if (const auto due = RunUserTimers(); due != ~0ull)
            sleeping = true, next = std::min(next, due);
        if (!sleeping && !busy && !options.window)
        {
            std::string text = "Every thread waits for something that never comes:";
            for (const auto &thread : threads)
                if (thread->state == Thread::State::Waiting)
                    text += Format(" [%03x/%03x]", thread->process->id, thread->id);
            Fail(text);
            break;
        }
        if (busy)
            next = std::min(next, soon);
        deep = next > soon;
        const auto time = InterruptTime();
        const auto most = std::min<unsigned long long>(next > time ? next - time : 0, 10000000);    // a second
        Release();
        {
            std::unique_lock guard(inbox_lock);
            if (!watch)
                inbox_filled.wait_for(guard, std::chrono::nanoseconds(most * 100), [this] { return kicked || !inbox.empty(); });
            else if (!kicked && inbox.empty())
            {
                watching = true;
                guard.unlock();
                NetHost::Current()->WaitWatched(unsigned((most + 9999) / 10000));
                guard.lock();
                watching = false;
            }
            hasty = watch && !kicked && InterruptTime() < std::min(soon, time + most);
            kicked = false;
        }
        Claim();
        deep = false;
    }
    while (hosts)
    {
        for (const auto &process : processes)
        {
            if (process->view)
                process->view->RequestStop();
            process->awake.notify_one();
        }
        Release();
        usleep(1000);
        Claim();
    }
    Vacate();
    hosting = false;
    Release();
}
} // namespace Nt
