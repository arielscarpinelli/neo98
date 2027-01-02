// SPDX-License-Identifier: GPL-2.0-or-later
// A thread of the host for each thread of Windows. The host shares out its
// processors; code of user mode runs at the same time on as many as there are.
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

unsigned Kernel::Processors() const
{
    return options.threads ? std::clamp(std::thread::hardware_concurrency(), 1u, 32u) : 1;
}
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
    if (thread.asleep && Runnable(thread))
        thread.awake.notify_one();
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
    if (!hosting || thread->hosted)
        return;
    // A descriptor table no other thread of the process has. Those of the
    // system never show a block in FS and share the first.
    while (thread->teb && (!thread->slot || std::any_of(threads.begin(), threads.end(), [&](const auto &other) {
               return other != thread && other->process == thread->process && other->slot == thread->slot && (other->hosted || other->state != Thread::State::Ended);
           })))
        if (++thread->slot == 1024)
            return Fail("A process has too many threads");
    struct Start { Kernel *kernel; std::shared_ptr<Thread> thread; };
    auto *start = new Start{this, thread};
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 4 << 20);    // FEXCore compiles on it
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t made;
    thread->hosted = true;
    ++hosts;
    const int error = pthread_create(&made, &attributes, [](void *given) -> void * {
        const std::unique_ptr<Start> start(static_cast<Start *>(given));
        start->kernel->Live(*start->thread);
        return nullptr;
    }, start);
    pthread_attr_destroy(&attributes);
    if (!error)
        return;
    delete start;
    thread->hosted = false;
    --hosts;
    Fail("The host gives no more threads");
}
// On one processor a thread that makes another goes on until its turn is over
// or it waits. Programs of the time rely on it without knowing: FMOD starts a
// thread first and makes the critical section for it afterwards. Here the new
// thread would run at once, while the other still has code to translate. Work
// on a disk ends the head start: LSASS saves its keys after it made a thread,
// and then counts on what the thread did in the meantime.
void Kernel::HeadStart(Thread &thread)
{
    const auto maker = std::exchange(thread.maker, nullptr);
    thread.fresh = false;
    if (!maker)
        return;
    const auto turn = InterruptTime() + 100000;    // 10 ms
    const unsigned yields = maker->yields;
    while (!ended && thread.state == Thread::State::Ready && !thread.suspended && maker->hosted && !maker->suspended &&
           maker->state == Thread::State::Ready && maker->yields == yields && !thread.eager && InterruptTime() < turn)
    {
        Release();
        usleep(100);
        Claim();
    }
}
// A new thread that gets a higher priority runs at once on one processor, and
// whoever gave it goes on when it waits for the first time.
void Kernel::GiveWay(Thread &thread, Thread &target)
{
    if (!hosting || target.slept || target.suspended || &target == &thread || target.process != thread.process)
        return;
    target.eager = true;
    const bool result = no_result, inherit = inherit_handle;
    const auto turn = InterruptTime() + 300000;    // 30 ms
    while (!ended && !target.slept && target.state != Thread::State::Ended && thread.state != Thread::State::Ended && InterruptTime() < turn)
    {
        Release();
        usleep(50);
        Claim();
        SwitchTo(thread);
        memory->kernel = thread.in_kernel;
    }
    no_result = result;
    inherit_handle = inherit;
}
void Kernel::Live(Thread &thread)
{
    own = &thread;
    Claim();
    X86::Cpu *view = nullptr;
    if (!ended && thread.state != Thread::State::Ended)
    {
        if (thread.process->cpu->NewThread(view))
            Fail("No processor for a thread");
        else
        {
            view->Restore(thread.registers);
            thread.view = view;
            PointTable(thread);
        }
    }
    while (!ended && thread.state != Thread::State::Ended)
    {
        if (!Runnable(thread))
        {
            thread.asleep = true;
            thread.slept |= thread.state == Thread::State::Waiting;    // not while it is made
            holding = false;
            std::unique_lock guard(big, std::adopt_lock);
            if (thread.state == Thread::State::Waiting && thread.deadline && !thread.suspended)
            {
                const auto time = InterruptTime();
                const auto left = std::min<unsigned long long>(thread.deadline > time ? thread.deadline - time : 0, 36000000000);    // an hour
                thread.awake.wait_for(guard, std::chrono::nanoseconds(left * 100));
            }
            else
                thread.awake.wait(guard);
            guard.release();
            holding = true;
            thread.asleep = false;
            if (thread.state == Thread::State::Waiting && thread.deadline && thread.deadline <= InterruptTime())
                Wake();
            if (deep && Runnable(thread))
                Kick();    // it may do something that has to be looked after
            continue;
        }
        if (thread.fresh)
        {
            HeadStart(thread);
            continue;
        }
        SwitchTo(thread);
        if (thread.state == Thread::State::Waiting)
        {
            memory->kernel = true;
            RunKernelApc(thread);
            continue;
        }
        Prepare(thread);
        if (thread.state == Thread::State::Ended)
            break;
        if (!Runnable(thread) || ended)    // the rest of a service waits again
            continue;
        const unsigned at = Get(Reg::Eip);
        unsigned error;
        if (thread.in_kernel)
        {
            error = cpu->Run(at, 0);
        }
        else
        {
            thread.in_user = true;
            Release();
            error = view->Run(at, 0);
            Claim();
            thread.in_user = false;
            SwitchTo(thread);
        }
        if (ended)
            break;
        if (Finish(thread, error))
        {
            // Kernel code that computes for long, or somebody who yields.
            Release();
            sched_yield();
            Claim();
        }
    }
    if (current == &thread)
        Vacate();
    thread.view = nullptr;
    delete view;
    thread.hosted = false;
    --hosts;
    Release();
    Kick();
    own = nullptr;
}
void Kernel::Supervise()
{
    Claim();
    hosting = true;
    for (size_t i = 0; i < threads.size(); ++i)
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
            if (!thread->hosted)
                continue;
            if (thread->state == Thread::State::Ended || Runnable(*thread))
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
        for (const auto &thread : threads)
        {
            if (thread->view)
                thread->view->RequestStop();
            thread->awake.notify_one();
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
