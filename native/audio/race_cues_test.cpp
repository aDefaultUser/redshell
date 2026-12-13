// Race cue checks: check_race_cues [revo_kart.brsar]
// Without arguments only the battle countdown rule runs. With the disc's sound archive the mixer
// renders synthetic race timelines for PAL and Retro Rewind and compares each with the same
// timeline without its roulette or clock submissions, so every difference is the cue itself.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "startup_audio.hpp"

namespace {
using native::MenuAudio;
using native::MenuCue;
using native::RouletteAward;

int failures = 0;
void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s\n", what.c_str());
}

void countdownRule() {
    using native::battleCountdownSecond;
    check(battleCountdownSecond(std::nullopt, 180000) == 0, "full clock");
    check(battleCountdownSecond(std::nullopt, 10000) == 10, "first update at ten seconds");
    check(battleCountdownSecond(std::nullopt, 0) == 10, "first update at zero takes the highest");
    check(battleCountdownSecond(10017, 10000) == 10, "ten exactly");
    check(battleCountdownSecond(10000, 9983) == 0, "below ten");
    check(battleCountdownSecond(10001, 10001) == 0, "above ten");
    check(battleCountdownSecond(4001, 3984) == 4, "four");
    check(battleCountdownSecond(1017, 1000) == 1, "one");
    check(battleCountdownSecond(1000, 0) == 0, "no tone at zero");
    check(battleCountdownSecond(5500, 3500) == 5, "a skipped second takes the highest");
    check(battleCountdownSecond(9000, 9000) == 0, "a held clock repeats nothing");
    unsigned tones = 0;
    std::optional<unsigned> previous;
    for (int ms = 12000; ms >= 0; ms -= 17) {
        tones += battleCountdownSecond(previous, unsigned(ms)) != 0;
        previous = unsigned(ms);
    }
    check(tones == 10, "ten tones down to zero");
}

using Bytes = std::vector<std::uint8_t>;
constexpr unsigned titleStart = 40, ticks = 700;

struct Plan {
    std::map<unsigned, MenuCue> cues;
    std::map<unsigned, std::pair<bool, RouletteAward>> roulette;
    std::map<unsigned, unsigned> clock;
};

struct Run {
    std::vector<std::int16_t> pcm;   // interleaved stereo
    std::vector<std::size_t> start;  // the first frame advance(tick) returned, by tick
};

Run render(const Bytes& brsar, bool retro, const Plan& plan, bool submit) {
    MenuAudio audio(brsar, retro);
    Run run;
    run.start.resize(ticks + 2);
    for (unsigned tick = 1; tick <= ticks; ++tick) {
        run.start[tick] = run.pcm.size() / 2;
        if (submit) {
            if (auto at = plan.roulette.find(tick); at != plan.roulette.end())
                audio.itemRoulette(at->second.first, at->second.second);
            if (auto at = plan.clock.find(tick); at != plan.clock.end()) audio.battleClock(at->second);
        }
        const auto cue = plan.cues.find(tick);
        const auto out = audio.advance(tick, titleStart, cue == plan.cues.end() ? MenuCue::none : cue->second);
        run.pcm.insert(run.pcm.end(), out.begin(), out.end());
    }
    run.start[ticks + 1] = run.pcm.size() / 2;
    return run;
}

// Frames where two runs differ, by channel (0 left, 1 right, 2 either).
struct Diff {
    const Run &a, &b;
    bool at(std::size_t frame, unsigned channel) const {
        if (channel < 2) return a.pcm[2 * frame + channel] != b.pcm[2 * frame + channel];
        return at(frame, 0) || at(frame, 1);
    }
    std::optional<std::size_t> first(unsigned channel, std::size_t from = 0) const {
        for (auto f = from; f < a.pcm.size() / 2; ++f)
            if (at(f, channel)) return f;
        return std::nullopt;
    }
    std::optional<std::size_t> last(unsigned channel) const {
        for (auto f = a.pcm.size() / 2; f-- > 0;)
            if (at(f, channel)) return f;
        return std::nullopt;
    }
    // The tick whose advance returned this frame.
    unsigned tick(std::size_t frame) const {
        return unsigned(std::upper_bound(a.start.begin() + 1, a.start.end() - 1, frame) - a.start.begin()) - 1;
    }
    bool silent(unsigned channel, std::size_t from, std::size_t to) const {
        for (auto f = from; f < to; ++f)
            if (at(f, channel)) return false;
        return true;
    }
};

std::string where(const Diff& d, std::optional<std::size_t> frame) {
    if (!frame) return "never";
    return "frame " + std::to_string(*frame) + " (tick " + std::to_string(d.tick(*frame)) + " output +" +
           std::to_string(*frame - d.a.start[d.tick(*frame)]) + ")";
}

void loop(Plan& plan, unsigned from, unsigned to, bool requested = true) {
    for (auto t = from; t <= to; ++t) plan.roulette[t] = {requested, RouletteAward::none};
}

void mixer(const Bytes& brsar, bool retro) {
    const std::string edition = retro ? "retro: " : "pal: ";
    const auto report = [&](const std::string& name, const Diff& d) {
        std::printf("%s%-12s left %s, right %s, last %s\n", edition.c_str(), name.c_str(), where(d, d.first(0)).c_str(),
                    where(d, d.first(1)).c_str(), where(d, d.last(2)).c_str());
    };
    const auto renderBoth = [&](const Plan& plan) { return std::pair{render(brsar, retro, plan, true), render(brsar, retro, plan, false)}; };

    {
        // Loop from 200, the item awarded on 279 (still a loop update), released from 280.
        Plan plan;
        loop(plan, 200, 278);
        plan.roulette[279] = {true, RouletteAward::item};
        loop(plan, 280, 320, false);
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("decide", d);
        check(d.tick(*d.first(2)) == 201 && d.silent(2, 0, cue.start[201]), edition + "loop starts with tick 200's update");
        check(d.first(1) && d.tick(*d.first(1)) == 280, edition + "the loop is left only until the decision");
        for (unsigned t = 202; t < 280; ++t)
            check(!d.silent(0, cue.start[t], cue.start[t + 1]), edition + "loop audible at tick " + std::to_string(t));
        check(d.last(2) && *d.last(2) < cue.start[280] + 32000 * 6 / 5, edition + "decision and tail end within 1.2 s");
    }
    {
        // A one-update roulette: requested and awarded a thunder cloud on 200 alone.
        Plan plan;
        plan.roulette[200] = {true, RouletteAward::thunderCloud};
        loop(plan, 201, 260, false);
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("one-update", d);
        check(d.first(0) && d.tick(*d.first(0)) == 201 && d.first(1) && d.tick(*d.first(1)) == 201,
              edition + "loop and miss both from tick 200's update");
        check(d.silent(2, 0, cue.start[201]) && d.last(2) && *d.last(2) < cue.start[201] + 32000,
              edition + "one-update cue window");
    }
    {
        // Cancelled by a respawn: no award, the loop releases from 241's update.
        Plan plan;
        loop(plan, 200, 240);
        loop(plan, 241, 400, false);
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("cancelled", d);
        check(!d.first(1), edition + "no decision sound on cancellation");
        check(d.last(0) && d.tick(*d.last(0)) >= 242 && *d.last(0) < cue.start[242] + 32000 / 2,
              edition + "release tail under half a second");
        check(!d.silent(0, cue.start[241], cue.start[242]), edition + "loop holds through tick 241's output");
    }
    {
        // Paused on 230 (the race held 231 to 300), resumed on 300, awarded on 320.
        Plan plan;
        loop(plan, 200, 230);
        plan.cues[230] = MenuCue::pause;
        plan.cues[300] = MenuCue::resume;
        loop(plan, 301, 319);
        plan.roulette[320] = {true, RouletteAward::item};
        loop(plan, 321, 400, false);
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("pause", d);
        check(d.silent(2, cue.start[245], cue.start[300]), edition + "silent while paused");
        check(!d.silent(0, cue.start[232], cue.start[236]), edition + "loop fades with the pause");
        check(!d.silent(0, cue.start[303], cue.start[320]), edition + "loop resumes after the pause");
        check(d.first(1) && d.tick(*d.first(1)) == 321, edition + "one decision, after the resume");
    }
    {
        // Quit from the pause with the loop still requested.
        Plan plan;
        loop(plan, 200, 230);
        plan.cues[230] = MenuCue::pause;
        plan.cues[260] = MenuCue::pauseQuit;
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("quit", d);
        check(d.silent(2, cue.start[262], cue.start[ticks + 1]), edition + "quit stops the loop");
    }
    {
        // The next race starts while the loop is requested, then a second roulette runs there.
        Plan plan;
        loop(plan, 200, 230);
        plan.cues[231] = MenuCue::raceIntro;
        loop(plan, 231, 300, false);
        loop(plan, 400, 420);
        plan.roulette[421] = {true, RouletteAward::item};
        loop(plan, 422, 500, false);
        const auto [cue, base] = renderBoth(plan);
        const Diff d{cue, base};
        report("next race", d);
        check(d.silent(2, cue.start[233], cue.start[401]), edition + "a new race stops the loop");
        check(d.first(0, cue.start[233]) && d.tick(*d.first(0, cue.start[233])) == 401, edition + "next roulette");
        check(d.first(1) && d.tick(*d.first(1)) == 422, edition + "next decision");
    }
    {
        // A battle clock from 10.5 s, 17 ms per update: one tone per second from 10 to 1, each on
        // the update its second is reached. Runs that stop submitting just before each crossing
        // isolate the tones.
        const auto clock = [](unsigned tick) { return 10500 - 17 * int(tick - 100); };
        std::map<unsigned, unsigned> crossing;  // second -> tick
        for (unsigned t = 100; t <= 800 && clock(t) >= 0; ++t)
            for (unsigned s = 1; s <= 10; ++s)
                if (clock(t) <= int(s * 1000) && clock(t - 1) > int(s * 1000)) crossing[s] = t;
        check(crossing.size() == 10, edition + "ten crossings in the plan");
        const auto upTo = [&](unsigned last) {
            Plan plan;
            for (unsigned t = 100; t <= last && t <= ticks && clock(t) >= 0; ++t) plan.clock[t] = unsigned(clock(t));
            return render(brsar, retro, plan, true);
        };
        std::map<unsigned, std::vector<std::int16_t>> tones;
        auto before = upTo(crossing.at(10) - 1);
        const Diff none{before, render(brsar, retro, {}, false)};
        check(!none.first(2), edition + "no tone above ten seconds");
        for (unsigned s = 10; s >= 1; --s) {
            const unsigned t = crossing.at(s);
            if (t >= ticks) continue;
            auto after = upTo(s > 1 ? crossing.at(s - 1) - 1 : ticks);
            const Diff d{after, before};
            std::printf("%ssecond %-2u    update %u, %s\n", edition.c_str(), s, t, where(d, d.first(2)).c_str());
            check(d.first(2) && d.tick(*d.first(2)) == t + 1, edition + "tone " + std::to_string(s) + " window");
            auto& tone = tones[s];
            for (auto f = *d.first(2); f < *d.first(2) + 12000 && f < after.pcm.size() / 2; ++f)
                for (unsigned c = 0; c < 2; ++c) tone.push_back(std::int16_t(after.pcm[2 * f + c] - before.pcm[2 * f + c]));
            before = std::move(after);
        }
        if (tones.size() == 10) {
            check(tones[10] == tones[4] && tones[7] == tones[4], edition + "seconds 10 to 4 share one tone");
            check(tones[3] == tones[1] && tones[3] != tones[4], edition + "seconds 3 to 1 share another");
        }
    }
}
}  // namespace

int main(int argc, char** argv) {
    countdownRule();
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        const Bytes brsar((std::istreambuf_iterator<char>(file)), {});
        check(!brsar.empty(), "read sound archive");
        if (!brsar.empty())
            for (const bool retro : {false, true}) mixer(brsar, retro);
    } else if (argc != 1) {
        return 2;
    }
    std::printf(failures ? "%d failures\n" : "PASS\n", failures);
    return failures ? 1 : 0;
}
