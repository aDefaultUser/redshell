#include "hle/net.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

using Clock = std::chrono::steady_clock;
using Bytes = std::vector<uint8_t>;

constexpr int32_t kIosInvalid = -4;

// /dev/net/ip/top requests: IOS_Ioctl, except the ioctlv ones marked. Layouts are those
// the SDK's SO* functions build (all fields big endian, sockets are Wii descriptors).
enum IpTopCommand : uint32_t {
    kAccept = 0x01,        // in {s}; out sockaddr
    kBind = 0x02,          // in {s, has_addr, sockaddr[28]}
    kClose = 0x03,         // in {s}
    kConnect = 0x04,       // in {s, has_addr, sockaddr[28]}
    kFcntl = 0x05,         // in {s, cmd, arg}
    kGetPeerName = 0x06,   // in {s}; out sockaddr
    kGetSockName = 0x07,   // in {s}; out sockaddr
    kGetSockOpt = 0x08,    // {s, level, name}; out +0xC optlen, +0x10 optval
    kSetSockOpt = 0x09,    // in {s, level, name, optlen, optval[20]}
    kListen = 0x0A,        // in {s, backlog}
    kPoll = 0x0B,          // in {s64 timeout_ms}; out (also the request) pollfd[]
    kRecvFrom = 0x0C,      // ioctlv: in {s, flags}; out data, sockaddr
    kSendTo = 0x0D,        // ioctlv: in data, {s, flags, has_addr, sockaddr[28]}
    kShutdown = 0x0E,      // in {s, how}
    kSocket = 0x0F,        // in {family, type, protocol}
    kGetHostId = 0x10,     // result: the IPv4 address
    kGetHostByName = 0x11,  // in name; out hostent (0x460 bytes)
    kGetLastError = 0x14,
    kInetAtoN = 0x15,      // in name; out address
    kGetAddrInfo = 0x18,   // ioctlv: in node, service, hints[32]; out addrinfo (0x834 bytes)
    kStartupV = 0x1A,
    kCleanup = 0x1B,
    kGetInterfaceOpt = 0x1C,  // ioctlv: in {level, name}; out optval, optlen
    kStartup = 0x1F,
};

// /dev/net/ncd/manage requests (ioctlv). Each reports its own result in a 32-byte
// output: {s32 result, u32 value}.
enum NcdCommand : uint32_t {
    kLockDriver = 1,    // out result {0, token}
    kUnlockDriver = 2,  // in token; out result
    kGetConfig = 3,    // out config, result {0, selected connection}
    kSetConfig = 4,    // in config; out result
    kReadConfig = 5,
    kWriteConfig = 6,
    kGetLinkStatus = 7,     // out result {0, link status}
    kGetMacAddress = 8,     // out result, mac[6]
};
constexpr uint32_t kNcdLinkWired = 3;  // NCDGetLinkStatus: 1 busy, 2 none, 3 wired
// NCDLockWirelessDriver while another holder has the driver; the request and its result
// word both carry it, like every NCD failure here.
constexpr int32_t kNcdBusy = -1;
constexpr size_t kNcdConfigSize = 0x1B5C;
constexpr size_t kNcdConnection = 0x8;  // three 0x91C-byte connection entries follow the header
constexpr size_t kNcdLinkTimeout = 0x6;
// Connection flags: wired, DNS and IP from DHCP, connection test passed, selected.
constexpr uint8_t kNcdConnectionFlags = 0x01 | 0x02 | 0x04 | 0x20 | 0x80;

// SO_E* error numbers; results are their negatives.
constexpr int32_t kSoEAfNoSupport = 5, kSoEBadF = 8, kSoECanceled = 11, kSoEInProgress = 26,
                  kSoEInval = 28, kSoEIo = 29, kSoEMFile = 33, kSoEProtoType = 69;
// What IOS answers for a name that does not resolve.
constexpr int32_t kSoHostNotFound = -305;

constexpr std::pair<int, int32_t> kErrnoToSo[] = {
    {E2BIG, 1},           {EACCES, 2},         {EADDRINUSE, 3},       {EADDRNOTAVAIL, 4},  {EAFNOSUPPORT, 5},
    {EAGAIN, 6},          {EALREADY, 7},       {EBADF, 8},            {EBADMSG, 9},        {EBUSY, 10},
    {ECANCELED, 11},      {ECHILD, 12},        {ECONNABORTED, 13},    {ECONNREFUSED, 14},  {ECONNRESET, 15},
    {EDEADLK, 16},        {EDESTADDRREQ, 17},  {EDOM, 18},            {EDQUOT, 19},        {EEXIST, 20},
    {EFAULT, 21},         {EFBIG, 22},         {EHOSTUNREACH, 23},    {EIDRM, 24},         {EILSEQ, 25},
    {EINPROGRESS, 26},    {EINTR, 27},         {EINVAL, 28},          {EIO, 29},           {EISCONN, 30},
    {EISDIR, 31},         {ELOOP, 32},         {EMFILE, 33},          {EMLINK, 34},        {EMSGSIZE, 35},
    {EMULTIHOP, 36},      {ENAMETOOLONG, 37},  {ENETDOWN, 38},        {ENETRESET, 39},     {ENETUNREACH, 40},
    {ENFILE, 41},         {ENOBUFS, 42},       {ENODATA, 43},         {ENODEV, 44},        {ENOENT, 45},
    {ENOEXEC, 46},        {ENOLCK, 47},        {ENOLINK, 48},         {ENOMEM, 49},        {ENOMSG, 50},
    {ENOPROTOOPT, 51},    {ENOSPC, 52},        {ENOSR, 53},           {ENOSTR, 54},        {ENOSYS, 55},
    {ENOTCONN, 56},       {ENOTDIR, 57},       {ENOTEMPTY, 58},       {ENOTSOCK, 59},      {ENOTTY, 61},
    {ENXIO, 62},          {EOPNOTSUPP, 63},    {EOVERFLOW, 64},       {EPERM, 65},         {EPIPE, 66},
    {EPROTO, 67},         {EPROTONOSUPPORT, 68}, {EPROTOTYPE, 69},    {ERANGE, 70},        {EROFS, 71},
    {ESPIPE, 72},         {ESRCH, 73},         {ESTALE, 74},          {ETIME, 75},         {ETIMEDOUT, 76},
    {ETXTBSY, 77},        {EXDEV, 78},
};

int32_t so_error(int error) {
    for (const auto& [host, wii] : kErrnoToSo) {
        if (host == error) return -wii;
    }
    return -kSoEIo;
}

bool would_block(int error) { return error == EAGAIN || error == EWOULDBLOCK; }

// Wii socket constants.
constexpr uint8_t kAfInet = 2;
constexpr uint32_t kSockStream = 1, kSockDgram = 2;
constexpr uint32_t kMsgOob = 0x1, kMsgPeek = 0x2, kMsgDontWait = 0x4;
constexpr uint32_t kFGetFl = 3, kFSetFl = 4, kONonBlock = 0x4;
constexpr uint32_t kSolSocket = 0xFFFF, kIpProtoTcp = 6;
constexpr uint32_t kSoError = 0x1009;
constexpr uint32_t kPollRdNorm = 0x01, kPollRdBand = 0x02, kPollPri = 0x04, kPollWrNorm = 0x08,
                   kPollWrBand = 0x10, kPollErr = 0x20, kPollHup = 0x40, kPollNval = 0x80;
constexpr size_t kPollFdSize = 12;  // {s32 fd, u32 events, u32 revents}
constexpr int64_t kMaxPollTimeoutMs = 24 * 60 * 60 * 1000;
constexpr size_t kSockAddrSize = 8;  // {u8 len, u8 family, u16 port, u32 address}
constexpr int32_t kFirstSocket = 1;
constexpr size_t kMaxSockets = 64;
constexpr size_t kDnsThreads = 2;

// Host-order IPv4 address.
using Ipv4 = uint32_t;

uint16_t be16(std::span<const uint8_t> data, size_t offset) {
    return offset + 2 > data.size() ? 0 : static_cast<uint16_t>(data[offset] << 8 | data[offset + 1]);
}
uint32_t be32(std::span<const uint8_t> data, size_t offset) {
    if (offset + 4 > data.size()) return 0;
    return uint32_t{data[offset]} << 24 | uint32_t{data[offset + 1]} << 16 | uint32_t{data[offset + 2]} << 8 |
           data[offset + 3];
}
void put16(Bytes& data, size_t offset, uint16_t value) {
    data[offset] = static_cast<uint8_t>(value >> 8);
    data[offset + 1] = static_cast<uint8_t>(value);
}
void put32(Bytes& data, size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}
Bytes word(uint32_t value) {
    Bytes data(4);
    put32(data, 0, value);
    return data;
}

std::string c_string(std::span<const uint8_t> data) {
    const auto end = std::find(data.begin(), data.end(), uint8_t{0});
    return std::string(data.begin(), end);
}

std::optional<sockaddr_in> read_sockaddr(std::span<const uint8_t> data, size_t offset) {
    if (offset + kSockAddrSize > data.size() || data[offset + 1] != kAfInet) return std::nullopt;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(be16(data, offset + 2));
    address.sin_addr.s_addr = htonl(be32(data, offset + 4));
    return address;
}

Bytes wii_sockaddr(Ipv4 address, uint16_t port) {
    Bytes data(kSockAddrSize);
    data[0] = kSockAddrSize;
    data[1] = kAfInet;
    put16(data, 2, port);
    put32(data, 4, address);
    return data;
}
Bytes wii_sockaddr(const sockaddr_in& address) {
    return wii_sockaddr(ntohl(address.sin_addr.s_addr), ntohs(address.sin_port));
}

short host_poll_events(uint32_t wii) {
    short events = 0;
    if (wii & kPollRdNorm) events |= POLLIN;
    if (wii & kPollRdBand) events |= POLLRDBAND;
    if (wii & kPollPri) events |= POLLPRI;
    if (wii & kPollWrNorm) events |= POLLOUT;
    if (wii & kPollWrBand) events |= POLLWRBAND;
    return events;
}

uint32_t wii_poll_events(short host) {
    uint32_t events = 0;
    if (host & (POLLIN | POLLRDNORM)) events |= kPollRdNorm;
    if (host & POLLRDBAND) events |= kPollRdBand;
    if (host & POLLPRI) events |= kPollPri;
    if (host & (POLLOUT | POLLWRNORM)) events |= kPollWrNorm;
    if (host & POLLWRBAND) events |= kPollWrBand;
    if (host & POLLERR) events |= kPollErr;
    if (host & POLLHUP) events |= kPollHup;
    if (host & POLLNVAL) events |= kPollNval;
    return events;
}

void log(const char* format, ...) __attribute__((format(printf, 1, 2)));
void log(const char* format, ...) {
    if (!System::active()) return;
    char text[400];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    System::get().log("%s", text);
}

// REDSHELL_NET_TRACE=1 prints name lookups, connections and the start of everything the
// guest's sockets send and receive, to follow an online sign-in.
bool tracing() {
    static const bool enabled = std::getenv("REDSHELL_NET_TRACE") != nullptr;
    return enabled;
}

void trace(const char* format, ...) __attribute__((format(printf, 1, 2)));
void trace(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::printf("[net] ");
    std::vprintf(format, args);
    std::printf("\n");
    std::fflush(stdout);
    va_end(args);
}

std::string ipv4_text(Ipv4 address) {
    return std::to_string(address >> 24) + "." + std::to_string((address >> 16) & 0xFF) + "." +
           std::to_string((address >> 8) & 0xFF) + "." + std::to_string(address & 0xFF);
}

// Up to 768 bytes as text, with other bytes escaped.
std::string printable(const uint8_t* data, size_t size) {
    std::string text;
    for (size_t i = 0; i < std::min<size_t>(size, 768); ++i) {
        const uint8_t c = data[i];
        if (c == '\r') {
            text += "\\r";
        } else if (c == '\n') {
            text += "\\n";
        } else if (c >= 0x20 && c < 0x7F) {
            text += static_cast<char>(c);
        } else {
            char escaped[5];
            std::snprintf(escaped, sizeof(escaped), "\\x%02X", c);
            text += escaped;
        }
    }
    if (size > 768) text += "...";
    return text;
}

// ---------------------------------------------------------------- host network

struct HostNetwork {
    Ipv4 address = INADDR_LOOPBACK;
    Ipv4 netmask = 0xFF000000;
    std::vector<Ipv4> dns;
    Ipv4 broadcast() const { return address | ~netmask; }
};

std::vector<Ipv4> resolv_conf_servers() {
    std::vector<Ipv4> servers;
    std::ifstream file("/etc/resolv.conf");
    std::string line;
    while (std::getline(file, line)) {
        char address[64];
        in_addr parsed{};
        if (std::sscanf(line.c_str(), " nameserver %63s", address) == 1 && ::inet_pton(AF_INET, address, &parsed) == 1) {
            servers.push_back(ntohl(parsed.s_addr));
        }
    }
    return servers;
}

HostNetwork probe_host_network() {
    HostNetwork net;
    // The address the host would reach the Internet from; connecting a UDP socket sends nothing.
    if (const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); fd >= 0) {
        sockaddr_in probe{};
        probe.sin_family = AF_INET;
        probe.sin_port = htons(53);
        probe.sin_addr.s_addr = htonl(0x08080808);
        sockaddr_in local{};
        socklen_t size = sizeof(local);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&probe), sizeof(probe)) == 0 &&
            ::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &size) == 0) {
            net.address = ntohl(local.sin_addr.s_addr);
        }
        ::close(fd);
    }
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) == 0) {
        for (const ifaddrs* at = interfaces; at != nullptr; at = at->ifa_next) {
            if (at->ifa_addr == nullptr || at->ifa_addr->sa_family != AF_INET || at->ifa_netmask == nullptr) continue;
            const Ipv4 address = ntohl(reinterpret_cast<const sockaddr_in*>(at->ifa_addr)->sin_addr.s_addr);
            const Ipv4 netmask = ntohl(reinterpret_cast<const sockaddr_in*>(at->ifa_netmask)->sin_addr.s_addr);
            const bool usable = (at->ifa_flags & IFF_UP) && !(at->ifa_flags & IFF_LOOPBACK);
            if (address == net.address || (net.address == INADDR_LOOPBACK && usable)) {
                net.address = address;
                net.netmask = netmask;
                if (address != INADDR_LOOPBACK) break;
            }
        }
        ::freeifaddrs(interfaces);
    }
    net.dns = resolv_conf_servers();
    for (const Ipv4 fallback : {Ipv4{0x08080808}, Ipv4{0x08080404}}) {
        if (net.dns.size() < 2) net.dns.push_back(fallback);
    }
    return net;
}

// ---------------------------------------------------------------- requests

struct DnsQuery {
    std::string node, service;  // empty: none
    int flags = 0, socktype = 0, protocol = 0;
};

struct DnsAnswer {
    int error = 0;  // EAI_*
    struct Entry {
        Ipv4 address;
        uint16_t port;
        int socktype;
        int protocol;
    };
    std::vector<Entry> entries;
    std::string canonical;
};

DnsAnswer resolve(const DnsQuery& query) {
    addrinfo hints{};
    hints.ai_family = AF_INET;  // the Wii's stack is IPv4 only
    // glibc rejects AI_CANONNAME without a node name (a service-only lookup).
    hints.ai_flags = query.flags | (query.node.empty() ? 0 : AI_CANONNAME);
    hints.ai_socktype = query.socktype;
    hints.ai_protocol = query.protocol;
    addrinfo* list = nullptr;
    DnsAnswer answer;
    answer.error = ::getaddrinfo(query.node.empty() ? nullptr : query.node.c_str(),
                                 query.service.empty() ? nullptr : query.service.c_str(), &hints, &list);
    if (answer.error != 0) return answer;
    for (const addrinfo* at = list; at != nullptr; at = at->ai_next) {
        if (at->ai_canonname != nullptr && answer.canonical.empty()) answer.canonical = at->ai_canonname;
        if (at->ai_addr == nullptr || at->ai_family != AF_INET) continue;
        const auto* address = reinterpret_cast<const sockaddr_in*>(at->ai_addr);
        answer.entries.push_back(
            {ntohl(address->sin_addr.s_addr), ntohs(address->sin_port), at->ai_socktype, at->ai_protocol});
    }
    ::freeaddrinfo(list);
    if (answer.entries.empty()) answer.error = EAI_NONAME;
    return answer;
}

// What a blocked operation waits for before it is retried.
struct Wait {
    std::vector<pollfd> fds;
    std::optional<Clock::time_point> deadline;
    std::optional<DnsQuery> dns;
};

struct Pending {
    uint64_t id = 0;
    int32_t ios_fd = 0;
    bool ncd = false;
    bool vectored = false;
    uint32_t command = 0;
    // Inputs as they were at submission: IOS_Ioctl's in and out buffers (requests such as
    // poll pass their arguments in the output), or IOS_Ioctlv's input vectors.
    std::vector<Bytes> in;
    std::vector<IoVector> out;
    int32_t socket = -1;  // the Wii socket it operates on, if any

    bool connecting = false;
    bool timed = false;
    std::optional<Clock::time_point> deadline;
    std::optional<DnsAnswer> dns;

    bool async = false;
    uint32_t callback = 0;
    uint32_t user_data = 0;
};

uint64_t g_next_request = 1;  // unique across systems, so stale completions match nothing

WaitKey wait_key(uint64_t id) { return (WaitKey{2} << 32) | static_cast<uint32_t>(id); }

bool can_park() {
    return Kernel::active() && !Kernel::get().in_interrupt() && Kernel::get().current() != nullptr;
}

// ---------------------------------------------------------------- host threads

// What the host threads share with the backend; outlives it while a name lookup runs.
struct Link : std::enable_shared_from_this<Link> {
    std::mutex mutex;
    Kernel* kernel = nullptr;         // null once the backend is gone
    NetBackend* backend = nullptr;    // kernel thread only
    std::condition_variable dns_wake;
    std::deque<std::pair<uint64_t, DnsQuery>> dns_jobs;
    size_t dns_threads = 0;
    size_t dns_idle = 0;

    // From any thread: runs `action` on the kernel thread if the backend still exists then.
    void post(std::function<void(NetBackend&)> action) {
        std::lock_guard lock(mutex);
        if (kernel == nullptr) return;
        kernel->post_host_action([weak = weak_from_this(), action = std::move(action)] {
            if (const auto link = weak.lock(); link && link->backend != nullptr) action(*link->backend);
        });
    }
};

void dns_worker(std::shared_ptr<Link> link);

// Waits for socket readiness or deadlines and reports which requests may now proceed.
class Poller {
public:
    explicit Poller(std::shared_ptr<Link> link) : link_(std::move(link)) {}
    ~Poller() {
        if (thread_.joinable()) {
            {
                std::lock_guard lock(mutex_);
                stop_ = true;
            }
            wake();
            thread_.join();
        }
        if (wake_fd_ >= 0) ::close(wake_fd_);
    }

    void add(uint64_t id, Wait wait) {
        {
            std::lock_guard lock(mutex_);
            if (!thread_.joinable()) {
                wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
                if (wake_fd_ < 0) throw std::runtime_error("eventfd failed");
                thread_ = std::thread(&Poller::loop, this);
            }
            waits_[id] = std::move(wait);
        }
        wake();
    }

    void remove(uint64_t id) {
        bool removed = false;
        {
            std::lock_guard lock(mutex_);
            removed = waits_.erase(id) != 0;
        }
        if (removed) wake();
    }

private:
    void wake() {
        const uint64_t one = 1;
        if (wake_fd_ >= 0 && ::write(wake_fd_, &one, sizeof(one)) < 0) {
            // The counter is saturated, so the poller is awake anyway.
        }
    }

    void loop();

    std::shared_ptr<Link> link_;
    std::mutex mutex_;
    std::map<uint64_t, Wait> waits_;
    bool stop_ = false;
    int wake_fd_ = -1;
    std::thread thread_;
};

}  // namespace

// ---------------------------------------------------------------- backend

class NetBackend {
public:
    NetBackend(Memory& mem, const std::array<uint8_t, 6>& mac)
        : mem_(mem), mac_(mac), link_(std::make_shared<Link>()), poller_(link_) {
        link_->backend = this;
    }

    ~NetBackend() {
        {
            std::lock_guard lock(link_->mutex);
            link_->kernel = nullptr;
            link_->backend = nullptr;
            link_->dns_jobs.clear();
        }
        link_->dns_wake.notify_all();
        // Guest threads parked on a request stay parked: the system is going away.
        if (Kernel::active()) {
            for (size_t i = 0; i < pending_.size(); ++i) Kernel::get().end_host_io();
        }
        for (const auto& [fd, socket] : sockets_) ::close(socket.host);
    }

    int32_t call(const NetRequest& request) {
        auto pending = make_pending(request);
        if (!pending) return kIosInvalid;
        Wait wait;
        if (const auto result = attempt(*pending, &wait)) return *result;
        if (!can_park()) return finish_inline(*pending, std::move(wait));
        // The backend owns the request from here: a cancelled thread's fiber never unwinds,
        // so it must hold nothing that needs releasing.
        const uint64_t id = pending->id;
        park(std::move(pending), std::move(wait));
        const auto abandon = [link = std::weak_ptr<Link>(link_), id] {
            if (const auto l = link.lock(); l && l->backend != nullptr) l->backend->abandon(id);
        };
        while (!sync_results_.contains(id)) Kernel::get().block_current(wait_key(id), abandon);
        return sync_results_.extract(id).mapped();
    }

    void call_async(const NetRequest& request, uint32_t callback, uint32_t user_data) {
        const auto pending = make_pending(request);
        if (!pending) return deliver(callback, user_data, kIosInvalid);
        pending->async = true;
        pending->callback = callback;
        pending->user_data = user_data;
        Wait wait;
        if (const auto result = attempt(*pending, &wait)) return deliver(callback, user_data, *result);
        if (!Kernel::active()) return;
        park(pending, std::move(wait));
    }

    void close_handle(int32_t fd) {
        cancel_if([fd](const Pending& p) { return p.ios_fd == fd; }, -kSoECanceled);
        close_sockets_of(fd);
        if (ncd_lock_owner_ == fd) ncd_lock_token_ = 0;
    }

    // The thread parked on synchronous request `id` finished without collecting it. Drop
    // the request so it never writes to its buffers, which may be a reused stack by now.
    void abandon(uint64_t id) {
        sync_results_.erase(id);
        if (pending_.erase(id) == 0) return;
        poller_.remove(id);
        {
            std::lock_guard lock(link_->mutex);
            std::erase_if(link_->dns_jobs, [id](const auto& job) { return job.first == id; });
        }
        Kernel::get().end_host_io();
    }

    // A host thread saw progress on request `id`: retry it.
    void resume(uint64_t id) {
        const auto it = pending_.find(id);
        if (it == pending_.end()) return;
        const auto pending = it->second;
        Wait wait;
        const auto result = attempt(*pending, &wait);
        if (!result) return start_wait(id, std::move(wait));
        pending_.erase(it);
        Kernel::get().end_host_io();
        finish(*pending, *result);
    }

    void answer(uint64_t id, DnsAnswer answer) {
        const auto it = pending_.find(id);
        if (it == pending_.end()) return;
        it->second->dns = std::move(answer);
        resume(id);
    }

    size_t pending_requests() const { return pending_.size(); }
    size_t open_sockets() const { return sockets_.size(); }

private:
    struct Socket {
        int host = -1;
        bool nonblocking = false;
        int32_t owner = 0;  // the IOS descriptor it was made through
    };

    std::shared_ptr<Pending> make_pending(const NetRequest& request) {
        auto pending = std::make_shared<Pending>();
        pending->id = g_next_request++;
        pending->ios_fd = request.fd;
        pending->ncd = request.ncd;
        pending->vectored = request.vectored;
        pending->command = request.command;
        const auto snapshot = [this](IoVector vector, Bytes* out) {
            if (vector.length == 0) return true;
            if (!valid_guest_ptr(vector.base, vector.length)) return false;
            out->assign(mem_.host(vector.base), mem_.host(vector.base) + vector.length);
            return true;
        };
        if (request.vectored) {
            pending->in.resize(request.inputs.size());
            for (size_t i = 0; i < request.inputs.size(); ++i) {
                if (!snapshot(request.inputs[i], &pending->in[i])) return nullptr;
            }
            pending->out = request.outputs;
        } else {
            pending->in.resize(2);
            if (!snapshot(request.in, &pending->in[0]) || !snapshot(request.out, &pending->in[1])) return nullptr;
            pending->out = {request.out};
        }
        for (const IoVector& vector : pending->out) {
            if (vector.length != 0 && !valid_guest_ptr(vector.base, vector.length)) return nullptr;
        }
        if (!request.ncd && !pending->in.empty() && pending->in[0].size() >= 4) {
            const bool takes_socket = request.vectored ? request.command == kRecvFrom
                                                       : request.command <= kShutdown && request.command != kPoll;
            if (takes_socket) pending->socket = static_cast<int32_t>(be32(pending->in[0], 0));
        }
        if (!request.ncd && request.vectored && request.command == kSendTo && pending->in.size() >= 2) {
            pending->socket = static_cast<int32_t>(be32(pending->in[1], 0));
        }
        return pending;
    }

    void park(std::shared_ptr<Pending> pending, Wait wait) {
        const uint64_t id = pending->id;
        pending_[id] = std::move(pending);
        Kernel::get().begin_host_io();
        start_wait(id, std::move(wait));
    }

    void start_wait(uint64_t id, Wait wait) {
        {
            std::lock_guard lock(link_->mutex);
            link_->kernel = &Kernel::get();
            if (wait.dns) {
                link_->dns_jobs.emplace_back(id, std::move(*wait.dns));
                if (link_->dns_idle == 0 && link_->dns_threads < kDnsThreads) {
                    ++link_->dns_threads;
                    std::thread(dns_worker, link_).detach();
                }
                link_->dns_wake.notify_one();
                return;
            }
        }
        poller_.add(id, std::move(wait));
    }

    // With no guest thread to park, waits on the host thread.
    int32_t finish_inline(Pending& pending, Wait wait) {
        for (;;) {
            if (wait.dns) {
                pending.dns = resolve(*wait.dns);
            } else {
                int timeout = -1;
                if (wait.deadline) {
                    timeout = static_cast<int>(std::clamp<long long>(
                        std::chrono::ceil<std::chrono::milliseconds>(*wait.deadline - Clock::now()).count(), 0,
                        std::numeric_limits<int>::max()));
                }
                ::poll(wait.fds.data(), wait.fds.size(), timeout);
            }
            wait = Wait{};
            if (const auto result = attempt(pending, &wait)) return *result;
        }
    }

    void finish(Pending& pending, int32_t result) {
        if (pending.async) {
            deliver(pending.callback, pending.user_data, result);
        } else {
            sync_results_[pending.id] = result;
            Kernel::get().wake_all(wait_key(pending.id));
        }
    }

    void deliver(uint32_t callback, uint32_t user_data, int32_t result) {
        if (callback == 0 || !Kernel::active()) return;
        Memory& mem = mem_;
        Kernel::get().schedule_now([&mem, callback, user_data, result](PpcContext& irq) {
            call_guest(irq, mem, callback, {static_cast<uint32_t>(result), user_data});
        });
    }

    template <typename Predicate>
    void cancel_if(Predicate predicate, int32_t result) {
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (!predicate(*it->second)) {
                ++it;
                continue;
            }
            const auto pending = it->second;
            it = pending_.erase(it);
            poller_.remove(pending->id);
            Kernel::get().end_host_io();
            finish(*pending, result);
        }
    }

    // ---- shared helpers

    std::optional<int32_t> attempt(Pending& pending, Wait* wait) {
        if (pending.ncd) return ncd(pending);
        const auto result = ip_top(pending, wait);
        if (result && *result < 0 && pending.command != kGetLastError) last_error_ = *result;
        return result;
    }

    bool write(const IoVector& vector, std::span<const uint8_t> data, size_t offset = 0) {
        if (offset + data.size() > vector.length) return false;
        mem_.copy_in(vector.base + static_cast<uint32_t>(offset), data);
        return true;
    }

    const HostNetwork& host_network() {
        if (!host_) host_ = probe_host_network();
        return *host_;
    }

    Socket* find_socket(int32_t fd) {
        const auto it = sockets_.find(fd);
        return it == sockets_.end() ? nullptr : &it->second;
    }

    std::optional<int32_t> add_socket(int host, int32_t owner) {
        if (sockets_.size() >= kMaxSockets) {
            ::close(host);
            return std::nullopt;
        }
        int32_t fd = kFirstSocket;
        while (sockets_.contains(fd)) ++fd;
        sockets_[fd] = Socket{host, false, owner};
        return fd;
    }

    void close_socket(int32_t fd) {
        const auto it = sockets_.find(fd);
        if (it == sockets_.end()) return;
        cancel_if([fd](const Pending& p) { return p.socket == fd; }, -kSoECanceled);
        // Closing a host descriptor does not wake a poll() on it, so polls that include the
        // socket are retried once it is gone: they complete with SO_POLLNVAL for it.
        std::vector<uint64_t> polls;
        for (const auto& [id, pending] : pending_) {
            if (polls_socket(*pending, fd)) polls.push_back(id);
        }
        for (const uint64_t id : polls) poller_.remove(id);
        ::close(it->second.host);
        sockets_.erase(it);
        for (const uint64_t id : polls) resume(id);
    }

    static bool polls_socket(const Pending& p, int32_t fd) {
        if (p.ncd || p.vectored || p.command != kPoll || p.in.size() < 2) return false;
        const Bytes& fds = p.in[1];
        for (size_t at = 0; at + kPollFdSize <= fds.size(); at += kPollFdSize) {
            if (static_cast<int32_t>(be32(fds, at)) == fd) return true;
        }
        return false;
    }

    void close_sockets_of(int32_t ios_fd) {
        std::vector<int32_t> owned;
        for (const auto& [fd, socket] : sockets_) {
            if (socket.owner == ios_fd) owned.push_back(fd);
        }
        for (const int32_t fd : owned) close_socket(fd);
    }

    // ---- /dev/net/ncd/manage

    Bytes ncd_config() {
        if (ncd_config_.empty()) {
            ncd_config_.assign(kNcdConfigSize, 0);
            ncd_config_[kNcdLinkTimeout] = 7;
            Bytes& c = ncd_config_;
            const size_t entry = kNcdConnection;
            c[entry] = kNcdConnectionFlags;
            const HostNetwork& net = host_network();
            put32(c, entry + 0x10, net.dns[0]);  // ip, netmask and gateway (+4..+0xF) come from DHCP
            put32(c, entry + 0x14, net.dns[1]);
            put16(c, entry + 0x1A, 1500);  // MTU
        }
        return ncd_config_;
    }

    std::optional<int32_t> ncd(Pending& p) {
        const auto result_word = [&](size_t index, uint32_t value, int32_t result = 0) {
            if (index < p.out.size() && p.out[index].length >= 8) {
                Bytes data(8);
                put32(data, 0, static_cast<uint32_t>(result));
                put32(data, 4, value);
                write(p.out[index], data);
            }
            return result;
        };
        switch (p.command) {
            case kLockDriver:
                // One holder at a time, identified by a nonzero token it unlocks with.
                if (ncd_lock_token_ != 0) return result_word(0, 0, kNcdBusy);
                if (++ncd_next_token_ == 0) ++ncd_next_token_;
                ncd_lock_token_ = ncd_next_token_;
                ncd_lock_owner_ = p.ios_fd;
                return result_word(0, ncd_lock_token_);
            case kUnlockDriver:
                if (ncd_lock_token_ == 0 || p.in.empty() || p.in[0].size() < 4 || be32(p.in[0], 0) != ncd_lock_token_) {
                    return result_word(0, 0, kIosInvalid);
                }
                ncd_lock_token_ = 0;
                return result_word(0, 0);
            case kGetConfig:
            case kReadConfig:
                if (p.out.size() < 2 || p.out[0].length < kNcdConfigSize) return kIosInvalid;
                write(p.out[0], ncd_config());
                result_word(1, 0);  // connection 0 is selected
                return 0;
            case kSetConfig:
            case kWriteConfig:
                if (p.in.empty() || p.in[0].size() < kNcdConfigSize) return kIosInvalid;
                ncd_config_.assign(p.in[0].begin(), p.in[0].begin() + kNcdConfigSize);
                result_word(0, 0);
                return 0;
            case kGetLinkStatus:
                result_word(0, kNcdLinkWired);
                return 0;
            case kGetMacAddress:
                if (p.out.size() < 2 || p.out[1].length < mac_.size()) return kIosInvalid;
                result_word(0, 0);
                write(p.out[1], mac_);
                return 0;
            default:
                log("/dev/net/ncd/manage: request %u accepted without effect", p.command);
                result_word(0, 0);
                return 0;
        }
    }

    // ---- /dev/net/ip/top

    std::optional<int32_t> ip_top(Pending& p, Wait* wait) {
        const bool vectored = p.command == kRecvFrom || p.command == kSendTo || p.command == kGetAddrInfo ||
                              p.command == kGetInterfaceOpt;
        const bool either = p.command == kStartup || p.command == kStartupV || p.command == kCleanup;
        if (!either && vectored != p.vectored) return -kSoEInval;
        static const Bytes kNone;
        const Bytes& in = p.in.empty() ? kNone : p.in[0];
        switch (p.command) {
            case kStartup:
            case kStartupV: return 0;
            case kCleanup:
                close_sockets_of(p.ios_fd);
                return 0;
            case kSocket: return so_socket(p, in);
            case kClose:
                if (!find_socket(static_cast<int32_t>(be32(in, 0)))) return -kSoEBadF;
                close_socket(static_cast<int32_t>(be32(in, 0)));
                return 0;
            case kShutdown: return with_socket(in, [&](Socket& s) {
                return ::shutdown(s.host, static_cast<int>(be32(in, 4))) == 0 ? 0 : so_error(errno);
            });
            case kBind: return with_socket(in, [&](Socket& s) {
                const auto address = read_sockaddr(in, 8);
                if (in.size() < 8 + kSockAddrSize || be32(in, 4) == 0) return -kSoEInval;
                if (!address) return -kSoEAfNoSupport;
                return ::bind(s.host, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) == 0
                           ? 0 : so_error(errno);
            });
            case kConnect: {
                const std::optional<int32_t> result = so_connect(p, in, wait);
                if (tracing() && result) trace("connect socket %d: result %d", static_cast<int32_t>(be32(in, 0)), *result);
                return result;
            }
            case kListen: return with_socket(in, [&](Socket& s) {
                return ::listen(s.host, static_cast<int>(be32(in, 4))) == 0 ? 0 : so_error(errno);
            });
            case kAccept: return so_accept(p, in, wait);
            case kFcntl: return so_fcntl(in);
            case kGetSockName:
            case kGetPeerName: return so_name(p, in);
            case kGetSockOpt: return so_getsockopt(p);
            case kSetSockOpt: return so_setsockopt(in);
            case kPoll: return so_poll(p, wait);
            case kRecvFrom: return so_recvfrom(p, wait);
            case kSendTo: return so_sendto(p, wait);
            case kGetHostId: return static_cast<int32_t>(host_network().address);
            case kGetHostByName: return so_gethostbyname(p, wait);
            case kGetAddrInfo: return so_getaddrinfo(p, wait);
            case kGetInterfaceOpt: return so_getinterfaceopt(p);
            case kGetLastError: return last_error_;
            case kInetAtoN: return so_inet_aton(p);
            default:
                log("/dev/net/ip/top: unsupported request %u", p.command);
                return -kSoEInval;
        }
    }

    template <typename Body>
    int32_t with_socket(const Bytes& in, Body body) {
        Socket* socket = in.size() >= 4 ? find_socket(static_cast<int32_t>(be32(in, 0))) : nullptr;
        return socket != nullptr ? body(*socket) : -kSoEBadF;
    }

    int32_t so_socket(const Pending& p, const Bytes& in) {
        if (in.size() < 12) return -kSoEInval;
        if (be32(in, 0) != kAfInet) return -kSoEAfNoSupport;
        const uint32_t type = be32(in, 4);
        if (type != kSockStream && type != kSockDgram) return -kSoEProtoType;
        const int host = ::socket(AF_INET, (type == kSockStream ? SOCK_STREAM : SOCK_DGRAM) | SOCK_NONBLOCK | SOCK_CLOEXEC,
                                  static_cast<int>(be32(in, 8)));
        if (host < 0) return so_error(errno);
        const auto fd = add_socket(host, p.ios_fd);
        return fd ? *fd : -kSoEMFile;
    }

    std::optional<int32_t> so_connect(Pending& p, const Bytes& in, Wait* wait) {
        Socket* s = in.size() >= 4 ? find_socket(static_cast<int32_t>(be32(in, 0))) : nullptr;
        if (s == nullptr) return -kSoEBadF;
        if (!p.connecting) {
            const auto address = read_sockaddr(in, 8);
            if (in.size() < 8 + kSockAddrSize || be32(in, 4) == 0) return -kSoEInval;
            if (!address) return -kSoEAfNoSupport;
            if (tracing()) {
                trace("connect socket %d to %s:%u", static_cast<int32_t>(be32(in, 0)),
                      ipv4_text(ntohl(address->sin_addr.s_addr)).c_str(), ntohs(address->sin_port));
            }
            if (::connect(s->host, reinterpret_cast<const sockaddr*>(&*address), sizeof(*address)) == 0) return 0;
            if (errno != EINPROGRESS) return so_error(errno);
            if (s->nonblocking) return -kSoEInProgress;
            p.connecting = true;
        }
        // A blocking connect finishes when the socket becomes writable; SO_ERROR tells how.
        pollfd fd{s->host, POLLOUT, 0};
        if (::poll(&fd, 1, 0) == 0) {
            wait->fds = {fd};
            return std::nullopt;
        }
        int error = 0;
        socklen_t size = sizeof(error);
        if (::getsockopt(s->host, SOL_SOCKET, SO_ERROR, &error, &size) != 0) return so_error(errno);
        return error == 0 ? 0 : so_error(error);
    }

    std::optional<int32_t> so_accept(Pending& p, const Bytes& in, Wait* wait) {
        Socket* s = in.size() >= 4 ? find_socket(static_cast<int32_t>(be32(in, 0))) : nullptr;
        if (s == nullptr) return -kSoEBadF;
        sockaddr_in peer{};
        socklen_t size = sizeof(peer);
        const int host = ::accept4(s->host, reinterpret_cast<sockaddr*>(&peer), &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (host < 0) {
            if (!would_block(errno) || s->nonblocking) return so_error(errno);
            wait->fds = {{s->host, POLLIN, 0}};
            return std::nullopt;
        }
        const auto fd = add_socket(host, p.ios_fd);
        if (!fd) return -kSoEMFile;
        if (!p.out.empty() && p.out[0].length >= kSockAddrSize) write(p.out[0], wii_sockaddr(peer));
        return *fd;
    }

    int32_t so_fcntl(const Bytes& in) {
        return with_socket(in, [&](Socket& s) {
            switch (be32(in, 4)) {
                case kFGetFl: return static_cast<int32_t>(s.nonblocking ? kONonBlock : 0);
                case kFSetFl:
                    s.nonblocking = (be32(in, 8) & kONonBlock) != 0;
                    return 0;
                default: return -kSoEInval;
            }
        });
    }

    int32_t so_name(Pending& p, const Bytes& in) {
        return with_socket(in, [&](Socket& s) {
            if (p.out.empty() || p.out[0].length < kSockAddrSize) return -kSoEInval;
            sockaddr_in address{};
            socklen_t size = sizeof(address);
            const int status = p.command == kGetSockName
                                   ? ::getsockname(s.host, reinterpret_cast<sockaddr*>(&address), &size)
                                   : ::getpeername(s.host, reinterpret_cast<sockaddr*>(&address), &size);
            if (status != 0) return so_error(errno);
            write(p.out[0], wii_sockaddr(address));
            return 0;
        });
    }

    // Wii socket options as host (level, name); nullopt for ones without a host equivalent.
    static std::optional<std::pair<int, int>> host_option(uint32_t level, uint32_t name) {
        if (level == kSolSocket) {
            switch (name) {
                case 0x0004: return std::pair{SOL_SOCKET, SO_REUSEADDR};
                case 0x0008: return std::pair{SOL_SOCKET, SO_KEEPALIVE};
                case 0x0020: return std::pair{SOL_SOCKET, SO_BROADCAST};
                case 0x0080: return std::pair{SOL_SOCKET, SO_LINGER};
                case 0x0100: return std::pair{SOL_SOCKET, SO_OOBINLINE};
                case 0x1001: return std::pair{SOL_SOCKET, SO_SNDBUF};
                case 0x1002: return std::pair{SOL_SOCKET, SO_RCVBUF};
                case 0x1004: return std::pair{SOL_SOCKET, SO_RCVLOWAT};
                case 0x1008: return std::pair{SOL_SOCKET, SO_TYPE};
                case kSoError: return std::pair{SOL_SOCKET, SO_ERROR};
                default: return std::nullopt;
            }
        }
        if (level == kIpProtoTcp && name == 0x2001) return std::pair{IPPROTO_TCP, TCP_NODELAY};
        return std::nullopt;
    }

    int32_t so_setsockopt(const Bytes& in) {
        return with_socket(in, [&](Socket& s) {
            if (in.size() < 16) return -kSoEInval;
            const uint32_t level = be32(in, 4), name = be32(in, 8), length = be32(in, 12);
            if (length > 20 || in.size() < 16 + length) return -kSoEInval;
            const auto option = host_option(level, name);
            if (!option) {
                log("SOSetSockOpt: option %08x/%08x accepted without effect", level, name);
                return 0;
            }
            const std::span<const uint8_t> value(in.data() + 16, length);
            int status;
            if (option->second == SO_LINGER) {
                const linger setting{static_cast<int>(be32(value, 0)), static_cast<int>(be32(value, 4))};
                status = ::setsockopt(s.host, option->first, option->second, &setting, sizeof(setting));
            } else {
                const int number = length >= 4 ? static_cast<int>(be32(value, 0)) : length == 1 ? value[0] : 0;
                status = ::setsockopt(s.host, option->first, option->second, &number, sizeof(number));
            }
            return status == 0 ? 0 : so_error(errno);
        });
    }

    int32_t so_getsockopt(Pending& p) {
        // The SDK passes {s, level, name} in the output buffer; an input buffer may carry them too.
        const Bytes& request = p.in[0].size() >= 12 ? p.in[0] : p.in[1];
        if (request.size() < 12 || p.out.empty() || p.out[0].length < 0x14) return -kSoEInval;
        return with_socket(request, [&](Socket& s) {
            const auto option = host_option(be32(request, 4), be32(request, 8));
            if (!option) return -kSoEInval;
            int value = 0;
            socklen_t size = sizeof(value);
            if (::getsockopt(s.host, option->first, option->second, &value, &size) != 0) return so_error(errno);
            // SO_ERROR reports the pending error as a positive SO_E* number.
            if (option->second == SO_ERROR && value != 0) value = -so_error(value);
            write(p.out[0], word(4), 0xC);
            write(p.out[0], word(static_cast<uint32_t>(value)), 0x10);
            return 0;
        });
    }

    std::optional<int32_t> so_poll(Pending& p, Wait* wait) {
        const Bytes& fds = p.in[1];  // the SDK copies the pollfds into the output buffer
        const size_t count = fds.size() / kPollFdSize;
        if (!p.timed) {
            if (p.in[0].size() < 8) return -kSoEInval;
            p.timed = true;
            const auto timeout_ms = static_cast<int64_t>(uint64_t{be32(p.in[0], 0)} << 32 | be32(p.in[0], 4));
            // Negative waits forever; a huge timeout is capped so the deadline cannot overflow.
            if (timeout_ms >= 0) {
                p.deadline = Clock::now() + std::chrono::milliseconds(std::min(timeout_ms, kMaxPollTimeoutMs));
            }
        }
        std::vector<pollfd> host(count);
        std::vector<bool> known(count);
        for (size_t i = 0; i < count; ++i) {
            const Socket* s = find_socket(static_cast<int32_t>(be32(fds, i * kPollFdSize)));
            known[i] = s != nullptr;
            host[i] = {s != nullptr ? s->host : -1, host_poll_events(be32(fds, i * kPollFdSize + 4)), 0};
        }
        ::poll(host.data(), host.size(), 0);
        Bytes out(count * kPollFdSize);
        int32_t ready = 0;
        for (size_t i = 0; i < count; ++i) {
            const uint32_t revents = known[i] ? wii_poll_events(host[i].revents) : kPollNval;
            std::copy_n(fds.begin() + i * kPollFdSize, 8, out.begin() + i * kPollFdSize);
            put32(out, i * kPollFdSize + 8, revents);
            if (revents != 0) ++ready;
        }
        if (ready == 0 && (!p.deadline || Clock::now() < *p.deadline)) {
            wait->fds = host;
            wait->deadline = p.deadline;
            return std::nullopt;
        }
        write(p.out[0], out);
        return ready;
    }

    std::optional<int32_t> so_recvfrom(Pending& p, Wait* wait) {
        if (p.in.empty() || p.in[0].size() < 8 || p.out.empty()) return -kSoEInval;
        Socket* s = find_socket(static_cast<int32_t>(be32(p.in[0], 0)));
        if (s == nullptr) return -kSoEBadF;
        const uint32_t flags = be32(p.in[0], 4);
        int host_flags = MSG_DONTWAIT;
        if (flags & kMsgOob) host_flags |= MSG_OOB;
        if (flags & kMsgPeek) host_flags |= MSG_PEEK;
        const IoVector buffer = p.out[0];
        sockaddr_in from{};
        socklen_t from_size = sizeof(from);
        const ssize_t received = ::recvfrom(s->host, buffer.length != 0 ? mem_.host(buffer.base) : nullptr, buffer.length,
                                            host_flags, reinterpret_cast<sockaddr*>(&from), &from_size);
        if (received < 0) {
            if (!would_block(errno) || s->nonblocking || (flags & kMsgDontWait)) return so_error(errno);
            wait->fds = {{s->host, POLLIN, 0}};
            return std::nullopt;
        }
        if (tracing() && received > 0) {
            trace("socket %d received %zd bytes: %s", static_cast<int32_t>(be32(p.in[0], 0)), received,
                  printable(mem_.host(buffer.base), static_cast<size_t>(received)).c_str());
        }
        if (p.out.size() > 1 && p.out[1].length >= kSockAddrSize) {
            if (from_size == 0 || from.sin_family != AF_INET) {
                from_size = sizeof(from);
                ::getpeername(s->host, reinterpret_cast<sockaddr*>(&from), &from_size);
            }
            write(p.out[1], wii_sockaddr(from));
        }
        return static_cast<int32_t>(received);
    }

    std::optional<int32_t> so_sendto(Pending& p, Wait* wait) {
        if (p.in.size() < 2 || p.in[1].size() < 12) return -kSoEInval;
        const Bytes& params = p.in[1];
        Socket* s = find_socket(static_cast<int32_t>(be32(params, 0)));
        if (s == nullptr) return -kSoEBadF;
        const uint32_t flags = be32(params, 4);
        std::optional<sockaddr_in> to;
        if (be32(params, 8) != 0) {
            to = read_sockaddr(params, 12);
            if (!to) return -kSoEAfNoSupport;
        }
        const Bytes& data = p.in[0];
        const ssize_t sent = ::sendto(s->host, data.data(), data.size(),
                                      MSG_DONTWAIT | MSG_NOSIGNAL | ((flags & kMsgOob) ? MSG_OOB : 0),
                                      to ? reinterpret_cast<const sockaddr*>(&*to) : nullptr, to ? sizeof(*to) : 0);
        if (sent < 0) {
            if (!would_block(errno) || s->nonblocking || (flags & kMsgDontWait)) return so_error(errno);
            wait->fds = {{s->host, POLLOUT, 0}};
            return std::nullopt;
        }
        if (tracing() && sent > 0) {
            trace("socket %d sent %zd bytes: %s", static_cast<int32_t>(be32(params, 0)), sent,
                  printable(data.data(), static_cast<size_t>(sent)).c_str());
        }
        return static_cast<int32_t>(sent);
    }

    static void trace_dns(const std::string& name, const DnsAnswer& answer) {
        if (!tracing()) return;
        std::string addresses;
        for (const DnsAnswer::Entry& entry : answer.entries) addresses += " " + ipv4_text(entry.address);
        trace("resolved %s:%s", name.c_str(), answer.error != 0 ? " not found" : addresses.c_str());
    }

    std::optional<int32_t> so_gethostbyname(Pending& p, Wait* wait) {
        // hostent { h_name, h_aliases, u16 h_addrtype, u16 h_length, h_addr_list } and its data,
        // at the offsets the SDK relocates: the name at 0x10, addresses at 0x110, the
        // address pointer list at 0x340. Pointers are absolute, so the relocation is a no-op.
        constexpr size_t kSize = 0x460, kName = 0x10, kAddresses = 0x110, kPointers = 0x340, kMaxAddresses = 71;
        const std::string name = c_string(p.in[0]);
        if (p.out.empty() || p.out[0].length < kSize || name.empty()) return -kSoEInval;
        if (!p.dns) {
            wait->dns = DnsQuery{name, {}, 0, 0, 0};
            return std::nullopt;
        }
        trace_dns(name, *p.dns);
        if (p.dns->error != 0) return kSoHostNotFound;
        const uint32_t base = p.out[0].base;
        Bytes out(kSize);
        const std::string canonical = (p.dns->canonical.empty() ? name : p.dns->canonical).substr(0, 0xFF);
        std::copy(canonical.begin(), canonical.end(), out.begin() + kName);
        // getaddrinfo answers once per socket type; a hostent lists each address once.
        std::vector<Ipv4> addresses;
        for (const DnsAnswer::Entry& entry : p.dns->entries) {
            if (std::ranges::find(addresses, entry.address) == addresses.end()) addresses.push_back(entry.address);
        }
        size_t count = 0;
        for (const Ipv4 address : addresses) {
            if (count == kMaxAddresses) break;
            put32(out, kAddresses + 4 * count, address);
            put32(out, kPointers + 4 * count, base + static_cast<uint32_t>(kAddresses + 4 * count));
            ++count;
        }
        put32(out, 0x0, base + kName);
        put32(out, 0x4, base + static_cast<uint32_t>(kPointers + 4 * count));  // no aliases: the list's terminator
        put16(out, 0x8, kAfInet);
        put16(out, 0xA, 4);
        put32(out, 0xC, base + kPointers);
        write(p.out[0], out);
        return 0;
    }

    // SOInetAtoN(name, &address): 1 and the address for an IPv4 literal, else 0 (no lookup).
    int32_t so_inet_aton(Pending& p) {
        if (p.in.empty() || p.out.empty() || p.out[0].length < 4) return -kSoEInval;
        in_addr address{};
        if (::inet_aton(c_string(p.in[0]).c_str(), &address) == 0) return 0;
        Bytes out(4);
        put32(out, 0, ntohl(address.s_addr));
        write(p.out[0], out);
        return 1;
    }

    std::optional<int32_t> so_getaddrinfo(Pending& p, Wait* wait) {
        // addrinfo entries (0x20 bytes: flags, family, socktype, protocol, addrlen, canonname,
        // addr, next) from the start, their sockaddrs (0x1C apart) from 0x460, as the SDK
        // relinks them.
        constexpr size_t kSize = 0x834, kEntry = 0x20, kAddresses = 0x460, kAddressStride = 0x1C;
        constexpr size_t kMaxEntries = (kSize - kAddresses) / kAddressStride;
        if (p.in.size() < 3 || p.out.empty() || p.out[0].length < kSize) return -kSoEInval;
        if (!p.dns) {
            const Bytes& hints = p.in[2];
            const uint32_t family = be32(hints, 4);
            if (family != 0 && family != kAfInet) return -kSoEAfNoSupport;
            wait->dns = DnsQuery{c_string(p.in[0]), c_string(p.in[1]), static_cast<int>(be32(hints, 0) & 0x7),
                                 static_cast<int>(be32(hints, 8)), static_cast<int>(be32(hints, 12))};
            return std::nullopt;
        }
        trace_dns(c_string(p.in[0]), *p.dns);
        if (p.dns->error != 0) return kSoHostNotFound;
        const uint32_t base = p.out[0].base;
        Bytes out(kSize);
        const size_t count = std::min(p.dns->entries.size(), kMaxEntries);
        for (size_t i = 0; i < count; ++i) {
            const DnsAnswer::Entry& entry = p.dns->entries[i];
            const size_t at = kEntry * i, address = kAddresses + kAddressStride * i;
            put32(out, at + 0x04, kAfInet);
            put32(out, at + 0x08, static_cast<uint32_t>(entry.socktype));
            put32(out, at + 0x0C, static_cast<uint32_t>(entry.protocol));
            put32(out, at + 0x10, kSockAddrSize);
            put32(out, at + 0x18, base + static_cast<uint32_t>(address));
            put32(out, at + 0x1C, i + 1 < count ? base + static_cast<uint32_t>(at + kEntry) : 0);
            const Bytes sockaddr = wii_sockaddr(entry.address, entry.port);
            std::copy(sockaddr.begin(), sockaddr.end(), out.begin() + address);
        }
        write(p.out[0], out);
        return 0;
    }

    int32_t so_getinterfaceopt(Pending& p) {
        if (p.in.empty() || p.in[0].size() < 8 || p.out.size() < 2 || p.out[1].length < 4) return -kSoEInval;
        const uint32_t name = be32(p.in[0], 4);
        const HostNetwork& net = host_network();
        Bytes value;
        switch (name) {
            case 0x1003: value = word(0); break;                                // pending error
            case 0x1004: value.assign(mac_.begin(), mac_.end()); break;         // MAC address
            case 0x1005: value = word(1); break;                                // link up
            case 0x3001: value = word(0x10); break;
            case 0x4002: value = word(1); break;                                // IPv4 addresses
            case 0x4003:                                                         // address, netmask, broadcast
                value.resize(12);
                put32(value, 0, net.address);
                put32(value, 4, net.netmask);
                put32(value, 8, net.broadcast());
                break;
            case 0x4005: value = word(0x20); break;
            case 0x6003:
            case 0x600A:
            case 0x600C: value = word(0x80); break;
            case 0xB002: value = word(2); break;                                // DNS servers
            case 0xB003:
                value.resize(8);
                put32(value, 0, net.dns[0]);
                put32(value, 4, net.dns[1]);
                break;
            default:
                log("SOGetInterfaceOpt: unknown option %08x", name);
                return -kSoEInval;
        }
        // The SDK compares the length written back with the space it offered.
        write(p.out[0], std::span(value).first(std::min<size_t>(value.size(), p.out[0].length)));
        write(p.out[1], word(static_cast<uint32_t>(value.size())));
        return 0;
    }

    Memory& mem_;
    std::array<uint8_t, 6> mac_;
    std::shared_ptr<Link> link_;
    Poller poller_;
    std::map<int32_t, Socket> sockets_;
    std::unordered_map<uint64_t, std::shared_ptr<Pending>> pending_;
    std::unordered_map<uint64_t, int32_t> sync_results_;  // finished synchronous requests, until collected
    Bytes ncd_config_;
    uint32_t ncd_lock_token_ = 0;  // 0: unlocked
    uint32_t ncd_next_token_ = 0;
    int32_t ncd_lock_owner_ = -1;
    std::optional<HostNetwork> host_;
    int32_t last_error_ = 0;
};

namespace {

void Poller::loop() {
    for (;;) {
        std::vector<pollfd> fds{{wake_fd_, POLLIN, 0}};
        std::vector<std::pair<uint64_t, size_t>> starts;
        std::optional<Clock::time_point> earliest;
        {
            std::lock_guard lock(mutex_);
            if (stop_) return;
            for (const auto& [id, wait] : waits_) {
                starts.emplace_back(id, fds.size());
                fds.insert(fds.end(), wait.fds.begin(), wait.fds.end());
                if (wait.deadline && (!earliest || *wait.deadline < *earliest)) earliest = wait.deadline;
            }
        }
        int timeout = -1;
        if (earliest) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(*earliest - Clock::now()).count();
            timeout = static_cast<int>(std::clamp<long long>(left, 0, 60'000));
        }
        ::poll(fds.data(), fds.size(), timeout);
        if (fds[0].revents != 0) {
            uint64_t count = 0;
            [[maybe_unused]] const auto read = ::read(wake_fd_, &count, sizeof(count));
        }
        const auto now = Clock::now();
        std::vector<uint64_t> ready;
        {
            std::lock_guard lock(mutex_);
            for (size_t i = 0; i < starts.size(); ++i) {
                const auto [id, start] = starts[i];
                const size_t end = i + 1 < starts.size() ? starts[i + 1].second : fds.size();
                const auto it = waits_.find(id);
                if (it == waits_.end()) continue;
                const bool signalled = std::any_of(fds.begin() + start, fds.begin() + end,
                                                   [](const pollfd& fd) { return fd.revents != 0; });
                if (signalled || (it->second.deadline && now >= *it->second.deadline)) {
                    ready.push_back(id);
                    waits_.erase(it);
                }
            }
        }
        for (const uint64_t id : ready) link_->post([id](NetBackend& backend) { backend.resume(id); });
    }
}

void dns_worker(std::shared_ptr<Link> link) {
    std::unique_lock lock(link->mutex);
    for (;;) {
        ++link->dns_idle;
        link->dns_wake.wait(lock, [&link] { return link->kernel == nullptr || !link->dns_jobs.empty(); });
        --link->dns_idle;
        if (link->kernel == nullptr) break;
        auto [id, query] = std::move(link->dns_jobs.front());
        link->dns_jobs.pop_front();
        lock.unlock();
        DnsAnswer answer = resolve(query);
        link->post([id, answer = std::move(answer)](NetBackend& backend) mutable { backend.answer(id, std::move(answer)); });
        lock.lock();
    }
    --link->dns_threads;
}

}  // namespace

Net::Net(Memory& mem, const std::array<uint8_t, 6>& mac) : backend_(std::make_unique<NetBackend>(mem, mac)) {}
Net::~Net() = default;
int32_t Net::call(const NetRequest& request) { return backend_->call(request); }
void Net::call_async(const NetRequest& request, uint32_t callback, uint32_t user_data) {
    backend_->call_async(request, callback, user_data);
}
void Net::close_handle(int32_t fd) { backend_->close_handle(fd); }
size_t Net::pending_requests() const { return backend_->pending_requests(); }
size_t Net::open_sockets() const { return backend_->open_sockets(); }

}  // namespace redshell::hle
