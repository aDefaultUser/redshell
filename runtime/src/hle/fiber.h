#pragma once

// Cooperative host fibers (POSIX ucontext). Each guest OSThread runs on its own
// fiber, so a thread that blocks inside an HLE call keeps its host call chain
// (the lifted guest frames) intact until it is resumed.

#include <ucontext.h>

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
    static void entry(int low, int high);

    ucontext_t context_{};
    std::function<void()> body_;
    void* stack_ = nullptr;
    size_t stack_bytes_ = 0;
    Fiber* resumer_ = nullptr;
    bool finished_ = false;
    std::exception_ptr exception_;
};

}  // namespace redshell::hle
