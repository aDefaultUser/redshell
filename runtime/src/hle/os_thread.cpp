// OSThread, OSMutex, OSCond, OSMessageQueue and OSAlarm on top of the cooperative kernel.
// Guest structures keep their real layout and fields, so native code that inspects
// them (EGG, NW4R) sees consistent values; wait queues live in the kernel.

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"

namespace redshell::hle {
namespace {

Kernel& kernel() { return Kernel::get(); }

// The calling thread. Interrupt handlers have none, even when they run at a safe point of
// a thread that kernel().current() still names: acting on that thread would be wrong.
Thread& current_thread() {
    Thread* thread = kernel().current();
    if (thread == nullptr || kernel().in_interrupt()) {
        throw GuestFault("OS thread call from interrupt or idle context", 0);
    }
    return *thread;
}

// Mutex owner stored in the guest OSMutex; the boot thread has no OSThread before OSInit.
uint32_t owner_token(const Thread& thread) { return thread.guest != 0 ? thread.guest : 0xFFFF0000u | thread.id; }

// ---------------------------------------------------------------- OSMutex / OSCond

namespace mutex = os_mutex;

void release_mutex(Memory& mem, Thread& thread, uint32_t m) {
    mem.write32(m + mutex::kThread, 0);
    mem.write32(m + mutex::kCount, 0);
    std::erase(thread.mutexes, m);
    kernel().wake_all(m);
}

void lock_mutex(Memory& mem, Thread& self, uint32_t m) {
    for (;;) {
        const uint32_t owner = mem.read32(m + mutex::kThread);
        if (owner == 0) {
            mem.write32(m + mutex::kThread, owner_token(self));
            mem.write32(m + mutex::kCount, 1);
            self.mutexes.push_back(m);
            if (self.guest != 0) mem.write32(self.guest + os_thread::kMutex, 0);
            return;
        }
        if (owner == owner_token(self)) {
            mem.write32(m + mutex::kCount, mem.read32(m + mutex::kCount) + 1);
            return;
        }
        if (self.guest != 0) mem.write32(self.guest + os_thread::kMutex, m);
        kernel().block_current(m);
    }
}

void os_init_mutex(PpcContext& ctx, Memory& mem) { fill(mem, ctx.r[3], mutex::kSize, 0); }

void os_lock_mutex(PpcContext& ctx, Memory& mem) { lock_mutex(mem, current_thread(), ctx.r[3]); }

void os_try_lock_mutex(PpcContext& ctx, Memory& mem) {
    Thread& self = current_thread();
    const uint32_t m = ctx.r[3];
    const uint32_t owner = mem.read32(m + mutex::kThread);
    if (owner != 0 && owner != owner_token(self)) return return_bool(ctx, false);
    lock_mutex(mem, self, m);
    return_bool(ctx, true);
}

void os_unlock_mutex(PpcContext& ctx, Memory& mem) {
    Thread& self = current_thread();
    const uint32_t m = ctx.r[3];
    if (mem.read32(m + mutex::kThread) != owner_token(self)) return;
    const uint32_t count = mem.read32(m + mutex::kCount);
    if (count > 1) return mem.write32(m + mutex::kCount, count - 1);
    release_mutex(mem, self, m);
}

void os_unlock_all_mutex(PpcContext& ctx, Memory&) {
    if (Thread* thread = kernel().find(ctx.r[3])) kernel().release_mutexes(*thread);
}

void os_init_cond(PpcContext& ctx, Memory& mem) { fill(mem, ctx.r[3], 8, 0); }

void os_wait_cond(PpcContext& ctx, Memory& mem) {
    Thread& self = current_thread();
    const uint32_t cond = ctx.r[3];
    const uint32_t m = ctx.r[4];
    if (mem.read32(m + mutex::kThread) != owner_token(self)) return;
    const uint32_t count = mem.read32(m + mutex::kCount);
    release_mutex(mem, self, m);
    kernel().block_current(cond);
    lock_mutex(mem, self, m);
    mem.write32(m + mutex::kCount, count);
}

void os_signal_cond(PpcContext& ctx, Memory&) { kernel().wake_all(ctx.r[3]); }

// ---------------------------------------------------------------- OSMessageQueue

namespace mq {
constexpr uint32_t kQueueSend = 0x00;
constexpr uint32_t kQueueReceive = 0x08;
constexpr uint32_t kArray = 0x10;
constexpr uint32_t kCount = 0x14;
constexpr uint32_t kFirst = 0x18;
constexpr uint32_t kUsed = 0x1C;
constexpr uint32_t kBlock = 1;
}  // namespace mq

void os_init_message_queue(PpcContext& ctx, Memory& mem) {
    const uint32_t q = ctx.r[3];
    fill(mem, q, 0x20, 0);
    mem.write32(q + mq::kArray, ctx.r[4]);
    mem.write32(q + mq::kCount, ctx.r[5]);
}

// Waits until the queue has room (jam) or a message (receive); false if it would block.
bool wait_for(Memory& mem, uint32_t q, bool for_room, uint32_t flags) {
    for (;;) {
        const uint32_t used = mem.read32(q + mq::kUsed);
        const bool ready = for_room ? used < mem.read32(q + mq::kCount) : used != 0;
        if (ready) return true;
        if (!(flags & mq::kBlock)) return false;
        kernel().block_current(q + (for_room ? mq::kQueueSend : mq::kQueueReceive));
    }
}

void os_send_message(PpcContext& ctx, Memory& mem) {
    const uint32_t q = ctx.r[3];
    if (!wait_for(mem, q, true, ctx.r[5])) return return_bool(ctx, false);
    const uint32_t count = mem.read32(q + mq::kCount);
    const uint32_t used = mem.read32(q + mq::kUsed);
    const uint32_t slot = (mem.read32(q + mq::kFirst) + used) % count;
    mem.write32(mem.read32(q + mq::kArray) + 4 * slot, ctx.r[4]);
    mem.write32(q + mq::kUsed, used + 1);
    kernel().wake_all(q + mq::kQueueReceive);
    return_bool(ctx, true);
}

void os_jam_message(PpcContext& ctx, Memory& mem) {
    const uint32_t q = ctx.r[3];
    if (!wait_for(mem, q, true, ctx.r[5])) return return_bool(ctx, false);
    const uint32_t count = mem.read32(q + mq::kCount);
    const uint32_t first = (mem.read32(q + mq::kFirst) + count - 1) % count;
    mem.write32(q + mq::kFirst, first);
    mem.write32(mem.read32(q + mq::kArray) + 4 * first, ctx.r[4]);
    mem.write32(q + mq::kUsed, mem.read32(q + mq::kUsed) + 1);
    kernel().wake_all(q + mq::kQueueReceive);
    return_bool(ctx, true);
}

void os_receive_message(PpcContext& ctx, Memory& mem) {
    const uint32_t q = ctx.r[3];
    if (!wait_for(mem, q, false, ctx.r[5])) return return_bool(ctx, false);
    const uint32_t count = mem.read32(q + mq::kCount);
    if (count == 0) return return_bool(ctx, false);  // corrupted queue: messages but no slots
    const uint32_t first = mem.read32(q + mq::kFirst);
    if (ctx.r[4] != 0) mem.write32(ctx.r[4], mem.read32(mem.read32(q + mq::kArray) + 4 * first));
    mem.write32(q + mq::kFirst, (first + 1) % count);
    mem.write32(q + mq::kUsed, mem.read32(q + mq::kUsed) - 1);
    kernel().wake_all(q + mq::kQueueSend);
    return_bool(ctx, true);
}

// ---------------------------------------------------------------- OSThread

void os_create_thread(PpcContext& ctx, Memory& mem) {
    using namespace os_thread;
    const uint32_t guest = ctx.r[3], entry = ctx.r[4], param = ctx.r[5], stack = ctx.r[6], stack_size = ctx.r[7];
    const auto priority = static_cast<int32_t>(ctx.r[8]);
    const auto attr = static_cast<uint16_t>(ctx.r[9]);
    if (priority < 0 || priority > 31) return return_bool(ctx, false);
    // The stack grows down from `stack` and must hold at least the initial frame.
    if (guest == 0 || !Memory::is_mapped(guest, kSize) || stack < 8 || stack_size < 8 || stack < stack_size ||
        !Memory::is_mapped(stack - stack_size, stack_size)) {
        return return_bool(ctx, false);
    }
    // Faults from an interrupt handler before any guest memory changes.
    const PpcContext creator = current_thread().ctx;
    // A reused OSThread block belongs to the new thread now: retire the old one first so
    // it leaves the active list and its wait queues.
    if (!kernel().reclaim_guest(guest)) return return_bool(ctx, false);
    fill(mem, guest, kSize, 0);
    mem.write16(guest + kAttr, attr);
    mem.write32(guest + kBase, static_cast<uint32_t>(priority));
    mem.write32(guest + kVal, 0xFFFFFFFF);
    mem.write32(guest + kStackBase, stack);
    mem.write32(guest + kStackEnd, stack - stack_size);
    mem.write32(stack - stack_size, kStackMagic);
    kernel().create_thread(guest, entry, param, stack, priority, attr & kAttrDetach, creator);
    return_bool(ctx, true);
}

void os_exit_thread(PpcContext& ctx, Memory&) {
    current_thread();
    kernel().exit_current(ctx.r[3]);
}

void os_cancel_thread(PpcContext& ctx, Memory&) {
    Thread* thread = kernel().find(ctx.r[3]);
    if (thread == nullptr) return;
    // From an interrupt handler the interrupted thread is cancelled like any other; the
    // kernel unwinds it when the handler returns.
    if (thread == kernel().current() && !kernel().in_interrupt()) kernel().exit_current(0);
    kernel().finish_thread(*thread, 0);
}

void os_join_thread(PpcContext& ctx, Memory& mem) {
    const uint32_t guest = ctx.r[3], value_out = ctx.r[4];
    for (;;) {
        Thread* thread = kernel().find(guest);
        if (thread == nullptr) return return_bool(ctx, false);
        if (thread->state == ThreadState::Moribund) {
            if (value_out != 0) mem.write32(value_out, mem.read32(guest + os_thread::kVal));
            thread->detached = true;
            kernel().finish_thread(*thread, mem.read32(guest + os_thread::kVal));
            return return_bool(ctx, true);
        }
        if (thread->detached) return return_bool(ctx, false);
        kernel().block_current(guest + os_thread::kQueueJoin);
    }
}

void os_detach_thread(PpcContext& ctx, Memory& mem) {
    Thread* thread = kernel().find(ctx.r[3]);
    if (thread == nullptr) return;
    thread->detached = true;
    mem.write16(thread->guest + os_thread::kAttr, mem.read16(thread->guest + os_thread::kAttr) | os_thread::kAttrDetach);
    if (thread->state == ThreadState::Moribund) kernel().finish_thread(*thread, mem.read32(thread->guest + os_thread::kVal));
}

void os_resume_thread(PpcContext& ctx, Memory&) {
    Thread* thread = kernel().find(ctx.r[3]);
    return_s32(ctx, thread ? kernel().resume_thread(*thread) : 0);
}

void os_suspend_thread(PpcContext& ctx, Memory&) {
    Thread* thread = kernel().find(ctx.r[3]);
    return_s32(ctx, thread ? kernel().suspend_thread(*thread) : 0);
}

void os_sleep_thread(PpcContext& ctx, Memory&) { kernel().block_current(ctx.r[3]); }

void os_wakeup_thread(PpcContext& ctx, Memory&) { kernel().wake_all(ctx.r[3]); }

void os_yield_thread(PpcContext&, Memory&) { kernel().yield_current(); }

void os_set_thread_priority(PpcContext& ctx, Memory&) {
    const auto priority = static_cast<int32_t>(ctx.r[4]);
    Thread* thread = kernel().find(ctx.r[3]);
    if (thread == nullptr || priority < 0 || priority > 31) return return_bool(ctx, false);
    kernel().set_priority(*thread, priority);
    return_bool(ctx, true);
}

void os_sleep_ticks(PpcContext& ctx, Memory&) { kernel().sleep_current_until(kernel().now() + pair(ctx.r[3], ctx.r[4])); }

void os_disable_scheduler(PpcContext& ctx, Memory&) { return_s32(ctx, kernel().disable_scheduler()); }

void os_enable_scheduler(PpcContext& ctx, Memory&) { return_s32(ctx, kernel().enable_scheduler()); }

void os_set_switch_thread_callback(PpcContext& ctx, Memory&) {
    // The callback is recorded but never invoked: thread switches are host fibers.
    std::swap(kernel().switch_thread_callback(), ctx.r[3]);
}

// Creates the default thread natively, then binds the running boot thread to it.
void os_thread_init(PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original("__OSThreadInit")) original(ctx, mem);
    kernel().adopt_current(mem.read32(kLowCurrentThread));
}

// ---------------------------------------------------------------- OSAlarm

namespace alarm {
constexpr uint32_t kHandler = 0x00;
constexpr uint32_t kTag = 0x04;
constexpr uint32_t kFire = 0x08;
constexpr uint32_t kPeriod = 0x18;
constexpr uint32_t kStart = 0x20;
constexpr uint32_t kSize = 0x30;
}  // namespace alarm

bool valid_alarm(uint32_t a) { return a != 0 && Memory::is_mapped(a, alarm::kSize); }

// Removes the alarm's pending event, if any.
void cancel_alarm_event(uint32_t a) {
    auto& events = kernel().alarm_events();
    if (const auto it = events.find(a); it != events.end()) {
        kernel().cancel(it->second);
        events.erase(it);
    }
}

void cancel_alarm(Memory& mem, uint32_t a) {
    if (!valid_alarm(a)) return;
    cancel_alarm_event(a);
    mem.write32(a + alarm::kHandler, 0);
}

// Alarm times in the guest structure are in guest time-base ticks; events use kernel time.
void fire_alarm(PpcContext& irq, uint32_t a, uint32_t handler, bool periodic) {
    Kernel& k = kernel();
    Memory& mem = k.memory();
    if (periodic) {
        mem.write64(a + alarm::kFire, k.timebase() + mem.read64(a + alarm::kPeriod));
    } else {
        k.alarm_events().erase(a);
        mem.write32(a + alarm::kHandler, 0);
    }
    call_guest(irq, mem, handler, {a, k.config().interrupt_context});
}

void set_alarm(Memory& mem, uint32_t a, Ticks first, Ticks period, uint32_t handler) {
    cancel_alarm(mem, a);
    mem.write32(a + alarm::kHandler, handler);
    mem.write64(a + alarm::kFire, first + kernel().timebase_offset());
    mem.write64(a + alarm::kPeriod, period);
    const bool periodic = period != 0;
    kernel().alarm_events()[a] = kernel().schedule(
        first, [a, handler, periodic](PpcContext& irq) { fire_alarm(irq, a, handler, periodic); }, period);
}

void os_create_alarm(PpcContext& ctx, Memory& mem) {
    const uint32_t a = ctx.r[3];
    if (!valid_alarm(a) || !fill(mem, a, alarm::kSize, 0)) return;
    cancel_alarm_event(a);
}

void os_set_alarm(PpcContext& ctx, Memory& mem) {
    // OSSetAlarm(OSAlarm*, OSTime tick, OSAlarmHandler): the 64-bit tick is in r5:r6.
    if (!valid_alarm(ctx.r[3])) return;
    set_alarm(mem, ctx.r[3], kernel().now() + pair(ctx.r[5], ctx.r[6]), 0, ctx.r[7]);
}

void os_set_periodic_alarm(PpcContext& ctx, Memory& mem) {
    // OSSetPeriodicAlarm(OSAlarm*, OSTime start (r5:r6), OSTime period (r7:r8), handler).
    if (!valid_alarm(ctx.r[3])) return;
    const Ticks guest_start = pair(ctx.r[5], ctx.r[6]);
    const Ticks start = guest_start - kernel().timebase_offset();  // kernel time, modulo 2^64
    const Ticks period = std::max<Ticks>(pair(ctx.r[7], ctx.r[8]), 1);
    const Ticks now = kernel().now();
    // A start in the past fires at the next period boundary after now.
    const Ticks first = static_cast<int64_t>(start - now) > 0 ? start : now + period - (now - start) % period;
    mem.write64(ctx.r[3] + alarm::kStart, guest_start);
    set_alarm(mem, ctx.r[3], first, period, ctx.r[9]);
}

void os_cancel_alarm(PpcContext& ctx, Memory& mem) { cancel_alarm(mem, ctx.r[3]); }

void os_cancel_alarms(PpcContext& ctx, Memory& mem) {
    std::vector<uint32_t> tagged;
    for (const auto& [a, id] : kernel().alarm_events()) {
        if (mem.read32(a + alarm::kTag) == ctx.r[3]) tagged.push_back(a);
    }
    for (const uint32_t a : tagged) cancel_alarm(mem, a);
}

constexpr HandlerEntry kHandlers[] = {
    {"OSInitMutex", &os_init_mutex},
    {"OSLockMutex", &os_lock_mutex},
    {"OSTryLockMutex", &os_try_lock_mutex},
    {"OSUnlockMutex", &os_unlock_mutex},
    {"__OSUnlockAllMutex", &os_unlock_all_mutex},
    {"OSInitCond", &os_init_cond},
    {"OSWaitCond", &os_wait_cond},
    {"OSSignalCond", &os_signal_cond},
    {"OSInitMessageQueue", &os_init_message_queue},
    {"OSSendMessage", &os_send_message},
    {"OSJamMessage", &os_jam_message},
    {"OSReceiveMessage", &os_receive_message},
    {"OSCreateThread", &os_create_thread},
    {"OSExitThread", &os_exit_thread},
    {"OSCancelThread", &os_cancel_thread},
    {"OSJoinThread", &os_join_thread},
    {"OSDetachThread", &os_detach_thread},
    {"OSResumeThread", &os_resume_thread},
    {"OSSuspendThread", &os_suspend_thread},
    {"OSSleepThread", &os_sleep_thread},
    {"OSWakeupThread", &os_wakeup_thread},
    {"OSYieldThread", &os_yield_thread},
    {"OSSetThreadPriority", &os_set_thread_priority},
    {"OSSleepTicks", &os_sleep_ticks},
    {"OSDisableScheduler", &os_disable_scheduler},
    {"OSEnableScheduler", &os_enable_scheduler},
    {"OSSetSwitchThreadCallback", &os_set_switch_thread_callback},
    {"__OSThreadInit", &os_thread_init},
    {"OSCreateAlarm", &os_create_alarm},
    {"OSSetAlarm", &os_set_alarm},
    {"OSSetPeriodicAlarm", &os_set_periodic_alarm},
    {"OSCancelAlarm", &os_cancel_alarm},
    {"OSCancelAlarms", &os_cancel_alarms},
};

}  // namespace

std::span<const HandlerEntry> os_thread_handlers() { return kHandlers; }

}  // namespace redshell::hle
