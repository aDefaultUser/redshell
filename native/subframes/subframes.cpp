#include "subframes.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "driver/driver_renderer.hpp"
#include "menu/menu_renderer.hpp"
#include "menu/scene.hpp"

namespace native::subframes {
namespace {
using namespace menu;

void prepare(Frame& record, MenuScene& scene, const Display& display, bool deferred) {
    record.batches.clear();
    record.model = nullptr;
    record.preview = {};
    record.deferred = deferred;
    struct Scope {
        Frame* previous;
        ~Scope() { recording = previous; }
    } scope{std::exchange(recording, &record)};
    scene.drawModel(display);
    scene.draw(display);
}

int mix(int a, int b, float fraction) { return a == b ? a : int(std::lround(a + (b - a) * fraction)); }

void blend(Color& a, const Color& b, float fraction) {
    for (unsigned i = 0; i < a.size(); ++i) a[i] = mix(a[i], b[i], fraction);
}

float uv(float a, float b, Wrap wrap, float t) {
    float delta = b - a;
    if (wrap == Wrap::repeat) delta -= std::round(delta);
    if (wrap == Wrap::mirror) delta -= 2 * std::round(delta * .5f);
    return a + delta * t;
}

void interpolate(Quad& a, const Quad& b, float t) {
    // Hold discontinuities such as a newly selected label or a replaced
    // material. A glyph can share the font atlas while changing characters.
    if (a.paint != b.paint || a.image != b.image || a.layer != b.layer || a.cutout != b.cutout || a.wrapU != b.wrapU ||
        a.wrapV != b.wrapV)
        return;
    for (unsigned i = 0; i < 4; ++i) {
        const auto& p = a.vertices[i];
        const auto& q = b.vertices[i];
        if (std::abs(p.x - q.x) > .30f || std::abs(p.y - q.y) > .30f) return;
        if ((a.paint == Paint::glyph || a.paint == Paint::icon) && (p.u != q.u || p.v != q.v)) return;
    }
    blend(a.low, b.low, t);
    blend(a.high, b.high, t);
    blend(a.multiply, b.multiply, t);
    for (unsigned i = 0; i < 4; ++i) {
        auto& p = a.vertices[i];
        const auto& q = b.vertices[i];
        p.x = std::lerp(p.x, q.x, t);
        p.y = std::lerp(p.y, q.y, t);
        p.u = uv(p.u, q.u, a.wrapU, t);
        p.v = uv(p.v, q.v, a.wrapV, t);
        p.layerOffset = std::lerp(p.layerOffset, q.layerOffset, t);
        blend(p.tint, q.tint, t);
    }
}

}  // namespace

void drawPreview(menu::Renderer& renderer, driver::Renderer& preview, driver::State pose) {
    auto draw = [&renderer, &preview, pose](float fraction) mutable {
        pose.fraction = fraction;
        renderer.setImage("driver/preview", preview.render(pose));
    };
    if (recording)
        recording->preview = draw;
    else
        draw(0);
}

void Sequence::controls(float fraction) {
    for (std::size_t i = 0; i < current.batches.size(); ++i) {
        const auto& batch = current.batches[i];
        if (fraction == 0 || i >= upcoming.batches.size() || batch.renderer != upcoming.batches[i].renderer ||
            batch.quads.size() != upcoming.batches[i].quads.size()) {
            batch.renderer->draw(batch.quads);
            continue;
        }
        blended = batch.quads;
        const auto& next = upcoming.batches[i].quads;
        for (std::size_t j = 0; j < blended.size(); ++j) interpolate(blended[j], next[j], fraction);
        batch.renderer->draw(blended);
    }
}

void Sequence::model(float fraction) {
    if (!current.model) return;
    const auto& a = current.pose;
    const auto& b = upcoming.pose;
    if (!fraction || current.model != upcoming.model || a.model != b.model || b.tick != a.tick + 1)
        return current.model->draw(a);
    current.model->draw(a.tick, a.model, mix(a.alpha, b.alpha, fraction), fraction, a.reflection);
}

Bytes Sequence::base(TitleRenderer& background, MenuScene& scene, const Display& display) {
    if (ready) {
        std::swap(current, upcoming);
        ready = false;
        for (auto& upload : current.uploads) upload();
        current.uploads.clear();
    } else {
        prepare(current, scene, display, false);
    }
    if (current.preview) current.preview(0);
    return background.drawSection(
        display.backdrop, display.sectionAge, display.black, [&] { controls(0); }, [&] { model(0); });
}

Bytes Sequence::motion(TitleRenderer& background, MenuScene& scene, const Display& display, const Display& next,
                       float fraction) {
    if (display.page != next.page || display.backdrop != next.backdrop || display.backdrop == Section::black ||
        (display.black == 255 && next.black == 255))
        return {};
    if (!ready) {
        prepare(upcoming, scene, next, true);
        ready = true;
    }
    // Preparing a newly selected vehicle may replace the loaded model. Hold
    // its predecessor's texture until the actual change reaches the display.
    const auto& a = display.pose;
    const auto& b = next.pose;
    if (current.preview && upcoming.preview && display.driver == next.driver && display.vehicle == next.vehicle &&
        display.costume == next.costume && a.phase == b.phase && a.tick + 1 == b.tick && a.chosenAt == b.chosenAt &&
        a.rideAt == b.rideAt && a.vehicleAt == b.vehicleAt)
        current.preview(fraction);
    const auto alpha = static_cast<std::uint8_t>(mix(display.black, next.black, fraction));
    const float scroll = next.sectionAge == display.sectionAge + 1 ? fraction : 0.f;
    return background.drawSection(
        display.backdrop, display.sectionAge, alpha, [&] { controls(fraction); }, [&] { model(fraction); }, scroll);
}

}  // namespace native::subframes
