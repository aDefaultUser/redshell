#include "racer_material.hpp"

#include <stdexcept>
#include <string>
#include <utility>

#include "back_motion.hpp"

namespace native::race {
namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Racer material: ") + message);
}

struct Reader {
    std::span<const std::uint8_t> data;
    unsigned half(std::size_t p) const {
        require(p + 2 <= data.size(), "truncated model");
        return unsigned(data[p]) << 8 | data[p + 1];
    }
    std::uint32_t word(std::size_t p) const { return half(p) << 16 | half(p + 2); }
    std::string_view name(std::size_t p) const {
        require(p >= 4, "invalid name");
        const auto size = word(p - 4);
        require(p + size <= data.size(), "truncated name");
        return {reinterpret_cast<const char*>(data.data() + p), size};
    }
    // Dictionary entries in index order.
    std::vector<std::pair<std::string_view, std::size_t>> table(std::size_t p) const {
        const auto count = word(p + 4);
        require(count < 65536 && word(p) == 24 + 16 * count, "bad dictionary");
        std::vector<std::pair<std::string_view, std::size_t>> entries;
        for (unsigned i = 0; i < count; ++i) {
            const auto e = p + 32 + 16 * i;
            entries.emplace_back(name(p + word(e)), p + word(e + 4));
        }
        return entries;
    }
};

void defaultSwaps(RacerMaterial& m) {
    for (unsigned t = 0; t < 4; ++t)
        for (unsigned k = 0; k < 4; ++k) m.swaps[t][k] = int(t == 0 ? k : k == 3 ? 3 : t - 1);
}

}  // namespace

RacerMaterial racerMaterial(const back::Material& m, const driver::MaterialProgram& p, bool view, bool translucent) {
    RacerMaterial b;
    // Some vehicles declare an indirect lookup that no stage reads.
    require(!p.stages.empty() && p.stages.size() <= 16, "unsupported program");
    b.config[0] = int(p.stages.size());
    b.config[1] = int(p.alphaCompare);
    b.config[2] = translucent ? 0 : 256;
    b.config[3] = int(m.channelCount);
    for (unsigned i = 0; i < p.stages.size(); ++i) {
        const auto& s = p.stages[i];
        require(!s.indirect, "unsupported indirect stage");
        b.stage[i][0] = int(s.color);
        b.stage[i][1] = int(s.alpha);
        b.stage[i][2] = int(s.order);
        b.stage[i][3] = int(s.konst);
    }
    for (unsigned t = 0; t < 4; ++t)
        for (unsigned k = 0; k < 4; ++k) {
            b.swaps[t][k] = int(p.swap[t][k]);
            b.konst[t][k] = m.konst[t][k];
            b.regs[t][k] = t ? m.registers[t - 1][k] : 255;
        }
    b.regs[2][3] = 255;  // Race parts force the C1 alpha.
    for (unsigned c = 0; c < 2; ++c) {
        b.control[c][0] = int(m.channels[c].colorControl);
        b.control[c][1] = int(m.channels[c].alphaControl);
        for (unsigned k = 0; k < 4; ++k) b.tint[c][k] = m.channels[c].material[k] / 255.f;
    }
    for (const auto& s : m.samplers) {
        require(s.unit < 8, "too many samplers");
        auto* r0 = b.rows[2 * s.unit];
        auto* r1 = b.rows[2 * s.unit + 1];
        if (s.mapping == 0) {
            const float x = s.scaleS, y = s.scaleT, u = s.translateS, v = s.translateT;
            if (s.rotation == 0) {
                r0[0] = x, r0[2] = -x * u;
                r1[1] = y, r1[2] = 1.f - y * (1.f - v);
            } else {
                const auto [sine, cosine] = back::sincosDegrees(s.rotation);
                r0[0] = x * cosine, r0[1] = x * sine, r0[2] = x * (.5f - .5f * (cosine + sine) - u);
                r1[0] = -y * sine, r1[1] = y * cosine, r1[2] = 1.f - y * (.5f + .5f * (cosine - sine) - v);
            }
        } else {
            // The environment post-transform of a normalized normal.
            b.generator[s.unit][0] = view ? 2 : 1;
            const auto [sine, cosine] = back::sincosDegrees(s.rotation);
            const float x = s.scaleS, y = s.scaleT;
            const float xx = x * cosine * .5f, xy = x * sine * -.5f;
            const float yx = y * sine * -.5f, yy = y * cosine * -.5f;
            const float a = -.5f * cosine, c = .5f * sine - .5f;
            const float dx = x * ((a - c) - s.translateS), dy = 1.f + y * ((s.translateT + a) + c);
            r0[0] = xx, r0[1] = xy, r0[3] = (xx - xy) + dx;
            r1[0] = yx, r1[1] = yy, r1[3] = (yx - yy) + dy;
        }
    }
    return b;
}

RacerMaterial shadowMaterial(bool retro) {
    RacerMaterial volume;
    volume.config[0] = 1;
    volume.config[1] = 0x3f0000;
    volume.stage[0][0] = 0x08fff2;
    volume.stage[0][1] = 0x08ff90;
    volume.stage[0][2] = 0x380;
    volume.stage[0][3] = retro ? 0x380 : 0x38c;
    defaultSwaps(volume);
    volume.regs[0][0] = volume.regs[0][1] = volume.regs[0][2] = volume.regs[0][3] = 255;
    volume.regs[1][3] = 64;
    return volume;
}

std::vector<bool> viewReflections(std::span<const std::uint8_t> brres, std::string_view mesh) {
    const Reader file{brres};
    const auto root = file.half(12);
    require(file.word(root) == 0x726f6f74, "missing root");
    for (const auto& [group, groupOffset] : file.table(root + 8)) {
        if (group != "3DModels(NW4R)") continue;
        for (const auto& [name, base] : file.table(groupOffset)) {
            if (name != mesh) continue;
            std::vector<bool> result;
            if (const auto shapes = file.word(base + 16 + 4 * 10))
                for (const auto& [shape, p] : file.table(base + shapes))
                    result.push_back(((file.word(p + 12) >> 1) & 0xff) != 0);
            return result;
        }
    }
    throw std::runtime_error("Racer material: missing mesh " + std::string(mesh));
}

}  // namespace native::race
