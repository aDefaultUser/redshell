#pragma once

#include <array>
#include <cstdint>

#include "cup_logic.hpp"

// Offline Time Trials after the cup choice: course 0x6F, the Retro Rewind track
// version 0x101, ghost choice 0x71 and the start dialog 0x4B. Ages count logical
// ticks from page activation and mark the input boundaries measured on the
// supplied PAL and Retro Rewind menus. VS races and battle stages use the same
// course and version pages without the ghost page: their course or version
// confirm opens the start dialog on the same tick (drive-5 versus and battle).
namespace port::trial {

using license::Input;

inline constexpr int coursePage = 0x6f, variantPage = 0x101, ghostPage = 0x71;
inline constexpr int raceSection = 0x1f, watchSection = 0x34;
inline constexpr unsigned courseHeading = 0xd4d, ghostHeading = 0xd4f;
// Retro Rewind titles the first row "Ghost Race" under 0x177f and adds Select Ghost.
inline constexpr std::array<unsigned, 4> choiceLabels{0x177f, 0x177c, 0x1780, 0x2840};

// Earliest accepted input age on each page and the ticks before the next page.
inline constexpr int courseInput = 18, courseBack = 17, courseLeave = 53, courseReturn = 16;
inline constexpr int variantInput = 22, variantLeave = 53, variantReturn = 53;
inline constexpr int ghostInput = 17, ghostReturn = 17;
inline constexpr int dialogInput = 23;
// Course or version confirm to ghost page activation: 0x70 opens after 53 and hands
// off to 0x71 on its second tick.
inline constexpr int toGhosts = 54;
// After the start confirm the section request comes at 63, the race section at 90 and
// its pages at 157. The race scene starts two ticks after this handoff, which puts
// ghost input 0 at accept + 331 as on the recordings.
inline constexpr int raceHandoff = 159;
// Battle stage groups of PAL hold five stages.
inline constexpr unsigned maxCourses = 5;

enum class Page { courses, variants, ghosts };
// Ghost list rows. Retro Rewind adds Select Ghost, which offers no other ghost offline.
enum class Choice { challenge, watch, solo, select };
enum class Action { none, focus, choose, back, open, cancel, accept, cups };

struct Flow {
    bool retro{};
    unsigned cup{}, race{}, variant{};
    // Rows of the course page, and the start confirm to race handoff and the end of its fade.
    // VS and Battle set the Grand Prix cup load (cup::firstRaceIntro) for both.
    unsigned courses = 4;
    int handoff = raceHandoff;
    unsigned fadeEnd = raceHandoff + 2;
    bool versus{};  // VS or Battle: no ghost page
    // Track versions of each course and, per version bit, whether a recorded ghost exists.
    std::array<unsigned, maxCourses> variants{1, 1, 1, 1, 1};
    std::array<std::uint16_t, maxCourses> ghosts{};
    Page page = Page::courses;
    int age{}, focus{}, previous = -1, sinceMove = -1, sinceClick = -1;
    int leaveIn = -1, sinceLeave = -1, sinceAccept = -1, dialogAge = -1;
    bool backward{}, toCups{}, done{};
    Page nextPage{};
    Choice choice{};
    cup::Dialog dialog{};
    license::Buttons buttons{};

    explicit constexpr Flow(bool isRetro = false, unsigned selectedCup = 0) : retro(isRetro), cup(selectedCup) {
        open(Page::courses, 0, false);
        age = -1;  // The page activates on the tick after the cup choice.
    }

    constexpr bool hasGhost() const { return (ghosts[race] >> variant) & 1; }
    constexpr int rows() const {
        if (page == Page::courses) return int(courses);
        if (page == Page::variants) return int(variants[race]);
        return retro ? 4 : 3;
    }
    constexpr bool enabled(int row) const {
        return page != Page::ghosts || row >= int(Choice::solo) || hasGhost();
    }
    constexpr bool finished() const { return done; }
    constexpr int section() const {
        if (versus) return cup::raceSection;
        return choice == Choice::watch ? watchSection : raceSection;
    }
    constexpr unsigned fadeAlpha() const { return cup::transitionAlpha(sinceAccept, fadeEnd); }

    Action step(Input input) {
        if (done || toCups) return Action::none;
        if (sinceMove >= 0) ++sinceMove;
        if (sinceClick >= 0) ++sinceClick;
        if (sinceLeave >= 0) ++sinceLeave;
        if (sinceAccept >= 0 && ++sinceAccept >= handoff) done = true;
        if (leaveIn > 0 && --leaveIn == 0) {
            leaveIn = -1;
            if (nextPage == Page::courses && page == Page::courses) {
                toCups = true;
                return Action::cups;
            }
            open(nextPage, nextPage == Page::courses ? int(race) : nextPage == Page::variants ? int(variant)
                                                                                                : firstRow(),
                 backward);
        } else {
            ++age;
        }
        const auto edges = buttons.poll(input);
        if (dialogAge >= 0) return stepDialog(edges);
        if (leaveIn >= 0 || sinceAccept >= 0) return Action::none;
        const int ready = page == Page::courses ? courseBack : page == Page::variants ? variantInput : ghostInput;
        if (age < ready) return Action::none;
        if (edges.move.y) {
            const int next = moved(edges.move.y);
            if (next == focus) return Action::none;
            previous = focus;
            focus = next;
            sinceMove = 0;
            return Action::focus;
        }
        if (edges.back) return back();
        if (edges.confirm && (page != Page::courses || age >= courseInput)) return confirm();
        return Action::none;
    }

private:
    constexpr int firstRow() const { return hasGhost() ? int(Choice::challenge) : int(Choice::solo); }

    constexpr void open(Page next, int row, bool reverse) {
        page = next;
        age = 0;
        focus = row;
        previous = sinceMove = sinceClick = sinceLeave = -1;
        backward = reverse;
        buttons = {};
    }

    constexpr int moved(int dy) const {
        const int count = rows();
        int next = focus;
        for (int i = 0; i < count; ++i) {
            next = (next - dy + count) % count;
            if (enabled(next)) return next;
        }
        return focus;
    }

    constexpr void leave(Page next, int ticks, bool reverse) {
        nextPage = next;
        leaveIn = ticks;
        sinceLeave = 0;
        backward = reverse;
    }

    constexpr Action back() {
        sinceClick = -1;
        if (page == Page::courses)
            leave(Page::courses, courseReturn, true);
        else if (page == Page::variants)
            leave(Page::courses, variantReturn, true);
        else
            leave(Page::courses, ghostReturn, true);  // Even after a track version choice.
        return Action::back;
    }

    constexpr Action confirm() {
        if (page == Page::courses) {
            race = unsigned(focus);
            variant = 0;
            sinceClick = 0;
            if (variants[race] > 1)
                leave(Page::variants, courseLeave, false);
            else if (versus)
                return openDialog();
            else
                leave(Page::ghosts, toGhosts, false);
            return Action::choose;
        }
        if (page == Page::variants) {
            variant = unsigned(focus);
            sinceClick = 0;
            if (versus) return openDialog();
            leave(Page::ghosts, toGhosts, false);
            return Action::choose;
        }
        if (focus == int(Choice::select)) return Action::none;
        choice = Choice(focus);
        sinceClick = 0;
        return openDialog();
    }

    constexpr Action openDialog() {
        dialog = {};
        dialog.phase = cup::Phase::entering;
        dialogAge = 0;
        return Action::open;
    }

    // The dialog keeps its own animation. Its buttons only see presses from the
    // measured age, so earlier presses are dropped as in the original.
    Action stepDialog(license::Edges edges) {
        Input pressed;
        if (++dialogAge >= dialogInput && sinceAccept < 0) {
            pressed.confirm = edges.confirm;
            pressed.back = edges.back;
        }
        const auto action = dialog.step(pressed);
        if (action == cup::Action::accept) {
            sinceAccept = 0;
            return Action::accept;
        }
        if (!dialog.visible()) {
            dialogAge = -1;
            sinceClick = -1;
            buttons.lock();
        }
        return action == cup::Action::cancel ? Action::cancel : Action::none;
    }
};

}  // namespace port::trial
