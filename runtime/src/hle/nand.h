#pragma once

// The console's NAND file system, sandboxed in a host directory. Guest paths are
// absolute ("/title/00010004/524d4350/data/rksys.dat") or relative to the current
// directory, which starts at the title's data directory. Results use the NAND
// library's codes (NAND_RESULT_*). Paths are limited to 64 bytes with the terminator,
// and symbolic links (on Windows, any reparse point, junctions included) inside the
// sandbox are never followed.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace redshell::hle {

// Host file names on Windows: bytes Windows rejects or reinterprets (reserved
// characters, '%', control and non-ASCII bytes, a trailing dot or space, and the first
// letter of a device name such as CON or COM1) become %XX, so a guest name can neither
// form host path syntax nor collide with another. Unescaping accepts only the
// canonical spelling, so the mapping is one to one. Other hosts use guest names as is.
std::string escape_windows_name(std::string_view guest);
std::optional<std::string> unescape_windows_name(std::string_view host);

class Nand {
public:
    static constexpr int32_t kOk = 0;
    static constexpr int32_t kAccess = -1;
    static constexpr int32_t kExists = -6;
    static constexpr int32_t kInvalid = -8;
    static constexpr int32_t kMaxFd = -10;
    static constexpr int32_t kNoExists = -12;
    static constexpr int32_t kNotEmpty = -13;
    static constexpr int32_t kUnknown = -64;

    static constexpr uint8_t kAccessRead = 1;
    static constexpr uint8_t kAccessWrite = 2;
    static constexpr uint8_t kTypeFile = 1;
    static constexpr uint8_t kTypeDir = 2;
    static constexpr size_t kMaxPath = 64;  // FS_MAX_PATH, terminator included

    // `game_code` is the title's game code word (0x524D4350 for RMCP).
    Nand(std::filesystem::path root, uint32_t game_code);
    ~Nand();
    Nand(const Nand&) = delete;
    Nand& operator=(const Nand&) = delete;

    const std::string& home_dir() const { return home_; }
    const std::string& current_dir() const { return current_; }
    int32_t change_dir(std::string_view path);
    // Absolute guest path for `path`; nullopt if it is malformed, too long or escapes the root.
    std::optional<std::string> absolute(std::string_view path) const;
    std::filesystem::path host_path(const std::string& absolute) const;

    // Returns a descriptor (> 0) or an error.
    int32_t open(std::string_view path, uint8_t access);
    int32_t close(int32_t fd);
    int32_t read(int32_t fd, std::span<uint8_t> out);
    int32_t write(int32_t fd, std::span<const uint8_t> data);
    // whence: 0 = set, 1 = current, 2 = end. Returns the new position.
    int32_t seek(int32_t fd, int32_t offset, int32_t whence);
    int32_t length(int32_t fd, uint32_t* length) const;

    int32_t create(std::string_view path);
    int32_t create_dir(std::string_view path);
    int32_t remove(std::string_view path);
    // NANDMove: moves `path` into the existing directory `destination_dir`, keeping its name.
    int32_t move(std::string_view path, std::string_view destination_dir);
    // ISFS_Rename: `destination` is the new full path of the file or directory.
    int32_t rename(std::string_view path, std::string_view destination);
    int32_t type(std::string_view path, uint8_t* type) const;
    // ISFS_ReadDir: the names of the files and directories in `path`, sorted.
    int32_t read_dir(std::string_view path, std::vector<std::string>* names) const;

    struct Stats {
        std::vector<std::string> created;
        std::vector<std::string> opened;
        uint64_t bytes_read = 0;
        uint64_t bytes_written = 0;
    };
    const Stats& stats() const { return stats_; }

private:
    struct OpenFile {
        intptr_t host_file;  // a POSIX descriptor or a Windows HANDLE
        std::string path;
        uint8_t access;
    };

    // Type of the host entry behind a guest path, without following symbolic links.
    // A symlink anywhere below the root reports `symlink`, which callers refuse.
    std::filesystem::file_type host_type(const std::string& absolute) const;
    int32_t rename_host(const std::string& from, const std::string& to);

    std::filesystem::path root_;
    std::string home_;
    std::string current_;
    std::unordered_map<int32_t, OpenFile> files_;
    int32_t next_fd_ = 1;  // a zeroed NANDFileInfo (fd 0) never names an open file
    Stats stats_;
};

}  // namespace redshell::hle
