#include "rkg.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

namespace rkg {
namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::size_t kCompressedLengthOffset = 0x88;
constexpr std::size_t kYazHeaderSize = 16;
constexpr std::size_t kInputHeaderSize = 8;
constexpr std::uint8_t kMaxStickValue = 14;
constexpr std::uint8_t kMaxTrick = 4;
constexpr std::size_t kVehicleCount = 36;
constexpr std::size_t kDriverCount = 48;

std::uint16_t be16(Bytes b, std::size_t at) { return std::uint16_t(b[at] << 8 | b[at + 1]); }
std::uint32_t be24(Bytes b, std::size_t at) { return std::uint32_t(b[at]) << 16 | b[at + 1] << 8 | b[at + 2]; }
std::uint32_t be32(Bytes b, std::size_t at) { return be24(b, at) << 8 | b[at + 3]; }

constexpr std::array<std::uint32_t, 256> kCrcTable = [] {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    return table;
}();

std::uint32_t crc32(Bytes data) {
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::uint8_t byte : data) c = kCrcTable[(c ^ byte) & 0xFF] ^ (c >> 8);
    return ~c;
}

bool crcMatches(Bytes file, std::size_t end) { return crc32(file.first(end)) == be32(file, end); }

Failure fail(Error error, std::size_t offset, bool inInputData = false) { return {error, offset, inInputData}; }

std::optional<RaceTime> decodeTime(Bytes b, std::size_t at) {
    const std::uint32_t v = be24(b, at);
    RaceTime t{std::uint8_t(v >> 17), std::uint8_t(v >> 10 & 0x7F), std::uint16_t(v & 0x3FF)};
    if (t.seconds >= 60 || t.milliseconds >= 1000) return std::nullopt;
    return t;
}

// Fills `header` from the fixed 0x88-byte block. Reads nothing past 0x20.
std::optional<Failure> decodeHeader(Bytes file, const Limits& limits, Header& header) {
    if (file.size() > limits.maxFileSize) return fail(Error::TooLarge, limits.maxFileSize);
    if (file.size() < kHeaderSize + 4) return fail(Error::TooSmall, file.size());
    if (!std::equal(file.begin(), file.begin() + 4, "RKGD")) return fail(Error::BadMagic, 0);
    if (limits.verifyChecksum && !crcMatches(file, file.size() - 4)) return fail(Error::BadChecksum, file.size() - 4);

    const auto finish = decodeTime(file, 0x04);
    if (!finish) return fail(Error::BadTime, 0x04);
    header.finishTime = *finish;
    header.courseId = file[0x07] >> 2;

    const std::uint32_t ids = be32(file, 0x08);
    header.vehicleId = ids >> 26;
    header.driverId = ids >> 20 & 0x3F;
    header.yearSince2000 = ids >> 13 & 0x7F;
    header.month = ids >> 9 & 0x0F;
    header.day = ids >> 4 & 0x1F;
    const std::uint8_t controller = ids & 0x0F;
    if (limits.requireKnownIds) {
        if (header.vehicleId >= kVehicleCount) return fail(Error::UnknownId, 0x08);
        if (header.driverId >= kDriverCount) return fail(Error::UnknownId, 0x08);
        if (controller > 3) return fail(Error::UnknownId, 0x0B);
    }
    header.controller = Controller(controller);

    const std::uint16_t flags = be16(file, 0x0C);
    header.compressed = flags >> 11 & 1;
    header.ghostType = flags >> 2 & 0x7F;
    header.automaticDrift = flags >> 1 & 1;
    header.unknownBits =
        std::uint16_t((file[0x07] & 3) << 7 | (flags >> 12) << 3 | (flags >> 9 & 3) << 1 | (flags & 1));
    header.inputDataSize = be16(file, 0x0E);

    header.lapCount = file[0x10];
    if (header.lapCount == 0) return fail(Error::BadLapCount, 0x10);
    for (std::size_t lap = 0; lap < header.storedSplitCount(); ++lap) {
        const std::size_t at = 0x11 + 3 * lap;
        const auto split = decodeTime(file, at);
        if (!split) return fail(Error::BadTime, at);
        header.lapSplits[lap] = *split;
    }
    return std::nullopt;
}

// Yaz0-style decoder for the Yaz1 payload. Produces exactly `size` bytes.
std::optional<std::vector<std::uint8_t>> decompress(Bytes src, std::size_t size, std::size_t& failOffset) {
    std::vector<std::uint8_t> out;
    out.reserve(size);
    std::size_t in = 0;
    while (out.size() < size) {
        if (in >= src.size()) return failOffset = in, std::nullopt;
        const std::uint8_t code = src[in++];
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (code >> bit & 1) {
                if (in >= src.size()) return failOffset = in, std::nullopt;
                out.push_back(src[in++]);
                continue;
            }
            if (in + 2 > src.size()) return failOffset = in, std::nullopt;
            const std::size_t start = in;
            const std::size_t distance = ((src[in] & 0x0F) << 8 | src[in + 1]) + 1;
            std::size_t length = src[in] >> 4;
            in += 2;
            if (length == 0) {
                if (in >= src.size()) return failOffset = in, std::nullopt;
                length = src[in++] + 0x12u;
            } else {
                length += 2;
            }
            if (distance > out.size() || length > size - out.size()) return failOffset = start, std::nullopt;
            for (std::size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
        }
    }
    return out;
}

// Recognises "<data><u32 size><4-byte tag>" between the original CRC (ending
// at `base`) and the final CRC. The original CRC must validate.
std::optional<Footer> readFooter(Bytes file, std::size_t base) {
    const std::size_t n = file.size();
    if (base < kHeaderSize + 4 || base + 4 + 8 > n) return std::nullopt;
    const std::size_t extra = n - 4 - base;
    const std::uint32_t declared = be32(file, n - 12);
    if (declared != extra && std::uint64_t(declared) + 8 != extra) return std::nullopt;
    Footer footer;
    for (std::size_t i = 0; i < 4; ++i) {
        const std::uint8_t c = file[n - 8 + i];
        if (c < 0x20 || c > 0x7E) return std::nullopt;
        footer.magic[i] = char(c);
    }
    if (!crcMatches(file, base - 4)) return std::nullopt;
    footer.size = std::uint32_t(extra);
    return footer;
}

}  // namespace

struct Parser {
    static std::optional<Failure> decodeInputs(Bytes data, const Limits& limits, Ghost& ghost) {
        auto failAt = [](Error error, std::size_t at) { return fail(error, at, true); };
        if (data.size() < kInputHeaderSize) return failAt(Error::BadInputCounts, 0);
        const std::size_t counts[3] = {be16(data, 0), be16(data, 2), be16(data, 4)};
        if (kInputHeaderSize + 2 * (counts[0] + counts[1] + counts[2]) > data.size())
            return failAt(Error::BadInputCounts, 0);

        std::size_t at = kInputHeaderSize;
        std::uint64_t totals[3] = {};
        auto addRun = [&](int stream, std::size_t ticks, std::vector<std::uint32_t>& ends) -> bool {
            totals[stream] += ticks;
            if (totals[stream] > limits.maxTicks) return false;
            ends.push_back(std::uint32_t(totals[stream]));
            return true;
        };
        for (std::size_t i = 0; i < counts[0]; ++i, at += 2) {
            const ButtonRun run{data[at], data[at + 1]};
            if (run.ticks == 0) return failAt(Error::BadInputEntry, at);
            if (!addRun(0, run.ticks, ghost.buttonEnds)) return failAt(Error::TooManyTicks, at);
            ghost.buttons.push_back(run);
        }
        for (std::size_t i = 0; i < counts[1]; ++i, at += 2) {
            const StickRun run{std::uint8_t(data[at] >> 4), std::uint8_t(data[at] & 0x0F), data[at + 1]};
            if (run.horizontal > kMaxStickValue || run.vertical > kMaxStickValue || run.ticks == 0)
                return failAt(Error::BadInputEntry, at);
            if (!addRun(1, run.ticks, ghost.stickEnds)) return failAt(Error::TooManyTicks, at);
            ghost.sticks.push_back(run);
        }
        for (std::size_t i = 0; i < counts[2]; ++i, at += 2) {
            const std::uint8_t trick = data[at] >> 4;
            const std::uint16_t ticks = std::uint16_t((data[at] & 0x0F) << 8 | data[at + 1]);
            if (trick > kMaxTrick || ticks == 0) return failAt(Error::BadInputEntry, at);
            if (!addRun(2, ticks, ghost.trickEnds)) return failAt(Error::TooManyTicks, at);
            ghost.tricks.push_back({Trick(trick), ticks});
        }
        if (totals[0] == 0) return failAt(Error::BadInputCounts, 0);
        if (totals[0] != totals[1] || totals[0] != totals[2]) return failAt(Error::StreamLengthMismatch, at);
        ghost.tickCount = std::uint32_t(totals[0]);
        return std::nullopt;
    }

    static Result<Ghost> parse(Bytes file, const Limits& limits) {
        Ghost ghost;
        if (auto failure = decodeHeader(file, limits, ghost.header)) return {std::nullopt, *failure};
        const Header& header = ghost.header;
        const std::size_t n = file.size();

        std::vector<std::uint8_t> inflated;
        Bytes inputs;
        if (header.compressed) {
            if (n < kCompressedLengthOffset + 4 + kYazHeaderSize + 4) return {std::nullopt, fail(Error::TooSmall, n)};
            const std::uint64_t length = be32(file, kCompressedLengthOffset);
            const std::uint64_t base = kCompressedLengthOffset + 4 + length + 4;
            if (length < kYazHeaderSize || base > n) return {std::nullopt, fail(Error::BadLayout, kCompressedLengthOffset)};
            if (base < n) {
                ghost.footer = readFooter(file, std::size_t(base));
                if (!ghost.footer) return {std::nullopt, fail(Error::BadLayout, std::size_t(base))};
            }
            const std::size_t yaz = kCompressedLengthOffset + 4;
            if (!std::equal(file.begin() + yaz, file.begin() + yaz + 4, "Yaz1"))
                return {std::nullopt, fail(Error::BadCompression, yaz)};
            if (be32(file, yaz + 4) != header.inputDataSize) return {std::nullopt, fail(Error::BadCompression, yaz + 4)};
            std::size_t failOffset = 0;
            const Bytes payload = file.subspan(yaz + kYazHeaderSize, std::size_t(length) - kYazHeaderSize);
            auto out = decompress(payload, header.inputDataSize, failOffset);
            if (!out) return {std::nullopt, fail(Error::BadCompression, yaz + kYazHeaderSize + failOffset)};
            inflated = std::move(*out);
            inputs = inflated;
        } else {
            std::size_t base = n;
            const std::uint32_t declared = be32(file, n - 12);
            for (const std::uint64_t extra : {std::uint64_t(declared), std::uint64_t(declared) + 8}) {
                if (extra + 4 > n) continue;
                if (auto footer = readFooter(file, std::size_t(n - 4 - extra))) {
                    ghost.footer = footer;
                    base = std::size_t(n - 4 - extra);
                    break;
                }
            }
            if (kHeaderSize + header.inputDataSize > base - 4) return {std::nullopt, fail(Error::BadLayout, 0x0E)};
            inputs = file.subspan(kHeaderSize, header.inputDataSize);
        }

        if (auto failure = decodeInputs(inputs, limits, ghost)) return {std::nullopt, *failure};
        return {std::move(ghost), {}};
    }
};

bool Header::splitsMatchFinish() const {
    if (lapCount > kMaxStoredSplits) return false;
    std::uint32_t sum = 0;
    for (std::size_t lap = 0; lap < lapCount; ++lap) sum += lapSplits[lap].totalMilliseconds();
    return sum == finishTime.totalMilliseconds();
}

std::optional<ControllerFrame> Ghost::frameAt(std::uint32_t tick) const {
    if (tick >= tickCount) return std::nullopt;
    auto run = [tick](const std::vector<std::uint32_t>& ends) {
        return std::size_t(std::upper_bound(ends.begin(), ends.end(), tick) - ends.begin());
    };
    const std::size_t b = run(buttonEnds), s = run(stickEnds), t = run(trickEnds);
    // Only reachable for a Ghost assembled by hand rather than by parse().
    if (b >= buttons.size() || s >= sticks.size() || t >= tricks.size()) return std::nullopt;
    return ControllerFrame{buttons[b].buttons, sticks[s].horizontal, sticks[s].vertical, tricks[t].trick};
}

std::vector<ControllerFrame> Ghost::frames() const {
    std::vector<ControllerFrame> out(tickCount);
    std::size_t tick = 0;
    for (const ButtonRun& run : buttons)
        for (std::size_t i = 0; i < run.ticks && tick < out.size(); ++i) out[tick++].buttons = run.buttons;
    tick = 0;
    for (const StickRun& run : sticks)
        for (std::size_t i = 0; i < run.ticks && tick < out.size(); ++i, ++tick) {
            out[tick].horizontal = run.horizontal;
            out[tick].vertical = run.vertical;
        }
    tick = 0;
    for (const TrickRun& run : tricks)
        for (std::size_t i = 0; i < run.ticks && tick < out.size(); ++i) out[tick++].trick = run.trick;
    return out;
}

std::string_view toString(Error error) {
    switch (error) {
        case Error::None: return "none";
        case Error::TooSmall: return "file too small";
        case Error::TooLarge: return "file exceeds size limit";
        case Error::BadMagic: return "missing RKGD magic";
        case Error::BadChecksum: return "CRC32 mismatch";
        case Error::BadTime: return "invalid time field";
        case Error::BadLapCount: return "lap count is zero";
        case Error::UnknownId: return "unknown vehicle, driver or controller";
        case Error::BadLayout: return "inconsistent section sizes or trailing data";
        case Error::BadCompression: return "invalid Yaz1 data";
        case Error::BadInputCounts: return "input counts exceed data or record no ticks";
        case Error::BadInputEntry: return "invalid input run";
        case Error::StreamLengthMismatch: return "input streams differ in length";
        case Error::TooManyTicks: return "input exceeds tick limit";
        case Error::Io: return "file could not be read";
    }
    return "unknown";
}

Result<Header> parseHeader(Bytes file, const Limits& limits) {
    Header header;
    if (auto failure = decodeHeader(file, limits, header)) return {std::nullopt, *failure};
    return {header, {}};
}

Result<Ghost> parse(Bytes file, const Limits& limits) { return Parser::parse(file, limits); }

namespace {

std::optional<std::vector<std::uint8_t>> readBounded(const std::filesystem::path& path, std::size_t limit,
                                                     Failure& failure) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return failure = fail(Error::Io, 0), std::nullopt;
    if (size > limit) return failure = fail(Error::TooLarge, limit), std::nullopt;
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size())) || in.peek() != EOF)
        return failure = fail(Error::Io, 0), std::nullopt;
    return data;
}

}  // namespace

Result<Ghost> parseFile(const std::filesystem::path& path, const Limits& limits) {
    Failure failure;
    auto data = readBounded(path, limits.maxFileSize, failure);
    if (!data) return {std::nullopt, failure};
    return parse(*data, limits);
}

Result<Header> parseHeaderFile(const std::filesystem::path& path, const Limits& limits) {
    Failure failure;
    auto data = readBounded(path, limits.maxFileSize, failure);
    if (!data) return {std::nullopt, failure};
    return parseHeader(*data, limits);
}

// Course order follows the course archive name table in the retail game.
constexpr std::array<Name, 32> kCourses{{
    {"castle_course", "Mario Circuit"},
    {"farm_course", "Moo Moo Meadows"},
    {"kinoko_course", "Mushroom Gorge"},
    {"volcano_course", "Grumble Volcano"},
    {"factory_course", "Toad's Factory"},
    {"shopping_course", "Coconut Mall"},
    {"boardcross_course", "DK Summit"},
    {"truck_course", "Wario's Gold Mine"},
    {"beginner_course", "Luigi Circuit"},
    {"senior_course", "Daisy Circuit"},
    {"ridgehighway_course", "Moonview Highway"},
    {"treehouse_course", "Maple Treeway"},
    {"koopa_course", "Bowser's Castle"},
    {"rainbow_course", "Rainbow Road"},
    {"desert_course", "Dry Dry Ruins"},
    {"water_course", "Koopa Cape"},
    {"old_peach_gc", "GCN Peach Beach"},
    {"old_mario_gc", "GCN Mario Circuit"},
    {"old_waluigi_gc", "GCN Waluigi Stadium"},
    {"old_donkey_gc", "GCN DK Mountain"},
    {"old_falls_ds", "DS Yoshi Falls"},
    {"old_desert_ds", "DS Desert Hills"},
    {"old_garden_ds", "DS Peach Gardens"},
    {"old_town_ds", "DS Delfino Square"},
    {"old_mario_sfc", "SNES Mario Circuit 3"},
    {"old_obake_sfc", "SNES Ghost Valley 2"},
    {"old_mario_64", "N64 Mario Raceway"},
    {"old_sherbet_64", "N64 Sherbet Land"},
    {"old_koopa_64", "N64 Bowser's Castle"},
    {"old_donkey_64", "N64 DK's Jungle Parkway"},
    {"old_koopa_gba", "GBA Bowser Castle 3"},
    {"old_heyho_gba", "GBA Shy Guy Beach"},
}};

constexpr std::array<Name, kVehicleCount> kVehicles{{
    {"sdf_kart", "Standard Kart S"}, {"mdf_kart", "Standard Kart M"}, {"ldf_kart", "Standard Kart L"},
    {"sa_kart", "Booster Seat"},     {"ma_kart", "Classic Dragster"}, {"la_kart", "Offroader"},
    {"sb_kart", "Mini Beast"},       {"mb_kart", "Wild Wing"},        {"lb_kart", "Flame Flyer"},
    {"sc_kart", "Cheep Charger"},    {"mc_kart", "Super Blooper"},    {"lc_kart", "Piranha Prowler"},
    {"sd_kart", "Tiny Titan"},       {"md_kart", "Daytripper"},       {"ld_kart", "Jetsetter"},
    {"se_kart", "Blue Falcon"},      {"me_kart", "Sprinter"},         {"le_kart", "Honeycoupe"},
    {"sdf_bike", "Standard Bike S"}, {"mdf_bike", "Standard Bike M"}, {"ldf_bike", "Standard Bike L"},
    {"sa_bike", "Bullet Bike"},      {"ma_bike", "Mach Bike"},        {"la_bike", "Flame Runner"},
    {"sb_bike", "Bit Bike"},         {"mb_bike", "Sugarscoot"},       {"lb_bike", "Wario Bike"},
    {"sc_bike", "Quacker"},          {"mc_bike", "Zip Zip"},          {"lc_bike", "Shooting Star"},
    {"sd_bike", "Magikruiser"},      {"md_bike", "Sneakster"},        {"ld_bike", "Spear"},
    {"se_bike", "Jet Bubble"},       {"me_bike", "Dolphin Dasher"},   {"le_bike", "Phantom"},
}};

constexpr std::array<std::string_view, kDriverCount> kDrivers{
    "Mario",
    "Baby Peach",
    "Waluigi",
    "Bowser",
    "Baby Daisy",
    "Dry Bones",
    "Baby Mario",
    "Luigi",
    "Toad",
    "Donkey Kong",
    "Yoshi",
    "Wario",
    "Baby Luigi",
    "Toadette",
    "Koopa Troopa",
    "Daisy",
    "Peach",
    "Birdo",
    "Diddy Kong",
    "King Boo",
    "Bowser Jr.",
    "Dry Bowser",
    "Funky Kong",
    "Rosalina",
    "Small Mii, outfit A, male",
    "Small Mii, outfit A, female",
    "Small Mii, outfit B, male",
    "Small Mii, outfit B, female",
    "Small Mii, outfit C, male",
    "Small Mii, outfit C, female",
    "Medium Mii, outfit A, male",
    "Medium Mii, outfit A, female",
    "Medium Mii, outfit B, male",
    "Medium Mii, outfit B, female",
    "Medium Mii, outfit C, male",
    "Medium Mii, outfit C, female",
    "Large Mii, outfit A, male",
    "Large Mii, outfit A, female",
    "Large Mii, outfit B, male",
    "Large Mii, outfit B, female",
    "Large Mii, outfit C, male",
    "Large Mii, outfit C, female",
    "Medium Mii",
    "Small Mii",
    "Large Mii",
    "Peach, biker outfit",
    "Daisy, biker outfit",
    "Rosalina, biker outfit",
};

std::optional<Name> courseName(std::uint8_t id) {
    if (id >= kCourses.size()) return std::nullopt;
    return kCourses[id];
}
std::optional<Name> vehicleName(std::uint8_t id) {
    if (id >= kVehicles.size()) return std::nullopt;
    return kVehicles[id];
}
std::optional<std::string_view> driverName(std::uint8_t id) {
    if (id >= kDrivers.size()) return std::nullopt;
    return kDrivers[id];
}
std::string_view controllerName(Controller controller) {
    switch (controller) {
        case Controller::WiiWheel: return "Wii Wheel";
        case Controller::WiiRemoteNunchuk: return "Wii Remote and Nunchuk";
        case Controller::ClassicController: return "Classic Controller";
        case Controller::GameCubeController: return "GameCube controller";
    }
    return "unknown";
}

std::optional<std::filesystem::path> findStaffGhost(const std::filesystem::path& timeAttackDir, std::uint8_t courseId,
                                                    StaffLevel level) {
    const char* folder = level == StaffLevel::Normal ? "ghost1" : "ghost2";
    const std::uint8_t type = level == StaffLevel::Normal ? kGhostTypeNormalStaff : kGhostTypeExpertStaff;
    std::optional<std::filesystem::path> found;
    for (int number = 0; number < 32; ++number) {
        const std::string name = std::string(folder) + "_comp_" + char('0' + number / 10) + char('0' + number % 10) + ".rkg";
        const auto path = timeAttackDir / folder / name;
        const auto header = parseHeaderFile(path);
        if (!header || header.value->courseId != courseId || header.value->ghostType != type) continue;
        if (found) return std::nullopt;  // ambiguous
        found = path;
    }
    return found;
}

namespace {

bool isHex(std::string_view s) {
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// Removes "\c{...}" text colour escapes.
std::string stripEscapes(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s.compare(i, 3, "\\c{") == 0) {
            const std::size_t close = s.find('}', i);
            if (close != std::string_view::npos) {
                i = close;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = char(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

std::optional<std::vector<TrackEntry>> loadTrackList(const std::filesystem::path& ghostsDir, TrackSet set) {
    const auto path = ghostsDir / (set == TrackSet::Retro ? "FolderToTrackNameRT.txt" : "FolderToTrackNameCT.txt");
    Failure failure;
    const auto data = readBounded(path, 1u << 20, failure);
    if (!data) return std::nullopt;
    const std::string_view text(reinterpret_cast<const char*>(data->data()), data->size());
    std::vector<TrackEntry> tracks;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = trim(text.substr(start, end - start));
        start = end + 1;
        if (line.empty()) continue;
        const std::size_t eq = line.rfind('=');
        if (eq == std::string_view::npos || tracks.size() > 0xFFFF) return std::nullopt;
        const std::string_view id = trim(line.substr(eq + 1));
        if (id.size() != 8 || !isHex(id)) return std::nullopt;
        tracks.push_back({set, std::uint16_t(tracks.size()), stripEscapes(trim(line.substr(0, eq))), upper(id)});
    }
    return tracks;
}

std::optional<TrackEntry> findTrack(const std::vector<TrackEntry>& tracks, std::string_view query) {
    const auto match = [&](auto predicate) -> std::optional<TrackEntry> {
        const auto it = std::find_if(tracks.begin(), tracks.end(), predicate);
        if (it == tracks.end()) return std::nullopt;
        return *it;
    };
    if (query.size() == 8 && isHex(query)) {
        const std::string id = upper(query);
        if (auto found = match([&](const TrackEntry& t) { return t.id == id; })) return found;
    }
    if (!query.empty() && query.size() <= 5 &&
        std::all_of(query.begin(), query.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
        const unsigned long index = std::stoul(std::string(query));
        return match([&](const TrackEntry& t) { return t.index == index; });
    }
    return match([&](const TrackEntry& t) { return t.name == query; });
}

std::optional<std::filesystem::path> findExpertGhost(const std::filesystem::path& ghostsDir, const TrackEntry& track,
                                                     Variant variant) {
    const char* suffix = variant == Variant::Cc150 ? "_150.rkg" : variant == Variant::Cc200 ? "_200.rkg" : "_v1_150.rkg";
    const auto path = ghostsDir / (track.set == TrackSet::Retro ? "ExpertsRT" : "ExpertsCT") /
                      (std::to_string(track.index) + suffix);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
    return path;
}

}  // namespace rkg
