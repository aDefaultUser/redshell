// Item presentation checks: the draw pass of each batch, the blast's clips and blending, and Retro
// Rewind's Mega Thunder Cloud assets. With FILES, the item models and blast clips of
// Race/Common.szs; with MOD too, the Mega cloud's model and item window picture.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>

#include "archive.hpp"
#include "item_presentation.hpp"
#include "object_model.hpp"

using namespace native;
using namespace native::race;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

void passes() {
    constexpr std::uint32_t test = 1, write = 1 << 4, blend = 1, subtract = 1 << 11;
    check(objectPass(false, test | write, blend) == opaquePass, "opaque draw");
    check(objectPass(true, test | write, 0) == unblendedPass, "depth writing unblended translucent draw");
    check(objectPass(true, test | write, blend) == blendedPass, "depth writing blended translucent draw");
    check(objectPass(true, test | write, blend | subtract) == blendedPass, "subtractive translucent draw");
    check(objectPass(true, test, 0) == blendedPass, "translucent draw without depth writes");
    check(objectPass(true, write, 0) == blendedPass, "depth writes need the depth test");
}

void looks() {
    check(megaCloudLook(true, 0), "Retro Mega cloud");
    check(!megaCloudLook(true, 1), "Retro regular cloud");
    check(!megaCloudLook(false, 0), "PAL cloud");
}

void bursts() {
    check(std::string(burstColorClip(false, 0)) == "bombCoreRed" && std::string(burstColorClip(true, 0)) == "bombCoreBlue",
          "solo blast colors");
    for (const bool blue : {false, true}) {
        check(std::string(burstColorClip(blue, 1)) == "bombCoreRed1", "red team blast color");
        check(std::string(burstColorClip(blue, 2)) == "bombCoreBlue1", "blue team blast color");
    }
    check(burstShown(0, burstEnd) && burstShown(54.9f, burstEnd), "blast shown before its clip ends");
    check(!burstShown(55, burstEnd) && !burstShown(86, burstEnd), "blast hidden from its clip end");

    ItemObjectView a;
    a.id = 7;
    a.kind = ItemObject::bomb;
    a.position = {10, 20, 30};
    a.blast = true;
    a.age = 10;
    a.team = 2;
    auto b = a;
    b.position = {20, 40, 60};
    b.age = 11;
    const auto half = inBetween(a, b, .5f);
    check(half.age == 10.5f && half.position.x == 15 && half.position.y == 30 && half.position.z == 45 &&
              half.team == 2 && half.blast,
          "a blast blends its clip frame and place");
    const auto still = inBetween(a, a, .5f);
    check(still.age == a.age && still.position.x == a.position.x && still.scale == a.scale, "a paused blast holds");
    auto resting = a;
    resting.blast = false;
    resting.age = 179;
    resting.yaw = 30;
    b.age = 0;
    const auto change = inBetween(resting, b, .5f);
    check(!change.blast && change.age == 179 && change.position.x == 10 && change.yaw == 30,
          "a bomb going off shows its last update, not a blend into the blast");
    check(inBetween(b, resting, .5f).blast && inBetween(b, resting, .5f).age == 0, "and the other way");
    auto shell = resting;
    shell.kind = ItemObject::greenShell;
    shell.spin = 100;
    auto next = shell;
    next.spin = 124;
    next.yaw = 350;
    const auto turned = inBetween(shell, next, .5f);
    check(turned.spin == 112 && turned.yaw == 30 + std::remainder(320.f, 360.f) * .5f, "other objects blend as before");
}

// Passes of every batch of a model: opaque, unblended and blended draw counts.
std::map<ObjectPass, unsigned> modelPasses(const Bytes& brres, const char* name) {
    const auto resource = object::loadResource(brres, name);
    std::map<ObjectPass, unsigned> counts;
    if (resource.models.size() != 1) return counts;
    const auto& model = resource.models.begin()->second;
    for (const auto& draw : model.draws) {
        const auto& bp = model.materials[draw.material].bp;
        ++counts[objectPass(draw.translucent, bp[0x40], bp[0x41])];
    }
    return counts;
}

// The registers a color clip writes at a frame, TEV colors 1 and 2 of every material.
std::vector<std::uint32_t> tevColors(const object::Model& model) {
    std::vector<std::uint32_t> out;
    for (const auto& m : model.materials) out.insert(out.end(), m.color.begin() + 2, m.color.begin() + 6);
    return out;
}

// The blast's bone and texture clip bombCore and its four color clips: 55 frames, played once.
void burstClips(const Bytes& brres) {
    const auto resource = object::loadResource(brres, "bombCore");
    check(resource.models.size() == 1, "bombCore model");
    if (resource.models.size() != 1) return;
    const auto& model = resource.models.begin()->second;
    const object::Animator clip(resource, model, "bombCore");
    check(!clip.empty() && !clip.morphs() && clip.duration() == burstEnd, "bombCore clip ends at frame 55");
    auto at = [&](const object::Animator& animator, float frame) {
        auto posed = model;
        animator.apply(posed, frame);
        return posed;
    };
    const auto start = at(clip, 0), middle = at(clip, 20), end = at(clip, burstEnd), after = at(clip, 86);
    auto scales = [](const object::Model& m) {
        std::vector<float> out;
        for (const auto& bone : m.bones) out.insert(out.end(), bone.scale.begin(), bone.scale.end());
        return out;
    };
    check(scales(start) != scales(middle), "the blast's bones grow");
    check(scales(end) == scales(after), "the bone clip holds its end");
    auto textures = [](const object::Model& m) {
        std::vector<float> out;
        for (const auto& material : m.materials)
            for (const auto& s : material.samplers) out.insert(out.end(), {s.scaleS, s.translateS, s.translateT});
        return out;
    };
    check(textures(start) != textures(middle), "the blast's textures move");
    std::vector<std::vector<std::uint32_t>> colors;
    for (const char* name : burstColorClips) {
        const object::Animator color(resource, model, name);
        check(!color.empty() && color.duration() == burstEnd, std::string(name) + " has 55 frames");
        colors.push_back(tevColors(at(color, 10)));
        check(colors.back() != tevColors(model), std::string(name) + " colors the blast");
        check(tevColors(at(color, 10)) != tevColors(at(color, 40)), std::string(name) + " changes over the clip");
    }
    for (unsigned i = 0; i < colors.size(); ++i)
        for (unsigned k = i + 1; k < colors.size(); ++k)
            check(colors[i] != colors[k], std::string(burstColorClips[i]) + " differs from " + burstColorClips[k]);
}

void items(const std::filesystem::path& files) {
    const auto common = loadArchive(files / "Race/Common.szs");
    // The bomb's body writes depth unblended and keeps its place before the racers; its eyes blend.
    auto bomb = modelPasses(common.at("bomb.brres"), "bomb");
    check(bomb[unblendedPass] == 1 && bomb[blendedPass] == 1 && bomb[opaquePass] > 0, "bomb passes");
    const auto resource = object::loadResource(common.at("bomb.brres"), "bomb");
    const auto& model = resource.models.begin()->second;
    for (const auto& draw : model.draws) {
        const auto& material = model.materials[draw.material];
        const auto pass = objectPass(draw.translucent, material.bp[0x40], material.bp[0x41]);
        if (material.name == "b_body") check(pass == unblendedPass, "bomb body unblended");
        if (material.name == "b_eye") check(pass == blendedPass, "bomb eyes blended");
    }
    // The blast's shock ring blends, its sphere is opaque.
    auto blast = modelPasses(common.at("bombCore.brres"), "bombCore");
    check(blast[blendedPass] == 1 && blast[opaquePass] > 0 && !blast[unblendedPass], "blast passes");
    burstClips(common.at("bombCore.brres"));
    // Bullets and shells draw nothing after the racers.
    for (const auto* name : {"kart_killer", "koura_green", "koura_red", "banana", "kumo"}) {
        auto counts = modelPasses(common.at(std::string(name) + ".brres"), name);
        check(counts[opaquePass] > 0 && !counts[unblendedPass] && !counts[blendedPass], std::string(name) + " passes");
    }
    for (const auto* name : {"thunder", "itemBoxNise"}) {
        auto counts = modelPasses(common.at(name == std::string("thunder") ? "thunder.brres" : "itemBoxNiseRtpa.brres"), name);
        check(counts[blendedPass] == 1 && !counts[unblendedPass], std::string(name) + " passes");
    }
    // The regular item window has no Mega cloud picture.
    const auto race = loadArchive(files / "Scene/UI/Race.szs");
    check(!megaCloudImage(race.at("game_image/blyt/item.brlyt")), "no Mega cloud picture in item.brlyt");
}

void mega(const std::filesystem::path& files, const std::filesystem::path& mod) {
    // The course's common archive takes CommonAssets.szs last; the cloud keeps its model name.
    const auto assets = loadArchive(mod / "Assets/CommonAssets.szs");
    const auto found = assets.find(megaCloudModelFile);
    check(found != assets.end(), "megaTC.brres in CommonAssets.szs");
    if (found != assets.end()) {
        const auto resource = object::loadResource(found->second, "kumo");
        check(resource.models.size() == 1 && resource.models.begin()->first == "kumo", "Mega cloud model kumo");
        check(!modelPasses(found->second, "kumo").empty(), "Mega cloud draws");
    }
    check(!loadArchive(files / "Race/Common.szs").contains(megaCloudModelFile), "no megaTC.brres on the disc");
    // The race HUD mounts RaceAssets.szs first; nothing later replaces the layout or its image.
    std::map<std::string, Bytes> hud;
    for (const auto& archive : {mod / "Assets/RaceAssets.szs", mod / "UI/Race.szs", files / "Scene/UI/Race_E.szs",
                                mod / "Assets/ReplacedAssets.szs"})
        for (auto& [name, bytes] : loadArchive(archive)) hud.insert_or_assign(name, std::move(bytes));
    const auto layout = hud.find(megaCloudLayout);
    check(layout != hud.end(), "PULitem.brlyt mounted");
    if (layout == hud.end()) return;
    const auto image = megaCloudImage(layout->second);
    check(image == "game_image/timg/fm_item_megaTC.tpl", "Mega cloud picture");
    check(image && hud.contains(*image), "Mega cloud image mounted");
}

}  // namespace

int main(int argc, char** argv) {
    passes();
    looks();
    bursts();
    if (argc > 1) items(argv[1]);
    if (argc > 2) mega(argv[1], argv[2]);
    if (failures) return 1;
    std::printf("item presentation checks passed\n");
    return 0;
}
