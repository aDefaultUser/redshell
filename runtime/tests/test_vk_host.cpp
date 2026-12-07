#include <gtest/gtest.h>

#include "redshell/vk_host.h"

TEST(VkHost, CreatesHeadlessInstanceAndDevice) {
    redshell::VkHost host;
    std::string error;
    if (!host.init({.headless = true}, &error)) {
        GTEST_SKIP() << "no usable Vulkan driver: " << error;
    }
    EXPECT_TRUE(host.headless());
    EXPECT_NE(host.instance(), VK_NULL_HANDLE);
    EXPECT_NE(host.device(), VK_NULL_HANDLE);
    EXPECT_NE(host.queue(), VK_NULL_HANDLE);
    EXPECT_FALSE(host.device_name().empty());
    EXPECT_FALSE(host.present_clear(0, 0, 0, &error));  // no swapchain without a window
    host.shutdown();
    EXPECT_EQ(host.device(), VK_NULL_HANDLE);
}

TEST(VkHost, PresentModesFallBackInTheirOrder) {
    using redshell::PresentMode;
    using redshell::choose_present_mode;
    const VkPresentModeKHR all[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR,
                                    VK_PRESENT_MODE_IMMEDIATE_KHR};
    const VkPresentModeKHR fifo_mailbox[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
    const VkPresentModeKHR fifo_immediate[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
    const VkPresentModeKHR fifo[] = {VK_PRESENT_MODE_FIFO_KHR};
    EXPECT_EQ(choose_present_mode(PresentMode::Immediate, all), VK_PRESENT_MODE_IMMEDIATE_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Immediate, fifo_mailbox), VK_PRESENT_MODE_MAILBOX_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Immediate, fifo), VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Mailbox, all), VK_PRESENT_MODE_MAILBOX_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Mailbox, fifo_immediate), VK_PRESENT_MODE_IMMEDIATE_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Mailbox, fifo), VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_EQ(choose_present_mode(PresentMode::Fifo, all), VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_STREQ(redshell::present_mode_name(VK_PRESENT_MODE_IMMEDIATE_KHR), "immediate");
}
