// /dev/net/ip/top and /dev/net/ncd/manage over loopback sockets, driven the way the SDK's
// SO* and NCD* functions drive them: IOS_Ioctl(v) from guest threads (host functions in the
// dispatch table) under the cooperative kernel, so blocking requests park their thread.
#include <gtest/gtest.h>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"
#include "redshell/dispatch.h"

using namespace redshell;
using namespace redshell::hle;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kLoopback = 0x7F000001;
constexpr uint32_t kSockStream = 1, kSockDgram = 2;
constexpr uint32_t kPollRdNorm = 0x01, kPollWrNorm = 0x08, kPollNval = 0x80;
constexpr int32_t kSoEAgain = -6;

int process_id() {
#ifdef _WIN32
    return ::_getpid();
#else
    return ::getpid();
#endif
}

Handler ios_handler(const char* name) {
    for (const HandlerEntry& entry : ios_handlers()) {
        if (std::strcmp(entry.name, name) == 0) return entry.handler;
    }
    ADD_FAILURE() << "no handler " << name;
    return nullptr;
}

// An IOS call as lifted code makes it: the handler, then the kernel's safe point.
int32_t ios(PpcContext& ctx, Memory& mem, const char* name, std::initializer_list<uint32_t> args) {
    uint32_t reg = 3;
    for (const uint32_t arg : args) ctx.r[reg++] = arg;
    ios_handler(name)(ctx, mem);
    if (Kernel::active()) Kernel::get().safe_point(ctx);
    return static_cast<int32_t>(ctx.r[3]);
}

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
    std::vector<uint8_t> data;
    for (const uint32_t value : values) {
        for (int shift = 24; shift >= 0; shift -= 8) data.push_back(static_cast<uint8_t>(value >> shift));
    }
    return data;
}

std::vector<uint8_t> sockaddr(uint32_t address, uint16_t port) {
    return {8, 2, static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port), static_cast<uint8_t>(address >> 24),
            static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address)};
}

uint32_t open_device(PpcContext& ctx, Memory& mem, const char* path, uint32_t scratch) {
    mem.copy_in(scratch, std::span(reinterpret_cast<const uint8_t*>(path), std::strlen(path) + 1));
    return static_cast<uint32_t>(ios(ctx, mem, "IOS_Open", {scratch, 0}));
}

// SO* requests the way the SDK builds them, in a scratch area of guest memory.
struct So {
    PpcContext& ctx;
    Memory& mem;
    uint32_t fd;       // the /dev/net/ip/top descriptor
    uint32_t scratch;  // 0x1000 bytes

    uint32_t in() const { return scratch; }
    uint32_t out() const { return scratch + 0x100; }
    uint32_t vectors() const { return scratch + 0x200; }
    uint32_t from() const { return scratch + 0x300; }
    uint32_t data() const { return scratch + 0x400; }

    int32_t ioctl(uint32_t command, const std::vector<uint8_t>& input, uint32_t out_length = 0) {
        mem.copy_in(in(), input);
        return ios(ctx, mem, "IOS_Ioctl",
                   {fd, command, input.empty() ? 0 : in(), static_cast<uint32_t>(input.size()),
                    out_length != 0 ? out() : 0, out_length});
    }
    void set_vectors(std::initializer_list<IoVector> list) {
        uint32_t at = vectors();
        for (const IoVector& v : list) {
            mem.write32(at, v.base);
            mem.write32(at + 4, v.length);
            at += 8;
        }
    }

    int32_t socket(uint32_t type) { return ioctl(0x0F, words({2, type, 0})); }
    int32_t close(int32_t s) { return ioctl(0x03, words({static_cast<uint32_t>(s)})); }
    int32_t address_request(uint32_t command, int32_t s, uint32_t address, uint16_t port) {
        std::vector<uint8_t> input = words({static_cast<uint32_t>(s), 1});
        const auto addr = sockaddr(address, port);
        input.insert(input.end(), addr.begin(), addr.end());
        input.resize(36, 0);
        return ioctl(command, input);
    }
    int32_t bind(int32_t s, uint32_t address, uint16_t port) { return address_request(0x02, s, address, port); }
    int32_t connect(int32_t s, uint32_t address, uint16_t port) { return address_request(0x04, s, address, port); }
    int32_t listen(int32_t s) { return ioctl(0x0A, words({static_cast<uint32_t>(s), 4})); }
    int32_t accept(int32_t s) { return ioctl(0x01, words({static_cast<uint32_t>(s)}), 8); }
    int32_t fcntl(int32_t s, uint32_t command, uint32_t arg) {
        return ioctl(0x05, words({static_cast<uint32_t>(s), command, arg}));
    }
    uint16_t port_of(int32_t s) {
        EXPECT_EQ(ioctl(0x07, words({static_cast<uint32_t>(s)}), 8), 0);
        return mem.read16(out() + 2);
    }

    int32_t send_to(int32_t s, const std::string& text, std::optional<uint16_t> port = std::nullopt) {
        return port ? send_to(s, text, kLoopback, *port) : send(s, text, std::nullopt);
    }
    int32_t send_to(int32_t s, const std::string& text, uint32_t address, uint16_t port) {
        return send(s, text, sockaddr(address, port));
    }
    int32_t send(int32_t s, const std::string& text, std::optional<std::vector<uint8_t>> to) {
        mem.copy_in(data(), std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
        std::vector<uint8_t> params = words({static_cast<uint32_t>(s), 0, to ? 1u : 0u});
        if (to) params.insert(params.end(), to->begin(), to->end());
        params.resize(40, 0);
        mem.copy_in(in(), params);
        set_vectors({{data(), static_cast<uint32_t>(text.size())}, {in(), 40}});
        return ios(ctx, mem, "IOS_Ioctlv", {fd, 0x0D, 2, 0, vectors()});
    }
    // The request vectors of SORecvFrom(s, data(), length, flags, from()).
    void recv_vectors(int32_t s, uint32_t length, uint32_t base, uint32_t from_address, uint32_t vector_table) {
        mem.copy_in(base, words({static_cast<uint32_t>(s), 0}));
        mem.write8(from_address, 8);
        uint32_t at = vector_table;
        for (const IoVector v : {IoVector{base, 8}, IoVector{base + 0x40, length}, IoVector{from_address, 8}}) {
            mem.write32(at, v.base);
            mem.write32(at + 4, v.length);
            at += 8;
        }
    }
    int32_t recv_from(int32_t s, uint32_t length = 64) {
        recv_vectors(s, length, in(), from(), vectors());
        return ios(ctx, mem, "IOS_Ioctlv", {fd, 0x0C, 1, 2, vectors()});
    }
    std::string received(int32_t length) const {
        std::string text(static_cast<size_t>(std::max(length, 0)), '\0');
        for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char>(mem.read8(in() + 0x40 + static_cast<uint32_t>(i)));
        return text;
    }
    std::vector<uint8_t> sender() const {
        std::vector<uint8_t> bytes(8);
        for (uint32_t i = 0; i < 8; ++i) bytes[i] = mem.read8(from() + i);
        return bytes;
    }

    int32_t poll(std::initializer_list<std::pair<int32_t, uint32_t>> fds, int64_t timeout_ms) {
        mem.copy_in(in(), words({static_cast<uint32_t>(static_cast<uint64_t>(timeout_ms) >> 32),
                                 static_cast<uint32_t>(timeout_ms)}));
        uint32_t at = out();
        for (const auto& [s, events] : fds) {
            mem.copy_in(at, words({static_cast<uint32_t>(s), events, 0}));
            at += 12;
        }
        return ios(ctx, mem, "IOS_Ioctl", {fd, 0x0B, in(), 8, out(), static_cast<uint32_t>(12 * fds.size())});
    }
    uint32_t revents(size_t index) const { return mem.read32(out() + 12 * static_cast<uint32_t>(index) + 8); }

    int32_t set_option(int32_t s, uint32_t level, uint32_t name, uint32_t value) {
        std::vector<uint8_t> input = words({static_cast<uint32_t>(s), level, name, 4, value});
        input.resize(36, 0);
        return ioctl(0x09, input);
    }
    // SOGetSockOpt: {s, level, name}; the length at +0xC of the output, the value at +0x10.
    int32_t option(int32_t s, uint32_t level, uint32_t name) {
        EXPECT_EQ(ioctl(0x08, words({static_cast<uint32_t>(s), level, name}), 0x20), 0);
        return static_cast<int32_t>(mem.read32(out() + 0x10));
    }
    // SOGetInterfaceOpt(SO_SOL_CONFIG, name, out(), length, &length): the length written back.
    uint32_t interface_option(uint32_t name, uint32_t length) {
        mem.copy_in(in(), words({0xFFFE, name}));
        mem.write32(from(), length);
        set_vectors({{in(), 8}, {out(), length}, {from(), 4}});
        EXPECT_EQ(ios(ctx, mem, "IOS_Ioctlv", {fd, 0x1C, 1, 2, vectors()}), 0);
        return mem.read32(from());
    }

    // A GT2 socket as GameSpy makes one for peer traffic: a datagram socket with its buffer
    // sizes set, made nonblocking through F_GETFL and F_SETFL, bound to 0.0.0.0:port.
    int32_t gt2_socket() {
        const int32_t s = socket(kSockDgram);
        EXPECT_GE(s, 0);
        EXPECT_EQ(set_option(s, 0xFFFF, 0x1002, 0x10000), 0);  // SO_RCVBUF
        EXPECT_EQ(set_option(s, 0xFFFF, 0x1001, 0x10000), 0);  // SO_SNDBUF
        const int32_t flags = fcntl(s, 3, 0);
        EXPECT_EQ(fcntl(s, 4, static_cast<uint32_t>(flags) | 4), 0);
        EXPECT_EQ(bind(s, 0, 0), 0);
        return s;
    }
};

constexpr uint32_t kBoot = 0x80001000, kSecond = 0x80001100, kCallback = 0x80001200;
constexpr uint32_t kBootScratch = 0x80100000, kSecondScratch = 0x80110000, kAsyncScratch = 0x80120000;
constexpr uint32_t kSecondStack = 0x80410000;
constexpr WaitKey kDoneKey = host_wait_key(0x7E570001);

std::vector<std::string> g_log;
uint32_t g_ip = 0;
uint16_t g_port = 0;
int32_t g_socket = -1;
bool g_second_done = false;
GuestFunction g_boot_body = nullptr;
GuestFunction g_second_body = nullptr;
struct CallbackRecord {
    int calls = 0;
    int32_t result = 0;
    uint32_t user_data = 0;
    bool in_interrupt = false;
} g_callback;

void boot(PpcContext& ctx, Memory& mem) { g_boot_body(ctx, mem); }
void second(PpcContext& ctx, Memory& mem) {
    g_second_body(ctx, mem);
    g_second_done = true;
    Kernel::get().wake_all(kDoneKey);
}
void callback(PpcContext& ctx, Memory&) {
    ++g_callback.calls;
    g_callback.result = static_cast<int32_t>(ctx.r[3]);
    g_callback.user_data = ctx.r[4];
    g_callback.in_interrupt = Kernel::get().in_interrupt();
    Kernel::get().wake_all(kDoneKey);
}

constexpr FunctionEntry kFunctions[] = {{kBoot, &boot}, {kSecond, &second}, {kCallback, &callback}};

// Starts the second guest thread at `priority` (the boot thread has 16; lower runs first).
Thread& start_second(PpcContext& ctx, GuestFunction body, int priority) {
    g_second_body = body;
    Thread& thread = Kernel::get().create_thread(0, kSecond, 0, kSecondStack, priority, true, ctx);
    Kernel::get().resume_thread(thread);
    return thread;
}

void wait_for_second() {
    while (!g_second_done) Kernel::get().block_current(kDoneKey);
}

class HleNet : public ::testing::Test {
protected:
    void SetUp() override {
        set_function_table(kFunctions);
        g_log.clear();
        g_port = 0;
        g_socket = -1;
        g_second_done = false;
        g_callback = {};
        dir = fs::temp_directory_path() / ("redshell-net-" + std::to_string(process_id()));
        fs::remove_all(dir);
        fs::create_directories(dir / "extracted/files");
        options.extracted = dir / "extracted";
        options.nand_dir = dir / "nand";
        options.fst = {0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        env.title_id_low = 0x524D4350;
        system = std::make_unique<System>(mem, layout, LoadedImage{}, env, options);
        g_ip = open_device(ctx, mem, "/dev/net/ip/top", 0x80180000);
        ASSERT_GE(static_cast<int32_t>(g_ip), 0);
    }
    void TearDown() override {
        system.reset();
        set_function_table({});
        fs::remove_all(dir);
    }

    void run(GuestFunction body) {
        g_boot_body = body;
        kernel.boot(kBoot);
        kernel.run();
        EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    }

    So so() { return So{ctx, mem, g_ip, kBootScratch}; }

    fs::path dir;
    Memory mem;
    PpcContext ctx;
    Kernel kernel{mem, {0x80F00000, 0x80F00100, 0}};
    GuestLayout layout{};
    BootEnvironment env;
    System::Options options;
    std::unique_ptr<System> system;
};

}  // namespace

TEST_F(HleNet, BlockingTcpParksOnlyTheCallingThread) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        const int32_t listener = so.socket(kSockStream);
        ASSERT_GE(listener, 0);
        ASSERT_EQ(so.bind(listener, kLoopback, 0), 0);
        ASSERT_EQ(so.listen(listener), 0);
        g_port = so.port_of(listener);
        start_second(ctx, [](PpcContext& ctx, Memory& mem) {
            So client{ctx, mem, g_ip, kSecondScratch};
            g_log.push_back("connect");
            const int32_t s = client.socket(kSockStream);
            EXPECT_EQ(client.connect(s, kLoopback, g_port), 0);  // blocking: completes or fails, never EINPROGRESS
            EXPECT_EQ(client.send_to(s, "hello"), 5);
            g_log.push_back("client sent");
            const int32_t n = client.recv_from(s);
            EXPECT_EQ(client.received(n), "world");
            g_log.push_back("client got world");
            EXPECT_EQ(client.close(s), 0);
        }, 20);
        g_log.push_back("accept");
        const int32_t connection = so.accept(listener);  // parks; the client runs meanwhile
        ASSERT_GE(connection, 0);
        EXPECT_EQ(mem.read8(so.out() + 1), 2);  // the peer's sockaddr
        EXPECT_EQ(mem.read32(so.out() + 4), kLoopback);
        g_log.push_back("accepted");
        const int32_t n = so.recv_from(connection);
        EXPECT_EQ(so.received(n), "hello");
        g_log.push_back("server got hello");
        EXPECT_EQ(so.send_to(connection, "world"), 5);
        EXPECT_EQ(so.close(connection), 0);
        EXPECT_EQ(so.close(listener), 0);
        wait_for_second();
        Kernel::get().stop("done", false);
    });
    ASSERT_GE(g_log.size(), 6u);
    EXPECT_EQ(g_log[0], "accept");
    EXPECT_EQ(g_log[1], "connect");  // the server was parked in accept while the client ran
    const auto at = [](const char* entry) { return std::find(g_log.begin(), g_log.end(), entry) - g_log.begin(); };
    EXPECT_LT(at("accepted"), at("server got hello"));
    EXPECT_EQ(g_log.back(), "client got world");
    EXPECT_EQ(kernel.pending_host_io(), 0u);
    EXPECT_EQ(system->net().open_sockets(), 0u);
}

TEST_F(HleNet, NonblockingSocketsReportEagainAndEinprogress) {
    So so = this->so();
    const int32_t listener = so.socket(kSockStream);
    ASSERT_EQ(so.bind(listener, kLoopback, 0), 0);
    ASSERT_EQ(so.listen(listener), 0);
    const uint16_t port = so.port_of(listener);
    EXPECT_EQ(so.fcntl(listener, 3, 0), 0);  // F_GETFL: blocking
    ASSERT_EQ(so.fcntl(listener, 4, 4), 0);  // F_SETFL O_NONBLOCK
    EXPECT_EQ(so.fcntl(listener, 3, 0), 4);
    EXPECT_EQ(so.accept(listener), -6);  // SO_EAGAIN: nothing to accept yet

    const int32_t s = so.socket(kSockStream);
    ASSERT_EQ(so.fcntl(s, 4, 4), 0);
    const int32_t connected = so.connect(s, kLoopback, port);
    EXPECT_TRUE(connected == 0 || connected == -26) << connected;  // SO_EINPROGRESS
    EXPECT_EQ(so.poll({{s, kPollWrNorm}}, 1000), 1);  // the connection completes
    EXPECT_EQ(so.revents(0) & kPollWrNorm, kPollWrNorm);
    const int32_t accepted = so.accept(listener);
    ASSERT_GE(accepted, 0);
    EXPECT_EQ(so.recv_from(s), -6);  // no data on a nonblocking socket
    // Connecting again reports the completed connection once, then SO_EISCONN.
    const int32_t again = so.connect(s, kLoopback, port);
    EXPECT_TRUE(again == 0 || again == -30) << again;
    EXPECT_EQ(so.connect(s, kLoopback, port), -30);
    EXPECT_EQ(so.close(9999), -8);  // SO_EBADF
    for (const int32_t fd : {accepted, s, listener}) EXPECT_EQ(so.close(fd), 0);
}

TEST_F(HleNet, UdpPeersExchangeDatagramsWithTheirAddresses) {
    So so = this->so();
    const int32_t a = so.socket(kSockDgram), b = so.socket(kSockDgram);
    ASSERT_EQ(so.bind(a, kLoopback, 0), 0);
    ASSERT_EQ(so.bind(b, kLoopback, 0), 0);
    const uint16_t port_a = so.port_of(a), port_b = so.port_of(b);
    EXPECT_NE(port_a, port_b);

    EXPECT_EQ(so.send_to(a, "ping", port_b), 4);
    int32_t n = so.recv_from(b);
    EXPECT_EQ(so.received(n), "ping");
    EXPECT_EQ(so.sender(), sockaddr(kLoopback, port_a));  // exactly the Wii sockaddr_in of the bound peer

    EXPECT_EQ(so.send_to(b, "pong!", port_a), 5);
    n = so.recv_from(a);
    EXPECT_EQ(so.received(n), "pong!");
    EXPECT_EQ(so.sender(), sockaddr(kLoopback, port_b));
    EXPECT_EQ(so.close(a), 0);
    EXPECT_EQ(so.close(b), 0);
}

TEST_F(HleNet, PollWaitsInRealTimeUntilTimeoutOrReadiness) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        const int32_t a = so.socket(kSockDgram), b = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(a, kLoopback, 0), 0);
        ASSERT_EQ(so.bind(b, kLoopback, 0), 0);
        const Ticks virtual_start = Kernel::get().now();
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(so.poll({{a, kPollRdNorm}}, 60), 0);
        const auto waited = std::chrono::steady_clock::now() - start;
        EXPECT_GE(waited, std::chrono::milliseconds(59));
        // The idle kernel let virtual time follow real time instead of jumping or deadlocking.
        EXPECT_GE(Kernel::get().now() - virtual_start, ticks_from_us(50'000));

        EXPECT_EQ(so.poll({{a, kPollWrNorm}}, 1000), 1);
        EXPECT_EQ(so.revents(0), kPollWrNorm);
        EXPECT_EQ(so.send_to(b, "x", so.port_of(a)), 1);
        EXPECT_EQ(so.poll({{a, kPollRdNorm}, {b, kPollRdNorm}}, 1000), 1);
        EXPECT_EQ(so.revents(0), kPollRdNorm);
        EXPECT_EQ(so.revents(1), 0u);
        EXPECT_EQ(so.poll({{12345, kPollRdNorm}}, -1), 1);  // an unknown socket answers at once
        EXPECT_EQ(so.revents(0), kPollNval);
        Kernel::get().stop("done", false);
    });
}

TEST_F(HleNet, AsyncRecvFromCompletesThroughTheCallback) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        const int32_t a = so.socket(kSockDgram), b = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(a, kLoopback, 0), 0);
        ASSERT_EQ(so.bind(b, kLoopback, 0), 0);
        const uint16_t port_a = so.port_of(a), port_b = so.port_of(b);
        constexpr uint32_t kBase = kAsyncScratch, kFrom = kAsyncScratch + 0x100, kVectors = kAsyncScratch + 0x200;
        so.recv_vectors(b, 64, kBase, kFrom, kVectors);
        EXPECT_EQ(ios(ctx, mem, "IOS_IoctlvAsync", {g_ip, 0x0C, 1, 2, kVectors, kCallback, 0x1234}), 0);
        EXPECT_EQ(g_callback.calls, 0);  // nothing to receive yet
        EXPECT_EQ(so.send_to(a, "async", port_b), 5);
        while (g_callback.calls == 0) Kernel::get().block_current(kDoneKey);
        EXPECT_EQ(g_callback.calls, 1);
        EXPECT_EQ(g_callback.result, 5);
        EXPECT_EQ(g_callback.user_data, 0x1234u);
        EXPECT_TRUE(g_callback.in_interrupt);
        std::string text(5, '\0');
        for (uint32_t i = 0; i < 5; ++i) text[i] = static_cast<char>(mem.read8(kBase + 0x40 + i));
        EXPECT_EQ(text, "async");
        EXPECT_EQ(mem.read16(kFrom + 2), port_a);
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(kernel.pending_host_io(), 0u);
}

namespace {

void check_name_lookups(PpcContext& ctx, Memory& mem) {
    So so{ctx, mem, g_ip, kBootScratch};
    // SOGetHostByName: the name in, a 0x460-byte hostent out.
    const char name[] = "localhost";
    constexpr uint32_t kHostent = kAsyncScratch;
    mem.copy_in(so.in(), std::span(reinterpret_cast<const uint8_t*>(name), sizeof(name)));
    ASSERT_EQ(ios(ctx, mem, "IOS_Ioctl", {g_ip, 0x11, so.in(), sizeof(name), kHostent, 0x460}), 0);
    EXPECT_EQ(mem.read32(kHostent), kHostent + 0x10);  // h_name
    EXPECT_NE(mem.read8(kHostent + 0x10), 0);
    EXPECT_EQ(mem.read16(kHostent + 8), 2);  // AF_INET
    EXPECT_EQ(mem.read16(kHostent + 10), 4);
    const uint32_t list = mem.read32(kHostent + 12);
    EXPECT_EQ(list, kHostent + 0x340);
    EXPECT_EQ(mem.read32(mem.read32(list)), kLoopback);
    EXPECT_EQ(mem.read32(mem.read32(kHostent + 4)), 0u);  // no aliases

    // SOGetAddrInfo("127.0.0.1", "80", {family AF_INET, SOCK_STREAM}).
    constexpr uint32_t kNode = kAsyncScratch + 0x800, kService = kNode + 0x20, kHints = kNode + 0x40,
                       kVectors = kNode + 0x80, kResult = kAsyncScratch + 0x1000;
    mem.copy_in(kNode, std::span(reinterpret_cast<const uint8_t*>("127.0.0.1"), 10));
    mem.copy_in(kService, std::span(reinterpret_cast<const uint8_t*>("80"), 3));
    mem.copy_in(kHints, words({0, 2, kSockStream, 0, 0, 0, 0, 0}));
    uint32_t at = kVectors;
    for (const IoVector v : {IoVector{kNode, 9}, IoVector{kService, 2}, IoVector{kHints, 32}, IoVector{kResult, 0x834}}) {
        mem.write32(at, v.base);
        mem.write32(at + 4, v.length);
        at += 8;
    }
    ASSERT_EQ(ios(ctx, mem, "IOS_Ioctlv", {g_ip, 0x18, 3, 1, kVectors}), 0);
    EXPECT_EQ(mem.read32(kResult + 0x04), 2u);
    EXPECT_EQ(mem.read32(kResult + 0x08), kSockStream);
    EXPECT_EQ(mem.read32(kResult + 0x10), 8u);
    EXPECT_EQ(mem.read32(kResult + 0x18), kResult + 0x460);
    EXPECT_EQ(mem.read32(kResult + 0x1C), 0u);  // one answer
    std::vector<uint8_t> address(8);
    for (uint32_t i = 0; i < 8; ++i) address[i] = mem.read8(kResult + 0x460 + i);
    EXPECT_EQ(address, sockaddr(kLoopback, 80));

    // SOInetAtoN parses IPv4 literals only; it never looks a name up.
    const auto inet_aton = [&](const char* text) {
        mem.write32(so.out(), 0xFFFFFFFF);
        return so.ioctl(0x15, std::vector<uint8_t>(text, text + std::strlen(text) + 1), 4);
    };
    EXPECT_EQ(inet_aton("192.168.1.20"), 1);
    EXPECT_EQ(mem.read32(so.out()), 0xC0A80114u);
    EXPECT_EQ(inet_aton("localhost"), 0);
    EXPECT_EQ(mem.read32(so.out()), 0xFFFFFFFFu);
}

}  // namespace

TEST_F(HleNet, NamesResolveOnTheWorkerPool) {
    // From a guest thread, the lookups run on the worker pool while the thread is parked.
    run([](PpcContext& ctx, Memory& mem) {
        check_name_lookups(ctx, mem);
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(kernel.pending_host_io(), 0u);
    // With no guest thread to park (the kernel is not running one), they block the caller.
    fill(mem, kAsyncScratch, 0x2000, 0);
    check_name_lookups(ctx, mem);
}

TEST_F(HleNet, ClosingCancelsBlockedRequests) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        g_socket = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(g_socket, kLoopback, 0), 0);
        // A higher-priority thread blocks in recvfrom on the socket...
        start_second(ctx, [](PpcContext& ctx, Memory& mem) {
            So receiver{ctx, mem, g_ip, kSecondScratch};
            g_log.push_back("receiving");
            g_log.push_back("received " + std::to_string(receiver.recv_from(g_socket)));
        }, 10);
        Kernel::get().reschedule();
        EXPECT_EQ(g_log, std::vector<std::string>{"receiving"});
        EXPECT_EQ(Kernel::get().pending_host_io(), 1u);
        // ...until the socket is closed under it: SO_ECANCELED.
        EXPECT_EQ(so.close(g_socket), 0);
        wait_for_second();
        EXPECT_EQ(g_log, (std::vector<std::string>{"receiving", "received -11"}));

        // An async request on a descriptor that is closed calls back with the error and
        // leaves its buffers alone; the descriptor's sockets close with it.
        const uint32_t other = open_device(ctx, mem, "/dev/net/ip/top", kAsyncScratch + 0x800);
        So second{ctx, mem, other, kSecondScratch};
        const int32_t s = second.socket(kSockDgram);
        ASSERT_EQ(second.bind(s, kLoopback, 0), 0);
        constexpr uint32_t kBase = kAsyncScratch, kFrom = kAsyncScratch + 0x100, kVectors = kAsyncScratch + 0x200;
        second.recv_vectors(s, 64, kBase, kFrom, kVectors);
        fill(mem, kBase + 0x40, 64, 0xEE);
        EXPECT_EQ(ios(ctx, mem, "IOS_IoctlvAsync", {other, 0x0C, 1, 2, kVectors, kCallback, 7}), 0);
        EXPECT_EQ(System::get().net().open_sockets(), 1u);
        EXPECT_EQ(ios(ctx, mem, "IOS_Close", {other}), 0);
        while (g_callback.calls == 0) Kernel::get().block_current(kDoneKey);
        EXPECT_EQ(g_callback.result, -11);
        EXPECT_EQ(g_callback.user_data, 7u);
        EXPECT_EQ(mem.read8(kBase + 0x40), 0xEE);
        EXPECT_EQ(System::get().net().open_sockets(), 0u);
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(kernel.pending_host_io(), 0u);
    EXPECT_EQ(system->net().pending_requests(), 0u);
}

TEST_F(HleNet, CancellingAThreadDropsItsBlockedRequest) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        g_socket = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(g_socket, kLoopback, 0), 0);
        const uint16_t port = so.port_of(g_socket);
        // The receive buffer lives on the second thread's side (So::received reads it).
        constexpr uint32_t kBuffer = kSecondScratch + 0x40;
        fill(mem, kBuffer, 64, 0xEE);
        Thread& receiver = start_second(ctx, [](PpcContext& ctx, Memory& mem) {
            So receiver{ctx, mem, g_ip, kSecondScratch};
            g_log.push_back("received " + std::to_string(receiver.recv_from(g_socket)));
        }, 10);
        Kernel::get().reschedule();
        EXPECT_EQ(System::get().net().pending_requests(), 1u);
        EXPECT_EQ(Kernel::get().pending_host_io(), 1u);

        // OSCancelThread from this thread: the parked recvfrom goes with it.
        Kernel::get().finish_thread(receiver, 0);
        EXPECT_EQ(System::get().net().pending_requests(), 0u);
        EXPECT_EQ(Kernel::get().pending_host_io(), 0u);

        // Data arriving afterwards stays in the socket instead of landing in the old buffer.
        const int32_t sender = so.socket(kSockDgram);
        EXPECT_EQ(so.send_to(sender, "late", port), 4);
        EXPECT_EQ(so.poll({{g_socket, kPollRdNorm}}, 1000), 1);
        for (uint32_t i = 0; i < 64; ++i) ASSERT_EQ(mem.read8(kBuffer + i), 0xEE) << i;
        const int32_t n = so.recv_from(g_socket);
        EXPECT_EQ(so.received(n), "late");
        EXPECT_TRUE(g_log.empty());
        EXPECT_EQ(so.close(sender), 0);
        EXPECT_EQ(so.close(g_socket), 0);
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(kernel.pending_host_io(), 0u);
    EXPECT_EQ(system->net().pending_requests(), 0u);
}

TEST_F(HleNet, ClosingAPolledSocketEndsThePollWithNval) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        g_socket = so.socket(kSockDgram);
        const int32_t other = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(g_socket, kLoopback, 0), 0);
        ASSERT_EQ(so.bind(other, kLoopback, 0), 0);
        // A lower-priority thread closes the socket once this one is parked in SOPoll.
        start_second(ctx, [](PpcContext& ctx, Memory& mem) {
            So closer{ctx, mem, g_ip, kSecondScratch};
            EXPECT_EQ(closer.close(g_socket), 0);
        }, 20);
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(so.poll({{other, kPollRdNorm}, {g_socket, kPollRdNorm}}, -1), 1);
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
        EXPECT_EQ(so.revents(0), 0u);
        EXPECT_EQ(so.revents(1), kPollNval);
        wait_for_second();
        EXPECT_EQ(so.close(other), 0);
        Kernel::get().stop("done", false);
    });
    EXPECT_EQ(kernel.pending_host_io(), 0u);
    EXPECT_EQ(system->net().pending_requests(), 0u);
}

TEST_F(HleNet, PollWithTheLargestTimeoutWaitsForReadiness) {
    run([](PpcContext& ctx, Memory& mem) {
        So so{ctx, mem, g_ip, kBootScratch};
        g_socket = so.socket(kSockDgram);
        ASSERT_EQ(so.bind(g_socket, kLoopback, 0), 0);
        g_port = so.port_of(g_socket);
        start_second(ctx, [](PpcContext& ctx, Memory& mem) {
            So sender{ctx, mem, g_ip, kSecondScratch};
            g_log.push_back("send");
            const int32_t s = sender.socket(kSockDgram);
            EXPECT_EQ(sender.send_to(s, "wake", g_port), 4);
            EXPECT_EQ(sender.close(s), 0);
        }, 20);
        // INT64_MAX ms must not wrap into a deadline in the past (an immediate 0).
        EXPECT_EQ(so.poll({{g_socket, kPollRdNorm}}, INT64_MAX), 1);
        EXPECT_EQ(so.revents(0), kPollRdNorm);
        EXPECT_EQ(g_log, std::vector<std::string>{"send"});
        wait_for_second();
        EXPECT_EQ(so.close(g_socket), 0);
        Kernel::get().stop("done", false);
    });
}

TEST_F(HleNet, ServiceOnlyAddrInfoAndDeduplicatedHostent) {
    run([](PpcContext& ctx, Memory& mem) {
        // SOGetAddrInfo(NULL, "80", {AF_INET, SOCK_STREAM}): the loopback address with the port.
        constexpr uint32_t kService = kAsyncScratch + 0x820, kHints = kAsyncScratch + 0x840,
                           kVectors = kAsyncScratch + 0x880, kResult = kAsyncScratch + 0x1000;
        mem.copy_in(kService, std::span(reinterpret_cast<const uint8_t*>("80"), 3));
        mem.copy_in(kHints, words({0, 2, kSockStream, 0, 0, 0, 0, 0}));
        uint32_t at = kVectors;
        // A null node is an empty input vector.
        for (const IoVector v :
             {IoVector{0, 0}, IoVector{kService, 2}, IoVector{kHints, 32}, IoVector{kResult, 0x834}}) {
            mem.write32(at, v.base);
            mem.write32(at + 4, v.length);
            at += 8;
        }
        ASSERT_EQ(ios(ctx, mem, "IOS_Ioctlv", {g_ip, 0x18, 3, 1, kVectors}), 0);
        EXPECT_EQ(mem.read32(kResult + 0x04), 2u);
        EXPECT_EQ(mem.read32(kResult + 0x08), kSockStream);
        EXPECT_EQ(mem.read32(kResult + 0x18), kResult + 0x460);
        EXPECT_EQ(mem.read16(kResult + 0x460 + 2), 80);
        EXPECT_EQ(mem.read32(kResult + 0x460 + 4), kLoopback);

        // SOGetHostByName("127.0.0.1"): getaddrinfo answers once per socket type, the
        // hostent lists the address once.
        const char name[] = "127.0.0.1";
        constexpr uint32_t kName = kAsyncScratch + 0x800, kHostent = kAsyncScratch;
        mem.copy_in(kName, std::span(reinterpret_cast<const uint8_t*>(name), sizeof(name)));
        ASSERT_EQ(ios(ctx, mem, "IOS_Ioctl", {g_ip, 0x11, kName, sizeof(name), kHostent, 0x460}), 0);
        const uint32_t list = mem.read32(kHostent + 12);
        EXPECT_EQ(mem.read32(mem.read32(list)), kLoopback);
        EXPECT_EQ(mem.read32(list + 4), 0u);
        Kernel::get().stop("done", false);
    });
}

TEST_F(HleNet, NcdDriverLockIsHeldByOneTokenAtATime) {
    constexpr uint32_t kToken = 0x80202000, kResult = 0x80202020, kVectors = 0x80202200;
    const uint32_t ncd = open_device(ctx, mem, "/dev/net/ncd/manage", 0x80202300);
    const auto lock = [&] {
        fill(mem, kResult, 32, 0xFF);
        mem.write32(kVectors, kResult);
        mem.write32(kVectors + 4, 32);
        return ios(ctx, mem, "IOS_Ioctlv", {ncd, 1, 0, 1, kVectors});
    };
    const auto unlock = [&](uint32_t token) {
        mem.write32(kToken, token);
        fill(mem, kResult, 32, 0xFF);
        for (const auto& [at, v] : {std::pair{0u, IoVector{kToken, 4}}, std::pair{8u, IoVector{kResult, 32}}}) {
            mem.write32(kVectors + at, v.base);
            mem.write32(kVectors + at + 4, v.length);
        }
        return ios(ctx, mem, "IOS_Ioctlv", {ncd, 2, 1, 1, kVectors});
    };
    ASSERT_EQ(lock(), 0);
    EXPECT_EQ(mem.read32(kResult), 0u);
    const uint32_t token = mem.read32(kResult + 4);
    EXPECT_NE(token, 0u);

    EXPECT_LT(lock(), 0);  // already held
    EXPECT_LT(static_cast<int32_t>(mem.read32(kResult)), 0);
    EXPECT_LT(unlock(token + 1), 0);  // not the holder's token
    EXPECT_LT(static_cast<int32_t>(mem.read32(kResult)), 0);
    EXPECT_EQ(unlock(token), 0);
    EXPECT_EQ(mem.read32(kResult), 0u);
    EXPECT_LT(unlock(token), 0);  // no longer held

    ASSERT_EQ(lock(), 0);
    EXPECT_EQ(mem.read32(kResult), 0u);
    EXPECT_NE(mem.read32(kResult + 4), 0u);
    EXPECT_NE(mem.read32(kResult + 4), token);
}

TEST_F(HleNet, NcdReportsAWiredLinkAndThePersistentMac) {
    constexpr uint32_t kConfig = 0x80200000, kResult = 0x80202000, kMac = 0x80202100, kVectors = 0x80202200;
    const uint32_t ncd = open_device(ctx, mem, "/dev/net/ncd/manage", 0x80202300);
    const auto ioctlv = [&](uint32_t command, std::initializer_list<IoVector> out) {
        uint32_t at = kVectors;
        for (const IoVector& v : out) {
            mem.write32(at, v.base);
            mem.write32(at + 4, v.length);
            at += 8;
        }
        return ios(ctx, mem, "IOS_Ioctlv", {ncd, command, 0, static_cast<uint32_t>(out.size()), kVectors});
    };
    fill(mem, kResult, 32, 0xFF);
    ASSERT_EQ(ioctlv(3, {{kConfig, 0x1B5C}, {kResult, 32}}), 0);  // NCDGetConfig
    EXPECT_EQ(mem.read32(kResult), 0u);
    EXPECT_EQ(mem.read32(kResult + 4), 0u);  // connection 0 is the one in use
    EXPECT_EQ(mem.read8(kConfig + 8), 0xA7);  // wired, DHCP, tested, selected
    EXPECT_EQ(mem.read16(kConfig + 8 + 0x1A), 1500);
    EXPECT_NE(mem.read32(kConfig + 8 + 0x10), 0u);  // DNS

    ASSERT_EQ(ioctlv(7, {{kResult, 32}}), 0);  // NCDGetLinkStatus
    EXPECT_EQ(mem.read32(kResult), 0u);
    EXPECT_EQ(mem.read32(kResult + 4), 3u);  // wired

    ASSERT_EQ(ioctlv(8, {{kResult, 32}, {kMac, 6}}), 0);  // NCDiGetWirelessMacAddress
    std::array<uint8_t, 6> mac{};
    for (uint32_t i = 0; i < 6; ++i) mac[i] = mem.read8(kMac + i);
    EXPECT_EQ(mac, system->identity().mac);
    EXPECT_EQ(mac[0], 0x00);
    EXPECT_EQ(mac[1], 0x17);
    EXPECT_EQ(mac[2], 0xAB);

    // SOGetInterfaceOpt reports the same MAC; SOGetHostID an address SOiWaitForDHCPEx accepts.
    So so = this->so();
    mem.copy_in(so.in(), words({0xFFFE, 0x1004}));
    mem.write32(so.from(), 6);
    so.set_vectors({{so.in(), 8}, {so.out(), 6}, {so.from(), 4}});
    ASSERT_EQ(ios(ctx, mem, "IOS_Ioctlv", {g_ip, 0x1C, 1, 2, so.vectors()}), 0);
    EXPECT_EQ(mem.read32(so.from()), 6u);
    EXPECT_EQ(mem.read8(so.out() + 5), mac[5]);
    EXPECT_NE(so.ioctl(0x10, {}), 0);
    EXPECT_EQ(so.ioctl(0x1F, {}), 0);  // startup

    // The same NAND is the same console after a restart.
    system.reset();
    system = std::make_unique<System>(mem, layout, LoadedImage{}, env, options);
    EXPECT_EQ(system->identity().mac, mac);
}

TEST_F(HleNet, GameSpyPeersReachEachOtherAtTheReportedLocalAddress) {
    So host = this->so();
    // getlocalhost(): the number of addresses, then {address, netmask, broadcast} for each.
    ASSERT_EQ(host.interface_option(0x4002, 4), 4u);
    const uint32_t count = mem.read32(host.out());
    ASSERT_EQ(count, 1u);
    ASSERT_EQ(host.interface_option(0x4003, 12 * count), 12u);
    const uint32_t local = mem.read32(host.out()), netmask = mem.read32(host.out() + 4);
    EXPECT_EQ(mem.read32(host.out() + 8), local | ~netmask);
    EXPECT_EQ(static_cast<uint32_t>(host.ioctl(0x10, {})), local);  // SOGetHostID agrees

    // Two consoles, each with its own /dev/net/ip/top, and a third peer (a NAT negotiation
    // server, say) that the host's one socket also talks to.
    const uint32_t guest_ip = open_device(ctx, mem, "/dev/net/ip/top", 0x80180100);
    So guest{ctx, mem, guest_ip, kSecondScratch};
    const int32_t host_socket = host.gt2_socket(), guest_socket = guest.gt2_socket();
    const int32_t server_socket = guest.gt2_socket();
    const uint16_t host_port = host.port_of(host_socket), guest_port = guest.port_of(guest_socket),
                   server_port = guest.port_of(server_socket);
    EXPECT_EQ(mem.read32(host.out() + 4), 0u);  // bound to every address

    EXPECT_EQ(host.send_to(host_socket, "ping", local, guest_port), 4);
    EXPECT_EQ(host.send_to(host_socket, "init", local, server_port), 4);
    // The guest waits for the datagram, then checks the way GSISocketSelect does: no timeout.
    EXPECT_EQ(guest.poll({{guest_socket, kPollRdNorm}}, 1000), 1);
    EXPECT_EQ(guest.poll({{guest_socket, kPollRdNorm | kPollWrNorm}}, 0), 1);
    EXPECT_EQ(guest.revents(0), kPollRdNorm | kPollWrNorm);
    int32_t n = guest.recv_from(guest_socket);
    EXPECT_EQ(guest.received(n), "ping");
    const std::vector<uint8_t> host_address = guest.sender();
    EXPECT_EQ(host_address, sockaddr(local, host_port));
    EXPECT_EQ(guest.recv_from(guest_socket), kSoEAgain);  // drained

    // Replies go to the address each datagram came from.
    EXPECT_EQ(guest.send(guest_socket, "pong", host_address), 4);
    EXPECT_EQ(guest.poll({{server_socket, kPollRdNorm}}, 1000), 1);
    n = guest.recv_from(server_socket);
    EXPECT_EQ(guest.received(n), "init");
    EXPECT_EQ(guest.send(server_socket, "init ack", guest.sender()), 8);

    std::vector<std::pair<std::string, std::vector<uint8_t>>> replies;
    while (replies.size() < 2 && host.poll({{host_socket, kPollRdNorm}}, 1000) == 1) {
        n = host.recv_from(host_socket);
        ASSERT_GT(n, 0);
        replies.emplace_back(host.received(n), host.sender());
    }
    std::ranges::sort(replies);
    EXPECT_EQ(replies, (std::vector<std::pair<std::string, std::vector<uint8_t>>>{
                           {"init ack", sockaddr(local, server_port)}, {"pong", sockaddr(local, guest_port)}}));
    EXPECT_EQ(host.recv_from(host_socket), kSoEAgain);
    for (const int32_t s : {guest_socket, server_socket}) EXPECT_EQ(guest.close(s), 0);
    EXPECT_EQ(host.close(host_socket), 0);
}

TEST_F(HleNet, UnreachablePeerLeavesTheUdpSocketWorking) {
    // A datagram to a port nobody listens on draws an ICMP port unreachable. As on the Wii,
    // an unconnected socket never reports it: GT2 and NAT negotiation keep using the socket
    // after a peer leaves.
    So so = this->so();
    const int32_t s = so.gt2_socket(), gone = so.socket(kSockDgram), live = so.socket(kSockDgram);
    ASSERT_EQ(so.bind(gone, kLoopback, 0), 0);
    const uint16_t gone_port = so.port_of(gone);
    EXPECT_EQ(so.close(gone), 0);
    EXPECT_EQ(so.send_to(s, "probe", gone_port), 5);
    EXPECT_EQ(so.poll({{s, kPollRdNorm}}, 100), 0);
    EXPECT_EQ(so.recv_from(s), kSoEAgain);

    EXPECT_EQ(so.send_to(live, "still here", so.port_of(s)), 10);
    EXPECT_EQ(so.poll({{s, kPollRdNorm}}, 1000), 1);
    const int32_t n = so.recv_from(s);
    EXPECT_EQ(so.received(n), "still here");
    EXPECT_EQ(so.close(s), 0);
    EXPECT_EQ(so.close(live), 0);
}

TEST_F(HleNet, OversizedDatagramIsTruncatedToTheBuffer) {
    So so = this->so();
    const int32_t a = so.socket(kSockDgram), b = so.socket(kSockDgram);
    ASSERT_EQ(so.bind(b, kLoopback, 0), 0);
    ASSERT_EQ(so.fcntl(b, 4, 4), 0);
    const std::string datagram = "0123456789abcdef and the rest is discarded";
    EXPECT_EQ(so.send_to(a, datagram, so.port_of(b)), static_cast<int32_t>(datagram.size()));
    EXPECT_EQ(so.poll({{b, kPollRdNorm}}, 1000), 1);
    const int32_t n = so.recv_from(b, 16);
    EXPECT_EQ(n, 16);
    EXPECT_EQ(so.received(n), datagram.substr(0, 16));
    EXPECT_EQ(so.recv_from(b), kSoEAgain);  // nothing left of it
    EXPECT_EQ(so.close(a), 0);
    EXPECT_EQ(so.close(b), 0);
}

TEST_F(HleNet, RefusedConnectionReportsEconnrefused) {
    So so = this->so();
    const int32_t closed = so.socket(kSockStream);
    ASSERT_EQ(so.bind(closed, kLoopback, 0), 0);  // bound, never listening
    const uint16_t port = so.port_of(closed);

    // Blocking: the connect waits for the outcome.
    const int32_t blocking = so.socket(kSockStream);
    EXPECT_EQ(so.connect(blocking, kLoopback, port), -14);  // SO_ECONNREFUSED

    // Nonblocking: SOPoll reports the socket done, SO_ERROR how.
    const int32_t s = so.socket(kSockStream);
    ASSERT_EQ(so.fcntl(s, 4, 4), 0);
    const int32_t connected = so.connect(s, kLoopback, port);
    if (connected == -26) {
        EXPECT_EQ(so.poll({{s, kPollWrNorm}}, 1000), 1);
        EXPECT_EQ(so.option(s, 0xFFFF, 0x1009), 14);  // SO_ERROR, then cleared
    } else {
        EXPECT_EQ(connected, -14);
    }
    EXPECT_EQ(so.option(s, 0xFFFF, 0x1009), 0);
    for (const int32_t fd : {closed, blocking, s}) EXPECT_EQ(so.close(fd), 0);
}

TEST_F(HleNet, InetAtoNAcceptsTheBsdForms) {
    So so = this->so();
    const auto inet_aton = [&](const char* text) -> std::optional<uint32_t> {
        if (so.ioctl(0x15, std::vector<uint8_t>(text, text + std::strlen(text) + 1), 4) != 1) return std::nullopt;
        return mem.read32(so.out());
    };
    EXPECT_EQ(inet_aton("192.168.1.20"), 0xC0A80114u);
    EXPECT_EQ(inet_aton("10.1"), 0x0A000001u);
    EXPECT_EQ(inet_aton("10.1.2"), 0x0A010002u);
    EXPECT_EQ(inet_aton("0x7f.1"), 0x7F000001u);
    EXPECT_EQ(inet_aton("010.0.0.1"), 0x08000001u);
    EXPECT_EQ(inet_aton("4294967295"), 0xFFFFFFFFu);
    EXPECT_EQ(inet_aton("1.2.3.4 port"), 0x01020304u);
    for (const char* bad : {"", "1.2.3.256", "1.2.3.4.5", "1..2", "1.2.", "0x", "08.1.1.1", "4294967296", "10.1.65536",
                            "a.b.c.d", " 1.2.3.4"}) {
        EXPECT_EQ(inet_aton(bad), std::nullopt) << bad;
    }
}

TEST_F(HleNet, NumericHostAddrInfoNeverLooksANameUp) {
    // SOGetAddrInfo with AI_NUMERICHOST (4): a literal resolves, a name fails at once.
    constexpr uint32_t kNode = kAsyncScratch + 0x800, kHints = kNode + 0x40, kVectors = kNode + 0x80,
                       kResult = kAsyncScratch + 0x1000;
    const auto lookup = [&](const char* node) {
        mem.copy_in(kNode, std::span(reinterpret_cast<const uint8_t*>(node), std::strlen(node) + 1));
        mem.copy_in(kHints, words({4, 2, kSockDgram, 0, 0, 0, 0, 0}));
        uint32_t at = kVectors;
        for (const IoVector v : {IoVector{kNode, static_cast<uint32_t>(std::strlen(node))}, IoVector{0, 0},
                                 IoVector{kHints, 32}, IoVector{kResult, 0x834}}) {
            mem.write32(at, v.base);
            mem.write32(at + 4, v.length);
            at += 8;
        }
        return ios(ctx, mem, "IOS_Ioctlv", {g_ip, 0x18, 3, 1, kVectors});
    };
    ASSERT_EQ(lookup("127.0.0.1"), 0);
    EXPECT_EQ(mem.read32(kResult + 0x08), kSockDgram);
    EXPECT_EQ(mem.read32(kResult + 0x460 + 4), kLoopback);
    EXPECT_EQ(lookup("localhost"), -305);
}
