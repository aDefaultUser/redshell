#include "hle/fiber.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <stdexcept>
#include <utility>

namespace redshell::hle {
namespace {
size_t page_size() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }
}  // namespace

Fiber::Fiber() { getcontext(&context_); }

Fiber::Fiber(std::function<void()> body, size_t stack_bytes) : body_(std::move(body)) {
    // One inaccessible guard page below the stack turns an overflow into a fault.
    const size_t guard = page_size();
    stack_bytes_ = (stack_bytes + guard - 1) / guard * guard + guard;
    stack_ = mmap(nullptr, stack_bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (stack_ == MAP_FAILED) throw std::runtime_error("fiber: cannot allocate a stack");
    if (mprotect(stack_, guard, PROT_NONE) != 0) {
        munmap(stack_, stack_bytes_);
        throw std::runtime_error("fiber: cannot protect the stack guard page");
    }

    getcontext(&context_);
    context_.uc_stack.ss_sp = static_cast<char*>(stack_) + guard;
    context_.uc_stack.ss_size = stack_bytes_ - guard;
    context_.uc_link = nullptr;
    // makecontext passes int arguments only, so the pointer travels in two halves.
    const auto self = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
    makecontext(&context_, reinterpret_cast<void (*)()>(&Fiber::entry), 2, static_cast<int>(static_cast<uint32_t>(self)),
                static_cast<int>(static_cast<uint32_t>(self >> 32)));
}

Fiber::~Fiber() {
    if (stack_ != nullptr) munmap(stack_, stack_bytes_);
}

void Fiber::resume_from(Fiber& current) {
    resumer_ = &current;
    swapcontext(&current.context_, &context_);
}

void Fiber::entry(int low, int high) {
    const uint64_t bits = uint64_t{static_cast<uint32_t>(low)} | (uint64_t{static_cast<uint32_t>(high)} << 32);
    auto* self = reinterpret_cast<Fiber*>(static_cast<uintptr_t>(bits));
    // Exceptions must not unwind past the fiber's first frame, so they are handed to the resumer.
    try {
        self->body_();
    } catch (...) {
        self->exception_ = std::current_exception();
    }
    self->finished_ = true;
    setcontext(&self->resumer_->context_);
}

}  // namespace redshell::hle
