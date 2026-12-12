#include "hle/kernel.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <utility>

#include "redshell/dispatch.h"
#include "redshell/hle.h"

namespace redshell::hle {
namespace {

Kernel* g_kernel = nullptr;

// Virtual cost of a time-base read and of an HLE call, so polling loops see time pass.
constexpr Ticks kTimebaseReadCost = 8;
constexpr Ticks kHleCallCost = ticks_from_us(1);
// Longest real-time wait of an idle kernel for host work before it checks again.
constexpr Ticks kHostWaitSlice = ticks_from_us(2000);

uint64_t virtual_timebase() {
    Kernel& kernel = Kernel::get();
    kernel.advance(kTimebaseReadCost);
    kernel.note_progress();
    return kernel.timebase();
}

void set_virtual_timebase(uint64_t value) { Kernel::get().set_timebase(value); }

void on_mtmsr(PpcContext& ctx, Memory&, uint32_t value) {
    if (value & kMsrEE) Kernel::get().safe_point(ctx);
}

void after_hle_call(PpcContext& ctx, Memory&) {
    Kernel& kernel = Kernel::get();
    kernel.advance(kHleCallCost);
    kernel.note_progress();
    kernel.safe_point(ctx);
}

}  // namespace

uint32_t call_guest(PpcContext& ctx, Memory& mem, uint32_t function, std::initializer_list<uint32_t> args) {
    uint32_t reg = 3;
    for (const uint32_t arg : args) ctx.r[reg++] = arg;
    const uint32_t saved_lr = ctx.lr;
    ctx.lr = 0;
    dispatch(ctx, mem, function);
    ctx.lr = saved_lr;
    return ctx.r[3];
}

Kernel::Kernel(Memory& mem, const Config& config)
    : mem_(mem), config_(config), clock_(config.start_time), last_thread_run_(config.start_time) {
    if (g_kernel != nullptr) throw std::logic_error("only one Kernel may exist at a time");
    g_kernel = this;
    reset_sprs();
    SystemHooks hooks;
    hooks.timebase = &virtual_timebase;
    hooks.set_timebase = &set_virtual_timebase;
    hooks.mtmsr = &on_mtmsr;
    set_system_hooks(hooks);
    set_epilogue(&after_hle_call);
}

Kernel::~Kernel() {
    set_system_hooks(SystemHooks{});
    set_epilogue(nullptr);
    g_kernel = nullptr;
}

Kernel& Kernel::get() { return *g_kernel; }

bool Kernel::active() { return g_kernel != nullptr; }

// ---------------------------------------------------------------- events

Kernel::EventId Kernel::schedule(Ticks when, Action action, Ticks period) {
    const EventId id = next_event_++;
    events_.emplace(EventKey{when, id}, Event{std::move(action), period});
    event_times_[id] = when;
    return id;
}

void Kernel::cancel(EventId id) {
    const auto it = event_times_.find(id);
    if (it == event_times_.end()) return;
    events_.erase(EventKey{it->second, id});
    event_times_.erase(it);
}

bool Kernel::has_due_events() const { return !events_.empty() && events_.begin()->first.when <= clock_; }

bool Kernel::only_periodic_events() const {
    return std::ranges::all_of(events_, [](const auto& entry) { return entry.second.period != 0; });
}

void Kernel::deliver_events() {
    in_interrupt_ = true;
    // Interrupt handlers share the boot thread's small-data bases and quantization registers.
    irq_ctx_ = PpcContext{};
    if (boot_thread_ != nullptr) {
        irq_ctx_.r[2] = boot_thread_->ctx.r[2];
        irq_ctx_.r[13] = boot_thread_->ctx.r[13];
        irq_ctx_.gqr = boot_thread_->ctx.gqr;
    }
    irq_ctx_.msr = kThreadMsr & ~kMsrEE;
    try {
        while (!stop_ && has_due_events()) {
            auto node = events_.extract(events_.begin());
            const EventKey key = node.key();
            Event event = std::move(node.mapped());
            event_times_.erase(key.id);
            // Re-arm before running, so the handler may cancel its own periodic event. A
            // period that would overflow the clock ends the event instead.
            if (event.period != 0 && key.when <= std::numeric_limits<Ticks>::max() - event.period) {
                events_.emplace(EventKey{key.when + event.period, key.id}, Event{event.action, event.period});
                event_times_[key.id] = key.when + event.period;
            }
            irq_ctx_.r[1] = config_.interrupt_stack_top - 64;
            event.action(irq_ctx_);
        }
    } catch (const KernelStop&) {
        // A handler stopped the kernel; the remaining events stay queued.
    } catch (...) {
        in_interrupt_ = false;
        throw;
    }
    in_interrupt_ = false;
}

void Kernel::post_host_action(std::function<void()> action) {
    {
        std::lock_guard lock(host_mutex_);
        host_actions_.push_back(std::move(action));
        host_actions_queued_.store(true, std::memory_order_release);
    }
    host_wake_.notify_one();
}

void Kernel::drain_host_actions() {
    if (!host_actions_queued_.load(std::memory_order_acquire)) return;
    std::vector<std::function<void()>> actions;
    {
        std::lock_guard lock(host_mutex_);
        actions.swap(host_actions_);
        host_actions_queued_.store(false, std::memory_order_relaxed);
    }
    for (auto& action : actions) action();
}

void Kernel::wait_for_host() {
    using Clock = std::chrono::steady_clock;
    Ticks budget = kHostWaitSlice;
    if (!events_.empty()) budget = std::min(budget, events_.begin()->first.when - clock_);
    const Ticks target = clock_ + budget;
    const auto host_work_queued = [this] { return !host_actions_.empty(); };

    if (real_time_anchored_ && target >= real_time_anchor_ticks_) {
        // Wait until the wall-clock time of `target` on the anchored timeline, which is
        // already past (no wait) when frame work used up the time. Whole seconds and the
        // rest convert separately so the arithmetic cannot overflow.
        const Ticks ahead = target - real_time_anchor_ticks_;
        const auto deadline = real_time_anchor_wall_ + std::chrono::seconds(ahead / kTicksPerSecond) +
                              std::chrono::nanoseconds((ahead % kTicksPerSecond) * 1'000'000'000 / kTicksPerSecond);
        {
            std::unique_lock lock(host_mutex_);
            host_wake_.wait_until(lock, deadline, host_work_queued);
        }
        const Clock::time_point now = Clock::now();
        if (now >= deadline) {
            clock_ = target;
        } else if (now > real_time_anchor_wall_) {
            // Woken early by host work: advance to the wall-clock time reached (short of the
            // deadline, so well within a frame of the anchor).
            const auto elapsed_us =
                std::chrono::duration_cast<std::chrono::microseconds>(now - real_time_anchor_wall_).count();
            const Ticks wall_ticks = real_time_anchor_ticks_ + ticks_from_us(static_cast<uint64_t>(elapsed_us));
            clock_ = std::clamp(wall_ticks, clock_, target);
        }
        note_progress();
        return;
    }

    // Not anchored (headless runs, unlocked play, or before VI paces): wait a fresh interval.
    const auto start = Clock::now();
    {
        std::unique_lock lock(host_mutex_);
        host_wake_.wait_for(lock, std::chrono::microseconds(budget * 1'000'000 / kTicksPerSecond), host_work_queued);
    }
    const auto waited = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start);
    // A coarse host timer can oversleep the polling slice. Account for real time
    // without stepping past the next guest interrupt.
    clock_ += ticks_from_us(static_cast<uint64_t>(waited.count()));
    if (!events_.empty()) clock_ = std::min(clock_, events_.begin()->first.when);
    note_progress();
}

void Kernel::safe_point(PpcContext& ctx) {
    if (in_interrupt_ || current_ == nullptr || &ctx != &current_->ctx) return;
    drain_host_actions();
    if (!stop_ && (ctx.msr & kMsrEE) && has_due_events()) deliver_events();
    // The kernel stopped (here or earlier): unwind this thread instead of returning to guest code.
    if (stop_) throw KernelStop{};
    // A handler cancelled the interrupted thread: it must not run on.
    if (current_->state == ThreadState::Moribund || current_->state == ThreadState::Dead) throw ThreadExit{};
    // A handler suspended the interrupted thread: it waits here until resumed.
    if (current_->suspend > 0) {
        current_->state = ThreadState::Ready;
        sync_guest(*current_);
        switch_to_root();
    }
    reschedule();
}

// ---------------------------------------------------------------- threads

void Kernel::sync_guest(const Thread& thread) {
    if (thread.guest == 0) return;
    using namespace os_thread;
    mem_.write16(thread.guest + kState, static_cast<uint16_t>(thread.state));
    mem_.write32(thread.guest + kSuspend, static_cast<uint32_t>(thread.suspend));
    mem_.write32(thread.guest + kPriority, static_cast<uint32_t>(thread.priority));
}

void Kernel::link_active(Thread& thread) {
    if (thread.linked || thread.guest == 0) return;
    const uint32_t guest = thread.guest;
    const uint32_t tail = mem_.read32(kLowActiveTail);
    mem_.write32(guest + os_thread::kLinkActive, 0);
    mem_.write32(guest + os_thread::kLinkActive + 4, tail);
    if (tail != 0) {
        mem_.write32(tail + os_thread::kLinkActive, guest);
    } else {
        mem_.write32(kLowActiveHead, guest);
    }
    mem_.write32(kLowActiveTail, guest);
    thread.linked = true;
}

void Kernel::unlink_active(Thread& thread) {
    if (!thread.linked) return;
    const uint32_t guest = thread.guest;
    const uint32_t next = mem_.read32(guest + os_thread::kLinkActive);
    const uint32_t prev = mem_.read32(guest + os_thread::kLinkActive + 4);
    mem_.write32(next != 0 ? next + os_thread::kLinkActive + 4 : kLowActiveTail, prev);
    mem_.write32(prev != 0 ? prev + os_thread::kLinkActive : kLowActiveHead, next);
    mem_.write32(guest + os_thread::kLinkActive, 0);
    mem_.write32(guest + os_thread::kLinkActive + 4, 0);
    thread.linked = false;
}

bool Kernel::active_list_contains(uint32_t guest) const {
    // Bounded walk: a corrupted guest list must not hang the kernel.
    uint32_t at = mem_.read32(kLowActiveHead);
    for (int steps = 0; at != 0 && steps < 4096; ++steps) {
        if (at == guest) return true;
        if (!Memory::is_mapped(at, os_thread::kSize)) return false;
        at = mem_.read32(at + os_thread::kLinkActive);
    }
    return false;
}

Thread& Kernel::create_thread(uint32_t guest, uint32_t entry, uint32_t param, uint32_t stack_top, int priority,
                              bool detached, const PpcContext& creator) {
    auto thread = std::make_unique<Thread>();
    Thread* t = thread.get();
    t->id = static_cast<uint32_t>(threads_.size());
    t->guest = guest;
    t->entry = entry;
    t->priority = priority;
    t->suspend = 1;
    t->detached = detached;
    t->state = ThreadState::Ready;
    // Fresh context like OSCreateThread: SDA bases and GQRs from the creator, an
    // 8-byte aligned stack with a zero back chain, interrupts enabled.
    t->ctx.r[2] = creator.r[2];
    t->ctx.r[13] = creator.r[13];
    t->ctx.gqr = creator.gqr;
    t->ctx.msr = kThreadMsr;
    t->ctx.r[1] = (stack_top & ~7u) - 8;
    t->ctx.r[3] = param;
    if (stack_top != 0) {
        mem_.write32(t->ctx.r[1], 0);
        mem_.write32(t->ctx.r[1] + 4, 0);
    }
    t->fiber = std::make_unique<Fiber>([this, t] {
        try {
            dispatch(t->ctx, mem_, t->entry);
            exit_current(t->ctx.r[3]);
        } catch (const ThreadExit&) {
        } catch (const KernelStop&) {
        }
    });
    threads_.push_back(std::move(thread));
    if (guest != 0) {
        link_active(*t);
        sync_guest(*t);
    }
    return *t;
}

Thread* Kernel::find(uint32_t guest) {
    if (guest == 0) return nullptr;
    for (const auto& t : threads_) {
        if (t->guest == guest && t->state != ThreadState::Dead) return t.get();
    }
    return nullptr;
}

void Kernel::adopt_current(uint32_t guest) {
    if (current_ == nullptr || current_->guest == guest) return;
    current_->guest = guest;
    // The native __OSThreadInit links the default thread itself.
    current_->linked = active_list_contains(guest);
    current_->priority = static_cast<int>(mem_.read32(guest + os_thread::kPriority));
    mem_.write32(kLowCurrentThread, guest);
    sync_guest(*current_);
}

void Kernel::make_ready(Thread& thread) {
    thread.state = ThreadState::Ready;
    thread.waiting_on = 0;
    thread.ready_order = ++ready_counter_;
    if (thread.guest != 0) mem_.write32(thread.guest + os_thread::kQueue, 0);
    sync_guest(thread);
}

Thread* Kernel::pick_ready() {
    Thread* best = nullptr;
    for (const auto& t : threads_) {
        if (t->state != ThreadState::Ready || t->suspend > 0 || t.get() == current_ || !t->fiber) continue;
        if (best == nullptr || t->priority < best->priority ||
            (t->priority == best->priority && t->ready_order < best->ready_order)) {
            best = t.get();
        }
    }
    return best;
}

void Kernel::switch_to(Thread& thread) {
    current_ = &thread;
    thread.state = ThreadState::Running;
    ++thread.switches;
    sync_guest(thread);
    mem_.write32(kLowCurrentThread, thread.guest);
    mem_.write32(kLowCurrentContext, thread.guest);
    thread.fiber->resume_from(root_);
    current_ = nullptr;
    mem_.write32(kLowCurrentThread, 0);
    if (thread.fiber->finished()) {
        if (thread.state != ThreadState::Moribund && thread.state != ThreadState::Dead) {
            thread.state = ThreadState::Dead;
        }
        std::exception_ptr error = thread.fiber->take_exception();
        thread.fiber.reset();  // the stack is no longer needed
        if (error) std::rethrow_exception(error);
    }
}

void Kernel::switch_to_root() {
    if (in_interrupt_) throw std::logic_error("a guest interrupt handler tried to block or switch threads");
    Thread* self = current_;
    root_.resume_from(*self->fiber);
    // Resumed by switch_to(): current_ == self again.
}

void Kernel::check_can_block() const {
    // An interrupt handler may run at a safe point of a thread, but it never is that thread.
    if (in_interrupt_) throw GuestFault("blocking OS call from an interrupt handler", 0);
    if (current_ == nullptr) throw std::logic_error("blocking call outside a guest thread");
}

void Kernel::block_current(WaitKey key, std::function<void()> on_aborted) {
    check_can_block();
    Thread* self = current_;
    self->state = ThreadState::Waiting;
    self->waiting_on = key;
    self->on_wait_aborted = std::move(on_aborted);
    if (self->guest != 0 && key <= 0xFFFFFFFFu) mem_.write32(self->guest + os_thread::kQueue, static_cast<uint32_t>(key));
    waiters_[key].push_back(self);
    sync_guest(*self);
    switch_to_root();
    self->on_wait_aborted = nullptr;
}

size_t Kernel::wake_all(WaitKey key) {
    const auto it = waiters_.find(key);
    if (it == waiters_.end()) return 0;
    std::vector<Thread*> woken = std::move(it->second);
    waiters_.erase(it);
    for (Thread* t : woken) {
        if (t->state == ThreadState::Waiting && t->waiting_on == key) make_ready(*t);
    }
    return woken.size();
}

void Kernel::sleep_current_until(Ticks when) {
    check_can_block();
    Thread* self = current_;
    const WaitKey key = host_wait_key(0x10000000u + self->id);
    schedule(when, [this, key](PpcContext&) { wake_all(key); });
    block_current(key);
}

void Kernel::yield_current() {
    Thread* self = current_;
    if (self == nullptr || scheduler_lock_ > 0 || in_interrupt_) return;
    Thread* other = pick_ready();
    if (other == nullptr || other->priority > self->priority) return;
    make_ready(*self);
    switch_to_root();
}

int Kernel::suspend_thread(Thread& thread) {
    const int previous = thread.suspend++;
    // From an interrupt handler, safe_point() switches the interrupted thread out once the
    // handler returns.
    const bool switch_out = &thread == current_ && previous == 0 && !in_interrupt_;
    if (switch_out) thread.state = ThreadState::Ready;
    sync_guest(thread);
    if (switch_out) switch_to_root();
    return previous;
}

int Kernel::resume_thread(Thread& thread) {
    const int previous = thread.suspend;
    if (previous > 0 && --thread.suspend == 0 && thread.state == ThreadState::Ready) {
        thread.ready_order = ++ready_counter_;
    }
    sync_guest(thread);
    return previous;
}

void Kernel::set_priority(Thread& thread, int priority) {
    thread.priority = priority;
    if (thread.guest != 0) mem_.write32(thread.guest + os_thread::kBase, static_cast<uint32_t>(priority));
    sync_guest(thread);
}

void Kernel::release_mutexes(Thread& thread) {
    while (!thread.mutexes.empty()) {
        const uint32_t m = thread.mutexes.back();
        thread.mutexes.pop_back();
        mem_.write32(m + os_mutex::kThread, 0);
        mem_.write32(m + os_mutex::kCount, 0);
        wake_all(m);
    }
}

void Kernel::finish_thread(Thread& thread, uint32_t value) {
    // A cancelled thread may still sit in a wait queue; it will never be woken.
    if (thread.waiting_on != 0) {
        if (const auto it = waiters_.find(thread.waiting_on); it != waiters_.end()) std::erase(it->second, &thread);
        thread.waiting_on = 0;
    }
    // Woken or not, it will never return from block_current to collect what it waited for.
    if (auto aborted = std::exchange(thread.on_wait_aborted, nullptr)) aborted();
    release_mutexes(thread);
    thread.state = thread.detached ? ThreadState::Dead : ThreadState::Moribund;
    if (thread.guest != 0) {
        mem_.write32(thread.guest + os_thread::kVal, value);
        mem_.write32(thread.guest + os_thread::kQueue, 0);
        sync_guest(thread);
        if (thread.detached) unlink_active(thread);
        wake_all(thread.guest + os_thread::kQueueJoin);
    }
}

bool Kernel::reclaim_guest(uint32_t guest) {
    if (guest == 0) return true;
    for (const auto& t : threads_) {
        if (t->guest != guest) continue;
        if (t.get() == current_) return false;
        if (t->state != ThreadState::Dead) {
            t->detached = true;
            finish_thread(*t, 0);
        }
        unlink_active(*t);
        // A thread that never finished is abandoned on its fiber; it cannot be resumed.
        t->fiber.reset();
        t->guest = 0;
    }
    return true;
}

void Kernel::exit_current(uint32_t value) {
    Thread* self = current_;
    if (self == nullptr) throw std::logic_error("thread exit outside a guest thread");
    finish_thread(*self, value);
    throw ThreadExit{};
}

void Kernel::reschedule() {
    if (in_interrupt_ || current_ == nullptr || scheduler_lock_ > 0) return;
    Thread* best = pick_ready();
    if (best == nullptr || best->priority >= current_->priority) return;
    make_ready(*current_);
    switch_to_root();
}

// ---------------------------------------------------------------- running

void Kernel::boot(uint32_t entry) {
    PpcContext initial;
    initial.msr = kThreadMsr;
    Thread& thread = create_thread(0, entry, 0, 0, 16, false, initial);
    thread.suspend = 0;
    thread.ctx.r[1] = 0;
    boot_thread_ = &thread;
    make_ready(thread);
    last_thread_run_ = clock_;
}

void Kernel::run() {
    while (!stop_) {
        try {
            drain_host_actions();
            if (Thread* next = pick_ready()) {
                switch_to(*next);
                last_thread_run_ = clock_;
                continue;
            }
            if (pending_host_io_ > 0) {
                // Blocked on the network, not hung. Virtual time must not outrun real time, or
                // the guest's network timeouts expire early: let real time pass until the next
                // event or an answer.
                if (!has_due_events()) wait_for_host();
                deliver_events();
                last_thread_run_ = clock_;
                continue;
            }
            if (events_.empty()) {
                stop("deadlock: every guest thread is blocked and no timer or device event is pending", true);
                break;
            }
            if (config_.hang_timeout != 0 && only_periodic_events() && clock_ - last_thread_run_ >= config_.hang_timeout) {
                char seconds[32];
                std::snprintf(seconds, sizeof seconds, "%.1f",
                              static_cast<double>(clock_ - last_thread_run_) / static_cast<double>(kTicksPerSecond));
                stop(std::string("guest hung: every guest thread stayed blocked for ") + seconds +
                         " s while only periodic events (VI retraces, periodic alarms) ran",
                     true);
                break;
            }
            clock_ = std::max(clock_, events_.begin()->first.when);
            deliver_events();
        } catch (const KernelStop&) {
            // stop() was requested; the loop condition ends the run.
        }
    }
}

void Kernel::stop(std::string reason, bool failure) {
    if (!stop_) {
        stop_ = true;
        failure_ = failure;
        stop_reason_ = std::move(reason);
    }
    if (in_interrupt_ || current_ != nullptr) throw KernelStop{};
}

}  // namespace redshell::hle
