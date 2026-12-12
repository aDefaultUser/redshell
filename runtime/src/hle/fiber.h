#pragma once

// Cooperative host fibers. Each guest OSThread runs on its own fiber, so a thread that
// blocks inside an HLE call keeps its host call chain (the lifted guest frames) intact
// until it is resumed. Windows uses native fibers; elsewhere a small stack switch saves
// the callee-saved registers and the floating-point control state (x86-64 and AArch64).

#include <cstddef>
#include <exception>
#include <functional>
#include <utility>

namespace redshell::hle {

class Fiber {
public:
    static constexpr size_t kDefaultStackBytes = 4u << 20;

    // Represents the calling host context; used as the scheduler's root fiber.
    Fiber();
    Fiber(std::function<void()> body, size_t stack_bytes = kDefaultStackBytes);
    ~Fiber();
    Fiber(const Fiber&) = delete;
    Fiber& operator=(const Fiber&) = delete;

    // Suspends `current` (the running fiber) and continues this one. Returns when
    // something switches back to `current`.
    void resume_from(Fiber& current);

    // True once the body has returned or thrown; the fiber must not be resumed again.
    bool finished() const { return finished_; }
    // The exception that escaped the body, if any (cleared by the call).
    std::exception_ptr take_exception() { return std::exchange(exception_, nullptr); }

private:
    static void run(Fiber* self);

    // The saved stack pointer while suspended, or the native fiber handle on Windows.
    void* context_ = nullptr;
    std::function<void()> body_;
    [[maybe_unused]] void* stack_ = nullptr;  // the mapped stack and guard page (POSIX)
    size_t stack_bytes_ = 0;
    Fiber* resumer_ = nullptr;
    // Windows: this root fiber converted its thread, and converts it back when destroyed.
    [[maybe_unused]] bool converted_thread_ = false;
    bool finished_ = false;
    std::exception_ptr exception_;
};

}  // namespace redshell::hle
