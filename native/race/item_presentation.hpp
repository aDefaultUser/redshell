#pragma once

// How items look beyond the simulation: which item batches draw after the racers, Retro Rewind's
// Mega Thunder Cloud model and item window picture, and the blast's clips.

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "item_effects.hpp"

namespace native::race {

// Draw passes of an object batch. Translucent batches that write depth without blending, as the
// bomb's body, draw with the opaque scene before the racers; the other translucent batches are
// blended, and item parts among them follow the racers.
enum ObjectPass : unsigned { opaquePass = 1, unblendedPass = 2, blendedPass = 4 };

// From a draw's translucency and its material's z mode and blend mode registers (BP 0x40, 0x41).
constexpr ObjectPass objectPass(bool translucent, std::uint32_t zmode, std::uint32_t blend) {
    if (!translucent) return opaquePass;
    const bool writesDepth = (zmode & 1) && (zmode >> 4 & 1);
    return writesDepth && !(blend & 1) ? unblendedPass : blendedPass;
}

// Thundercloud Type 0 (Mega) loads the cloud's model, kumo, from its own file (0x803D1904) and
// shows pane megaTC of PULitem.brlyt for the cloud in the item window (0x803D1D60). Without those
// assets the regular cloud look stays.
constexpr bool megaCloudLook(bool retro, unsigned cloudType) { return retro && cloudType == 0; }
inline constexpr const char* megaCloudModelFile = "megaTC.brres";
inline constexpr const char* megaCloudLayout = "game_image/blyt/PULitem.brlyt";

// The item window image of the Mega Thunder Cloud in a PULitem layout, if it has the pane.
std::optional<std::string> megaCloudImage(std::span<const std::uint8_t> layout);

// A bomb or blue shell blast (entered at 0x807A45E0 and 0x807AE180) draws bombCore at 1.2 times
// its size (0x808A5500, 0x808A5C90), placed but not turned (makeT at 0x807A5410 and 0x807AC888).
// It plays the bone and texture clips bombCore and one color clip from frame 0, a frame per
// update, and hides once the bone clip reaches its end, frame 55 (0x807A53C4, 0x807AC83C), even
// while the object lives on.
inline constexpr float burstScale = 1.2f;
inline constexpr float burstEnd = 55;  // when the model has no bone clip
inline constexpr const char* burstColorClips[] = {"bombCoreRed", "bombCoreBlue", "bombCoreRed1", "bombCoreBlue1"};
constexpr bool burstShown(float frame, float end) { return frame < end; }

// The color clip of a blast by its owner's team (0 none, 1 red, 2 blue): the team's color in a
// team race (0x807A5C2C, 0x807AE200), else red for a bomb and blue for a blue shell.
constexpr const char* burstColorClip(bool blueShell, unsigned team) {
    return team == 1 ? "bombCoreRed1" : team == 2 ? "bombCoreBlue1" : blueShell ? "bombCoreBlue" : "bombCoreRed";
}

// An item object drawn between two updates. One that changes state, as a bomb going off, keeps
// the earlier update's look until the next.
ItemObjectView inBetween(ItemObjectView a, const ItemObjectView& b, float t);

}  // namespace native::race
