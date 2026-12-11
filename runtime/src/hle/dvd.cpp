#include "hle/dvd.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>
#include <system_error>

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

uint32_t be32(const std::vector<uint8_t>& bytes, size_t at) {
    return (uint32_t{bytes[at]} << 24) | (uint32_t{bytes[at + 1]} << 16) | (uint32_t{bytes[at + 2]} << 8) | bytes[at + 3];
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text;
}

// Joins `path` onto directory `base` and resolves "." and "..".
std::string normalize(const std::string& base, std::string_view path) {
    std::vector<std::string> parts;
    auto push_all = [&parts](std::string_view text) {
        size_t start = 0;
        while (start <= text.size()) {
            const size_t end = std::min(text.find('/', start), text.size());
            const std::string_view part = text.substr(start, end - start);
            if (part == "..") {
                if (!parts.empty()) parts.pop_back();
            } else if (!part.empty() && part != ".") {
                parts.emplace_back(part);
            }
            start = end + 1;
        }
    };
    if (path.empty() || path.front() != '/') push_all(base);
    push_all(path);
    std::string out;
    for (const std::string& part : parts) out += "/" + part;
    return out.empty() ? "/" : out;
}

}  // namespace

Dvd::Dvd(Vfs vfs, std::vector<uint8_t> fst) : vfs_(std::move(vfs)) {
    if (fst.size() < 12 || (fst[0] & 1) == 0) throw std::runtime_error("fst.bin does not start with a root directory");
    fst_count_ = be32(fst, 8);
    const size_t strings = size_t{fst_count_} * 12;
    if (fst_count_ == 0 || strings > fst.size()) throw std::runtime_error("fst.bin entry count is out of range");
    entries_.resize(fst_count_);
    entries_[0] = Entry{"/", true, 0, 0, fst_count_};
    // Directories end at their `next` index; a stack of (end, path) tracks the parents.
    std::vector<std::pair<uint32_t, std::string>> dirs{{fst_count_, ""}};
    for (uint32_t i = 1; i < fst_count_; ++i) {
        while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
        Entry& entry = entries_[i];
        entry.is_dir = fst[i * 12] & 1;
        entry.name_offset = be32(fst, i * 12) & 0x00FFFFFF;
        entry.disc_offset = be32(fst, i * 12 + 4);
        entry.size_or_next = be32(fst, i * 12 + 8);
        std::string name;
        for (size_t at = strings + entry.name_offset; at < fst.size() && fst[at] != 0; ++at) name.push_back(fst[at]);
        entry.path = dirs.back().second + "/" + name;
        by_path_[lower(entry.path)] = static_cast<int32_t>(i);
        if (entry.is_dir) {
            dirs.emplace_back(entry.size_or_next, entry.path);
        } else {
            by_start_[entry.disc_offset].push_back(static_cast<int32_t>(i));
        }
    }
    by_path_["/"] = 0;
}

std::optional<int32_t> Dvd::lookup(const std::string& absolute) const {
    const auto it = by_path_.find(lower(absolute));
    if (it == by_path_.end()) return std::nullopt;
    return it->second;
}

int32_t Dvd::entry_for_path(std::string_view path) {
    const std::string absolute = normalize(entries_[current_dir_].path, path);
    if (const auto index = lookup(absolute)) return *index;
    // A file added by the mod overlay: give it a stable entry number past the FST.
    // Only regular files: the DVD library has no way to open an overlay-only directory.
    const auto host = vfs_.is_overridden(absolute) ? vfs_.resolve(absolute) : std::nullopt;
    std::error_code error;
    if (host && std::filesystem::is_regular_file(*host, error)) {
        const auto index = static_cast<int32_t>(entries_.size());
        entries_.push_back(Entry{absolute, false, 0, 0, 0});
        by_path_[lower(absolute)] = index;
        return index;
    }
    return -1;
}

bool Dvd::change_dir(std::string_view path) {
    const int32_t index = entry_for_path(path);
    if (index < 0 || !entries_[index].is_dir) return false;
    current_dir_ = static_cast<uint32_t>(index);
    return true;
}

const Dvd::Entry* Dvd::entry(int32_t index) const {
    return index >= 0 && static_cast<size_t>(index) < entries_.size() ? &entries_[index] : nullptr;
}

uint64_t Dvd::file_size(int32_t index) const {
    const Entry* e = entry(index);
    if (e == nullptr || e->is_dir) return 0;
    return vfs_.file_size(e->path).value_or(e->size_or_next);
}

size_t Dvd::read(int32_t index, uint64_t offset, std::span<uint8_t> out) {
    const Entry* e = entry(index);
    if (e == nullptr || e->is_dir) return 0;
    const size_t count = vfs_.read(e->path, offset, out).value_or(0);
    ++stats_.reads;
    stats_.bytes += count;
    return count;
}

uint32_t Dvd::file_start(int32_t index) const {
    if (index < 0 || static_cast<size_t>(index) >= entries_.size()) return 0;
    // Overlay-only files are not on the disc. Disc offsets are stored divided by 4, so
    // real ones stay below 2^31 and these cannot collide with them.
    if (static_cast<uint32_t>(index) >= fst_count_) return 0x80000000u + static_cast<uint32_t>(index);
    const Entry* e = entry(index);
    return e ? e->disc_offset : 0;
}

std::optional<int32_t> Dvd::open_file(uint32_t info, uint32_t start, uint32_t length) const {
    // The block a file was opened in, unless the guest has since copied another open
    // file's start and length over it (a stale, unclosed DVDFileInfo reused).
    if (const auto it = open_files_.find(info); it != open_files_.end()) {
        const int32_t index = it->second;
        if ((start == 0 && length == 0) || (file_start(index) == start && file_size(index) == length)) return index;
    }
    for (const auto& [address, index] : open_files_) {
        if (file_start(index) == start && file_size(index) == length) return index;
    }
    if (const auto it = by_start_.find(start); it != by_start_.end()) {
        for (const int32_t index : it->second) {
            if (file_size(index) == length) return index;
        }
    }
    return std::nullopt;
}

void Dvd::note_open(int32_t index) {
    if (opened_.emplace(index, true).second) {
        if (const Entry* e = entry(index)) stats_.opened.push_back(e->path);
    }
}

// ---------------------------------------------------------------- handlers

namespace {

// DVDCommandBlock / DVDFileInfo fields.
constexpr uint32_t kCbState = 0x0C;
constexpr uint32_t kCbOffset = 0x10;
constexpr uint32_t kCbLength = 0x14;
constexpr uint32_t kCbAddr = 0x18;
constexpr uint32_t kCbTransferred = 0x20;
constexpr uint32_t kCbCallback = 0x28;
constexpr uint32_t kFileStart = 0x30;
constexpr uint32_t kFileLength = 0x34;
constexpr uint32_t kFileCallback = 0x38;
constexpr uint32_t kFileInfoSize = 0x3C;
constexpr uint32_t kStateEnd = 0;
constexpr uint32_t kStateBusy = 1;

constexpr uint32_t kCommandBlockSize = 0x30;
constexpr uint32_t kDirSize = 12;
constexpr uint32_t kDirEntrySize = 12;

Dvd& dvd() { return System::get().dvd(); }

std::unordered_map<uint32_t, int32_t>& open_files() { return dvd().open_files(); }

bool open_entry(Memory& mem, int32_t index, uint32_t info) {
    if (!fill(mem, info, kFileInfoSize, 0)) return false;
    mem.write32(info + kFileStart, dvd().file_start(index));
    mem.write32(info + kFileLength, static_cast<uint32_t>(dvd().file_size(index)));
    mem.write32(info + kCbState, kStateEnd);
    open_files()[info] = index;
    dvd().note_open(index);
    return true;
}

// Reads into guest memory; returns the byte count (short at the end of the file) or -1.
int32_t read_into(Memory& mem, uint32_t info, uint32_t address, uint32_t length, uint32_t offset) {
    if (!valid_guest_ptr(info, kFileInfoSize) || !valid_guest_ptr(address, length)) return -1;
    const auto index = dvd().open_file(info, mem.read32(info + kFileStart), mem.read32(info + kFileLength));
    if (!index) return -1;
    const size_t count = dvd().read(*index, offset, std::span(mem.host(address), length));
    return static_cast<int32_t>(count);
}

// Callers have checked that `block` is a valid command block.
void complete_async(Memory& mem, uint32_t block, int32_t result, uint32_t callback, uint32_t callback_arg) {
    mem.write32(block + kCbState, kStateBusy);
    Kernel::get().schedule_now([&mem, block, result, callback, callback_arg](PpcContext& irq) {
        mem.write32(block + kCbState, kStateEnd);
        mem.write32(block + kCbTransferred, static_cast<uint32_t>(std::max(result, 0)));
        if (callback != 0) call_guest(irq, mem, callback, {static_cast<uint32_t>(result), callback_arg});
    });
}

void dvd_init(PpcContext& ctx, Memory& mem) {
    System::get().milestone("DVDInit");
    // Native FST bookkeeping (pointers into the FST loaded by the boot environment).
    System::get().call_symbol(ctx, mem, "__DVDFSInit");
}

void dvd_convert_path(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, dvd().entry_for_path(read_string(mem, ctx.r[3])));
}

void dvd_fast_open(PpcContext& ctx, Memory& mem) {
    const auto index = static_cast<int32_t>(ctx.r[3]);
    const Dvd::Entry* e = dvd().entry(index);
    if (e == nullptr || e->is_dir) return return_bool(ctx, false);
    return_bool(ctx, open_entry(mem, index, ctx.r[4]));
}

void dvd_open(PpcContext& ctx, Memory& mem) {
    const std::string path = read_string(mem, ctx.r[3]);
    const int32_t index = dvd().entry_for_path(path);
    const Dvd::Entry* e = dvd().entry(index);
    if (e == nullptr || e->is_dir) {
        System::get().log("DVDOpen: \"%s\" is not on the disc", path.c_str());
        return return_bool(ctx, false);
    }
    return_bool(ctx, open_entry(mem, index, ctx.r[4]));
}

void dvd_close(PpcContext& ctx, Memory&) {
    open_files().erase(ctx.r[3]);
    return_bool(ctx, true);
}

// DVDReadPrio(fileInfo, addr, length, offset, prio)
void dvd_read_prio(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, read_into(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6]));
}

// DVDReadAsyncPrio(fileInfo, addr, length, offset, callback, prio)
void dvd_read_async_prio(PpcContext& ctx, Memory& mem) {
    const uint32_t info = ctx.r[3];
    if (!valid_guest_ptr(info, kFileInfoSize)) return return_bool(ctx, false);
    mem.write32(info + kCbAddr, ctx.r[4]);
    mem.write32(info + kCbLength, ctx.r[5]);
    mem.write32(info + kCbOffset, ctx.r[6]);
    mem.write32(info + kFileCallback, ctx.r[7]);
    const int32_t result = read_into(mem, info, ctx.r[4], ctx.r[5], ctx.r[6]);
    complete_async(mem, info, result, ctx.r[7], info);
    return_bool(ctx, true);
}

// DVDReadAbsAsyncPrio(block, addr, length, offset, callback, prio): raw disc reads are not
// backed by extracted files; the buffer is zeroed and the read reported as complete.
void dvd_read_abs_async_prio(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], kCommandBlockSize) || !fill(mem, ctx.r[4], ctx.r[5], 0)) {
        return return_bool(ctx, false);
    }
    mem.write32(ctx.r[3] + kCbCallback, ctx.r[7]);
    complete_async(mem, ctx.r[3], static_cast<int32_t>(ctx.r[5]), ctx.r[7], ctx.r[3]);
    return_bool(ctx, true);
}

// DVDInquiryAsync(block, DVDDriveInfo*, callback)
void dvd_inquiry_async(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], kCommandBlockSize) || !fill(mem, ctx.r[4], 0x20, 0)) return return_bool(ctx, false);
    complete_async(mem, ctx.r[3], 0x20, ctx.r[5], ctx.r[3]);
    return_bool(ctx, true);
}

void dvd_get_command_block_status(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], kCommandBlockSize)) return return_s32(ctx, -1);
    return_u32(ctx, mem.read32(ctx.r[3] + kCbState));
}

void dvd_return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }

void dvd_return_true(PpcContext& ctx, Memory&) { return_bool(ctx, true); }

void dvd_nothing(PpcContext&, Memory&) {}

void dvd_get_current_disk_id(PpcContext& ctx, Memory&) { return_u32(ctx, 0x80000000); }

// DVDCancelAsync(block, callback)
void dvd_cancel_async(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], kCommandBlockSize)) return return_bool(ctx, false);
    complete_async(mem, ctx.r[3], 0, ctx.r[4], ctx.r[3]);
    return_bool(ctx, true);
}

void dvd_change_dir(PpcContext& ctx, Memory& mem) { return_bool(ctx, dvd().change_dir(read_string(mem, ctx.r[3]))); }

// DVDDir { entryNum, location, next }; DVDDirEntry { entryNum, isDir, name* }.
void dvd_open_dir(PpcContext& ctx, Memory& mem) {
    const int32_t index = dvd().entry_for_path(read_string(mem, ctx.r[3]));
    const Dvd::Entry* e = dvd().entry(index);
    if (e == nullptr || !e->is_dir || !valid_guest_ptr(ctx.r[4], kDirSize)) return return_bool(ctx, false);
    mem.write32(ctx.r[4], static_cast<uint32_t>(index));
    mem.write32(ctx.r[4] + 4, static_cast<uint32_t>(index) + 1);
    mem.write32(ctx.r[4] + 8, e->size_or_next);
    return_bool(ctx, true);
}

void dvd_read_dir(PpcContext& ctx, Memory& mem) {
    const uint32_t dir = ctx.r[3], out = ctx.r[4];
    if (!valid_guest_ptr(dir, kDirSize) || !valid_guest_ptr(out, kDirEntrySize)) return return_bool(ctx, false);
    const uint32_t location = mem.read32(dir + 4);
    const Dvd::Entry* e = dvd().entry(static_cast<int32_t>(location));
    if (e == nullptr || location >= mem.read32(dir + 8) || location >= dvd().fst_entry_count()) {
        return return_bool(ctx, false);
    }
    const uint32_t fst = mem.read32(0x80000038);
    mem.write32(out, location);
    mem.write32(out + 4, e->is_dir);
    mem.write32(out + 8, fst + dvd().fst_entry_count() * 12 + e->name_offset);
    mem.write32(dir + 4, e->is_dir ? e->size_or_next : location + 1);
    return_bool(ctx, true);
}

constexpr HandlerEntry kHandlers[] = {
    {"DVDInit", &dvd_init},
    {"DVDConvertPathToEntrynum", &dvd_convert_path},
    {"DVDFastOpen", &dvd_fast_open},
    {"DVDOpen", &dvd_open},
    {"DVDClose", &dvd_close},
    {"DVDReadPrio", &dvd_read_prio},
    {"DVDReadAsyncPrio", &dvd_read_async_prio},
    {"DVDReadAbsAsyncPrio", &dvd_read_abs_async_prio},
    {"DVDInquiryAsync", &dvd_inquiry_async},
    {"__DVDCheckDevice", &dvd_return_true},
    {"DVDGetCommandBlockStatus", &dvd_get_command_block_status},
    {"DVDGetDriveStatus", &dvd_return_zero},
    {"DVDCancel", &dvd_return_zero},
    {"DVDCancelAsync", &dvd_cancel_async},
    {"DVDCancelAll", &dvd_return_zero},
    {"DVDCheckDisk", &dvd_return_true},
    {"DVDSetAutoInvalidation", &dvd_return_true},
    {"DVDSetAutoFatalMessaging", &dvd_return_zero},
    {"DVDPause", &dvd_nothing},
    {"DVDResume", &dvd_nothing},
    {"DVDGetCurrentDiskID", &dvd_get_current_disk_id},
    {"DVDChangeDir", &dvd_change_dir},
    {"DVDOpenDir", &dvd_open_dir},
    {"DVDReadDir", &dvd_read_dir},
    {"DVDCloseDir", &dvd_return_true},
};

}  // namespace

std::span<const HandlerEntry> dvd_handlers() { return kHandlers; }

}  // namespace redshell::hle
