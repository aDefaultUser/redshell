#include "redshell/vfs.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace redshell {
namespace {

bool equal_ignore_case(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b,
                              [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// Splits a guest path into components, rejecting anything that could escape the root.
std::optional<std::vector<std::string>> components(std::string_view path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = std::min(path.find_first_of("/\\", start), path.size());
        const std::string_view part = path.substr(start, end - start);
        if (part == "..") return std::nullopt;
        if (!part.empty() && part != ".") parts.emplace_back(part);
        start = end + 1;
    }
    return parts;
}

// Every path under `root` matching `parts` case-insensitively; exact spellings come first.
// Mods often mix "race/" and "Race/", so all case variants of a directory are searched.
std::vector<fs::path> find_all(const fs::path& root, std::span<const std::string> parts) {
    std::error_code ec;
    if (parts.empty()) return fs::exists(root, ec) ? std::vector{root} : std::vector<fs::path>{};
    std::vector<fs::path> candidates;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name == parts.front()) {
            candidates.insert(candidates.begin(), it->path());
        } else if (equal_ignore_case(name, parts.front())) {
            candidates.push_back(it->path());
        }
    }
    std::vector<fs::path> found;
    for (const auto& candidate : candidates) {
        auto deeper = find_all(candidate, parts.subspan(1));
        found.insert(found.end(), deeper.begin(), deeper.end());
    }
    return found;
}

std::optional<fs::path> find_in(const fs::path& root, std::span<const std::string> parts) {
    // Fast path: the exact spelling exists.
    fs::path exact = root;
    for (const auto& part : parts) exact /= part;
    std::error_code ec;
    if (fs::exists(exact, ec)) return exact;
    auto found = find_all(root, parts);
    return found.empty() ? std::nullopt : std::optional(std::move(found.front()));
}

std::optional<uint64_t> regular_file_size(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return std::nullopt;
    const auto size = fs::file_size(path, ec);
    return ec ? std::nullopt : std::optional<uint64_t>(size);
}

std::optional<size_t> read_at(const fs::path& path, uint64_t offset, std::span<uint8_t> out) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return std::nullopt;
    if (offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) return std::nullopt;
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<size_t>(file.gcount());
}

// The key a mapped path is stored under: "/a/b", lower-cased.
std::string mapping_key(std::span<const std::string> parts) {
    std::string key;
    for (const std::string& part : parts) key += "/" + part;
    std::ranges::transform(key, key.begin(), [](unsigned char c) { return std::tolower(c); });
    return key;
}

}  // namespace

Vfs::Vfs(fs::path disc_root, std::optional<fs::path> mod_root)
    : disc_root_(std::move(disc_root)), mod_root_(std::move(mod_root)) {}

void Vfs::map_file(std::string_view guest_path, fs::path host) {
    if (const auto parts = components(guest_path)) mapped_[mapping_key(*parts)] = std::move(host);
}

std::optional<fs::path> Vfs::resolve(std::string_view guest_path) const {
    const auto parts = components(guest_path);
    if (!parts) return std::nullopt;
    if (!mapped_.empty()) {
        if (const auto it = mapped_.find(mapping_key(*parts)); it != mapped_.end()) return it->second;
    }
    if (mod_root_) {
        if (auto overridden = find_in(*mod_root_, *parts)) return overridden;
    }
    return find_in(disc_root_, *parts);
}

bool Vfs::is_overridden(std::string_view guest_path) const {
    const auto parts = components(guest_path);
    if (parts && mapped_.contains(mapping_key(*parts))) return true;
    return parts && mod_root_ && find_in(*mod_root_, *parts).has_value();
}

std::optional<uint64_t> Vfs::file_size(std::string_view guest_path) const {
    const auto path = resolve(guest_path);
    return path ? regular_file_size(*path) : std::nullopt;
}

std::optional<std::vector<uint8_t>> Vfs::read_file(std::string_view guest_path) const {
    const auto path = resolve(guest_path);
    const auto size = path ? regular_file_size(*path) : std::nullopt;
    if (!size) return std::nullopt;
    std::vector<uint8_t> bytes(*size);
    const auto read_bytes = read_at(*path, 0, bytes);
    if (!read_bytes || *read_bytes != bytes.size()) return std::nullopt;
    return bytes;
}

std::optional<size_t> Vfs::read(std::string_view guest_path, uint64_t offset, std::span<uint8_t> out) const {
    const auto path = resolve(guest_path);
    return path ? read_at(*path, offset, out) : std::nullopt;
}

std::vector<std::string> Vfs::list_directory(std::string_view guest_path) const {
    const auto parts = components(guest_path);
    if (!parts) return {};
    std::vector<std::string> names;
    std::set<std::string> seen;  // lower-cased, so the mod layer shadows regardless of case
    auto collect = [&](const fs::path& root) {
        for (const auto& dir : find_all(root, *parts)) {
            std::error_code ec;
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                std::string name = it->path().filename().string();
                std::string key = name;
                std::ranges::transform(key, key.begin(), [](unsigned char c) { return std::tolower(c); });
                if (seen.insert(key).second) names.push_back(std::move(name));
            }
        }
    };
    if (mod_root_) collect(*mod_root_);
    collect(disc_root_);
    std::ranges::sort(names);
    return names;
}

}  // namespace redshell
