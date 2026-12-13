// The VS and Battle select and rules pages, without rendering: the message formatting and movie
// start ticks always, and with the edition's files the page layouts, both movies, the strips and
// that a tick drawn again draws the same.
//   check_series_pages [FILES [MOD]]
#include <cstdio>
#include <filesystem>
#include <string>

#include "menu_movie.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"
#include "series_menu.hpp"

namespace {
using namespace native;
using namespace native::menu;
using port::license::Input;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)

void portable() {
    // Retro Rewind's 0xd7b: "Races: " and a number argument (10 bytes, group 2).
    const std::u16string races{u'R', u'a', u'c', u'e', u's', u':', u' ', 0x1a, 0x0a02, 0x0010, 0x0000, 0x0001};
    CHECK(plainMessage(races, 4) == u"Races: 4");
    CHECK(plainMessage(races, 32) == u"Races: 32");
    CHECK(plainMessage(races) == u"Races: ");
    // A font scale (8 bytes, group 0) is dropped, never filled.
    const std::u16string scaled{0x1a, 0x0800, 0x0000, 0x0050, u'O', u'K'};
    CHECK(plainMessage(scaled, 3) == u"OK");
    for (auto page : {MoviePage::versus, MoviePage::battle}) {
        CHECK(ButtonMovie::firstTick(page, false) == 3);
        CHECK(ButtonMovie::firstTick(page, true) == 2);
    }
}

bool same(const DrawList& a, const DrawList& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto &p = a[i], &q = b[i];
        if (p.image != q.image || p.paint != q.paint || p.low != q.low || p.high != q.high ||
            p.multiply != q.multiply || p.layer != q.layer)
            return false;
        for (unsigned k = 0; k < 4; ++k) {
            const auto &v = p.vertices[k], &w = q.vertices[k];
            if (v.x != w.x || v.y != w.y || v.u != w.u || v.v != w.v || v.tint != w.tint) return false;
        }
    }
    return true;
}

std::vector<const Quad*> movies(const DrawList& list) {
    std::vector<const Quad*> result;
    for (const auto& q : list)
        if (q.paint == Paint::movie) result.push_back(&q);
    return result;
}

unsigned glyphs(const DrawList& list) {
    unsigned count = 0;
    for (const auto& q : list) count += q.paint == Paint::glyph;
    return count;
}

Input side(bool right) {
    Input input;
    input.right = right;
    input.left = !right;
    return input;
}

void edition(const std::filesystem::path& files, const std::filesystem::path& mod) {
    const bool retro = !mod.empty();
    const MenuResources title(files, mod), single(files, mod, 0x48);
    const Font font = readFont(title.at("kart_kanji_font.brfnt"));
    const SeriesMenu menu(retro, font, single);

    for (auto page : {MoviePage::versus, MoviePage::battle}) {
        ButtonMovie movie(page, files, mod);
        CHECK(movie.frameCount() == 480);
        CHECK(!movie.at(2, false) && !movie.at(1, true));
        const auto* frame = movie.at(3, false);
        CHECK(frame && frame->width == 496 && frame->height == (page == MoviePage::versus ? 224u : 240u));
    }

    for (bool battle : {false, true}) {
        port::series::SelectFlow flow;
        flow.enter(false, port::series::Button::first);
        PageFrame frame;
        DrawList early, out, again;
        menu.select(early, frame, flow, battle);
        // The pattern shows until the movie starts, then each game shows its half.
        CHECK(movies(early).empty() && glyphs(early) > 0);
        while (frame.tick < 20) {
            flow.step(Input{});
            frame.tick = unsigned(flow.age);
            out.clear();
            menu.select(out, frame, flow, battle);
        }
        menu.select(again, frame, flow, battle);
        CHECK(same(out, again));
        const auto strips = movies(out);
        CHECK(strips.size() == 2);
        if (strips.size() == 2) {
            CHECK(strips[0]->vertices[0].v == 0.f && strips[0]->vertices[2].v == .5f);
            CHECK(strips[1]->vertices[0].v == .5f && strips[1]->vertices[2].v == 1.f);
            // The focused game plays at full gain, the other at half.
            CHECK(strips[0]->multiply[0] == 255 && strips[1]->multiply[0] == 127);
        }
    }

    const auto rules = [&](auto flow) {
        flow.enter();
        PageFrame frame;
        DrawList out, again;
        const auto draw = [&](DrawList& list) {
            if constexpr (requires { flow.rules.races; })
                menu.versusRules(list, frame, flow);
            else
                menu.battleRules(list, frame, flow);
        };
        const auto run = [&](Input input) {
            flow.step(input);
            frame.tick = unsigned(flow.age);
            out.clear();
            draw(out);
        };
        while (flow.age < port::series::inputAge) run(Input{});
        const auto rest = out;
        // A side move shifts the cursor only; the committed choice stays.
        const unsigned chosen = flow.chosen(0);
        run(chosen + 1 < flow.options(0) ? side(true) : side(false));
        CHECK(flow.cursor != chosen && flow.chosen(0) == chosen);
        CHECK(!same(rest, out) && glyphs(out) > 0);
        draw(again);
        CHECK(same(out, again));
    };
    rules(port::series::RulesFlow(retro));
    rules(port::battle::RulesFlow(retro));
}

}  // namespace

int main(int argc, char** argv) {
    portable();
    try {
        if (argc > 1) edition(argv[1], {});
        if (argc > 2) edition(argv[1], argv[2]);
    } catch (const std::exception& e) {
        std::printf("FAIL: %s\n", e.what());
        ++failures;
    }
    std::printf("%s\n", failures ? "series pages FAILED" : "series pages OK");
    return failures ? 1 : 0;
}
