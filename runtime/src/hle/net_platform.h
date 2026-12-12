#pragma once

// The host socket layer under hle/net.cpp, for POSIX hosts (Linux, macOS) and Winsock.
// Every socket it opens is nonblocking, and every error it reports is a POSIX errno
// value, returned negated, so the caller maps a single set of codes to the Wii's.
//
// Where hosts disagree it follows the BSD stack the Wii's is derived from: a datagram
// larger than the buffer is truncated rather than an error, and an ICMP port unreachable
// answer to a datagram never fails later operations on an unconnected UDP socket.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#if _WIN32_WINNT < 0x0600
#error "hle/net needs WSAPoll and GetAdaptersAddresses prefix lengths: build for Windows Vista or later"
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace redshell::hle::host_net {

// Host-order IPv4 address.
using Ipv4 = uint32_t;

#ifdef _WIN32
using Socket = SOCKET;
using PollFd = WSAPOLLFD;
inline constexpr Socket kInvalidSocket = INVALID_SOCKET;
// POLLIN includes POLLRDBAND here, so normal data is asked for and recognized on its own.
inline constexpr short kPollIn = POLLRDNORM;
// WSAPoll fails the whole call with WSAEINVAL for POLLPRI or POLLWRBAND.
inline constexpr short kPollSupported = POLLRDNORM | POLLRDBAND | POLLWRNORM;
#else
using Socket = int;
using PollFd = pollfd;
inline constexpr Socket kInvalidSocket = -1;
inline constexpr short kPollIn = POLLIN;
inline constexpr short kPollSupported = ~short{0};
#endif

// ---------------------------------------------------------------- errors

#ifdef _WIN32
inline int errno_from_wsa(int error) {
    switch (error) {
        case WSAEINTR: return EINTR;
        case WSAEBADF: return EBADF;
        case WSAEACCES: return EACCES;
        case WSAEFAULT: return EFAULT;
        case WSAEINVAL: return EINVAL;
        case WSAEMFILE: return EMFILE;
        case WSAEWOULDBLOCK: return EAGAIN;
        case WSAEINPROGRESS: return EINPROGRESS;
        case WSAEALREADY: return EALREADY;
        case WSAENOTSOCK: return ENOTSOCK;
        case WSAEDESTADDRREQ: return EDESTADDRREQ;
        case WSAEMSGSIZE: return EMSGSIZE;
        case WSAEPROTOTYPE: return EPROTOTYPE;
        case WSAENOPROTOOPT: return ENOPROTOOPT;
        case WSAEPROTONOSUPPORT:
        case WSAESOCKTNOSUPPORT: return EPROTONOSUPPORT;
        case WSAEOPNOTSUPP: return EOPNOTSUPP;
        case WSAEPFNOSUPPORT:
        case WSAEAFNOSUPPORT: return EAFNOSUPPORT;
        case WSAEADDRINUSE: return EADDRINUSE;
        case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
        case WSAENETDOWN: return ENETDOWN;
        case WSAENETUNREACH: return ENETUNREACH;
        case WSAENETRESET: return ENETRESET;
        case WSAECONNABORTED: return ECONNABORTED;
        case WSAECONNRESET: return ECONNRESET;
        case WSAENOBUFS: return ENOBUFS;
        case WSAEISCONN: return EISCONN;
        case WSAENOTCONN: return ENOTCONN;
        case WSAESHUTDOWN: return EPIPE;
        case WSAETIMEDOUT: return ETIMEDOUT;
        case WSAECONNREFUSED: return ECONNREFUSED;
        case WSAELOOP: return ELOOP;
        case WSAENAMETOOLONG: return ENAMETOOLONG;
        case WSAEHOSTDOWN:
        case WSAEHOSTUNREACH: return EHOSTUNREACH;
        case WSAECANCELLED:
        case WSA_OPERATION_ABORTED: return ECANCELED;
        default: return EIO;
    }
}
inline int last_error() { return errno_from_wsa(::WSAGetLastError()); }
#else
inline int last_error() { return errno; }
#endif

// Negated errno for a failed call: what the wrappers below return.
inline int failure() { return -last_error(); }

// ---------------------------------------------------------------- sockets

// Winsock needs WSAStartup before any other call, including name lookups. Without it,
// every socket call fails (as EIO).
inline bool startup() {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started;
#else
    return true;
#endif
}

inline void close_socket(Socket socket) {
#ifdef _WIN32
    ::closesocket(socket);
#else
    ::close(socket);
#endif
}

// Makes `socket` nonblocking and keeps it out of child processes; 0 or a negated errno.
inline int prepare(Socket socket) {
#ifdef _WIN32
    u_long nonblocking = 1;
    if (::ioctlsocket(socket, FIONBIO, &nonblocking) != 0) return failure();
#else
    const int flags = ::fcntl(socket, F_GETFL);
    if (flags < 0 || ::fcntl(socket, F_SETFL, flags | O_NONBLOCK) != 0) return failure();
    if (::fcntl(socket, F_SETFD, FD_CLOEXEC) != 0) return failure();
#ifdef SO_NOSIGPIPE
    // No MSG_NOSIGNAL on macOS: a send to a closed connection must fail, not raise SIGPIPE.
    const int on = 1;
    ::setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
#endif
    return 0;
}

// A nonblocking IPv4 socket, or kInvalidSocket with *error set to the errno.
inline Socket open_socket(int type, int protocol, int* error) {
#ifdef __linux__
    const Socket socket = ::socket(AF_INET, type | SOCK_NONBLOCK | SOCK_CLOEXEC, protocol);
    if (socket == kInvalidSocket) *error = last_error();
    return socket;
#else
    const Socket socket = ::socket(AF_INET, type, protocol);
    if (socket == kInvalidSocket) {
        *error = last_error();
        return socket;
    }
    if (const int status = prepare(socket); status != 0) {
        *error = -status;
        close_socket(socket);
        return kInvalidSocket;
    }
#ifdef _WIN32
    if (type == SOCK_DGRAM) {
        // Winsock fails the next recvfrom with WSAECONNRESET after an ICMP port unreachable
        // (and WSAENETRESET after a TTL expiry); a BSD stack never reports either on an
        // unconnected UDP socket. NAT negotiation and lost race peers rely on that.
        DWORD off = 0, returned = 0;
        constexpr DWORD kUdpConnReset = 0x9800000C;  // SIO_UDP_CONNRESET
        constexpr DWORD kUdpNetReset = 0x9800000F;   // SIO_UDP_NETRESET
        for (const DWORD control : {kUdpConnReset, kUdpNetReset}) {
            ::WSAIoctl(socket, control, &off, sizeof(off), nullptr, 0, &returned, nullptr, nullptr);
        }
    }
#endif
    return socket;
#endif
}

// The next connection on `listener`, nonblocking, or kInvalidSocket with *error set.
inline Socket accept_socket(Socket listener, sockaddr_in* peer, int* error) {
    socklen_t size = sizeof(*peer);
#ifdef __linux__
    const Socket socket = ::accept4(listener, reinterpret_cast<sockaddr*>(peer), &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (socket == kInvalidSocket) *error = last_error();
    return socket;
#else
    const Socket socket = ::accept(listener, reinterpret_cast<sockaddr*>(peer), &size);
    if (socket == kInvalidSocket) {
        *error = last_error();
        return socket;
    }
    if (const int status = prepare(socket); status != 0) {
        *error = -status;
        close_socket(socket);
        return kInvalidSocket;
    }
    return socket;
#endif
}

inline int bind(Socket socket, const sockaddr_in& address) {
    return ::bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 ? 0 : failure();
}

// 0, or a negated errno; -EINPROGRESS while a connection is being made.
inline int connect(Socket socket, const sockaddr_in& address) {
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) return 0;
    const int error = last_error();
#ifdef _WIN32
    // Winsock reports a nonblocking connection in progress as WSAEWOULDBLOCK.
    if (error == EAGAIN) return -EINPROGRESS;
#endif
    return -error;
}

inline int listen(Socket socket, int backlog) { return ::listen(socket, backlog) == 0 ? 0 : failure(); }
inline int shutdown(Socket socket, int how) { return ::shutdown(socket, how) == 0 ? 0 : failure(); }

inline int local_name(Socket socket, sockaddr_in* address) {
    socklen_t size = sizeof(*address);
    return ::getsockname(socket, reinterpret_cast<sockaddr*>(address), &size) == 0 ? 0 : failure();
}
inline int peer_name(Socket socket, sockaddr_in* address) {
    socklen_t size = sizeof(*address);
    return ::getpeername(socket, reinterpret_cast<sockaddr*>(address), &size) == 0 ? 0 : failure();
}

inline int set_option(Socket socket, int level, int name, const void* value, size_t size) {
    return ::setsockopt(socket, level, name, static_cast<const char*>(value), static_cast<socklen_t>(size)) == 0
               ? 0 : failure();
}
inline int get_option(Socket socket, int level, int name, int* value) {
    socklen_t size = sizeof(*value);
    return ::getsockopt(socket, level, name, reinterpret_cast<char*>(value), &size) == 0 ? 0 : failure();
}

// The error pending on `socket` (SO_ERROR), such as how a connect ended, as an errno value
// in *error; returns 0 or a negated errno.
inline int pending_error(Socket socket, int* error) {
    const int status = get_option(socket, SOL_SOCKET, SO_ERROR, error);
#ifdef _WIN32
    if (status == 0 && *error != 0) *error = errno_from_wsa(*error);
#endif
    return status;
}

// The bytes sent, or a negated errno. `flags` may hold MSG_OOB.
inline int64_t send_to(Socket socket, const uint8_t* data, size_t size, int flags, const sockaddr_in* to) {
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    const auto sent = ::sendto(socket, reinterpret_cast<const char*>(data), static_cast<int>(size), flags,
                               reinterpret_cast<const sockaddr*>(to), to != nullptr ? sizeof(*to) : 0);
    return sent < 0 ? failure() : static_cast<int64_t>(sent);
}

// The bytes received, or a negated errno. `flags` may hold MSG_OOB and MSG_PEEK. A
// connection-oriented socket leaves `from` with family 0.
inline int64_t receive_from(Socket socket, uint8_t* data, size_t size, int flags, sockaddr_in* from) {
    *from = {};
    socklen_t from_size = sizeof(*from);
    const auto received = ::recvfrom(socket, reinterpret_cast<char*>(data), static_cast<int>(size), flags,
                                     reinterpret_cast<sockaddr*>(from), &from_size);
    if (received >= 0) return received;
    const int error = last_error();
#ifdef _WIN32
    // Winsock fails a datagram that did not fit; it filled the buffer, as BSD would.
    if (error == EMSGSIZE) return static_cast<int64_t>(size);
#endif
    return -error;
}

// poll(2) over `count` entries; with none, it sleeps for the timeout (WSAPoll would fail).
inline int poll(PollFd* fds, size_t count, int timeout_ms) {
    for (size_t i = 0; i < count; ++i) fds[i].revents = 0;
#ifdef _WIN32
    if (count == 0) {
        if (timeout_ms < 0) {
            for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
        return 0;
    }
    const int ready = ::WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
#else
    const int ready = ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
#endif
    return ready < 0 ? failure() : ready;
}

// ---------------------------------------------------------------- wake signal

// Ends another thread's poll(): notify() makes poll_entry() readable until drain().
class WakeSignal {
public:
    WakeSignal() {
        startup();
#ifdef _WIN32
        // A UDP socket on loopback, connected to itself: Winsock cannot poll a pipe.
        int error = 0;
        read_ = open_socket(SOCK_DGRAM, 0, &error);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (read_ == kInvalidSocket || bind(read_, address) != 0 || local_name(read_, &address) != 0 ||
            ::connect(read_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            if (read_ != kInvalidSocket) close_socket(read_);
            throw std::runtime_error("cannot create the network poller's wake socket");
        }
        write_ = read_;
#else
        int fds[2];
        if (::pipe(fds) != 0) throw std::runtime_error("cannot create the network poller's wake pipe");
        read_ = fds[0];
        write_ = fds[1];
        for (const int fd : fds) {
            if (prepare(fd) != 0) {
                close();
                throw std::runtime_error("cannot configure the network poller's wake pipe");
            }
        }
#endif
    }
    ~WakeSignal() { close(); }
    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;

    PollFd poll_entry() const { return PollFd{read_, kPollIn, 0}; }

    // A full buffer already holds a wake-up, so a failed write needs nothing more.
    void notify() {
        const char one = 1;
#ifdef _WIN32
        ::send(write_, &one, 1, 0);
#else
        while (::write(write_, &one, 1) < 0 && errno == EINTR) {}
#endif
    }

    void drain() {
        char buffer[64];
#ifdef _WIN32
        while (::recv(read_, buffer, sizeof(buffer), 0) > 0) {
        }
#else
        while (::read(read_, buffer, sizeof(buffer)) > 0) {
        }
#endif
    }

private:
    void close() {
        if (read_ != kInvalidSocket) close_socket(read_);
        if (write_ != kInvalidSocket && write_ != read_) close_socket(write_);
        read_ = write_ = kInvalidSocket;
    }

    Socket read_ = kInvalidSocket;
    Socket write_ = kInvalidSocket;
};

// ---------------------------------------------------------------- host configuration

// An IPv4 address on an interface that is up and not loopback.
struct Interface {
    Ipv4 address = 0;
    Ipv4 netmask = 0;
    std::vector<Ipv4> dns;  // the interface's own name servers, where the host keeps them per interface
};

inline Ipv4 netmask_of_prefix(unsigned prefix) {
    return prefix == 0 ? 0 : prefix >= 32 ? 0xFFFFFFFF : ~((Ipv4{1} << (32 - prefix)) - 1);
}

inline std::vector<Interface> interfaces() {
    std::vector<Interface> found;
#ifdef _WIN32
    constexpr ULONG kFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer;
    ULONG status = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && status == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        status = ::GetAdaptersAddresses(AF_INET, kFlags, nullptr,
                                        reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (status != NO_ERROR) return found;
    for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter != nullptr;
         adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        std::vector<Ipv4> dns;
        for (auto* server = adapter->FirstDnsServerAddress; server != nullptr; server = server->Next) {
            const sockaddr* address = server->Address.lpSockaddr;
            if (address != nullptr && address->sa_family == AF_INET) {
                dns.push_back(ntohl(reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr));
            }
        }
        for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
            const sockaddr* address = unicast->Address.lpSockaddr;
            if (address == nullptr || address->sa_family != AF_INET) continue;
            found.push_back({ntohl(reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr),
                             netmask_of_prefix(unicast->OnLinkPrefixLength), dns});
        }
    }
#else
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return found;
    for (const ifaddrs* at = list; at != nullptr; at = at->ifa_next) {
        if (at->ifa_addr == nullptr || at->ifa_addr->sa_family != AF_INET || at->ifa_netmask == nullptr) continue;
        if (!(at->ifa_flags & IFF_UP) || (at->ifa_flags & IFF_LOOPBACK)) continue;
        found.push_back({ntohl(reinterpret_cast<const sockaddr_in*>(at->ifa_addr)->sin_addr.s_addr),
                         ntohl(reinterpret_cast<const sockaddr_in*>(at->ifa_netmask)->sin_addr.s_addr),
                         {}});
    }
    ::freeifaddrs(list);
#endif
    return found;
}

// The host-wide name servers, for hosts that do not keep them per interface.
inline std::vector<Ipv4> system_dns_servers() {
    std::vector<Ipv4> servers;
#ifndef _WIN32
    std::ifstream file("/etc/resolv.conf");
    std::string line;
    while (std::getline(file, line)) {
        char address[64];
        in_addr parsed{};
        if (std::sscanf(line.c_str(), " nameserver %63s", address) == 1 && ::inet_pton(AF_INET, address, &parsed) == 1) {
            servers.push_back(ntohl(parsed.s_addr));
        }
    }
#endif
    return servers;
}

}  // namespace redshell::hle::host_net
