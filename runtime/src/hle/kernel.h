#pragma once

// The cooperative Revolution OS kernel behind the thread, sync and device HLE.
//
// Every guest OSThread runs on a host fiber with its own PpcContext. Threads switch
// only inside HLE calls (blocking, yielding, waking a higher-priority thread), which
// is where the real OS reschedules too, so priorities behave as on hardware.
//
// Time is virtual: a 60.75 MHz time base that jumps to the next pending event when
// every thread is blocked, and advances slightly on each HLE call and time-base read
// so polling loops make progress. Device completions, alarms and VI retraces are
// events; they run in "interrupt context" (a separate PpcContext on a dedicated guest
// stack) when no thread is runnable or at a safe point of a thread with MSR[EE] set.
//
// Host work that takes real time (network I/O, DNS) runs on other host threads, which
// post completion actions back to the kernel thread. While such work is outstanding, an
// idle kernel waits for it in real time instead of jumping ahead or declaring a deadlock.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "hle/fiber.h"
#include "redshell/context.h"
#include "redshell/hooks.h"
#include "redshell/memory.h"

namespace redshell::hle {

using Ticks = uint64_t;
inline constexpr Ticks kTicksPerSecond = kTimebaseHz;
inline constexpr Ticks ticks_from_us(uint64_t us) { return us * kTicksPerSecond / 1'000'000; }
inline constexpr uint32_t kMsrEE = 0x8000;
// MSR for guest threads: EE, FP, ME, IR, DR, RI.
inline constexpr uint32_t kThreadMsr = 0x0000B032;

// Revolution OSThread layout (the leading OSContext is 0x2C8 bytes).
namespace os_thread {
inline constexpr uint32_t kState = 0x2C8;      // u16
inline constexpr uint32_t kAttr = 0x2CA;       // u16, bit 0 = detached
inline constexpr uint32_t kSuspend = 0x2CC;    // s32
inline constexpr uint32_t kPriority = 0x2D0;   // s32, effective
inline constexpr uint32_t kBase = 0x2D4;       // s32, base priority
inline constexpr uint32_t kVal = 0x2D8;        // exit value
inline constexpr uint32_t kQueue = 0x2DC;      // OSThreadQueue* slept on
inline constexpr uint32_t kQueueJoin = 0x2E8;  // OSThreadQueue of joiners
inline constexpr uint32_t kMutex = 0x2F0;
inline constexpr uint32_t kLinkActive = 0x2FC;  // next, prev
inline constexpr uint32_t kStackBase = 0x304;
inline constexpr uint32_t kStackEnd = 0x308;
inline constexpr uint32_t kError = 0x30C;
inline constexpr uint32_t kSize = 0x318;
inline constexpr uint16_t kAttrDetach = 1;
inline constexpr uint32_t kStackMagic = 0xDEADBABE;
}  // namespace os_thread

// Revolution OSMutex fields the kernel touches when a thread's mutexes are released.
namespace os_mutex {
inline constexpr uint32_t kThread = 0x8;  // owner
inline constexpr uint32_t kCount = 0xC;   // recursion count
inline constexpr uint32_t kSize = 0x18;
}  // namespace os_mutex

// Low-memory OS globals the kernel keeps current.
inline constexpr uint32_t kLowCurrentContext = 0x800000D4;
inline constexpr uint32_t kLowActiveHead = 0x800000DC;
inline constexpr uint32_t kLowActiveTail = 0x800000E0;
inline constexpr uint32_t kLowCurrentThread = 0x800000E4;

enum class ThreadState : uint16_t { Dead = 0, Ready = 1, Running = 2, Waiting = 4, Moribund = 8 };

// Wait queues are keyed by the guest address of an OSThreadQueue; keys above 32 bits
// belong to the host (VI retrace waiters, OSSleepTicks, ...).
using WaitKey = uint64_t;
inline constexpr WaitKey host_wait_key(uint32_t id) { return (WaitKey{1} << 32) | id; }

struct Thread {
    uint32_t id = 0;
    uint32_t guest = 0;  // OSThread address, 0 until known (the boot thread before OSInit)
    uint32_t entry = 0;
    PpcContext ctx;
    std::unique_ptr<Fiber> fiber;
    ThreadState state = ThreadState::Ready;
    int priority = 16;
    int suspend = 0;
    bool detached = false;
    WaitKey waiting_on = 0;
    // Set while the thread is inside block_current with an abort action; run (once) if the
    // thread finishes before that call returns.
    std::function<void()> on_wait_aborted;
    uint64_t ready_order = 0;
    uint64_t switches = 0;
    bool linked = false;            // in the guest active-thread list
    std::vector<uint32_t> mutexes;  // held OSMutex addresses
};

// Thrown on a thread's own fiber to unwind it when the thread exits.
struct ThreadExit {};
// Thrown by Kernel::stop() from a guest thread or interrupt handler, so that no more
// guest code runs after a noreturn call (OSPanic, exit, ...). Caught by the kernel.
struct KernelStop {};

class Kernel {
public:
    using EventId = uint64_t;
    using Action = std::function<void(PpcContext& irq)>;

    struct Config {
        uint32_t interrupt_stack_top = 0;  // guest stack for interrupt-context callbacks
        uint32_t interrupt_context = 0;    // zeroed OSContext passed to alarm handlers
        Ticks start_time = 0;
        // A guest whose threads all stay blocked this long while only periodic events (VI
        // retraces, periodic alarms) fire is hung: those events never end on their own, so
        // without this the run would fast-forward through them forever. 0 disables it.
        Ticks hang_timeout = 3 * kTicksPerSecond;
    };

    Kernel(Memory& mem, const Config& config);
    ~Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;

    // The kernel HLE handlers and system hooks talk to.
    static Kernel& get();
    static bool active();

    Memory& memory() { return mem_; }
    const Config& config() const { return config_; }

    // ---- virtual time and events
    Ticks now() const { return clock_; }
    void advance(Ticks ticks) { clock_ += ticks; }
    // The guest-visible time base: virtual time plus the offset set by mtspr TBL/TBU.
    // One offset for the whole console, so every thread and interrupt reads the same clock.
    Ticks timebase() const { return clock_ + timebase_offset_; }
    Ticks timebase_offset() const { return timebase_offset_; }
    void set_timebase(Ticks value) { timebase_offset_ = value - clock_; }
    // Bumped on every HLE call and time-base read; safe to read from another host thread.
    uint64_t progress() const { return progress_.load(std::memory_order_relaxed); }
    void note_progress() { progress_.store(progress_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
    EventId schedule(Ticks when, Action action, Ticks period = 0);
    EventId schedule_now(Action action) { return schedule(clock_, std::move(action)); }
    void cancel(EventId id);
    bool has_due_events() const;
    bool in_interrupt() const { return in_interrupt_; }
    // Runs due events now when allowed (not nested, MSR[EE] set), then preempts if needed.
    void safe_point(PpcContext& ctx);

    // ---- host work
    // Queues `action` to run on the kernel thread (at the next safe point, or at once if
    // the kernel is idle). The only kernel call that is safe from other host threads.
    void post_host_action(std::function<void()> action);
    // Runs the queued host actions; kernel thread only. Actions must not run guest code:
    // they wake threads and schedule events.
    void drain_host_actions();
    // Outstanding host operations (kernel thread only). Each begin is ended once, when
    // its completion has been handled on the kernel thread.
    void begin_host_io() { ++pending_host_io_; }
    void end_host_io() {
        if (pending_host_io_ > 0) --pending_host_io_;
    }
    size_t pending_host_io() const { return pending_host_io_; }
    // Ties the current virtual time to `wall_time` (redshell_play does at each paced VI
    // retrace, with the wall-clock deadline it slept until). Waits for host work then run
    // until the wall-clock time that matches the virtual target instead of for a fresh
    // interval, so frame work already done counts toward it and nothing sleeps twice.
    void anchor_real_time(std::chrono::steady_clock::time_point wall_time) {
        real_time_anchored_ = true;
        real_time_anchor_ticks_ = clock_;
        real_time_anchor_wall_ = wall_time;
    }

    // ---- threads
    // Creates a suspended thread that will run entry(param) on the given guest stack.
    Thread& create_thread(uint32_t guest, uint32_t entry, uint32_t param, uint32_t stack_top, int priority,
                          bool detached, const PpcContext& creator);
    Thread* current() { return current_; }
    Thread* find(uint32_t guest);
    const std::vector<std::unique_ptr<Thread>>& threads() const { return threads_; }
    // Binds the running thread to a guest OSThread (the boot thread once OSInit made one).
    void adopt_current(uint32_t guest);

    void make_ready(Thread& thread);
    // Blocks the current thread on `key` until wake_all(key). If the thread is finished
    // (cancelled, reclaimed) instead of resuming, `on_aborted` runs on the kernel thread so
    // whoever would have resumed it lets go of its state; it must not run guest code.
    void block_current(WaitKey key, std::function<void()> on_aborted = {});
    // Readies every thread blocked on `key`; returns how many.
    size_t wake_all(WaitKey key);
    void sleep_current_until(Ticks when);
    void yield_current();
    int suspend_thread(Thread& thread);
    int resume_thread(Thread& thread);
    void set_priority(Thread& thread, int priority);
    // Marks a thread finished, releases its mutexes and wakes its joiners; detached
    // threads are also unlinked from the active list at once.
    void finish_thread(Thread& thread, uint32_t value);
    // Releases every OSMutex the thread holds and wakes their waiters.
    void release_mutexes(Thread& thread);
    // Retires every kernel thread bound to the OSThread at `guest` so the block can be
    // reused; false if it belongs to the running thread.
    bool reclaim_guest(uint32_t guest);
    // Ends the current thread; unwinds its fiber with ThreadExit.
    [[noreturn]] void exit_current(uint32_t value);
    // Switches away if a ready thread has a higher priority than the current one.
    void reschedule();
    int disable_scheduler() { return scheduler_lock_++; }
    int enable_scheduler() { return scheduler_lock_ > 0 ? scheduler_lock_-- : 0; }

    // ---- running
    // Creates the boot thread, which starts executing at `entry`.
    void boot(uint32_t entry);
    // Schedules threads and events until stop() or a deadlock. Guest faults propagate.
    void run();
    // Records the stop request. Called from a guest thread or interrupt handler it does
    // not return: it throws KernelStop, which the kernel catches.
    void stop(std::string reason, bool failure);
    bool stopped() const { return stop_; }
    bool failed() const { return failure_; }
    const std::string& stop_reason() const { return stop_reason_; }

    // Writes the kernel's view of a thread into its guest OSThread.
    void sync_guest(const Thread& thread);

    // ---- OS state owned by this kernel instance
    std::unordered_map<uint32_t, EventId>& alarm_events() { return alarm_events_; }  // OSAlarm* -> event
    uint32_t& switch_thread_callback() { return switch_thread_callback_; }

private:
    struct EventKey {
        Ticks when;
        EventId id;
        bool operator<(const EventKey& other) const {
            return when != other.when ? when < other.when : id < other.id;
        }
    };
    struct Event {
        Action action;
        Ticks period;
    };

    // Throws unless a guest thread (not an interrupt handler) is running.
    void check_can_block() const;
    bool only_periodic_events() const;
    Thread* pick_ready();
    void switch_to(Thread& thread);
    void switch_to_root();
    void deliver_events();
    // Idle with host work outstanding: waits for a host action, at most until the next
    // event or a short slice, and advances virtual time by the real time that passed.
    void wait_for_host();
    void link_active(Thread& thread);
    void unlink_active(Thread& thread);
    bool active_list_contains(uint32_t guest) const;

    Memory& mem_;
    Config config_;
    Ticks clock_ = 0;
    Ticks timebase_offset_ = 0;
    std::atomic<uint64_t> progress_{0};
    std::map<EventKey, Event> events_;
    std::unordered_map<EventId, Ticks> event_times_;
    EventId next_event_ = 1;
    bool in_interrupt_ = false;
    PpcContext irq_ctx_;

    Ticks last_thread_run_ = 0;  // when a guest thread last gave up the CPU

    Fiber root_;
    std::vector<std::unique_ptr<Thread>> threads_;
    std::unordered_map<WaitKey, std::vector<Thread*>> waiters_;
    Thread* current_ = nullptr;
    Thread* boot_thread_ = nullptr;
    uint64_t ready_counter_ = 0;
    int scheduler_lock_ = 0;
    bool stop_ = false;
    bool failure_ = false;
    std::string stop_reason_;
    std::unordered_map<uint32_t, EventId> alarm_events_;
    uint32_t switch_thread_callback_ = 0;

    std::mutex host_mutex_;
    std::condition_variable host_wake_;
    std::vector<std::function<void()>> host_actions_;  // guarded by host_mutex_
    std::atomic<bool> host_actions_queued_{false};
    size_t pending_host_io_ = 0;
    bool real_time_anchored_ = false;
    Ticks real_time_anchor_ticks_ = 0;
    std::chrono::steady_clock::time_point real_time_anchor_wall_;
};

// Calls a guest function on `ctx` like a nested `bl`: arguments in r3.., result in r3.
uint32_t call_guest(PpcContext& ctx, Memory& mem, uint32_t function, std::initializer_list<uint32_t> args = {});

}  // namespace redshell::hle
