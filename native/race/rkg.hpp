// Standalone reader for RKG time trial ghost files: header, finish and lap
// times, Yaz1 compression and the three run-length controller streams.
// Personal data (Mii, country, region, location and trailing footers) is
// never decoded or exposed.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rkg {

inline constexpr std::size_t kHeaderSize = 0x88;
// Input frames recorded before the race clock starts, measured on all supplied
// ghosts (see README). An empirical constant, not a field of the file.
inline constexpr std::uint32_t kObservedCountdownTicks = 240;
inline constexpr double kTicksPerSecond = 60000.0 / 1001.0;

struct RaceTime {
    std::uint8_t minutes = 0;  // 7 bits
    std::uint8_t seconds = 0;  // 7 bits, validated < 60
    std::uint16_t milliseconds = 0;  // 10 bits, validated < 1000

    std::uint32_t totalMilliseconds() const { return minutes * 60000u + seconds * 1000u + milliseconds; }
    friend bool operator==(const RaceTime&, const RaceTime&) = default;
};

enum class Controller : std::uint8_t { WiiWheel = 0, WiiRemoteNunchuk = 1, ClassicController = 2, GameCubeController = 3 };

inline constexpr std::uint8_t kGhostTypeNormalStaff = 0x25;
inline constexpr std::uint8_t kGhostTypeExpertStaff = 0x26;
inline constexpr std::size_t kMaxStoredSplits = 5;

struct Header {
    RaceTime finishTime;
    std::uint8_t courseId = 0;  // 6 bits; retail race courses are 0..31
    std::uint8_t vehicleId = 0;  // 6 bits, validated < 36
    std::uint8_t driverId = 0;  // 6 bits, validated < 48
    std::uint8_t yearSince2000 = 0;  // 7 bits, unvalidated
    std::uint8_t month = 0;  // 4 bits, unvalidated
    std::uint8_t day = 0;  // 5 bits, unvalidated
    Controller controller = Controller::WiiWheel;
    bool compressed = false;
    std::uint8_t ghostType = 0;  // 7 bits
    bool automaticDrift = false;
    std::uint16_t inputDataSize = 0;  // decompressed controller data size
    std::uint8_t lapCount = 0;
    // Only min(lapCount, 5) splits exist in the format; the rest stay zero.
    std::array<RaceTime, kMaxStoredSplits> lapSplits{};
    // Undocumented bits kept for diagnostics: 0x07 bits 1..0, 0x0C bits 15..12,
    // 0x0C bits 10..9 and 0x0D bit 0, packed in that order.
    std::uint16_t unknownBits = 0;

    // Retro Rewind's transmission for this recording, 0x0C bits 10..9.
    unsigned transmission() const { return unknownBits >> 1 & 3; }

    std::size_t storedSplitCount() const { return lapCount < kMaxStoredSplits ? lapCount : kMaxStoredSplits; }
    // True when every lap is stored and the splits add up to the finish time.
    bool splitsMatchFinish() const;
};

enum Button : std::uint8_t {
    kAccelerate = 0x01,
    kBrake = 0x02,
    kItem = 0x04,
    kDrift = 0x08,
    // Retro Rewind's dedicated brake drift (803C9060). 0x20 occurs in the supplied data but its
    // meaning is unknown.
    kBrakeDrift = 0x10,
    kUnknownButtons = 0xF0,
};

enum class Trick : std::uint8_t { None = 0, Up = 1, Down = 2, Left = 3, Right = 4 };

struct ButtonRun {
    std::uint8_t buttons;
    std::uint8_t ticks;  // 1..255
};
struct StickRun {
    std::uint8_t horizontal;  // 0..14, 7 is centred
    std::uint8_t vertical;  // 0..14, 7 is centred
    std::uint8_t ticks;  // 1..255
};
struct TrickRun {
    Trick trick;
    std::uint16_t ticks;  // 1..4095
};

struct ControllerFrame {
    std::uint8_t buttons = 0;
    std::uint8_t horizontal = 7;
    std::uint8_t vertical = 7;
    Trick trick = Trick::None;

    bool held(Button button) const { return (buttons & button) != 0; }
    // Stick position mapped to [-1, 1]; see README for the sign convention.
    float steering() const { return (horizontal - 7) / 7.0f; }
    float pitch() const { return (vertical - 7) / 7.0f; }
    friend bool operator==(const ControllerFrame&, const ControllerFrame&) = default;
};

// An extension block appended by third-party tools after the original CRC.
// Only its tag and size are reported; its contents are never read.
struct Footer {
    std::array<char, 4> magic{};
    std::uint32_t size = 0;  // bytes between the original CRC and the final CRC
};

struct Ghost {
    Header header;
    std::vector<ButtonRun> buttons;
    std::vector<StickRun> sticks;
    std::vector<TrickRun> tricks;
    std::uint32_t tickCount = 0;  // identical for all three streams
    std::optional<Footer> footer;

    // Controller state on a logical tick, or nullopt past the end. O(log n).
    std::optional<ControllerFrame> frameAt(std::uint32_t tick) const;
    // Every tick in order. Bounded by Limits::maxTicks at parse time.
    std::vector<ControllerFrame> frames() const;

private:
    friend struct Parser;
    std::vector<std::uint32_t> buttonEnds, stickEnds, trickEnds;  // exclusive end tick of each run
};

enum class Error : std::uint8_t {
    None,
    TooSmall,
    TooLarge,
    BadMagic,
    BadChecksum,
    BadTime,
    BadLapCount,
    UnknownId,
    BadLayout,
    BadCompression,
    BadInputCounts,
    BadInputEntry,
    StreamLengthMismatch,
    TooManyTicks,
    Io,
};
std::string_view toString(Error error);

struct Limits {
    std::size_t maxFileSize = 1u << 20;
    // One hour of input; the format itself allows several million ticks.
    std::uint32_t maxTicks = 216000;
    bool verifyChecksum = true;
    bool requireKnownIds = true;  // vehicle < 36, driver < 48, controller < 4
};

struct Failure {
    Error error = Error::None;
    std::size_t offset = 0;  // file offset, or offset in decompressed input data
    bool inInputData = false;
};

template <typename T>
struct Result {
    std::optional<T> value;
    Failure failure;

    explicit operator bool() const { return value.has_value(); }
};

Result<Header> parseHeader(std::span<const std::uint8_t> file, const Limits& limits = {});
Result<Ghost> parse(std::span<const std::uint8_t> file, const Limits& limits = {});
Result<Ghost> parseFile(const std::filesystem::path& path, const Limits& limits = {});
Result<Header> parseHeaderFile(const std::filesystem::path& path, const Limits& limits = {});

// Reference data: retail identifiers, archive or model names and English names.
struct Name {
    std::string_view archive;
    std::string_view english;
};
std::optional<Name> courseName(std::uint8_t courseId);  // 0..31
std::optional<Name> vehicleName(std::uint8_t vehicleId);  // 0..35
std::optional<std::string_view> driverName(std::uint8_t driverId);  // 0..47
std::string_view controllerName(Controller controller);

// Locating supplied staff ghosts.
enum class StaffLevel : std::uint8_t { Normal, Expert };

// Scans <timeAttackDir>/ghost{1,2}/ghost{1,2}_comp_NN.rkg (NN = 00..31) and
// returns the one file whose header has the course and staff ghost type.
// The file number does not follow course IDs, so headers are authoritative.
std::optional<std::filesystem::path> findStaffGhost(const std::filesystem::path& timeAttackDir,
                                                    std::uint8_t courseId, StaffLevel level);

enum class TrackSet : std::uint8_t { Retro, Custom };
enum class Variant : std::uint8_t { Cc150, Cc200, Version1Cc150 };

struct TrackEntry {
    TrackSet set;
    std::uint16_t index;  // entry number (blank lines skipped), also the ghost file number
    std::string name;  // colour escapes removed, UTF-8
    std::string id;  // the 8 hex digits after "=", upper case
};

// Reads FolderToTrackName{RT,CT}.txt from a Retro Rewind Ghosts directory.
std::optional<std::vector<TrackEntry>> loadTrackList(const std::filesystem::path& ghostsDir, TrackSet set);
// Accepts a track index, exact name, or 8-digit id (case insensitive).
std::optional<TrackEntry> findTrack(const std::vector<TrackEntry>& tracks, std::string_view query);
// Experts{RT,CT}/<index>_{150,200,v1_150}.rkg when the file exists.
std::optional<std::filesystem::path> findExpertGhost(const std::filesystem::path& ghostsDir, const TrackEntry& track,
                                                     Variant variant);

}  // namespace rkg
