#pragma once

// Wii networking over the host's sockets: /dev/net/ncd/manage (the network configuration
// and link state NCD reads) and /dev/net/ip/top (the socket interface behind SO*).
//
// Requests run on the kernel thread. One that would block (a blocking connect, accept,
// send or receive, a poll with a timeout, a name lookup) leaves the work to host threads:
// a poller waits for socket readiness and a small pool resolves names. They post their
// completion back to the kernel, which retries the operation without blocking, writes
// its outputs to guest memory and then either wakes the guest thread parked in IOS_Ioctl
// or calls the IOS_IoctlAsync callback. Host threads never touch guest memory.
//
// Wii sockets map to nonblocking host sockets; whether a Wii socket blocks is tracked
// here. Host errors become negative SO_E* codes.

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "redshell/memory.h"

namespace redshell::hle {

struct IoVector {
    uint32_t base;
    uint32_t length;
};

// One IOS_Ioctl or IOS_Ioctlv request to a network device.
struct NetRequest {
    int32_t fd = 0;     // the IOS descriptor it was made on
    bool ncd = false;   // /dev/net/ncd/manage; otherwise /dev/net/ip/top
    bool vectored = false;
    uint32_t command = 0;
    IoVector in{}, out{};                   // IOS_Ioctl
    std::vector<IoVector> inputs, outputs;  // IOS_Ioctlv
};

class NetBackend;

class Net {
public:
    static constexpr const char* kNcdPath = "/dev/net/ncd/manage";
    static constexpr const char* kIpTopPath = "/dev/net/ip/top";
    static bool is_device(std::string_view path) { return path == kNcdPath || path == kIpTopPath; }

    Net(Memory& mem, const std::array<uint8_t, 6>& mac);
    ~Net();
    Net(const Net&) = delete;
    Net& operator=(const Net&) = delete;

    // IOS_Ioctl(v): the result. A blocking operation parks the calling guest thread until
    // it completes (or, with no guest thread to park, blocks the host thread).
    int32_t call(const NetRequest& request);
    // IOS_Ioctl(v)Async: completes through callback(result, user_data) in interrupt context.
    void call_async(const NetRequest& request, uint32_t callback, uint32_t user_data);
    // IOS_Close: cancels the descriptor's requests and closes the sockets made through it.
    void close_handle(int32_t fd);

    size_t pending_requests() const;
    size_t open_sockets() const;

private:
    std::unique_ptr<NetBackend> backend_;
};

}  // namespace redshell::hle
