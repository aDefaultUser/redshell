#pragma once

// The disc as the DVD library sees it: FST entry numbers and paths, backed by the
// layered Vfs (extracted files plus an optional mod overlay). Files that exist only
// in the overlay get entry numbers after the FST's own.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "redshell/vfs.h"

namespace redshell::hle {

class Dvd {
public:
    Dvd(Vfs vfs, std::vector<uint8_t> fst);

    struct Entry {
        std::string path;  // "/Race/Common.szs"; "/" for the root
        bool is_dir = false;
        uint32_t name_offset = 0;  // into the FST string table
        uint32_t disc_offset = 0;  // file: position on disc (as stored), 0 if overlay-only; dir: parent
        uint32_t size_or_next = 0; // file: size; dir: index after its last child
    };

    // DVDConvertPathToEntrynum semantics: absolute or relative to the current
    // directory, case-insensitive, "." and ".." allowed. -1 if missing.
    int32_t entry_for_path(std::string_view path);
    bool change_dir(std::string_view path);
    uint32_t current_dir() const { return current_dir_; }

    const Entry* entry(int32_t index) const;
    uint32_t fst_entry_count() const { return fst_count_; }
    // Size of a file entry as the overlay sees it.
    uint64_t file_size(int32_t index) const;
    // Reads up to out.size() bytes at offset; returns the byte count (0 past the end).
    size_t read(int32_t index, uint64_t offset, std::span<uint8_t> out);

    struct Stats {
        uint64_t reads = 0;
        uint64_t bytes = 0;
        std::vector<std::string> opened;  // distinct paths, in first-open order
    };
    void note_open(int32_t index);
    const Stats& stats() const { return stats_; }
    const Vfs& vfs() const { return vfs_; }

    // Open guest DVDFileInfo blocks: DVDFileInfo address -> entry number.
    std::unordered_map<uint32_t, int32_t>& open_files() { return open_files_; }
    // The open file a DVDFileInfo at `info` refers to: the one opened there, or else one
    // still open whose start and length match, since the DVD library identifies a file
    // by those fields and NW4R's DvdFileStream reads through its own copy of the block.
    // Blocks the guest's own DVDOpen filled from the FST match an FST entry by start.
    std::optional<int32_t> open_file(uint32_t info, uint32_t start, uint32_t length) const;
    // The start a DVDFileInfo records for a file entry.
    uint32_t file_start(int32_t index) const;

private:
    std::optional<int32_t> lookup(const std::string& absolute) const;

    Vfs vfs_;
    std::vector<Entry> entries_;
    uint32_t fst_count_ = 0;
    std::unordered_map<std::string, int32_t> by_path_;  // lowercase path -> entry
    uint32_t current_dir_ = 0;
    Stats stats_;
    std::unordered_map<int32_t, bool> opened_;
    std::unordered_map<uint32_t, int32_t> open_files_;
    // FST file entries by stored disc offset; empty files may share one with the next file.
    std::unordered_map<uint32_t, std::vector<int32_t>> by_start_;
};

}  // namespace redshell::hle
