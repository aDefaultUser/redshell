// Offline replay of gameplay updates. All inputs are plain numeric fields.
#include "kart/kart.hpp"
#include "session/session.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace port;
using Word = std::uint32_t;

void check(bool condition, const char* field) {
    if (!condition) throw std::runtime_error(field);
}

struct Replay {
    std::ifstream input;
    unsigned records = 0;
    session::Edition edition{};
    session::State state{};
    bool wasDemo = false;
    bool restartRequested = false;
    std::array<kart::BoostProfile, kart::boostCount> profiles{};
    std::array<kart::Boosts, 64> boosts{};
    std::array<kart::Hop, 64> hops{};
    unsigned frames = 0, starts = 0, restarts = 0, preloads = 0, running = 0;
    unsigned boostSteps = 0, active = 0, changes = 0, profileCount = 0;
    unsigned hopSteps = 0, moving = 0, impulses = 0;

    explicit Replay(const char* path) : input(path) {}

    Word word() {
        std::uint64_t n{};
        check((input >> n) && n <= UINT32_MAX, "invalid unsigned field");
        return static_cast<Word>(n);
    }
    bool flag() {
        const auto n = word();
        check(n <= 1, "invalid boolean");
        return n != 0;
    }
    float scalar() { return std::bit_cast<float>(word()); }
    void expect(float actual, const char* field) { check(std::bit_cast<Word>(actual) == word(), field); }
    char next() {
        char tag{};
        check(bool(input >> tag), "truncated record");
        ++records;
        return tag;
    }
    void expect(char tag) { check(next() == tag, "record order"); }

    using Snapshot = std::array<Word, 8>;
    Snapshot recorded() {
        Snapshot result{};
        for (auto& field : result) field = word();
        return result;
    }
    Snapshot current() const {
        return {static_cast<Word>(state.phase), state.waitingFrames, state.elapsed, state.exitRequested,
                state.forced, state.timerRunning, state.monitorActivity, state.frameBit};
    }

    void frame() {
        // Only reinitialize when the demo actually changes to the player's race.
        // Check every incoming state against the previous prediction before advancing.
        const auto incoming = recorded();
        expect('I');
        const session::Input in{edition, static_cast<std::int32_t>(word()), static_cast<std::int32_t>(word()),
                                flag(), flag(), flag(), flag(), flag(), flag(), flag(), word(), word()};
        if (!frames || (wasDemo && in.camera != 5)) {
            if (frames) check(restartRequested, "unexpected scene change");
            state = {};
            state.frameBit = 0x80000000u;
        }
        wasDemo = in.camera == 5;
        check(current() == incoming, "race state before update");
        const auto events = session::advance(state, in);
        expect('E');
        check(events.startGhosts == flag(), "start");
        check(events.resetActivity == flag(), "activity reset");
        check(events.preloadRequested == flag(), "preload");
        check(events.restartSection == flag(), "scene restart");
        expect('F');
        check(current() == recorded(), "race state after update");
        restartRequested |= events.restartSection;
        restarts += events.restartSection;
        starts += events.startGhosts;
        preloads += events.preloadRequested;
        running += state.phase == session::Phase::running;
        ++frames;
    }

    void hop() {
        auto& h = hops.at(word());
        const auto velocity = word(), height = word();
        // Other kart systems can initiate a hop or end it between physics calls.
        if (std::bit_cast<Word>(h.velocity) != velocity || std::bit_cast<Word>(h.height) != height) {
            ++impulses;
            h.velocity = std::bit_cast<float>(velocity);
            h.height = std::bit_cast<float>(height);
        }
        moving += h.velocity != 0 || h.height != 0;
        h.acceleration = scalar();
        const auto damping = scalar(), floor = scalar();
        h.advance(damping, floor);
        expect(h.velocity, "hop velocity");
        expect(h.height, "hop height");
        ++hopSteps;
    }

    void boost() {
        check(profileCount == profiles.size(), "missing boost profiles");
        const auto player = word();
        auto& b = boosts.at(player);
        b.profiles = profiles;
        const auto mask = word();
        check(mask <= UINT16_MAX, "boost mask");
        auto timers = b.timers;
        for (auto& t : timers) {
            const auto duration = word();
            check(duration <= UINT16_MAX, "input duration");
            t = static_cast<std::int16_t>(duration);
        }
        // Activation, refresh and cancellation happen outside the traced update.
        if (mask != b.active || timers != b.timers) {
            ++changes;
            b.active = static_cast<std::uint16_t>(mask);
            b.timers = timers;
        }
        active += b.active != 0;
        auto previousFlag = word();
        const auto change = b.advance();
        expect('T');
        check(word() == player, "boost slot");
        check(word() == b.active, "active boost mask");
        for (auto t : b.timers) check(word() == static_cast<std::uint16_t>(t), "boost timer");
        check(word() == (change.ended() ? 1 : previousFlag), "boost expiry");
        expect('V');
        check(flag() == b.effect.boosting(), "boost active");
        expect(b.effect.speedFactor, "boost factor");
        expect(b.effect.acceleration, "boost acceleration");
        expect(b.effect.speedLimit, "boost limit");
        ++boostSteps;
    }

    void run() {
        std::string version, game;
        check((input >> version >> game) && version == "offline-v1", "invalid trace header");
        check(game == "pal" || game == "retro", "edition");
        edition = game == "retro" ? session::Edition::retro : session::Edition::pal;
        for (;;) {
            switch (next()) {
            case 'S': frame(); break;
            case 'B': boost(); break;
            case 'H': hop(); break;
            case 'P':
                check(word() == profileCount, "boost profile order");
                profiles.at(profileCount++) = {scalar(), scalar(), scalar(), scalar()};
                break;
            case 'X':
                check(word() == records - 1, "truncated trace");
                input >> std::ws;
                check(input.eof(), "trailing data");
                check(running && starts && restarts && preloads && moving && active, "incomplete race sample");
                check(hopSteps == frames * 12 && boostSteps == hopSteps, "incomplete kart sample");
                std::cout << game << " matched " << frames << " race updates (" << running
                          << " running), " << restarts << " demo restart, " << starts
                          << " start, " << preloads << " preload request\n"
                          << hopSteps << " hop updates (" << moving << " in motion, " << impulses
                          << " external changes), " << boostSteps << " boost updates (" << active
                          << " active, " << changes << " external changes)\n";
                return;
            default: throw std::runtime_error("unknown record");
            }
        }
    }
};
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: replay file.trace [...]\n";
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        Replay replay(argv[i]);
        try {
            replay.run();
        } catch (const std::exception& error) {
            std::cerr << argv[i] << " at record " << replay.records << " after " << replay.frames
                      << " frames: " << error.what() << '\n';
            return 1;
        }
    }
}
