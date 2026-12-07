#include "hle/diagnostics.h"

#include <cxxabi.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "hle/kernel.h"
#include "hle/system.h"
#include "redshell/hle.h"
#include "redshell/hooks.h"

namespace redshell::hle {
namespace {

const Memory* g_memory = nullptr;
// Set by the first fatal signal, so a fault inside the handler cannot recurse.
std::atomic_flag g_in_fatal_handler = ATOMIC_FLAG_INIT;

struct Watchdog {
    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
};
Watchdog g_watchdog;

const char* symbol_name(uint32_t address, uint32_t* offset = nullptr) {
    return System::active() ? System::get().symbol_at(address, offset) : nullptr;
}

// Guest address encoded in a lifted function's (mangled) host symbol: fn_XXXXXXXX / orig_XXXXXXXX.
bool guest_address_of(const char* symbol, uint32_t* address) {
    for (const char* prefix : {"fn_", "orig_"}) {
        const char* at = std::strstr(symbol, prefix);
        if (at == nullptr) continue;
        at += std::strlen(prefix);
        uint32_t value = 0;
        int digits = 0;
        for (; digits < 8 && std::isxdigit(static_cast<unsigned char>(at[digits])); ++digits) {
            const char c = at[digits];
            value = value << 4 | static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        }
        if (digits == 8) {
            *address = value;
            return true;
        }
    }
    return false;
}

void print_frames(FILE* out) {
    void* frames[96];
    const int count = backtrace(frames, 96);
    int printed = 0;
    for (int i = 0; i < count; ++i) {
        Dl_info info{};
        if (dladdr(frames[i], &info) == 0 || info.dli_sname == nullptr) continue;
        uint32_t address = 0;
        if (guest_address_of(info.dli_sname, &address)) {
            const char* name = symbol_name(address);
            std::fprintf(out, "    guest %08X %s\n", address, name ? name : "?");
            ++printed;
            continue;
        }
        int status = 0;
        char* demangled = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
        const char* name = status == 0 ? demangled : info.dli_sname;
        if (std::strstr(name, "redshell::hle::") != nullptr) std::fprintf(out, "    host  %s\n", name);
        std::free(demangled);
    }
    if (printed == 0) std::fprintf(out, "    (no lifted guest frames on this host stack)\n");
}

void print_thread(FILE* out) {
    if (!Kernel::active()) return;
    Kernel& kernel = Kernel::get();
    const Thread* thread = kernel.current();
    if (thread == nullptr) {
        std::fprintf(out, "  context: %s\n", kernel.in_interrupt() ? "interrupt (idle)" : "scheduler (idle)");
        return;
    }
    const PpcContext& c = thread->ctx;
    const char* entry = symbol_name(thread->entry);
    std::fprintf(out, "  thread #%u (OSThread %08X, entry %s)%s\n", thread->id, thread->guest, entry ? entry : "?",
                 kernel.in_interrupt() ? ", inside an interrupt handler" : "");
    std::fprintf(out, "  r1=%08X lr=%08X ctr=%08X r3=%08X r4=%08X r5=%08X r6=%08X r31=%08X\n", c.r[1], c.lr, c.ctr,
                 c.r[3], c.r[4], c.r[5], c.r[6], c.r[31]);
    uint32_t offset = 0;
    if (const char* caller = symbol_name(c.lr, &offset)) {
        std::fprintf(out, "  lr is in %s+0x%X\n", caller, offset);
    }
}

void report_guest_fault(const char* message, uint32_t) {
    std::fprintf(stderr, "\n[fault] %s\n", message);
    print_guest_state(stderr);
}

// Best-effort report before exiting: the process is already lost, so the handler uses
// stdio and backtrace(), which are not async-signal-safe.
void on_fatal_signal(int signal, siginfo_t* info, void*) {
    if (g_in_fatal_handler.test_and_set()) _exit(3);
    const auto host = reinterpret_cast<uintptr_t>(info->si_addr);
    std::fprintf(stderr, "\n[fault] %s", strsignal(signal));
    if (signal == SIGSEGV || signal == SIGBUS) {
        const auto base = g_memory != nullptr ? reinterpret_cast<uintptr_t>(g_memory->host(0)) : 0;
        if (g_memory != nullptr && host >= base && host - base <= 0xFFFFFFFFu) {
            std::fprintf(stderr, ": guest access to unmapped address %08X",
                         static_cast<uint32_t>(host - base));
        } else {
            std::fprintf(stderr, " at host address %p (outside guest memory)", info->si_addr);
        }
    }
    std::fprintf(stderr, "\n");
    print_guest_state(stderr);
    std::fflush(stderr);
    _exit(3);
}

// Runs on its own host thread and only reads the kernel's atomic progress counter, so
// nothing runs in signal context. On a hang it reports the guest thread the kernel was
// running (a racy read, but the process exits right after) and exits.
void watchdog_loop(const Kernel* kernel, unsigned limit) {
    uint64_t last = kernel->progress();
    unsigned stalled = 0;
    std::unique_lock lock(g_watchdog.mutex);
    while (!g_watchdog.wake.wait_for(lock, std::chrono::seconds(1), [] { return g_watchdog.stopping; })) {
        const uint64_t now = kernel->progress();
        if (now != last) {
            last = now;
            stalled = 0;
            continue;
        }
        if (++stalled < limit) continue;
        std::fprintf(stderr, "\n[hang] no HLE call or time-base read for %u s; the guest is spinning in:\n", stalled);
        print_thread(stderr);
        std::fflush(stderr);
        _exit(4);
    }
}

}  // namespace

void print_guest_state(FILE* out) {
    print_thread(out);
    std::fprintf(out, "  guest call stack (innermost first):\n");
    print_frames(out);
}

void install_diagnostics(const Memory& mem) {
    g_memory = &mem;
    set_fault_reporter(&report_guest_fault);
    static std::vector<char> alternate_stack(1 << 16);
    stack_t stack{};
    stack.ss_sp = alternate_stack.data();
    stack.ss_size = alternate_stack.size();
    sigaltstack(&stack, nullptr);
    struct sigaction action {};
    action.sa_sigaction = &on_fatal_signal;
    // SA_RESETHAND: a second fault of the same kind takes the default action.
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(signal, &action, nullptr);
}

void start_watchdog(const Kernel& kernel, unsigned seconds) {
    stop_watchdog();
    if (seconds == 0) return;
    g_watchdog.stopping = false;
    g_watchdog.thread = std::thread(&watchdog_loop, &kernel, seconds);
}

void stop_watchdog() {
    if (!g_watchdog.thread.joinable()) return;
    {
        std::lock_guard lock(g_watchdog.mutex);
        g_watchdog.stopping = true;
    }
    g_watchdog.wake.notify_all();
    g_watchdog.thread.join();
}

}  // namespace redshell::hle
