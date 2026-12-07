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
