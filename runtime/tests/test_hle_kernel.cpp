// The cooperative kernel with the OS thread HLE: guest functions are host functions
// installed in the dispatch table, and OS calls go through HLE trampolines exactly
// as lifted code makes them.
#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "hle/kernel.h"
#include "hle/modules.h"
#include "redshell/hle.h"

using namespace redshell;
using namespace redshell::hle;

namespace {

constexpr HleImport kImports[] = {
    {0x80000100, "OSCreateThread", nullptr},     {0x80000104, "OSResumeThread", nullptr},
    {0x80000108, "OSJoinThread", nullptr},       {0x8000010C, "OSExitThread", nullptr},
    {0x80000110, "OSInitMutex", nullptr},        {0x80000114, "OSLockMutex", nullptr},
    {0x80000118, "OSUnlockMutex", nullptr},      {0x8000011C, "OSInitMessageQueue", nullptr},
    {0x80000120, "OSSendMessage", nullptr},      {0x80000124, "OSReceiveMessage", nullptr},
    {0x80000128, "OSCreateAlarm", nullptr},      {0x8000012C, "OSSetAlarm", nullptr},
    {0x80000130, "OSSetPeriodicAlarm", nullptr}, {0x80000134, "OSCancelAlarm", nullptr},
    {0x80000138, "OSSleepTicks", nullptr},       {0x8000013C, "OSSleepThread", nullptr},
    {0x80000140, "OSPanic", nullptr},            {0x80000144, "OSCancelThread", nullptr},
    {0x80000148, "OSSuspendThread", nullptr},
};

// Makes an OS call through its trampoline: handler, then the kernel's epilogue (safe point).
void os(const char* name, PpcContext& ctx, Memory& mem, std::initializer_list<uint32_t> args) {
    uint32_t reg = 3;
    for (const uint32_t arg : args) ctx.r[reg++] = arg;
    for (uint32_t slot = 0; slot < std::size(kImports); ++slot) {
        if (std::string_view(kImports[slot].name) == name) return hle_call(slot, ctx, mem);
    }
    FAIL() << "no import " << name;
}

constexpr uint32_t kBoot = 0x80001000;
constexpr uint32_t kWorker = 0x80001100;
constexpr uint32_t kMutexWaiter = 0x80001200;
constexpr uint32_t kConsumer = 0x80001300;
constexpr uint32_t kAlarmHandler = 0x80001400;
constexpr uint32_t kPanickingHandler = 0x80001500;
constexpr uint32_t kMutexHolder = 0x80001600;
constexpr uint32_t kLockingHandler = 0x80001700;
constexpr uint32_t kCancellingHandler = 0x80001800;
constexpr uint32_t kSelfCancelled = 0x80001900;
constexpr uint32_t kSuspendingHandler = 0x80001A00;
constexpr uint32_t kSelfSuspended = 0x80001B00;
constexpr uint32_t kThreadA = 0x80100000;
constexpr uint32_t kThreadB = 0x80100400;
constexpr uint32_t kMutex = 0x80100800;
constexpr uint32_t kQueue = 0x80100840;
constexpr uint32_t kQueueSlots = 0x80100880;
constexpr uint32_t kAlarm = 0x801008C0;
constexpr uint32_t kScratch = 0x80100900;
constexpr uint32_t kSleepQueue = 0x80100940;
constexpr uint32_t kPanicText = 0x80100980;

std::vector<std::string> g_log;
GuestFunction g_boot_body = nullptr;
std::vector<Ticks> g_alarm_times;
bool g_alarm_in_interrupt = false;

void create(PpcContext& ctx, Memory& mem, uint32_t thread, uint32_t entry, uint32_t param, int priority) {
    const uint32_t stack_top = 0x80400000 + (thread - kThreadA) * 0x40;
    os("OSCreateThread", ctx, mem, {thread, entry, param, stack_top, 0x4000, static_cast<uint32_t>(priority), 0});
    ASSERT_EQ(ctx.r[3], 1u);
}

void boot(PpcContext& ctx, Memory& mem) { g_boot_body(ctx, mem); }

void worker(PpcContext& ctx, Memory&) {
    g_log.push_back("worker " + std::to_string(ctx.r[3]));
    ctx.r[3] += 100;  // returning from the entry point exits with r3
}

void mutex_waiter(PpcContext& ctx, Memory& mem) {
    g_log.push_back("waiter locks");
    os("OSLockMutex", ctx, mem, {kMutex});
    g_log.push_back("waiter owns");
    os("OSUnlockMutex", ctx, mem, {kMutex});
}

void consumer(PpcContext& ctx, Memory& mem) {
    for (int i = 0; i < 3; ++i) {
        os("OSReceiveMessage", ctx, mem, {kQueue, kScratch, 1});
        g_log.push_back("got " + std::to_string(mem.read32(kScratch)));
    }
}

void alarm_handler(PpcContext& ctx, Memory&) {
    EXPECT_EQ(ctx.r[3], kAlarm);
    g_alarm_in_interrupt = Kernel::get().in_interrupt();
    g_alarm_times.push_back(Kernel::get().now());
}

// An interrupt handler that panics: nothing after OSPanic may run.
void panicking_handler(PpcContext& ctx, Memory& mem) {
    g_log.push_back("handler panics");
    mem.write32(kPanicText, 0x626F6F6D);  // "boom"
    mem.write32(kPanicText + 4, 0);
    os("OSPanic", ctx, mem, {kPanicText, 42, kPanicText});
    g_log.push_back("handler continued after OSPanic");
}

// Locks the mutex and returns from its entry point without unlocking it.
void mutex_holder(PpcContext& ctx, Memory& mem) {
    os("OSLockMutex", ctx, mem, {kMutex});
    g_log.push_back("holder returns");
}

// An alarm handler that takes a mutex: interrupt handlers have no thread to own it.
void locking_handler(PpcContext& ctx, Memory& mem) {
    g_log.push_back("handler locks");
    os("OSLockMutex", ctx, mem, {kMutex});
    g_log.push_back("handler owns");
}

// An alarm handler that cancels the thread it interrupted.
void cancelling_handler(PpcContext& ctx, Memory& mem) {
    g_log.push_back("handler cancels");
    os("OSCancelThread", ctx, mem, {kThreadA});
}

// Arms an alarm that is due at this call's own safe point, then would keep running.
void self_cancelled(PpcContext& ctx, Memory& mem) {
    os("OSCreateAlarm", ctx, mem, {kAlarm});
    os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, 1, kCancellingHandler});
    g_log.push_back("cancelled thread continued");
}

// An alarm handler that suspends the thread it interrupted.
void suspending_handler(PpcContext& ctx, Memory& mem) {
    g_log.push_back("handler suspends");
    os("OSSuspendThread", ctx, mem, {kThreadA});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), 0);
}

// Arms an alarm that suspends this thread at this call's own safe point.
void self_suspended(PpcContext& ctx, Memory& mem) {
    os("OSCreateAlarm", ctx, mem, {kAlarm});
    os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, 1, kSuspendingHandler});
    g_log.push_back("suspended thread resumed");
}

constexpr FunctionEntry kFunctions[] = {
    {kBoot, &boot},
    {kWorker, &worker},
    {kMutexWaiter, &mutex_waiter},
    {kConsumer, &consumer},
    {kAlarmHandler, &alarm_handler},
    {kPanickingHandler, &panicking_handler},
    {kMutexHolder, &mutex_holder},
    {kLockingHandler, &locking_handler},
    {kCancellingHandler, &cancelling_handler},
    {kSelfCancelled, &self_cancelled},
    {kSuspendingHandler, &suspending_handler},
    {kSelfSuspended, &self_suspended},
};

void bind_os_handlers() {
    set_function_table(kFunctions);
    hle::register_handlers(os_thread_handlers());
    hle::register_handlers(os_system_handlers());
    const hle::BindReport report = hle::bind(kImports);
    ASSERT_TRUE(report.missing.empty());
    g_log.clear();
    g_alarm_times.clear();
    g_alarm_in_interrupt = false;
}

// The guest active-thread list from head to tail (stops at 16 entries, so a cycle shows up as 16).
std::vector<uint32_t> active_threads(const Memory& mem) {
    std::vector<uint32_t> list;
    for (uint32_t at = mem.read32(kLowActiveHead); at != 0 && list.size() < 16; at = mem.read32(at + os_thread::kLinkActive)) {
        list.push_back(at);
    }
    return list;
}

class HleKernel : public ::testing::Test {
protected:
    void SetUp() override { bind_os_handlers(); }
    void TearDown() override { set_function_table({}); }

    void run(GuestFunction body) {
        g_boot_body = body;
        kernel.boot(kBoot);
        kernel.run();
    }

    Memory mem;
    Kernel kernel{mem, {0x80F00000, 0x80F00100, 1000}};
};

TEST_F(HleKernel, HigherPriorityThreadsPreemptAndJoinReturnsExitValues) {
    run([](PpcContext& ctx, Memory& mem) {
        create(ctx, mem, kThreadA, kWorker, 1, 10);
        create(ctx, mem, kThreadB, kWorker, 2, 20);
        os("OSResumeThread", ctx, mem, {kThreadB});  // lower priority than the boot thread (16): waits
        os("OSResumeThread", ctx, mem, {kThreadA});  // higher: runs to completion right here
        g_log.push_back("boot");
        os("OSJoinThread", ctx, mem, {kThreadB, kScratch});  // blocks until B ran
        g_log.push_back("joined B " + std::to_string(mem.read32(kScratch)));
        os("OSJoinThread", ctx, mem, {kThreadA, kScratch});
        g_log.push_back("joined A " + std::to_string(mem.read32(kScratch)));
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"worker 1", "boot", "worker 2", "joined B 102", "joined A 101"}));
    EXPECT_FALSE(kernel.failed());
    EXPECT_EQ(mem.read16(kThreadA + os_thread::kState), static_cast<uint16_t>(ThreadState::Dead));
}

TEST_F(HleKernel, MutexBlocksUntilTheOwnerUnlocks) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSInitMutex", ctx, mem, {kMutex});
        os("OSLockMutex", ctx, mem, {kMutex});
        os("OSLockMutex", ctx, mem, {kMutex});  // recursive
        create(ctx, mem, kThreadA, kMutexWaiter, 0, 10);
        os("OSResumeThread", ctx, mem, {kThreadA});
        g_log.push_back("boot unlocks");
        os("OSUnlockMutex", ctx, mem, {kMutex});
        EXPECT_EQ(mem.read32(kMutex + 0xC), 1u);  // still held once
        os("OSUnlockMutex", ctx, mem, {kMutex});
        g_log.push_back("boot done");
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"waiter locks", "boot unlocks", "waiter owns", "boot done"}));
}

TEST_F(HleKernel, MessageQueueWakesBlockedReceivers) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSInitMessageQueue", ctx, mem, {kQueue, kQueueSlots, 2});
        os("OSReceiveMessage", ctx, mem, {kQueue, kScratch, 0});
        EXPECT_EQ(ctx.r[3], 0u);  // empty, non-blocking
        create(ctx, mem, kThreadA, kConsumer, 0, 10);
        os("OSResumeThread", ctx, mem, {kThreadA});  // consumer blocks on the empty queue
        for (uint32_t message = 1; message <= 3; ++message) {
            g_log.push_back("send " + std::to_string(message));
            os("OSSendMessage", ctx, mem, {kQueue, message, 1});
        }
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"send 1", "got 1", "send 2", "got 2", "send 3", "got 3"}));
}

TEST_F(HleKernel, AlarmsFireInInterruptContextAtVirtualTimes) {
    run([](PpcContext& ctx, Memory& mem) {
        const Ticks start = Kernel::get().now();
        const Ticks delay = ticks_from_us(1000);
        os("OSCreateAlarm", ctx, mem, {kAlarm});
        os("OSSetAlarm", ctx, mem, {kAlarm, 0, static_cast<uint32_t>(delay >> 32), static_cast<uint32_t>(delay), kAlarmHandler});
        const Ticks sleep = ticks_from_us(2000);
        os("OSSleepTicks", ctx, mem, {static_cast<uint32_t>(sleep >> 32), static_cast<uint32_t>(sleep)});
        ASSERT_EQ(g_alarm_times.size(), 1u);
        EXPECT_GE(g_alarm_times[0], start + delay);
        EXPECT_LT(g_alarm_times[0], start + sleep);
        EXPECT_GE(Kernel::get().now(), start + sleep);

        const Ticks period = ticks_from_us(1000);
        const Ticks now = Kernel::get().now();
        os("OSSetPeriodicAlarm", ctx, mem,
           {kAlarm, 0, static_cast<uint32_t>(now >> 32), static_cast<uint32_t>(now), static_cast<uint32_t>(period >> 32),
            static_cast<uint32_t>(period), kAlarmHandler});
        const Ticks five_and_a_half = ticks_from_us(5500);
        os("OSSleepTicks", ctx, mem, {static_cast<uint32_t>(five_and_a_half >> 32), static_cast<uint32_t>(five_and_a_half)});
        os("OSCancelAlarm", ctx, mem, {kAlarm});
        Kernel::get().stop("done", false);
    });
    EXPECT_TRUE(g_alarm_in_interrupt);
    EXPECT_EQ(g_alarm_times.size(), 1u + 5u);
}

TEST_F(HleKernel, ReportsADeadlockWhenEveryThreadBlocks) {
    run([](PpcContext& ctx, Memory& mem) { os("OSSleepThread", ctx, mem, {kSleepQueue}); });
    EXPECT_TRUE(kernel.failed());
    EXPECT_NE(kernel.stop_reason().find("deadlock"), std::string::npos);
}

TEST_F(HleKernel, ReportsAHangWhenEveryThreadBlocksWhileOnlyPeriodicEventsRun) {
    run([](PpcContext& ctx, Memory& mem) {
        // A 50 Hz periodic alarm, like the VI retrace, keeps the event queue from ever emptying.
        const Ticks period = kTicksPerSecond / 50;
        const Ticks now = Kernel::get().now();
        os("OSCreateAlarm", ctx, mem, {kAlarm});
        os("OSSetPeriodicAlarm", ctx, mem,
           {kAlarm, 0, static_cast<uint32_t>(now >> 32), static_cast<uint32_t>(now), static_cast<uint32_t>(period >> 32),
            static_cast<uint32_t>(period), kAlarmHandler});
        os("OSSleepThread", ctx, mem, {kSleepQueue});  // nobody ever wakes it
        g_log.push_back("boot woke up");
    });
    EXPECT_TRUE(kernel.failed());
    EXPECT_NE(kernel.stop_reason().find("guest hung"), std::string::npos) << kernel.stop_reason();
    EXPECT_TRUE(g_log.empty());
    // Stopped after the 3 s timeout (150 periods at 50 Hz), not later.
    EXPECT_GE(g_alarm_times.size(), 149u);
    EXPECT_LE(g_alarm_times.size(), 151u);
}

TEST_F(HleKernel, ThreadsWokenByAPeriodicEventAreNotHung) {
    run([](PpcContext&, Memory&) {
        Kernel& kernel = Kernel::get();
        const WaitKey retrace = host_wait_key(0x1234);
        const Ticks period = kTicksPerSecond / 50;
        kernel.schedule(kernel.now() + period, [retrace](PpcContext&) { Kernel::get().wake_all(retrace); }, period);
        for (int frame = 0; frame < 250; ++frame) kernel.block_current(retrace);  // 5 s of frames
        kernel.stop("done", false);
    });
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    EXPECT_GE(kernel.now() - 1000, 5 * kTicksPerSecond);
}

// With a network request outstanding, every guest thread blocked and a 100 Hz periodic
// event that does 5 ms of frame work. When `anchored`, the event also paces itself and
// anchors the kernel's real time like redshell_play's VI retrace. Returns the real time
// 10 periods took.
using SteadyClock = std::chrono::steady_clock;
bool g_anchored;
SteadyClock::time_point g_deadline;
int g_events;

std::chrono::duration<double> idle_with_host_io(Kernel& kernel, bool anchored) {
    constexpr int kPeriods = 10;
    constexpr Ticks kPeriod = kTicksPerSecond / 100;
    g_anchored = anchored;
    g_events = 0;
    g_boot_body = [](PpcContext&, Memory&) {
        Kernel& kernel = Kernel::get();
        kernel.begin_host_io();
        g_deadline = SteadyClock::now();
        if (g_anchored) kernel.anchor_real_time(g_deadline);
        kernel.schedule(kernel.now() + kPeriod, [](PpcContext&) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (g_anchored) {
                g_deadline += std::chrono::milliseconds(10);
                std::this_thread::sleep_until(g_deadline);
                Kernel::get().anchor_real_time(g_deadline);
            }
            if (++g_events == kPeriods) Kernel::get().stop("done", false);
        }, kPeriod);
        kernel.block_current(host_wait_key(0x1234));  // the answer never comes
    };
    const auto start = SteadyClock::now();
    kernel.boot(kBoot);
    kernel.run();
    const auto real = SteadyClock::now() - start;
    EXPECT_EQ(g_events, kPeriods);
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    EXPECT_EQ(kernel.now() - 1000, kPeriods * kPeriod);
    return real;
}

TEST_F(HleKernel, IdleWithHostIoWaitsInRealTimeBeforeAnAnchor) {
    // Headless runs, or a periodic event before VI paces: the 10 ms periods pass in real
    // time, on top of the events' own 5 ms.
    EXPECT_GE(idle_with_host_io(kernel, false), std::chrono::milliseconds(140));
}

TEST_F(HleKernel, IdleWithHostIoDoesNotWaitAgainOnTopOfAnchoredFrames) {
    // Paced runs: the frame work fits inside each 10 ms period instead of adding to it.
    const auto real = idle_with_host_io(kernel, true);
    EXPECT_GE(real, std::chrono::milliseconds(95));
    EXPECT_LT(real, std::chrono::milliseconds(135));
}

TEST_F(HleKernel, AnchoredIdleWithHostIoFiresATimerAtItsRealTime) {
    // A one-shot timer due 30 ms in, well before the next 100 ms periodic event.
    static SteadyClock::time_point fired;
    static Ticks fired_at;
    g_boot_body = [](PpcContext&, Memory&) {
        Kernel& kernel = Kernel::get();
        kernel.begin_host_io();
        g_deadline = SteadyClock::now();
        kernel.anchor_real_time(g_deadline);
        const Ticks period = kTicksPerSecond / 10;
        kernel.schedule(kernel.now() + period, [](PpcContext&) {}, period);
        kernel.schedule(kernel.now() + ticks_from_us(30'000), [](PpcContext&) {
            fired = SteadyClock::now();
            fired_at = Kernel::get().now();
            Kernel::get().stop("done", false);
        });
        kernel.block_current(host_wait_key(0x1234));
    };
    kernel.boot(kBoot);
    kernel.run();
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    EXPECT_EQ(fired_at - 1000, ticks_from_us(30'000));
    EXPECT_GE(fired - g_deadline, std::chrono::milliseconds(29));
    EXPECT_LT(fired - g_deadline, std::chrono::milliseconds(90));
}

TEST_F(HleKernel, AnchoredIdleWithHostIoWakesPromptlyForAnAnswer) {
    // The answer arrives 20 ms in, long before the next 200 ms periodic event.
    static SteadyClock::time_point woke;
    static Ticks woke_at;
    g_events = 0;
    g_boot_body = [](PpcContext&, Memory&) {
        Kernel& kernel = Kernel::get();
        kernel.begin_host_io();
        g_deadline = SteadyClock::now();
        kernel.anchor_real_time(g_deadline);
        const Ticks period = kTicksPerSecond / 5;
        kernel.schedule(kernel.now() + period, [](PpcContext&) { ++g_events; }, period);
        kernel.block_current(host_wait_key(0x1234));
        woke = SteadyClock::now();
        woke_at = kernel.now();
        kernel.stop("done", false);
    };
    kernel.boot(kBoot);
    std::thread network([this] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        kernel.post_host_action([] {
            Kernel::get().end_host_io();
            Kernel::get().wake_all(host_wait_key(0x1234));
        });
    });
    kernel.run();
    network.join();
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    EXPECT_EQ(g_events, 0);  // the periodic event is not pulled in early
    EXPECT_LT(woke - g_deadline, std::chrono::milliseconds(150));
    EXPECT_GE(woke_at - 1000, ticks_from_us(18'000));  // virtual time kept up with real time
    EXPECT_LT(woke_at - 1000, kTicksPerSecond / 5);
}

TEST_F(HleKernel, AnAlarmAtASafePointCannotActAsTheInterruptedThread) {
    g_boot_body = [](PpcContext& ctx, Memory& mem) {
        os("OSInitMutex", ctx, mem, {kMutex});
        os("OSCreateAlarm", ctx, mem, {kAlarm});
        // Due at this call's own safe point, where kernel().current() is still the boot thread.
        os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, 1, kLockingHandler});
        g_log.push_back("boot continued");
    };
    kernel.boot(kBoot);
    EXPECT_THROW(kernel.run(), GuestFault);
    EXPECT_EQ(g_log, (std::vector<std::string>{"handler locks"}));
    EXPECT_EQ(mem.read32(kMutex + os_mutex::kThread), 0u);  // not locked on the boot thread's behalf
}

TEST_F(HleKernel, AnInterruptHandlerCanCancelTheThreadItInterrupted) {
    run([](PpcContext& ctx, Memory& mem) {
        create(ctx, mem, kThreadA, kSelfCancelled, 0, 10);
        os("OSResumeThread", ctx, mem, {kThreadA});  // runs until its own alarm cancels it
        os("OSJoinThread", ctx, mem, {kThreadA, kScratch});
        EXPECT_EQ(ctx.r[3], 1u);
        g_log.push_back("joined");
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"handler cancels", "joined"}));
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
}

TEST_F(HleKernel, AnInterruptHandlerCanSuspendTheThreadItInterrupted) {
    run([](PpcContext& ctx, Memory& mem) {
        create(ctx, mem, kThreadA, kSelfSuspended, 0, 10);
        os("OSResumeThread", ctx, mem, {kThreadA});  // runs until its own alarm suspends it
        g_log.push_back("boot");
        EXPECT_EQ(mem.read32(kThreadA + os_thread::kSuspend), 1u);
        EXPECT_EQ(mem.read16(kThreadA + os_thread::kState), static_cast<uint16_t>(ThreadState::Ready));
        os("OSResumeThread", ctx, mem, {kThreadA});  // higher priority: runs to completion here
        os("OSJoinThread", ctx, mem, {kThreadA, kScratch});
        EXPECT_EQ(ctx.r[3], 1u);
        g_log.push_back("joined");
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"handler suspends", "boot", "suspended thread resumed", "joined"}));
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
}

TEST_F(HleKernel, PanicInAnInterruptHandlerStopsAllGuestCode) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSCreateAlarm", ctx, mem, {kAlarm});
        // Due before this call's own safe point, which runs the handler on this thread.
        os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, 1, kPanickingHandler});
        g_log.push_back("boot continued after the panic");
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"handler panics"}));
    EXPECT_TRUE(kernel.stopped());
    EXPECT_TRUE(kernel.failed());
    EXPECT_NE(kernel.stop_reason().find("OSPanic"), std::string::npos) << kernel.stop_reason();
    EXPECT_NE(kernel.stop_reason().find("boom"), std::string::npos) << kernel.stop_reason();
}

TEST_F(HleKernel, PanicWhileEveryThreadSleepsStopsTheScheduler) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSCreateAlarm", ctx, mem, {kAlarm});
        const Ticks delay = ticks_from_us(100);
        os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, static_cast<uint32_t>(delay), kPanickingHandler});
        const Ticks sleep = ticks_from_us(1000);
        os("OSSleepTicks", ctx, mem, {0, static_cast<uint32_t>(sleep)});
        g_log.push_back("boot woke up");
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"handler panics"}));
    EXPECT_TRUE(kernel.failed());
}

TEST_F(HleKernel, ReturningFromTheEntryPointReleasesHeldMutexes) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSInitMutex", ctx, mem, {kMutex});
        create(ctx, mem, kThreadA, kMutexHolder, 0, 10);
        os("OSResumeThread", ctx, mem, {kThreadA});  // runs to completion, mutex still locked
        EXPECT_EQ(mem.read32(kMutex + 0x8), 0u);
        EXPECT_EQ(mem.read32(kMutex + 0xC), 0u);
        os("OSLockMutex", ctx, mem, {kMutex});  // would deadlock if the mutex were still held
        g_log.push_back("boot owns");
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"holder returns", "boot owns"}));
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
}

TEST_F(HleKernel, ReusingAnExitedThreadBlockKeepsTheActiveListIntact) {
    run([](PpcContext& ctx, Memory& mem) {
        create(ctx, mem, kThreadA, kWorker, 1, 10);
        create(ctx, mem, kThreadB, kWorker, 2, 20);
        EXPECT_EQ(active_threads(mem), (std::vector<uint32_t>{kThreadA, kThreadB}));
        os("OSResumeThread", ctx, mem, {kThreadA});  // exits; not joined, so it stays Moribund and listed
        EXPECT_EQ(mem.read16(kThreadA + os_thread::kState), static_cast<uint16_t>(ThreadState::Moribund));

        create(ctx, mem, kThreadA, kWorker, 3, 10);  // the same OSThread block, reused
        EXPECT_EQ(active_threads(mem), (std::vector<uint32_t>{kThreadB, kThreadA}));
        EXPECT_EQ(mem.read32(kLowActiveTail), kThreadA);
        os("OSResumeThread", ctx, mem, {kThreadA});
        os("OSJoinThread", ctx, mem, {kThreadA, kScratch});
        EXPECT_EQ(mem.read32(kScratch), 103u);
        EXPECT_EQ(active_threads(mem), (std::vector<uint32_t>{kThreadB}));
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(g_log, (std::vector<std::string>{"worker 1", "worker 3"}));
}

TEST_F(HleKernel, RejectsThreadsWithUnusableStacks) {
    run([](PpcContext& ctx, Memory& mem) {
        os("OSCreateThread", ctx, mem, {kThreadA, kWorker, 0, 0x4000, 0x8000, 10, 0});  // size above top
        EXPECT_EQ(ctx.r[3], 0u);
        os("OSCreateThread", ctx, mem, {kThreadA, kWorker, 0, 0x70004000, 0x4000, 10, 0});  // unmapped
        EXPECT_EQ(ctx.r[3], 0u);
        os("OSCreateThread", ctx, mem, {0, kWorker, 0, 0x80404000, 0x4000, 10, 0});  // no OSThread
        EXPECT_EQ(ctx.r[3], 0u);
        EXPECT_TRUE(active_threads(mem).empty());
        Kernel::get().stop("done", false);
    });
    EXPECT_FALSE(kernel.failed());
}

TEST(HleKernelLifetime, AlarmsOfAnEarlierKernelCannotCancelEventsOfTheNextOne) {
    bind_os_handlers();
    Memory mem;
    {
        Kernel first(mem, {0x80F00000, 0x80F00100, 1000});
        g_boot_body = [](PpcContext& ctx, Memory& mem) {
            os("OSCreateAlarm", ctx, mem, {kAlarm});
            os("OSSetAlarm", ctx, mem, {kAlarm, 0, 0, static_cast<uint32_t>(ticks_from_us(500)), kAlarmHandler});
            Kernel::get().stop("first kernel done", false);
        };
        first.boot(kBoot);
        first.run();
        ASSERT_EQ(first.alarm_events().size(), 1u);
    }
    Kernel second(mem, {0x80F00000, 0x80F00100, 1000});
    g_boot_body = [](PpcContext& ctx, Memory& mem) {
        Kernel& kernel = Kernel::get();
        EXPECT_TRUE(kernel.alarm_events().empty());
        // Gets the same event id the first kernel's alarm had.
        kernel.schedule(kernel.now() + ticks_from_us(100), [](PpcContext&) { g_log.push_back("event fired"); });
        os("OSCancelAlarm", ctx, mem, {kAlarm});  // stale state would cancel the event above
        os("OSSleepTicks", ctx, mem, {0, static_cast<uint32_t>(ticks_from_us(200))});
        kernel.stop("second kernel done", false);
    };
    second.boot(kBoot);
    second.run();
    set_function_table({});
    EXPECT_EQ(g_log, (std::vector<std::string>{"event fired"}));
    EXPECT_TRUE(g_alarm_times.empty());
    EXPECT_FALSE(second.failed()) << second.stop_reason();
}

TEST_F(HleKernel, TimeBaseWritesAreSharedByEveryThread) {
    run([](PpcContext& ctx, Memory& mem) {
        mtspr(ctx, mem, 284, 0);           // TBL
        mtspr(ctx, mem, 285, 0x00000123);  // TBU
        const uint64_t written = read_timebase(ctx);
        EXPECT_GE(written, 0x0000012300000000ull);
        EXPECT_LT(written, 0x0000012300100000ull);
        PpcContext other;  // another thread's or an interrupt's context
        EXPECT_GE(read_timebase(other), written);
        EXPECT_LT(read_timebase(other), 0x0000012300100000ull);
        EXPECT_EQ(Kernel::get().timebase() - Kernel::get().now(), Kernel::get().timebase_offset());
        Kernel::get().stop("done", false);
    });
}

TEST_F(HleKernel, GuestFaultsPropagateOutOfRun) {
    g_boot_body = [](PpcContext& ctx, Memory& mem) { dispatch(ctx, mem, 0x80009990); };
    kernel.boot(kBoot);
    EXPECT_THROW(kernel.run(), GuestFault);
}

}  // namespace
