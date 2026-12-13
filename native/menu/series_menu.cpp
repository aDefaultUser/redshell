#include "series_menu.hpp"

#include "layout_control.hpp"
#include "menu_movie.hpp"
#include "menu_navigation_detail.hpp"
#include "series.hpp"
#include "top_footer.hpp"

#include <algorithm>
#include <optional>
#include <string>

namespace native::menu {
namespace {

using namespace navigation_detail;
namespace lyt = race::layout;
using grand_prix::Hover;

// Check Teams and the stage pages. Layout units: 832 by 456 with the origin at the centre and
// y up. The rows stay inside the area both editions leave between the header and the Back control.
constexpr float barLeft = -270, barRight = 270, barHeight = 28, rowStep = 34, firstRow = 134;
constexpr float labelX = -250, labelWidth = 150, valueX = 70, valueWidth = 320, arrowGap = 16;
constexpr float footerGap = 8, footerWidth = barRight - labelX;
constexpr Color barColor{0, 0, 0, 190}, focusColor{30, 110, 200, 230}, textColor{255, 255, 255, 255},
    dimColor{200, 200, 200, 255}, redColor{170, 30, 30, 220}, blueColor{30, 60, 170, 220};
constexpr int fadeTicks = 10;

constexpr std::string_view movieImage = "movie/series";
constexpr std::uint32_t textureTransform = 0x524c5453;  // RLTS: texture translation, rotation, scale
// The rim colors the game sets on each edition's buttons (as on the class and race pages).
constexpr Color palRim{255, 255, 0, 255}, palRimDark{210, 170, 0, 255}, retroRim{255, 255, 255, 253},
    retroRimDark{205, 205, 205, 253};
// The OK button's face on PAL when focused, and otherwise (race pages).
constexpr Color okGold{210, 170, 0, 70}, okShade{0, 0, 0, 70};

std::u16string widen(std::string_view text) { return {text.begin(), text.end()}; }

void rect(DrawList& out, float left, float top, float right, float bottom, Color color, int alpha) {
    const Pane root{0, 0};
    auto& q = out.emplace_back();
    q.paint = Paint::solid;
    q.multiply = color;
    q.multiply[3] = color[3] * alpha / 255;
    q.vertices = {root.project(left, top, 0, 0), root.project(right, top, 1, 0), root.project(right, bottom, 1, 1),
                  root.project(left, bottom, 0, 1)};
}

int opacity(int age, int leave) {
    if (leave >= 0) return 255 * std::max(0, fadeTicks - leave) / fadeTicks;
    return 255 * std::clamp(age, 0, fadeTicks) / fadeTicks;
}
int opacity(const port::series::Page& flow) { return opacity(flow.age, flow.leave); }

float rowTop(int row) { return firstRow - rowStep * float(row); }

// Animation clocks of one control. Hover, label pulse and flash follow the Grand Prix buttons;
// the rim loop rests at frame 30 and runs only while the control is raised (the class page).
// A radio option also has its committed choice.
struct Clock {
    static constexpr unsigned restingRim = 30;
    grand_prix::Button button{{}, -1, -1, restingRim};
    bool chosen{};
    int choice = -1;  // Ticks since the choice changed

    // A page entered, or drawn without its previous tick, shows its focus and choices at rest.
    void settle(bool focus, bool on, int age) {
        *this = {};
        chosen = on;
        if (focus) {
            button.hover = {Hover::State::selected, float((age + 1) % 92)};
            button.loop = unsigned(age) % 199;
        }
    }
    void advance(bool focus) {
        const auto before = button.hover.state;
        button.hover.advance(focus, 6.f, 100.f, 92.f);
        if (button.hover.state == Hover::State::free)
            button.loop = restingRim;
        else if (before != Hover::State::free)
            button.loop = (button.loop + 1) % 199;
        if (button.selectIn >= 0) ++button.selectIn;
        if (button.ok >= 0) ++button.ok;
        if (choice >= 0) ++choice;
    }
};

void play(const Control& control, lyt::Layout& state, std::string_view group, std::string_view name, float frame) {
    if (control.animations.contains(std::string(group) + "/" + std::string(name)))
        control.animate(state, group, name, frame);
}

// The control's layout at its clock, with every caption set to the label.
lyt::Layout pose(const Control& control, const Clock& clock, std::u16string_view label) {
    lyt::Layout state = control.base;
    for (auto& pane : state.panes)
        if (pane.kind == lyt::Pane::Kind::text) pane.text = label;
    const auto& b = clock.button;
    play(control, state, "Loop", "Loop", float(b.loop));
    // The layout library keeps no texture transforms, so the loop's rim scroll or turn moves the
    // rim panes' coordinates instead, turning about the texture's centre.
    if (const auto loop = control.animations.find("Loop/Loop"); loop != control.animations.end())
        for (const auto& target : loop->second.targets) {
            if (!target.material || target.type != textureTransform || target.channel > 2) continue;
            const float value = target.curve.at(float(b.loop));
            const auto [sine, cosine] = lyt::sinCos(target.channel == 2 ? value : 0.f);
            for (auto& pane : state.panes) {
                if (pane.material < 0 || state.materials[unsigned(pane.material)].name != target.name) continue;
                for (auto& [u, v] : pane.uv) {
                    if (target.channel < 2) {
                        (target.channel ? v : u) += value;
                        continue;
                    }
                    const float x = u - .5f, y = v - .5f;
                    u = x * cosine - y * sine + .5f;
                    v = x * sine + y * cosine + .5f;
                }
            }
        }
    switch (b.hover.state) {
        // Free holds its first frame, as on the race pages: its later keys move the captions.
        case Hover::State::free: play(control, state, "Select", "Free", 0); break;
        case Hover::State::selecting: play(control, state, "Select", "FreeToSelect", b.hover.frame); break;
        case Hover::State::selected: play(control, state, "Select", "Select", b.hover.frame); break;
        case Hover::State::releasing: play(control, state, "Select", "SelectToFree", b.hover.frame); break;
    }
    // Every control rests in SelectStop, which on OK also colors the caption (PAL f1130).
    if (b.selectIn >= 0 && b.selectIn <= 30)
        play(control, state, "SelectIn", "SelectIn", float(b.selectIn));
    else
        play(control, state, "SelectIn", "SelectStop", 0);
    if (b.ok >= 0 && b.ok <= 30)
        play(control, state, "OK", "OK", float(b.ok));
    else
        play(control, state, "OK", "OKStop", 0);
    // The control plays ChoiceOnToOff as ChoiceOffToOn backwards.
    if (const auto change = control.animations.find("Choice/ChoiceOffToOn"); change != control.animations.end()) {
        const float length = change->second.frames, age = float(clock.choice);
        if (clock.choice >= 0 && age < length)
            lyt::apply(change->second, clock.chosen ? age : length - age, state);
        else
            play(control, state, "Choice", clock.chosen ? "ChoiceOn" : "ChoiceOff", 0);
    }
    play(control, state, "Slide", "Show", 0);
    return state;
}

// Emits the posed layout with its root at (x, y) in display units, z above its parent control's.
// Buttons take the edition's rim color; the count's arrows keep their layout's.
void emit(Emitter& out, const Control& control, lyt::Layout state, float x, float y, bool retro, float z = 0,
          bool rim = true) {
    auto& root = state.panes.front();
    root.translate = {x, y, z + control.placement.position[2]};
    root.scale = {root.scale[0] * control.placement.scale[0], root.scale[1] * control.placement.scale[1]};
    for (auto& m : state.materials)
        if (rim && m.name == "fuchi_pattern") {
            m.registers[0] = retro ? retroRim : palRim;
            m.registers[1] = retro ? retroRimDark : palRimDark;
        }
    out.layout(state, control.images);
}

// Controls enter from the right one delay step after another, ten ticks each, and leave to the
// left, or to the right in reverse order on Back. Not measured on these pages; the class page's
// timing.
float slide(const PageFrame& frame, float delay, float last) {
    const auto progress = [](float n) { return std::clamp(n, 0.f, 10.f) * .1f; };
    if (frame.sinceLeave >= 0)
        return frame.backward ? 608 * progress(float(frame.sinceLeave) + 1 - last + delay)
                              : -608 * progress(float(frame.sinceLeave) + 1 - delay);
    const float hold = 1 + (frame.enteringBackward ? last - delay : delay);
    return (frame.enteringBackward ? -608.f : 608.f) * (1 - progress(float(std::min(frame.tick, 100u)) - hold));
}

// The help caption fades in with the title and out as the page leaves (the modes page's fade).
int helpAlpha(const PageFrame& frame) {
    int age = std::max(0, (frame.enteringBackward ? 15 : 10) - int(std::min(frame.tick, 15u)));
    if (frame.sinceLeave >= 0) age = std::max(0, std::min(frame.sinceLeave, 14) + (frame.backward ? -3 : 2));
    return 255 * std::max(0, 100 - age * age) / 100;
}

TopFooter::MessageIds ids(std::initializer_list<unsigned> list) {
    TopFooter::MessageIds result{};
    std::copy(list.begin(), list.end(), result.begin());
    return result;
}

// The select page: the two games' movie buttons and the Rules icon.
struct SelectPage {
    std::array<Control, 2> games;
    Control rules;
    std::array<std::u16string, 2> labels;
    std::u16string rulesLabel;
    TopFooter help;
    MoviePage movie;

    struct State {
        int age = -1, focus{};
        std::array<Clock, 3> clocks;
    };
    mutable State state;

    void advance(const port::series::SelectFlow& flow) const {
        auto& s = state;
        if (flow.age == s.age) return;
        if (!flow.age || flow.age != s.age + 1) {
            for (int i = 0; i < 3; ++i) s.clocks[i].settle(i == flow.focus, false, flow.age);
        } else {
            for (int i = 0; i < 3; ++i) s.clocks[i].advance(i == flow.focus);
            if (flow.focus != s.focus) s.clocks[flow.focus].button.selectIn = 0;
            if (flow.leave == 0 && !flow.backward) s.clocks[flow.focus].button.ok = 0;
        }
        s.age = flow.age;
        s.focus = flow.focus;
    }
};

// A rules page: a base per radio row and the count row, the radio options, the count's arrows,
// value and text, and OK. Help captions by row, then the option under the cursor.
struct RulesPage {
    std::vector<Control> bases;
    std::vector<std::vector<Control>> options;
    Control left, right, value, number, ok;
    std::vector<std::u16string> labels;
    std::vector<std::vector<std::u16string>> names;
    std::u16string count, okLabel;
    std::vector<TopFooter> help;
    std::span<const unsigned> counts;

    struct State {
        int age = -1, focus{};
        unsigned cursor{}, count{};
        std::vector<unsigned> chosen;
        std::vector<Clock> rows;  // the bases, then OK
        std::vector<std::vector<Clock>> options;
        std::array<Clock, 2> arrows;
    };
    mutable State state;

    template <class Flow>
    void advance(const Flow& flow, unsigned count) const {
        auto& s = state;
        if (flow.age == s.age) return;
        const unsigned radios = unsigned(Flow::countRow);
        const auto cursorOn = [&](unsigned row, unsigned i) { return int(row) == flow.focus && i == flow.cursor; };
        if (!flow.age || flow.age != s.age + 1) {
            s.rows.assign(unsigned(Flow::okRow) + 1, {});
            for (unsigned r = 0; r < s.rows.size(); ++r) s.rows[r].settle(int(r) == flow.focus, false, flow.age);
            s.options.assign(radios, {});
            s.chosen.assign(radios, 0);
            for (unsigned r = 0; r < radios; ++r) {
                s.options[r].resize(flow.options(int(r)));
                s.chosen[r] = flow.chosen(int(r));
                for (unsigned i = 0; i < s.options[r].size(); ++i)
                    s.options[r][i].settle(cursorOn(r, i), i == s.chosen[r], flow.age);
            }
            s.arrows = {};
        } else {
            for (unsigned r = 0; r < s.rows.size(); ++r) s.rows[r].advance(int(r) == flow.focus);
            for (unsigned r = 0; r < radios; ++r)
                for (unsigned i = 0; i < s.options[r].size(); ++i) s.options[r][i].advance(cursorOn(r, i));
            for (auto& arrow : s.arrows) arrow.advance(false);
            const bool radio = flow.focus < Flow::countRow;
            if (flow.focus != s.focus) {
                s.rows[unsigned(flow.focus)].button.selectIn = 0;
                if (radio) s.options[unsigned(flow.focus)][flow.cursor].button.selectIn = 0;
            } else if (radio && flow.cursor != s.cursor) {
                s.options[unsigned(flow.focus)][flow.cursor].button.selectIn = 0;
            }
            for (unsigned r = 0; r < radios; ++r) {
                const unsigned now = flow.chosen(int(r));
                if (now == s.chosen[r]) continue;
                auto &before = s.options[r][s.chosen[r]], &after = s.options[r][now];
                before.chosen = false;
                before.choice = 0;
                after.chosen = true;
                after.choice = after.button.ok = 0;
                s.chosen[r] = now;
            }
            if (count != s.count) {
                // The arrow that stepped the count flashes: right steps up, wrapping.
                const auto at = std::find(counts.begin(), counts.end(), s.count);
                const auto next = (std::size_t(at - counts.begin()) + 1) % counts.size();
                s.arrows[at != counts.end() && counts[next] == count].button.ok = 0;
            }
            if (flow.leave == 0 && !flow.backward) s.rows.back().button.ok = 0;
        }
        s.age = flow.age;
        s.focus = flow.focus;
        s.cursor = flow.cursor;
        s.count = count;
    }
};

}  // namespace

// A control sequence's second unit holds its byte size and its group.
std::u16string plainMessage(std::u16string_view text, std::optional<unsigned> number) {
    std::u16string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == 0x1a && i + 1 < text.size()) {
            if (number && (text[i + 1] & 0xff) == 2)
                for (char c : std::to_string(*number)) result.push_back(char16_t(c));
            i += std::max(2u, unsigned(text[i + 1]) >> 8) / 2 - 1;
            continue;
        }
        result.push_back(text[i]);
    }
    return result;
}

struct SeriesMenu::Pages {
    SelectPage versusSelect, battleSelect;
    RulesPage versusRules, battleRules;
};

SeriesMenu::SeriesMenu(bool retro, const Font& normal, const MenuResources& files)
    : retro_(retro), font_(normal) {
    // Message IDs of each edition's pages (vsbattle-assets FINDINGS and the drive-5 frames).
    const auto message = [&](unsigned id, std::string_view bank = "message/Menu.bmg") {
        return plainMessage(files.message(id, bank));
    };
    versusHeading_ = message(0xd51);
    battleHeading_ = message(0xd50);
    rulesHeading_ = message(0xd48);
    stageHeading_ = message(port::trial::courseHeading);

    const auto selectPage = [&](bool battle) {
        const std::string control = battle ? "BattleSelect" : "VSSelect";
        return SelectPage{{Control(files, "button", control, battle ? "ButtonBalloon" : "ButtonIndividual"),
                           Control(files, "button", control, battle ? "ButtonCoin" : "ButtonTeam")},
                          Control(files, "button", "RuleSetting", "ButtonRuleSetting"),
                          {message(battle ? 0xc81 : 0xd87), message(battle ? 0xc82 : 0xd86)},
                          rulesHeading_,
                          TopFooter(normal, files, battle ? ids({0xcb2, 0xcb3, 0xd93}) : ids({0xd8c, 0xd8b, 0xd92})),
                          battle ? MoviePage::battle : MoviePage::versus,
                          {}};
    };

    // Rules rows: the base and option variants, the label, the options in display order and
    // their help. Vehicles list All first; their help IDs run karts, bikes, all. Not in the
    // frames: Retro Rewind's Custom help (0xd5a follows the class help) and the OK caption's ID
    // (0x7d0, one of several "OK" messages).
    struct RowSpec {
        std::string_view base, option;
        unsigned label;
        std::vector<std::u16string> names;
        TopFooter::MessageIds help;
    };
    struct CountSpec {
        unsigned label, value, help, okHelp;
        std::span<const unsigned> counts;
    };
    const auto rulesPage = [&](bool battle, const std::vector<RowSpec>& rows, const CountSpec& count) {
        const std::string prefix = battle ? "BattleSetting" : "VSSetting";
        RulesPage page{{},
                       {},
                       Control(files, "control", prefix + "UpDownButtonL", "LeftButton"),
                       Control(files, "control", prefix + "UpDownButtonR", "RightButton"),
                       Control(files, "control", prefix + "UpDownValue", "Value"),
                       Control(files, "control", prefix + "UpDownText", "Text"),
                       Control(files, "button", prefix, "ButtonOK"),
                       {},
                       {},
                       files.message(count.value),
                       message(0x7d0),
                       {},
                       count.counts,
                       {}};
        for (const auto& row : rows) {
            page.bases.emplace_back(files, "control", prefix + "RadioBase", row.base);
            auto& options = page.options.emplace_back();
            for (unsigned i = 0; i < row.names.size(); ++i)
                options.emplace_back(files, "control", prefix + "RadioOption",
                                     std::string(row.option) + std::to_string(i));
            page.labels.push_back(message(row.label));
            page.names.push_back(row.names);
            page.help.emplace_back(normal, files, row.help);
        }
        page.bases.emplace_back(files, "control", prefix + "UpDownBase", "UpDownRaceNum");
        page.labels.push_back(message(count.label));
        page.help.emplace_back(normal, files, ids({count.help}));
        page.help.emplace_back(normal, files, ids({count.okHelp}));
        return page;
    };

    std::vector<std::u16string> classes{message(0xd53), message(0xd54), message(0xd55)};
    auto classHelp = ids({0xd57, 0xd58, 0xd59});
    if (retro) {
        classes.push_back(message(0x69013, "message/Common.bmg"));
        classHelp[3] = 0xd5a;
    }
    const std::vector<std::u16string> cpu{message(0xd5d), message(0xd5e), message(0xd5f)};
    const std::vector<std::u16string> vehicles{message(0xd69), message(0xd67), message(0xd68)};
    const std::vector<std::u16string> order{message(0xd71), message(0xd72), message(0xd73)};
    const std::vector<std::u16string> items{message(0xd99), message(0xd9a), message(0xd9b), message(0xd9c)};
    const std::vector<std::u16string> battleItems(items.begin(), items.begin() + port::battle::itemSettings);
    pages_ = std::make_unique<Pages>(Pages{
        selectPage(false),
        selectPage(true),
        rulesPage(false,
                  {{"RadioClass", "OptionClass", 0xd52, classes, classHelp},
                   {"RadioLevel", "OptionLevel", 0xd5c, cpu, ids({0xd61, 0xd62, 0xd63})},
                   {"RadioMachine", "OptionMachine", 0xd66, vehicles, ids({0xd6c, 0xd6a, 0xd6b})},
                   {"RadioCourse", "OptionCourse", 0xd70, order, ids({0xd74, 0xd75, 0xd76})},
                   {"RadioItem", "OptionItem", 0xd98, items, ids({0xd9d, 0xd9e, 0xd9f, 0xda0})}},
                  {0xd7a, 0xd7b, 0xd89, 0xd90, port::series::raceCounts}),
        rulesPage(true,
                  {{"RadioLevel", "OptionLevel", 0xd5c, cpu, ids({0xd61, 0xd62, 0xd63})},
                   {"RadioMachine", "OptionMachine", 0xd66, vehicles, ids({0xd6f, 0xd6d, 0xd6e})},
                   {"RadioCourse", "OptionCourse", 0xd8d, order, ids({0xd77, 0xd78, 0xd79})},
                   {"RadioItem", "OptionItem", 0xd98, battleItems, ids({0xd9d, 0xd9e, 0xd9f})}},
                  {0xd7c, 0xd84, 0xd8a, 0xd91, port::battle::winCounts})});
}

SeriesMenu::~SeriesMenu() = default;

void SeriesMenu::text(DrawList& out, std::u16string_view value, float x, float y, float size, Color color, int alpha,
                      float align, float width) const {
    const Run run{font_};
    float natural = 0;
    for (char16_t ch : value) natural += float(font_.lookup(ch).advance) * run.scale();
    const float fit = natural * size > width ? width / size / natural : 1.f;
    const Pane pane = Pane{0, 0}.child(x, y, size, size);
    // The glyph sheet's dark intensity is the letter outline, drawn in the low ink.
    const Ink ink{clear, color, alpha};
    // Run::draw scales the cursor by fit.
    float cursor = -align * natural;
    for (char16_t ch : value) cursor = run.draw(out, ch, pane, cursor, cellHeight * .5f, ink, fit);
}

void SeriesMenu::page(DrawList& out, int alpha, int focus, const std::vector<Row>& rows,
                      std::u16string_view footer) const {
    if (!alpha) return;
    for (unsigned i = 0; i < rows.size(); ++i) {
        const float top = rowTop(int(i));
        const bool focused = focus == int(i);
        rect(out, barLeft, top, barRight, top - barHeight, focused ? focusColor : barColor, alpha);
        const float middle = top - barHeight * .5f;
        const auto& row = rows[i];
        text(out, row.label, labelX, middle, .8f, focused ? textColor : dimColor, alpha, 0, labelWidth);
        if (row.value.empty()) continue;
        text(out, row.value, valueX, middle, .8f, textColor, alpha, .5f, valueWidth);
        if (focused && row.choice) {
            text(out, u"<", valueX - valueWidth * .5f - arrowGap, middle, .8f, textColor, alpha, .5f, valueWidth);
            text(out, u">", valueX + valueWidth * .5f + arrowGap, middle, .8f, textColor, alpha, .5f, valueWidth);
        }
    }
    // One footer line per newline, a row apart.
    float top = rowTop(int(rows.size())) - footerGap;
    for (std::size_t start = 0; start < footer.size(); top -= rowStep) {
        const auto end = std::min(footer.find(u'\n', start), footer.size());
        text(out, footer.substr(start, end - start), labelX, top - barHeight * .5f, .7f, dimColor, alpha, 0, footerWidth);
        start = end + 1;
    }
}

void SeriesMenu::select(DrawList& out, const PageFrame& frame, const port::series::SelectFlow& flow,
                        bool battle) const {
    const auto& page = battle ? pages_->battleSelect : pages_->versusSelect;
    page.advance(flow);
    const auto& clocks = page.state.clocks;
    auto emitter = Emitter::menu(font_, out);
    const float last = page.games[1].placement.delay;
    // Each game shows its half of the page's movie, fading in over the pattern once it plays.
    const int time = int(std::min(frame.tick, 1000u)) - int(ButtonMovie::firstTick(page.movie, frame.enteringBackward));
    if (time >= 0) emitter.images["black_base"] = movieImage;
    const int fade = std::clamp((time + 1) * 6, 1, 255);
    for (unsigned i = 0; i < page.games.size(); ++i) {
        const auto& control = page.games[i];
        auto state = pose(control, clocks[i], page.labels[i]);
        const float top = .5f * float(i), bottom = top + .5f;
        state.pane("black_base").uv = {{{0, top}, {1, top}, {0, bottom}, {1, bottom}}};
        const auto first = out.size();
        const auto& at = control.placement.position;
        emit(emitter, control, std::move(state), at[0] + slide(frame, control.placement.delay, last), at[1], retro_);
        for (auto q = out.begin() + std::ptrdiff_t(first); q != out.end(); ++q) {
            if (q->image != movieImage) continue;
            q->paint = Paint::movie;
            for (auto& v : q->vertices) v.tint[3] = v.tint[3] * fade / 255;
            // A game without focus shows its strip at half gain, as the class page does.
            if (clocks[i].button.hover.state == Hover::State::free) q->multiply = {127, 127, 127, 255};
        }
    }
    emitter.images.clear();
    const auto& rules = page.rules;
    const auto& at = rules.placement.position;
    emit(emitter, rules, pose(rules, clocks[2], page.rulesLabel),
         at[0] + slide(frame, rules.placement.delay, last), at[1], retro_);
    page.help.drawCaption(out, flow.focus, helpAlpha(frame));
}

template <class Flow>
void SeriesMenu::rules(DrawList& out, const PageFrame& frame, const Flow& flow, bool battle, unsigned count) const {
    const auto& page = battle ? pages_->battleRules : pages_->versusRules;
    page.advance(flow, count);
    const auto& s = page.state;
    auto emitter = Emitter::menu(font_, out);
    const float last = page.ok.placement.delay;
    const auto draw = [&](const Control& control, lyt::Layout state, float delay, float x, float y, float z = 0,
                          bool rim = true) {
        emit(emitter, control, std::move(state), x + slide(frame, delay, last), y, retro_, z, rim);
    };
    // Options, arrows and the count are children of their row: placed from it, in front of it,
    // and entering with it. The count's text is a child of its value.
    for (unsigned r = 0; r < page.bases.size(); ++r) {
        const auto& base = page.bases[r];
        const auto& [x, y, z] = base.placement.position;
        const float delay = base.placement.delay;
        draw(base, pose(base, s.rows[r], page.labels[r]), delay, x, y);
        if (int(r) == Flow::countRow) {
            for (unsigned side = 0; side < 2; ++side) {
                const auto& arrow = side ? page.right : page.left;
                draw(arrow, pose(arrow, s.arrows[side], {}), delay, x + arrow.placement.position[0], y, z, false);
            }
            const auto& value = page.value.placement.position;
            draw(page.value, pose(page.value, s.rows[r], {}), delay, x + value[0], y + value[1], z);
            // The text hangs from the value's location-adjusted pane, which narrows it.
            const auto& text = page.number.placement.position;
            auto number = pose(page.number, s.rows[r], plainMessage(page.count, count));
            number.panes.front().scale[0] = 608.f / 832;
            draw(page.number, std::move(number), delay, x + value[0] + text[0], y + value[1] + text[1], z + value[2]);
            continue;
        }
        for (unsigned i = 0; i < page.options[r].size(); ++i) {
            const auto& option = page.options[r][i];
            const auto& at = option.placement.position;
            draw(option, pose(option, s.options[r][i], page.names[r][i]), delay,
                 x + at[0], y + at[1], z);
        }
    }
    const bool okFocus = flow.focus == Flow::okRow;
    auto ok = pose(page.ok, s.rows.back(), page.okLabel);
    for (auto& m : ok.materials)
        if (m.name == "color_base") m.registers[0] = m.registers[1] = okFocus && !retro_ ? okGold : okShade;
    draw(page.ok, std::move(ok), last, page.ok.placement.position[0], page.ok.placement.position[1]);
    const bool radio = flow.focus < Flow::countRow;
    page.help.at(unsigned(flow.focus)).drawCaption(out, radio ? int(flow.cursor) : 0, helpAlpha(frame));
}

void SeriesMenu::versusRules(DrawList& out, const PageFrame& frame, const port::series::RulesFlow& flow) const {
    rules(out, frame, flow, false, flow.rules.races);
}

void SeriesMenu::battleRules(DrawList& out, const PageFrame& frame, const port::battle::RulesFlow& flow) const {
    rules(out, frame, flow, true, flow.rules.wins);
}

void SeriesMenu::teams(DrawList& out, const port::series::TeamsFlow& flow, bool colors) const {
    const int alpha = opacity(flow);
    if (!alpha) return;
    constexpr unsigned perTeam = series::fieldSize / series::teamCount;
    for (unsigned racer = 0; racer < series::fieldSize; ++racer) {
        const unsigned side = series::team(racer), row = racer / series::teamCount;
        const float left = side ? 10.f : barLeft, right = side ? barRight : -10.f, top = rowTop(int(row));
        rect(out, left, top, right, top - barHeight, colors ? (side ? blueColor : redColor) : barColor, alpha);
        const auto name = racer ? "CPU " + std::to_string(racer) : std::string("Player");
        text(out, widen(name), left + 14, top - barHeight * .5f, .8f, textColor, alpha, 0, right - left - 28);
    }
    const float top = rowTop(int(perTeam)) - footerGap;
    rect(out, -150, top, 150, top - barHeight - 10, focusColor, alpha);
    text(out, u"OK", 0, top - barHeight * .5f - 5, .9f, textColor, alpha, .5f, 280);
}

void SeriesMenu::groups(DrawList& out, const port::battle::GroupFlow& flow, std::span<const std::u16string> stages,
                        const Standing& standing) const {
    const unsigned size = race::battleGroupSize(retro_), focused = unsigned(flow.focus);
    std::vector<Row> rows{{stageHeading_, widen(std::to_string(focused + 1) + " / " + std::to_string(flow.groups)),
                           flow.groups > 1}};
    for (unsigned i = focused * size; i < std::min<std::size_t>(stages.size(), (focused + 1) * size); ++i)
        rows.push_back({{}, stages[i]});
    std::string footer;
    if (standing.later) {
        // Round wins decide the battle; points are the round scores added up.
        const auto count = [](unsigned n) { return std::to_string(n) + (n == 1 ? " win" : " wins"); };
        const std::string target = "   First to " + std::to_string(standing.target) + "\n";
        if (standing.teams) {
            const auto totals = series::teamTotals(standing.points);
            footer = "Red " + count(standing.wins[0]) + "   Blue " + count(standing.wins[1]) + target +
                     "Points: Red " + std::to_string(totals[0]) + "   Blue " + std::to_string(totals[1]);
        } else {
            const unsigned rival = *std::max_element(standing.wins.begin() + 1, standing.wins.end());
            footer = "You " + count(standing.wins[0]) + "   Best rival " + count(rival) + target + "Your points " +
                     std::to_string(standing.points[0]);
        }
    }
    page(out, opacity(flow), 0, rows, widen(footer));
}

void SeriesMenu::stages(DrawList& out, const port::trial::Flow& flow, std::span<const std::u16string> stages,
                        unsigned first) const {
    std::vector<Row> rows;
    for (unsigned i = 0; i < flow.courses; ++i)
        rows.push_back({first + i < stages.size() ? stages[first + i] : std::u16string{}, {}});
    page(out, opacity(flow.age, flow.sinceLeave), flow.focus, rows, {});
}

}  // namespace native::menu
