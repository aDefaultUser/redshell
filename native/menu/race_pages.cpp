#include "race_pages.hpp"

#include "archive.hpp"
#include "layout_control.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"
#include "prompt/fonts/message.hpp"
#include "race/hud_layout.hpp"
#include "race/hud_renderer.hpp"
#include "series.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace native::menu {
namespace {

namespace lyt = race::layout;
using lyt::Layout;
using lyt::Pane;
using Path = std::filesystem::path;
using grand_prix::Page;

// Buttons and help slide a full display width in ten ticks, two ticks after
// the page opens. Result rows slide in one after another, five ticks apart.
constexpr float slideWidth = 832.f, rowSlide = 812.f;
constexpr int slideTicks = 10, slideStart = 2, rowStart = 1, rowStagger = 5;
// Totals count up one point per tick from this results page age.
constexpr int countStart = 86;
constexpr Color gold{210, 170, 0, 70}, shade{0, 0, 0, 70};
// Time Trial results. The total time shows at the left of the display, where the PAL
// results capture places it, and the laps step down by the spacing of the first three
// lap controls. Digits use the race HUD gradient.
constexpr float totalX = -248.f, lapStep = 40.f;
constexpr std::array<Color, 4> palDigits{{{232, 212, 0, 255}, {232, 212, 0, 255}, {255, 255, 40, 255}, {255, 255, 80, 255}}};
constexpr std::array<Color, 4> retroDigits{
    {{255, 255, 255, 253}, {255, 255, 255, 253}, {235, 235, 235, 253}, {235, 235, 235, 253}}};
// Rows of the record list before its best lap row.
constexpr unsigned palRecords = 5, retroRecords = 10;

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

std::u16string widen(std::string_view text) { return {text.begin(), text.end()}; }

struct Resources {
    std::map<std::string, Bytes, std::less<>> files;
    std::map<std::string, Font, std::less<>> fonts;

    void mount(const Path& archive) {
        for (auto& [name, bytes] : loadArchive(archive)) {
            auto path = std::string_view(name);
            if (path.starts_with("./")) path.remove_prefix(2);
            files.insert_or_assign(lower(path), std::move(bytes));
        }
    }
    const Bytes& at(std::string_view name) const {
        const auto found = files.find(lower(name));
        if (found == files.end()) throw std::out_of_range("Missing race page resource " + std::string(name));
        return found->second;
    }
};

std::string_view iconName(unsigned driver) {
    static constexpr const char* names[] = {
        "mario", "baby_peach", "waluigi", "koopa", "baby_daisy", "karon", "baby_mario", "luigi",
        "kinopio", "donky", "yoshi", "wario", "baby_luigi", "kinopico", "noko", "daisy",
        "peach", "catherine", "didy", "teresa", "koopa_jr", "hone_koopa", "funky", "roseta"};
    return driver < std::size(names) ? names[driver] : "hatena";
}

std::u16string clock(unsigned ms) {
    char text[16];
    std::snprintf(text, sizeof text, "%02u:%02u.%03u", std::min(ms / 60000, 99u), ms / 1000 % 60, ms % 1000);
    return widen(text);
}

void hide(Layout& state, std::string_view pane) { state.pane(pane).flags &= ~1; }

}  // namespace

struct RacePages::Impl {
    bool retro;
    Resources files;
    race::HudRenderer renderer;
    std::vector<Quad> quads;
    Control pad, window;
    std::vector<Control> pauseButtons, confirmButtons, choiceButtons, lastButtons, rows;
    std::array<std::u16string, 2> pauseText, confirmText, lastText;
    std::array<std::u16string, 3> choiceText;
    std::array<std::u16string, grand_prix::fieldSize> places;
    std::u16string point, points;
    std::array<std::u16string, 24> names;
    // Time Trials.
    std::vector<Control> afterButtons, recordRows, lapTimes;
    std::optional<Control> totalTime, newRecord;
    std::array<std::u16string, trial_results::rowCount> afterText;
    std::u16string newRecordText, bestLapText, emptyTime;
    // Time Trial pause, the menus over a staff ghost and over a replay, and the question
    // of the staff ghost's end dialog.
    std::vector<Control> trialPauseButtons, watchButtons, replayButtons;
    std::vector<std::u16string> trialPauseText, watchText, replayText, endText;
    std::u16string courseQuestion;

    static Resources load(const Path& filesDir, const Path& mod) {
        Resources r;
        if (mod.empty()) {
            r.mount(filesDir / "Scene/UI/Race.szs");
            r.mount(filesDir / "Scene/UI/Race_E.szs");
        } else {
            r.mount(mod / "UI/Race.szs");
            r.mount(mod / "UI/Race_U.szs");
            r.mount(mod / "Assets/RaceAssets.szs");
        }
        const auto fonts = loadArchive(mod.empty() ? filesDir / "Scene/UI/Font.szs" : mod / "UI/Font.szs");
        for (const auto* name : {"tt_kart_font_rodan_ntlg_pro_b.brfnt", "kart_kanji_font.brfnt"}) {
            const auto found = fonts.find(name);
            if (found == fonts.end()) throw std::runtime_error("Missing race font " + std::string(name));
            r.fonts.emplace(name, readFont(found->second));
        }
        return r;
    }

    std::u16string message(std::uint32_t id, std::string_view bank = "message/Race.bmg") const {
        return readMessage(files.at(bank), id);
    }

    Impl(const Path& filesDir, const Path& mod)
        : retro(!mod.empty()),
          files(load(filesDir, mod)),
          pad(files, "game_image", retro ? "PadInfoCore" : "PadInfoDolphin", retro ? "PadInfoCore" : "PadInfoDolphin"),
          window(files, "message_window", "MessageWindowHalf", "MessageWindowHalf") {
        for (auto variant : {"ButtonContinue", "ButtonQuit"}) pauseButtons.emplace_back(files, "button", "PauseMenuGrandPrix", variant);
        for (auto variant : {"ButtonConfirmContinue", "ButtonConfirmQuit"})
            confirmButtons.emplace_back(files, "button", "ConfirmMenuExit", variant);
        for (auto variant : {"ButtonNext", "ButtonReplay", "ButtonQuit"})
            choiceButtons.emplace_back(files, "button", "AfterMenuGrandPrix3", variant);
        for (auto variant : {"ButtonNext", "ButtonReplay"}) lastButtons.emplace_back(files, "button", "AfterMenuGrandPrix2", variant);
        for (unsigned i = 0; i < grand_prix::fieldSize; ++i)
            rows.emplace_back(files, "result", "ResultGP", "rank" + std::to_string(i + 1));
        pauseText = {message(0x3eb), message(0x3ec)};
        confirmText = {message(0x3ea), message(0x3e9)};
        choiceText = {message(0x3f1), message(0x3f4), message(0x3ec)};
        lastText = {message(0x3f2), message(0x3f4)};
        for (unsigned i = 0; i < places.size(); ++i) places[i] = message(0x515 + i);
        point = message(0x524);
        points = message(0x525);
        for (unsigned i = 0; i < names.size(); ++i) names[i] = message(0x2328 + i, "message/Common.bmg");
        // The help labels and the question do not change between frames.
        auto& help = pad.base;
        help.pane("accel").text = message(0x5de);
        help.pane("brake").text = message(0x5e0);
        help.pane("handle").text = message(0x5dd);
        help.pane("item").text = message(0x5dc);
        window.base.pane("text").text = message(0x44d);
        for (auto variant : {"ButtonRestart", "ButtonChangeCourse", "ButtonChangeCharacter", "ButtonReplay", "ButtonRanking",
                             "ButtonQuit"})
            afterButtons.emplace_back(files, "button", "AfterMenuTimeAttack", variant);
        afterText = {message(0x3f3), message(0x3ed), message(0x3ee), message(0x3f4), message(0x3f7), message(0x3ec)};
        for (unsigned i = 0; i < 12; ++i) recordRows.emplace_back(files, "result", "ResultTA", "rank" + std::to_string(i + 1));
        totalTime.emplace(files, "game_image", "time_number", "CtrlRaceTime");
        lapTimes.emplace_back(files, "game_image", "time_number", "CtrlRaceTimeLap1");
        newRecord.emplace(files, "game_image", "newrecord", "NewRecord");
        newRecordText = message(0x4bb);
        bestLapText = message(0x4bd);
        emptyTime = message(0x579);
        for (auto variant : {"ButtonContinue", "ButtonRestart", "ButtonChangeCourse", "ButtonChangeCharacter", "ButtonQuit"})
            trialPauseButtons.emplace_back(files, "button", "PauseMenuTimeAttack", variant);
        trialPauseText = {message(0x3eb), message(0x3f3), message(0x3ed), message(0x3ee), message(0x3ec)};
        for (auto variant : {"ButtonContinue", "ButtonRestart", "ButtonBattleGhost", "ButtonQuit"})
            watchButtons.emplace_back(files, "button", "PauseMenuGhostWatch", variant);
        watchText = {message(0x404), message(0x406), message(0x3fe), message(0x405)};
        for (auto variant : {"ButtonContinueReplay", "ButtonRestartReplay", "ButtonQuitReplay"})
            replayButtons.emplace_back(files, "button", "PauseMenuReplayTA", variant);
        replayText = {message(0x3f5), message(0x3f6), message(0x3fd)};
        // Both editions ask Yes or No here, unlike the Retro Rewind Grand Prix quit dialog.
        courseQuestion = message(0x45e);
        endText = {message(0x454), message(0x455)};
    }

    template <class Frame>
    float slide(const Frame& s, float f, int delay, int last) const {
        constexpr bool canReturn = requires { s.backward; };
        bool backward = false;
        if constexpr (canReturn) backward = s.backward;
        if (s.leave >= 0) {
            const int start = backward ? last - delay : delay;
            const float t = std::clamp(float(s.leave) + f - float(start), 0.f, float(slideTicks)) / slideTicks;
            return (backward ? slideWidth : -slideWidth) * t;
        }
        const float t = std::clamp(float(s.age) + f - float(slideStart + delay), 0.f, float(slideTicks)) / slideTicks;
        return slideWidth * (1 - t);
    }

    void button(Emitter& emit, const Control& control, const grand_prix::Button& b, bool focus,
                const std::u16string& text, float dx, float f) const {
        Layout state = control.base;
        state.pane("text").text = text;
        state.pane("text_light_01").text = text;
        for (auto& m : state.materials) {
            if (m.name == "color_base") m.registers[0] = m.registers[1] = focus && !retro ? gold : shade;
            if (m.name == "fuchi_pattern") {
                m.registers[0] = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
                m.registers[1] = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
            }
        }
        control.animate(state, "Loop", "Loop", float(b.loop) + f);
        using State = grand_prix::Hover::State;
        switch (b.hover.state) {
            case State::free: control.animate(state, "Select", "Free", 0); break;
            case State::selecting: control.animate(state, "Select", "FreeToSelect", b.hover.frame + f); break;
            case State::selected: control.animate(state, "Select", "Select", b.hover.frame); break;
            case State::releasing: control.animate(state, "Select", "SelectToFree", b.hover.frame + f); break;
        }
        if (b.selectIn >= 0 && b.selectIn <= 30)
            control.animate(state, "SelectIn", "SelectIn", float(b.selectIn) + f);
        else if (focus)
            control.animate(state, "SelectIn", "SelectStop", 0);
        if (b.ok >= 0 && b.ok <= 30)
            control.animate(state, "OK", "OK", float(b.ok) + f);
        else
            control.animate(state, "OK", "OKStop", 0);
        control.place(state, dx);
        emit.layout(state, control.images);
    }

    template <std::size_t N>
    void buttons(Emitter& emit, const grand_prix::Frame& s, float f, const std::vector<Control>& controls,
                 const std::array<std::u16string, N>& text, std::array<int, 3> delays, int last) const {
        for (unsigned i = 0; i < controls.size(); ++i) {
            const float dx = slide(s, f, delays[i], last);
            if (std::abs(dx) < slideWidth) button(emit, controls[i], s.states[i], s.focus == int(i), text[i], dx, f);
        }
    }

    static float rowOffset(const grand_prix::Frame& s, float f, unsigned k) {
        const float start = float(rowStart + rowStagger * int(k));
        if (s.leave >= 0) return -rowSlide * std::clamp(float(s.leave) + f - start, 0.f, float(slideTicks)) / slideTicks;
        return rowSlide * (1 - std::clamp(float(s.age) + f - start, 0.f, float(slideTicks)) / slideTicks);
    }

    void table(Emitter& emit, const grand_prix::Frame& s, float f, const grand_prix::Flow& flow,
               const std::array<unsigned, grand_prix::fieldSize>& drivers) const {
        const bool totals = s.page == Page::totals;
        const bool teams = flow.cupState().plan().teams;
        const bool battle = flow.cupState().plan().battle;
        const auto& result = flow.result();
        for (unsigned k = 0; k < rows.size(); ++k) {
            const float dx = rowOffset(s, f, k);
            if (std::abs(dx) >= rowSlide) continue;
            const auto& standing = totals ? *std::find_if(result.begin(), result.end(), [&](const auto& r) {
                return r.racer == flow.order()[k];
            }) : result[k];
            const bool human = standing.racer == 0;
            const auto& control = rows[k];
            Layout state = control.base;
            control.animate(state, "Select", human ? "selectOn" : "selectOff", 0);
            control.animate(state, "Player", human ? "1P" : "Other", 0);
            const unsigned driver = drivers[standing.racer];
            state.pane("position").text = places[k];
            state.pane("player_name").text = human ? u"Player" : driver < names.size() ? names[driver] : u"";
            if (teams)
                state.pane("player_name").text.insert(0, series::team(standing.racer) ? battle ? u"Blue  " : u"B  "
                                                         : battle                         ? u"Red  "
                                                                                          : u"A  ");
            // Without teams a battle is won by the entrants' round wins, listed on the totals.
            if (battle && totals && !teams) state.pane("player_name").text += battleWins(flow, standing.racer);
            state.pane("time").text = clock(standing.timeMs);
            state.pane("get_point").text = u"+" + widen(std::to_string(standing.points));
            unsigned total = standing.total;
            if (!totals) total = standing.previous + std::min<unsigned>(standing.points, std::max(0, s.age - countStart + 1));
            state.pane("total_score").text = widen(std::to_string(total));
            state.pane("total_point").text = total == 1 ? point : points;
            // PAL lists race times on the results page, Retro Rewind names. Battles have no times.
            if (totals || retro || battle)
                hide(state, "time");
            else
                hide(state, "player_name");
            if (totals) hide(state, "get_point");
            if (!(retro && human)) hide(state, "handle_text");
            const auto icon = "result/timg/tt_" + std::string(iconName(driver)) + "_64x64.tpl";
            emit.images = {{"chara_icon", icon}, {"chara_icon_sha", icon}};
            control.place(state, dx);
            emit.layout(state, control.images);
            emit.images.clear();
        }
    }

    // A battle side's round wins after its name, and the side that won the battle.
    static std::u16string battleWins(const grand_prix::Flow& flow, unsigned side) {
        const unsigned wins = flow.cupState().wins()[side];
        std::string text = "  " + std::to_string(wins) + (wins == 1 ? " win" : " wins");
        if (flow.cupState().champion() == int(side)) text += "  Winner";
        return widen(text);
    }

    // The quit question window, with its own text when given.
    void question(Emitter& emit, float dx, const std::u16string* text) const {
        if (std::abs(dx) >= slideWidth) return;
        Layout box = window.base;
        if (text) box.pane("text").text = *text;
        window.place(box, dx);
        // The window pane is not drawn. Its checker shows the race through
        // its dark squares instead.
        emit.images["check"] = window.images + "tt_pattern_chek_alpha_nasi_32x32.tpl#alpha";
        for (auto& m : box.materials)
            if (m.name == "check") m.registers[0][3] = 100, m.registers[1][3] = 150;
        emit.layout(box, window.images);
        emit.images.clear();
    }

    // A column of buttons, each two ticks behind the one above.
    template <class Text>
    void column(Emitter& emit, const trial_results::Frame& s, float f, const std::vector<Control>& controls,
                const Text& text) const {
        const int last = 2 * (int(controls.size()) - 1);
        for (unsigned i = 0; i < controls.size(); ++i) {
            const float dx = slide(s, f, 2 * int(i), last);
            if (std::abs(dx) < slideWidth) button(emit, controls[i], s.states[i], s.focus == int(i), text[i], dx, f);
        }
    }

    // VS team totals in the first two result rows, the player's team highlighted. Equal
    // totals share a place. Each row shows the icon of the team's highest scorer.
    void teamTable(Emitter& emit, const grand_prix::Frame& s, float f, const grand_prix::Flow& flow,
                   const std::array<unsigned, grand_prix::fieldSize>& drivers) const {
        series::Points totals{};
        for (const auto& standing : flow.result()) totals[standing.racer] = standing.total;
        // Battle teams rank by round wins, which decide the battle, then by points.
        const bool battle = flow.cupState().plan().battle;
        const auto& wins = flow.cupState().wins();
        const auto order = series::teamStandings(totals, battle ? std::array{wins[0], wins[1]} : std::array{0u, 0u});
        for (unsigned k = 0; k < order.size(); ++k) {
            const float dx = rowOffset(s, f, k);
            if (std::abs(dx) >= rowSlide) continue;
            const auto& team = order[k];
            unsigned leader = team.team;
            for (unsigned racer = 0; racer < totals.size(); ++racer)
                if (series::team(racer) == team.team && totals[racer] > totals[leader]) leader = racer;
            const bool own = team.team == series::team(0);
            const auto& control = rows[k];
            Layout state = control.base;
            control.animate(state, "Select", own ? "selectOn" : "selectOff", 0);
            control.animate(state, "Player", own ? "1P" : "Other", 0);
            state.pane("position").text = places[team.place];
            state.pane("player_name").text = team.team ? battle ? u"Blue Team" : u"Team B"
                                             : battle    ? u"Red Team"
                                                         : u"Team A";
            if (battle) state.pane("player_name").text += battleWins(flow, team.team);
            state.pane("total_score").text = widen(std::to_string(team.total));
            state.pane("total_point").text = team.total == 1 ? point : points;
            for (auto pane : {"time", "get_point", "handle_text"}) hide(state, pane);
            const auto icon = "result/timg/tt_" + std::string(iconName(drivers[leader])) + "_64x64.tpl";
            emit.images = {{"chara_icon", icon}, {"chara_icon_sha", icon}};
            control.place(state, dx);
            emit.layout(state, control.images);
            emit.images.clear();
        }
    }

    void fade(unsigned alpha) {
        if (!alpha) return;
        Quad& q = quads.emplace_back();
        q.image = "result/timg/ht_squareWhite_00.tpl";
        q.low = q.high = {0, 0, 0, 255};
        q.vertices = {{{-1, 1, 0, 0}, {1, 1, 1, 0}, {1, -1, 1, 1}, {-1, -1, 0, 1}}};
        for (auto& v : q.vertices) v.tint = {255, 255, 255, int(alpha)};
    }

    void draw(const grand_prix::Flow& flow, const std::array<unsigned, grand_prix::fieldSize>& drivers, float fraction) {
        quads.clear();
        const auto& s = flow.displayed();
        const auto& next = flow.upcoming();
        const float f = next.page == s.page ? fraction : 0.f;
        Emitter emit(files.fonts.at("kart_kanji_font.brfnt"), quads);
        switch (s.page) {
            case Page::pause: {
                const float dx = slide(s, f, 0, 2);
                if (std::abs(dx) < slideWidth) {
                    Layout help = pad.base;
                    pad.place(help, dx);
                    emit.layout(help, pad.images);
                }
                buttons(emit, s, f, pauseButtons, pauseText, {0, 2, 0}, 2);
                break;
            }
            case Page::confirm:
                question(emit, slide(s, f, 0, 4), nullptr);
                buttons(emit, s, f, confirmButtons, confirmText, {2, 4, 0}, 4);
                break;
            case Page::results:
            case Page::totals: table(emit, s, f, flow, drivers); break;
            case Page::teams: teamTable(emit, s, f, flow, drivers); break;
            case Page::choice:
                if (s.lastRace)
                    buttons(emit, s, f, lastButtons, lastText, {0, 2, 0}, 2);
                else
                    buttons(emit, s, f, choiceButtons, choiceText, {0, 2, 4}, 4);
                break;
            case Page::none: break;
        }
        fade(unsigned(std::lround(std::lerp(float(s.fade), float(next.fade), fraction))));
        submit();
    }

    void submit() {
        for (const auto& q : quads) {
            if (renderer.hasImage(q.image)) continue;
            if (q.image.starts_with("font/")) {
                const auto hash = q.image.find('#');
                const auto& font = files.fonts.at(q.image.substr(5, hash - 5));
                renderer.setImage(q.image, font.sheets.at(std::stoul(q.image.substr(hash + 1))));
            } else if (q.image.ends_with("#alpha")) {
                auto image = decodeTpl(files.at(q.image.substr(0, q.image.size() - 6)));
                for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
                    image.rgba[i + 3] = image.rgba[i];
                    image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = 255;
                }
                renderer.setImage(q.image, image);
            } else {
                renderer.setImage(q.image, decodeTpl(files.at(q.image)));
            }
        }
        renderer.draw(quads);
    }

    // A time in the race digit layout at a layout position, with another label image.
    void timeRow(Emitter& emit, const Control& control, unsigned ms, float x, float y, const std::string& label) const {
        Layout state = control.base;
        control.animate(state, "eAFColor", "normal", 0);
        static constexpr const char* groups[]{"eAFMin0",      "eAFMin1",      "eAFSec0",     "eAFSec1",
                                              "eAFMilliSec0", "eAFMilliSec1", "eAFMilliSec2"};
        const unsigned minutes = std::min(ms / 60000, 99u), seconds = ms / 1000 % 60, milli = ms % 1000;
        const std::array<unsigned, 7> digits{minutes / 10, minutes % 10,     seconds / 10, seconds % 10,
                                             milli / 100,  milli / 10 % 10, milli % 10};
        for (unsigned i = 0; i < digits.size(); ++i)
            control.animate(state, groups[i], "texture_pattern_0_9_" + std::to_string(i), float(digits[i]));
        for (auto& p : state.panes)
            if (p.kind == Pane::Kind::picture) p.colors = retro ? retroDigits : palDigits;
        control.placeAt(state, x, y);
        if (!label.empty()) emit.images["set_p"] = label;
        emit.layout(state, control.images);
        emit.images.clear();
    }

    void trialResults(Emitter& emit, const trial_results::Summary& sum, const trial_results::Frame& s, float f) const {
        const auto& total = *totalTime;
        timeRow(emit, total, sum.ms, totalX, total.placement.position[1], "");
        const auto& lap = lapTimes.front();
        for (unsigned k = 0; k < sum.lapsMs.size(); ++k) {
            const auto label = "game_image/timg/tt_lap_E_" + std::string(k ? "lap" : "Lap") + std::to_string(k + 1) + ".tpl";
            if (!files.files.contains(lower(label))) continue;
            timeRow(emit, lap, sum.lapsMs[k], lap.placement.position[0], lap.placement.position[1] - lapStep * float(k),
                    label);
        }
        // NEW RECORD shows through its fade in.
        const float age = float(s.age) + f;
        if (sum.newRecord && age <= newRecord->animations.at("Fade/Fadein").frames) {
            Layout state = newRecord->base;
            newRecord->animate(state, "Fade", "Fadein", age);
            for (auto* name : {"text_00", "text_light"}) state.pane(name).text = newRecordText;
            newRecord->place(state, 0);
            emit.layout(state, newRecord->images);
        }
    }

    // The fastest attempts of the session, then its best lap. Rows of this attempt are lit.
    void trialRecords(Emitter& emit, const trial_results::Summary& sum, const trial_results::Frame& s, float f) const {
        const unsigned count = retro ? retroRecords : palRecords;
        for (unsigned k = 0; k <= count; ++k) {
            const float start = float(rowStart + rowStagger * int(k));
            float dx;
            if (s.leave >= 0)
                dx = -rowSlide * std::clamp(float(s.leave) + f - start, 0.f, float(slideTicks)) / slideTicks;
            else
                dx = rowSlide * (1 - std::clamp(float(s.age) + f - start, 0.f, float(slideTicks)) / slideTicks);
            if (std::abs(dx) >= rowSlide) continue;
            const bool lapRow = k == count;
            const auto& times = sum.records.times;
            const trial_results::Entry* entry = lapRow ? (sum.records.bestLap ? &*sum.records.bestLap : nullptr)
                                                       : k < times.size() ? &times[k] : nullptr;
            const bool current = entry && entry->attempt == sum.attempt;
            const auto& control = recordRows[k];
            Layout state = control.base;
            control.animate(state, "Select", current ? "selectOn" : "selectOff", 0);
            control.animate(state, "Player", current ? "1P" : "Other", 0);
            state.pane("position").text = lapRow ? bestLapText : places[k];
            state.pane("time").text = entry ? clock(entry->ms) : emptyTime;
            state.pane("player_name").text = entry ? vehicleName(entry->vehicle) : u"";
            for (auto* pane : {"get_point", "total_score", "total_point"}) hide(state, pane);
            if (!(retro && entry)) hide(state, "handle_text");
            if (entry) {
                const auto icon = "result/timg/tt_" + std::string(iconName(entry->driver)) + "_64x64.tpl";
                emit.images = {{"chara_icon", icon}, {"chara_icon_sha", icon}};
            } else {
                hide(state, "chara_icon_null");
            }
            control.place(state, dx);
            emit.layout(state, control.images);
            emit.images.clear();
        }
    }

    std::u16string vehicleName(unsigned vehicle) const {
        if (vehicle >= 36) return {};
        return message(vehicle < 18 ? 0x238c + vehicle : 0x23be + vehicle - 18, "message/Common.bmg");
    }

    void draw(const trial_results::Flow& flow, const trial_results::Summary& summary, float fraction) {
        quads.clear();
        const auto& s = flow.displayed();
        const auto& next = flow.upcoming();
        const float f = next.page == s.page ? fraction : 0.f;
        Emitter emit(files.fonts.at("kart_kanji_font.brfnt"), quads);
        using trial_results::Page;
        switch (s.page) {
            case Page::results: trialResults(emit, summary, s, f); break;
            case Page::records: trialRecords(emit, summary, s, f); break;
            case Page::choice: column(emit, s, f, afterButtons, afterText); break;
            case Page::pause: column(emit, s, f, trialPauseButtons, trialPauseText); break;
            case Page::watch: column(emit, s, f, watchButtons, watchText); break;
            case Page::replay: column(emit, s, f, replayButtons, replayText); break;
            case Page::confirm:
                question(emit, slide(s, f, 0, 4), &courseQuestion);
                for (unsigned i = 0; i < confirmButtons.size(); ++i) {
                    const float dx = slide(s, f, 2 + 2 * int(i), 4);
                    if (std::abs(dx) < slideWidth)
                        button(emit, confirmButtons[i], s.states[i], s.focus == int(i), endText[i], dx, f);
                }
                break;
            case Page::none: break;
        }
        fade(unsigned(std::lround(std::lerp(float(s.fade), float(next.fade), fraction))));
        submit();
    }
};

RacePages::RacePages(const Path& files, const Path& mod) : impl(std::make_unique<Impl>(files, mod)) {}
RacePages::~RacePages() = default;

void RacePages::draw(const grand_prix::Flow& flow, const std::array<unsigned, grand_prix::fieldSize>& drivers,
                     float fraction) {
    impl->draw(flow, drivers, fraction);
}

void RacePages::draw(const trial_results::Flow& flow, const trial_results::Summary& summary, float fraction) {
    impl->draw(flow, summary, fraction);
}

}  // namespace native::menu
