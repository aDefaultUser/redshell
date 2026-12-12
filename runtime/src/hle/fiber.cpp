#include "hle/fiber.h"

#ifdef _WIN32
#include <windows.h>
#include <cfenv>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace redshell::hle {

#ifdef _WIN32

// FIBER_FLAG_FLOAT_SWITCH keeps each fiber's floating-point control state, as a
// context switch elsewhere does. Fiber stacks get Windows' own guard pages.
Fiber::Fiber() {
    if (IsThreadAFiber()) {
        context_ = GetCurrentFiber();
    } else {
        context_ = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
        converted_thread_ = context_ != nullptr;
    }
    if (context_ == nullptr) throw std::runtime_error("fiber: cannot convert the thread to a fiber");
}

Fiber::Fiber(std::function<void()> body, size_t stack_bytes) : body_(std::move(body)), stack_bytes_(stack_bytes) {
    // x64 and ARM64 have a single calling convention, so the lambda is a valid start routine.
    context_ = CreateFiberEx(0, stack_bytes, FIBER_FLAG_FLOAT_SWITCH,
                             [](void* self) { run(static_cast<Fiber*>(self)); }, this);
    if (context_ == nullptr) throw std::runtime_error("fiber: cannot create a fiber");
}

Fiber::~Fiber() {
    if (stack_bytes_ != 0) DeleteFiber(context_);
    if (converted_thread_) ConvertFiberToThread();
}

void Fiber::resume_from(Fiber& current) {
    resumer_ = &current;
    // Some hosts do not preserve the full floating-point environment with FLOAT_SWITCH.
    std::fenv_t environment;
    std::fegetenv(&environment);
    SwitchToFiber(context_);
    std::fesetenv(&environment);
}

void Fiber::run(Fiber* self) {
    // Exceptions must not unwind past the fiber's first frame, so they are handed to the resumer.
    try {
        self->body_();
    } catch (...) {
        self->exception_ = std::current_exception();
    }
    self->finished_ = true;
    // Returning from a fiber's start routine would end the host thread.
    SwitchToFiber(self->resumer_->context_);
    std::abort();
}

#else

// fiber_switch(void** save_sp, void* load_sp) pushes the callee-saved registers and the
// floating-point control state on the current stack, stores the stack pointer through
// `save_sp`, then pops the same frame from `load_sp` and returns into that context. A
// new fiber's stack holds a prepared frame that returns into fiber_start, which calls
// the function in a callee-saved register with the fiber as its argument. fiber_start's
// unwind information marks the return address undefined and the frame pointer starts
// at zero, so unwinders and backtraces stop there.
extern "C" void redshell_fiber_switch(void** save_sp, void* load_sp);
extern "C" void redshell_fiber_start();

#if defined(__APPLE__)
#define REDSHELL_ASM_FUNCTION(name) ".globl _" #name "\n.private_extern _" #name "\n.p2align 4\n_" #name ":\n"
#define REDSHELL_ASM_END(name) ""
#else
#define REDSHELL_ASM_FUNCTION(name) \
    ".globl " #name "\n.hidden " #name "\n.type " #name ", %function\n.p2align 4\n" #name ":\n"
#define REDSHELL_ASM_END(name) ".size " #name ", .-" #name "\n"
#endif

#if defined(__x86_64__)

// Frame, from the saved stack pointer up: x87 control word, MXCSR, r15, r14, r13, r12,
// rbx, rbp, return address.
asm(".text\n" REDSHELL_ASM_FUNCTION(redshell_fiber_switch)
    "    pushq %rbp\n"
    "    pushq %rbx\n"
    "    pushq %r12\n"
    "    pushq %r13\n"
    "    pushq %r14\n"
    "    pushq %r15\n"
    "    subq $16, %rsp\n"
    "    stmxcsr 8(%rsp)\n"
    "    fnstcw (%rsp)\n"
    "    movq %rsp, (%rdi)\n"
    "    movq %rsi, %rsp\n"
    "    ldmxcsr 8(%rsp)\n"
    "    fldcw (%rsp)\n"
    "    addq $16, %rsp\n"
    "    popq %r15\n"
    "    popq %r14\n"
    "    popq %r13\n"
    "    popq %r12\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    ret\n" REDSHELL_ASM_END(redshell_fiber_switch)
    REDSHELL_ASM_FUNCTION(redshell_fiber_start)
    "    .cfi_startproc\n"
    "    .cfi_undefined %rip\n"
    "    movq %r12, %rdi\n"
    "    callq *%r13\n"
    "    ud2\n"
    "    .cfi_endproc\n" REDSHELL_ASM_END(redshell_fiber_start));

namespace {
constexpr size_t kSlots = 9;

void prepare_frame(uint64_t* frame, void* fiber, void (*function)(Fiber*)) {
    uint16_t control_word = 0;
    asm volatile("fnstcw %0" : "=m"(control_word));
    frame[0] = control_word;
    frame[1] = __builtin_ia32_stmxcsr();
    frame[4] = reinterpret_cast<uint64_t>(function);  // r13
    frame[5] = reinterpret_cast<uint64_t>(fiber);     // r12
    frame[7] = 0;                                     // rbp: ends frame-pointer walks
    frame[8] = reinterpret_cast<uint64_t>(&redshell_fiber_start);
}

// fiber_start must begin with the stack 16-byte aligned so its call is ABI conformant;
// the frame is popped (and returned from) above the saved stack pointer.
uint64_t* frame_below(uint8_t* top) { return reinterpret_cast<uint64_t*>(top - 16 - kSlots * 8); }
}  // namespace

#elif defined(__aarch64__)

// Frame (176 bytes), from the saved stack pointer up: x19-x28, x29 (frame pointer),
// x30 (return address), d8-d15, FPCR, padding. x18 is reserved by the platform.
asm(".text\n" REDSHELL_ASM_FUNCTION(redshell_fiber_switch)
    "    sub sp, sp, #176\n"
    "    stp x19, x20, [sp, #0]\n"
    "    stp x21, x22, [sp, #16]\n"
    "    stp x23, x24, [sp, #32]\n"
    "    stp x25, x26, [sp, #48]\n"
    "    stp x27, x28, [sp, #64]\n"
    "    stp x29, x30, [sp, #80]\n"
    "    stp d8, d9, [sp, #96]\n"
    "    stp d10, d11, [sp, #112]\n"
    "    stp d12, d13, [sp, #128]\n"
    "    stp d14, d15, [sp, #144]\n"
    "    mrs x9, fpcr\n"
    "    str x9, [sp, #160]\n"
    "    mov x9, sp\n"
    "    str x9, [x0]\n"
    "    mov sp, x1\n"
    "    ldr x9, [sp, #160]\n"
    "    msr fpcr, x9\n"
    "    ldp x19, x20, [sp, #0]\n"
    "    ldp x21, x22, [sp, #16]\n"
    "    ldp x23, x24, [sp, #32]\n"
    "    ldp x25, x26, [sp, #48]\n"
    "    ldp x27, x28, [sp, #64]\n"
    "    ldp x29, x30, [sp, #80]\n"
    "    ldp d8, d9, [sp, #96]\n"
    "    ldp d10, d11, [sp, #112]\n"
    "    ldp d12, d13, [sp, #128]\n"
    "    ldp d14, d15, [sp, #144]\n"
    "    add sp, sp, #176\n"
    "    ret\n" REDSHELL_ASM_END(redshell_fiber_switch)
    REDSHELL_ASM_FUNCTION(redshell_fiber_start)
    "    .cfi_startproc\n"
    "    .cfi_undefined x30\n"
    "    mov x0, x19\n"
    "    blr x20\n"
    "    brk #0\n"
    "    .cfi_endproc\n" REDSHELL_ASM_END(redshell_fiber_start));

namespace {
constexpr size_t kSlots = 22;

void prepare_frame(uint64_t* frame, void* fiber, void (*function)(Fiber*)) {
    uint64_t fpcr = 0;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    frame[0] = reinterpret_cast<uint64_t>(fiber);     // x19
    frame[1] = reinterpret_cast<uint64_t>(function);  // x20
    frame[10] = 0;                                    // x29: ends frame-pointer walks
    frame[11] = reinterpret_cast<uint64_t>(&redshell_fiber_start);
    frame[20] = fpcr;
}

uint64_t* frame_below(uint8_t* top) { return reinterpret_cast<uint64_t*>(top - kSlots * 8); }
}  // namespace

#else
#error "Fiber: no context switch for this architecture"
#endif

namespace {
size_t page_size() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }
}  // namespace

// The root fiber's context is filled in by the first switch away from it.
Fiber::Fiber() = default;

Fiber::Fiber(std::function<void()> body, size_t stack_bytes) : body_(std::move(body)) {
    // One inaccessible guard page below the stack turns an overflow into a fault.
    const size_t guard = page_size();
    stack_bytes_ = (stack_bytes + guard - 1) / guard * guard + guard;
    stack_ = mmap(nullptr, stack_bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (stack_ == MAP_FAILED) {
        stack_ = nullptr;
        throw std::runtime_error("fiber: cannot allocate a stack");
    }
    if (mprotect(stack_, guard, PROT_NONE) != 0) {
        munmap(stack_, stack_bytes_);
        stack_ = nullptr;
        throw std::runtime_error("fiber: cannot protect the stack guard page");
    }
    uint64_t* frame = frame_below(static_cast<uint8_t*>(stack_) + stack_bytes_);
    std::memset(frame, 0, kSlots * sizeof(uint64_t));
    prepare_frame(frame, this, &Fiber::run);
    context_ = frame;
}

Fiber::~Fiber() {
    if (stack_ != nullptr) munmap(stack_, stack_bytes_);
}

void Fiber::resume_from(Fiber& current) {
    resumer_ = &current;
    redshell_fiber_switch(&current.context_, context_);
}

void Fiber::run(Fiber* self) {
    // Exceptions must not unwind past the fiber's first frame, so they are handed to the resumer.
    try {
        self->body_();
    } catch (...) {
        self->exception_ = std::current_exception();
    }
    self->finished_ = true;
    redshell_fiber_switch(&self->context_, self->resumer_->context_);
    std::abort();
}

#endif

}  // namespace redshell::hle
