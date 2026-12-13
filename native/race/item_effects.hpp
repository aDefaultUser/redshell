#pragma once

// What used items do in an offline race: item objects on the course (shells, bananas, fake boxes,
// bombs, the blue shell), the instant items (star, mega, bullet, lightning, blooper, POW, thunder
// cloud), the per-racer status they leave and the kart damage reactions (KartAction, PlayerSub14).
// Tables and timings are read from the PAL StaticR addresses cited beside them. Motion that was
// not ported instruction by instruction is marked as an approximation.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "types.hpp"

namespace native::race {

enum class Item : std::uint8_t {
    greenShell, redShell, banana, fakeBox, mushroom, tripleMushroom, bomb, blueShell, lightning, star,
    goldenMushroom, megaMushroom, blooper, pow, thunderCloud, bulletBill, tripleGreen, tripleRed, tripleBanana,
    none = 20,
};
inline constexpr unsigned itemKinds = 19;
// Uses per box for each item.
unsigned itemCount(Item);

// ItemObj kinds (0x809C36A0 +4). Draw limits count live, held and pending objects per kind.
enum class ItemObject : std::uint8_t {
    greenShell, redShell, banana, mushroom, star, blueShell, lightning, fakeBox, mega, bomb, blooper, pow,
    golden, bullet, cloud,
};
inline constexpr unsigned objectKinds = 15;
ItemObject objectOf(Item);
// How an item is held (ItemProperties +0x14): 0 used at once, 1 one trailing object, 2 three in a
// line behind the kart, 3 three orbiting it.
unsigned holdMode(Item);
// A thunder cloud forms over the kart on its award and strikes its holder once its elapsed count
// reaches this (0x807AF76C). A pass can bring the count back.
inline constexpr unsigned cloudFrames = 600;

// One bump of a kart update: the kart at index source bumped the one at receiver, which took the
// bump because its collision cooldown was clear (0x80570DA8). Driver::advanceAll reports them.
struct KartContact {
    unsigned source{}, receiver{};
};

// One racer's item control for a tick: the item button (GC L, input+0x2c bit 2) and the raw
// vertical stick that picks the throw direction (input+0x34). Above 0.6 sets forward and below
// 0.1 clears it, below -0.6 sets backward and above -0.1 clears it (0x80797928).
struct ItemControl {
    bool button{};
    float stickY{};
};

// ---------------------------------------------------------------- KartAction (PlayerSub14)

// Damage reactions by action id. Items and kart contacts start these (0x8057257C, 0x8056F7F0).
namespace action {
inline constexpr int spin = 0;         // banana: one turn about the up axis
inline constexpr int doubleSpin = 1;   // two turns (used here for POW, inferred)
inline constexpr int shellHit = 2;     // shells and fake boxes: hop and a forward flip
inline constexpr int starRam = 3;      // rammed by a star: stop, hop and flip
inline constexpr int sideSwipe = 5;    // a traffic side swipe: knocked aside, hop and a flip
inline constexpr int bulletRam = 6;    // rammed by a bullet: stop, knocked aside and flipped twice
inline constexpr int explosion = 7;    // bomb or blue shell blast: thrown up 60 and turned over
inline constexpr int lightning = 10;   // lightning: two turns
inline constexpr int megaCrush = 13;   // flattened by a mega kart
inline constexpr int crush14 = 14;     // flattened for 30 + 240 (traffic, observed)
inline constexpr int cloudStrike = 17; // a thunder cloud's strike (0x80580778 with its cloud flag)
inline constexpr int count = 19;
}  // namespace action

// Speed factors and priority by action (0x808B4C58, 12 bytes per action): the speed is multiplied
// by start once and by each on every update. A new action needs at least the current priority.
struct ActionParams {
    float start, each;
    std::int16_t priority;
};
extern const std::array<ActionParams, action::count> actionParams;
// Rotation curves (0x80891550, 24 bytes): initial rate in degrees per update, its floor, the floor
// of the rate multiplier, the multiplier's decrease per update, the fraction of the final angle
// where slowing starts, and the final angle.
struct RotationParams {
    float rate, minimum, factorFloor, factorStep, slowFrom, final;
};
extern const std::array<RotationParams, 5> rotationParams;

// What an action asks of the kart on one update. Spin and flip are degrees about the smoothed up
// axis and the body's right axis.
struct ActionStep {
    float speedScale{1};
    Vec3 push{};          // added to the external velocity (world)
    bool replaceVertical{};  // the blast sets the external velocity to push instead
    float spin{}, flip{};
    bool locked{};        // no driving input while the action runs
    // The first update of an accepted action, fresh or replacing one of lower priority
    // (0x805675DC), which resets the kart's motion once. endsDrift: its start factor is zero, so
    // the drift also ends at once (0x8057E348).
    bool began{}, endsDrift{};
    // A crush (0x80569A1C, actions 12, 13, 14 and 16) keeps the external velocity from rising.
    bool noRise{};
};

// Which new actions PlayerSub14_update (0x805675DC) lets start. In races a new action replaces a
// running one of lower priority. Battles (modes 3, 9 and 10) never replace a running action, and
// from the end of the stage (RaceManager stage 4) start none at all.
enum class ActionGate : std::uint8_t { race, battle, closed };

class KartAction {
public:
    // KartAction start (vtable +0xc). side is +1 or -1 and turns spins and flips the other way.
    // knock is the push direction of rams and side swipes, scaled by the action's knock on its
    // first update. bike takes the action's bike hop where it has one. Returns false when the
    // gate refuses it or a running action of higher priority keeps going.
    bool start(int id, float side = 1, Vec3 knock = {}, bool bike = false, ActionGate gate = ActionGate::race);
    // Once per racing update before physics. grounded is the kart's contact state from the last one.
    ActionStep update(bool grounded);
    void clear() { *this = {}; }
    bool active() const { return id_ >= 0; }
    int id() const { return id_; }
    unsigned frame() const { return frame_; }

private:
    int id_{-1};
    unsigned frame_{}, duration_{};
    float angle_{}, rate_{}, factor_{1}, side_{1};
    int curve_{-1};
    bool landed_{}, started_{}, bike_{};
    Vec3 knock_{};
    float pending_{1};  // the start factor, applied with the first update
};

// The knock direction of a mode 2 start (0x80568794): KartAction vtable +0x18 (0x80569AE8) then
// +0x1c (0x80569B94). push is the contact push, speed the contact speed and up the kart's smoothed
// up (KartMove+0x38). The side is the push's in-plane direction, world up when it has none; the
// knock is the in-plane horizontal perpendicular of the speed, toward that side by the sign of
// (speed x side).y, or world up when the speed is vertical or zero. The result is unit length or
// world up, and tilts with up.
Vec3 knockDirection(Vec3 push, Vec3 speed, Vec3 up);

// ---------------------------------------------------------------- status

// A crush's press (start 0x80580F28, update 0x80580F9C) and the scale it drives (0x8056B060,
// 0x8056B094, 0x8056B218). The press starts with the crush action and counts down its duration
// plus 480 (240 for action 14). Meanwhile Y falls from 1 by 0.2 per update to 0.3. On release Y
// follows press_scale_up from Race/Common.szs driver.brres a frame per update and keeps its last
// value. X and Z stay 1.
struct Press {
    enum class Mode : std::uint8_t { idle, down, up };
    unsigned remaining{};  // KartMove+0x192
    Mode mode{Mode::idle};
    unsigned frame{};
    float target{1};  // the controller's Y
    float y{1};       // KartMove+0x168 as this update left it
    bool active() const { return remaining > 0; }
    // One update of the counter and the scale controller. recovery is press_scale_up's Y track.
    void advance(std::span<const float> recovery);
};
// The Y track of press_scale_up in a driver.brres, one value per frame. Empty when the clip is
// missing or malformed; the press then recovers at once to 1.
std::vector<float> pressRecovery(std::span<const std::uint8_t> driverBrres);

// The racer status items leave (KartMove fields cited in item_effects.cpp), as the last kart update
// and the item update after it left it: a Star used on this update already counts 450.
struct KartStatus {
    unsigned star{}, mega{}, shrink{}, ink{};
    // Bullet Bill (status +0xC bit 27), on from its use; bulletEnds when the next kart update
    // ends it, which RaceItems' BulletRide decides.
    bool bullet{}, bulletEnds{};
    Press press;
    float shrinkFactor{1};  // KartMove+0x178: speed and size while shrunk, 0.7 to 1
    float megaScale{1};     // KartMove+0x17c: 1 to the vehicle's mega scale
    KartAction action;
    bool invincible() const { return star || bullet; }
    // The kart update's own countdown (0x805788DC), before it drives: Mega, Star and shrink each
    // lose one and end at zero, and the scales step toward the state left. A bullet ends when
    // its ride said so. megaLimit is the vehicle's mega scale.
    void age(float megaLimit);
};

// The item effects on a kart's next update, read by course::Driver::setItems.
struct ItemDrive {
    float topFactor{1};  // base speed factor (shrink)
    bool ignoreSurface{};
    // Star (status +8 bit 31), Mega (+0xC bit 15) or a Thunder Cloud overhead (+0xC bit 29), set
    // by 0x80580268, 0x80580B14 and 0x80581A28. None is a boost slot: on the ground they
    // accelerate by 3 and raise the speed floor (0x8057AB68, 0x8057B9BC), and a moving road pushes
    // only along the drive direction.
    bool star{}, mega{}, cloud{};
    bool powered() const { return star || mega || cloud; }
    // Mega, Bullet or Thunder Cloud (status +0xC & 0x28008000), which the sea check (0x8058677C)
    // treats like off-road immunity.
    bool surfaceProof{};
    ActionStep action{};
    // Bullet Bill (status +0xC bit 27): no boost slot. The kart drives at 145 times the class
    // scale and engine factor (0x8057B9BC) toward the item point bulletTarget.
    bool bullet{};
    Vec3 bulletTarget{};
    // The crush press's Y on that update, which the press counter and scale controller set before
    // the kart moves, so it equals the pressY the next view shows. The suspension travel scales
    // by travelScale, the larger of that Y and the vehicle's shrunk scale (0x80596CFC). Both are 1
    // when nothing presses the kart.
    float pressY{1}, travelScale{1};
};

// ---------------------------------------------------------------- views

struct ItemObjectView {
    std::uint32_t id{};  // stable while the object lives, to blend subframes
    ItemObject kind{};
    Vec3 position{};
    float yaw{}, spin{};  // degrees: heading and the model's own turn
    float scale{1};
    bool blast{};         // drawn as an explosion
    float age{};          // its own update count, which restarts when it goes off: the blast's clip frame
    std::uint8_t team{};  // its owner's team: 0 none, 1 red, 2 blue
};

struct RacerStatusView {
    float scale{1};
    bool star{}, bullet{}, ink{};
    float spin{}, flip{};  // the current damage rotation, degrees
    bool cloud{};          // a thunder cloud overhead
    float pressY{1};       // the crush press's vertical scale
};

// One logical item event, for scoring later battle modes. tick counts race updates from GO.
struct ItemHit {
    // A hit, a thunder cloud moving from owner to victim, or a cloud striking victim. A strike
    // credits owner, the racer who last passed that cloud on or else the victim itself. Coin
    // battles score only strikes and balloon battles no cloud event at all (0x807AF76C).
    enum class Event : std::uint8_t { hit, cloudPass, cloudStrike };
    unsigned tick{};
    ItemObject kind{};
    unsigned owner{}, victim{};
    int action{-1};  // the KartAction started, or -1 when only a status changed
    Event event{};
};

}  // namespace native::race
