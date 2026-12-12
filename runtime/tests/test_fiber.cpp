#include <gtest/gtest.h>

#include <cfenv>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef _WIN32
#include <execinfo.h>
#endif

#include "hle/fiber.h"

using redshell::hle::Fiber;

namespace {

int recurse(int depth) {
    volatile char frame[256] = {};
    frame[0] = static_cast<char>(depth);
    return depth == 0 ? frame[0] : recurse(depth - 1) + 1;
}

}  // namespace

TEST(Fiber, SwitchesBackAndForthKeepingEachStack) {
    Fiber root;
    std::vector<std::string> log;
    Fiber* self = nullptr;
    Fiber worker([&] {
        int local = 1;
        log.push_back("worker " + std::to_string(local));
        root.resume_from(*self);
        local += 1;
        log.push_back("worker " + std::to_string(local));
    });
    self = &worker;

    worker.resume_from(root);
    log.push_back("root");
    EXPECT_FALSE(worker.finished());
    worker.resume_from(root);
    EXPECT_TRUE(worker.finished());
    EXPECT_EQ(worker.take_exception(), nullptr);
    EXPECT_EQ(log, (std::vector<std::string>{"worker 1", "root", "worker 2"}));
}

TEST(Fiber, InterleavesSeveralFibers) {
    Fiber root;
    std::vector<int> order;
    std::vector<std::unique_ptr<Fiber>> fibers;
    for (int id = 0; id < 3; ++id) {
        fibers.push_back(std::make_unique<Fiber>([&, id] {
            for (int round = 0; round < 3; ++round) {
                order.push_back(id * 10 + round);
                root.resume_from(*fibers[id]);
            }
        }));
    }
    for (int round = 0; round <= 3; ++round) {
        for (auto& fiber : fibers) fiber->resume_from(root);
    }
    for (auto& fiber : fibers) EXPECT_TRUE(fiber->finished());
    EXPECT_EQ(order, (std::vector<int>{0, 10, 20, 1, 11, 21, 2, 12, 22}));
}

TEST(Fiber, HandsAnEscapingExceptionToTheResumer) {
    Fiber root;
    Fiber worker([] {
        try {
            throw std::logic_error("caught inside");
        } catch (const std::logic_error&) {
        }
        throw std::runtime_error("escaped");
    });
    worker.resume_from(root);
    ASSERT_TRUE(worker.finished());
    const std::exception_ptr error = worker.take_exception();
    ASSERT_NE(error, nullptr);
    EXPECT_THROW(std::rethrow_exception(error), std::runtime_error);
    EXPECT_EQ(worker.take_exception(), nullptr);
}

TEST(Fiber, RunsDeepCallChainsOnItsOwnStack) {
    Fiber root;
    int result = 0;
    // ~2 MiB of frames: more than a default Windows thread stack, less than the fiber's 4 MiB.
    Fiber worker([&] { result = recurse(6000); });
    worker.resume_from(root);
    ASSERT_TRUE(worker.finished());
    EXPECT_EQ(result, 6000);
}

TEST(Fiber, KeepsTheFloatingPointRoundingModePerFiber) {
    const int original = std::fegetround();
    Fiber root;
    Fiber* self = nullptr;
    int seen_after_resume = -1;
    Fiber worker([&] {
        std::fesetround(FE_TOWARDZERO);
        root.resume_from(*self);
        seen_after_resume = std::fegetround();
    });
    self = &worker;

    worker.resume_from(root);
    EXPECT_EQ(std::fegetround(), original);
    std::fesetround(FE_UPWARD);
    worker.resume_from(root);
    EXPECT_EQ(seen_after_resume, FE_TOWARDZERO);
    EXPECT_EQ(std::fegetround(), FE_UPWARD);
    std::fesetround(original);
}

#ifndef _WIN32
TEST(Fiber, BacktracesStopAtTheFibersFirstFrame) {
    Fiber root;
    int frames = -1;
    Fiber worker([&] {
        void* addresses[256];
        frames = backtrace(addresses, 256);
    });
    worker.resume_from(root);
    ASSERT_TRUE(worker.finished());
    EXPECT_GT(frames, 0);
    EXPECT_LT(frames, 32);
}
#endif
