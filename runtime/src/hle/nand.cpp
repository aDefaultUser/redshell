#include "hle/nand.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <stdexcept>
#include <system_error>

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {

namespace fs = std::filesystem;

Nand::Nand(fs::path root, uint32_t game_code) : root_(std::move(root)) {
    char home[64];
    std::snprintf(home, sizeof(home), "/title/00010004/%08x/data", game_code);
    home_ = current_ = home;
    for (const std::string& dir : {home_, std::string("/shared2"), std::string("/tmp")}) {
        std::error_code error;
        fs::create_directories(host_path(dir), error);
        if (error) throw std::runtime_error("cannot create NAND directory " + host_path(dir).string() + ": " + error.message());
    }
}

Nand::~Nand() {
    for (const auto& [fd, file] : files_) ::close(file.host_fd);
}

int32_t Nand::change_dir(std::string_view path) {
    uint8_t kind = 0;
    if (type(path, &kind) != kOk || kind != kTypeDir) return kNoExists;
    current_ = *absolute(path);
    return kOk;
}

std::optional<std::string> Nand::absolute(std::string_view path) const {
    if (path.empty() || path.size() >= kMaxPath) return std::nullopt;
    std::vector<std::string> parts;
    std::string joined = path.front() == '/' ? std::string(path) : current_ + "/" + std::string(path);
    size_t start = 0;
    while (start <= joined.size()) {
        const size_t end = std::min(joined.find('/', start), joined.size());
        const std::string part = joined.substr(start, end - start);
        if (part == "..") {
            if (parts.empty()) return std::nullopt;
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        start = end + 1;
    }
    std::string out;
    for (const std::string& part : parts) out += "/" + part;
    if (out.size() >= kMaxPath) return std::nullopt;
    return out.empty() ? "/" : out;
}

fs::path Nand::host_path(const std::string& absolute) const { return root_ / absolute.substr(1); }

fs::file_type Nand::host_type(const std::string& absolute) const {
    // Every component below the root is checked, so a linked directory cannot lead out.
    fs::path at = root_;
    fs::file_type type = fs::file_type::directory;
    for (const fs::path& part : fs::path(absolute.substr(1))) {
        if (type != fs::file_type::directory) return fs::file_type::not_found;
        at /= part;
        std::error_code error;
        type = fs::symlink_status(at, error).type();
        if (error && type != fs::file_type::not_found) return fs::file_type::unknown;
        if (type == fs::file_type::symlink) return type;
    }
    return type;
}

int32_t Nand::open(std::string_view path, uint8_t access) {
    const auto guest = absolute(path);
    if (!guest || access == 0 || access > 3) return kInvalid;
    const fs::file_type kind = host_type(*guest);
    if (kind == fs::file_type::symlink) return kAccess;
    if (kind != fs::file_type::regular) return kNoExists;
    const int flags = access == 3 ? O_RDWR : access == kAccessWrite ? O_WRONLY : O_RDONLY;
    const int host_fd = ::open(host_path(*guest).c_str(), flags | O_CLOEXEC | O_NOFOLLOW);
    if (host_fd < 0) return kAccess;
    if (next_fd_ <= 0) next_fd_ = 1;
    const int32_t fd = next_fd_++;
    files_[fd] = OpenFile{host_fd, *guest, access};
    if (std::find(stats_.opened.begin(), stats_.opened.end(), *guest) == stats_.opened.end()) {
        stats_.opened.push_back(*guest);
    }
    return fd;
}

int32_t Nand::close(int32_t fd) {
    const auto it = files_.find(fd);
    if (it == files_.end()) return kInvalid;
    ::close(it->second.host_fd);
    files_.erase(it);
    return kOk;
}

int32_t Nand::read(int32_t fd, std::span<uint8_t> out) {
    const auto it = files_.find(fd);
    if (it == files_.end()) return kInvalid;
    if (!(it->second.access & kAccessRead)) return kAccess;
    const ssize_t count = ::read(it->second.host_fd, out.data(), out.size());
    if (count < 0) return kUnknown;
    stats_.bytes_read += static_cast<uint64_t>(count);
    return static_cast<int32_t>(count);
}

int32_t Nand::write(int32_t fd, std::span<const uint8_t> data) {
    const auto it = files_.find(fd);
    if (it == files_.end()) return kInvalid;
    if (!(it->second.access & kAccessWrite)) return kAccess;
    const ssize_t count = ::write(it->second.host_fd, data.data(), data.size());
    if (count < 0) return kUnknown;
    stats_.bytes_written += static_cast<uint64_t>(count);
    return static_cast<int32_t>(count);
}

int32_t Nand::seek(int32_t fd, int32_t offset, int32_t whence) {
    const auto it = files_.find(fd);
    if (it == files_.end() || whence < 0 || whence > 2) return kInvalid;
    const int host_whence = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
    const off_t position = ::lseek(it->second.host_fd, offset, host_whence);
    return position < 0 || position > INT32_MAX ? kInvalid : static_cast<int32_t>(position);
}

int32_t Nand::length(int32_t fd, uint32_t* length) const {
    const auto it = files_.find(fd);
    if (it == files_.end()) return kInvalid;
    // The descriptor, not the path: the file may have been renamed while open.
    struct stat st {};
    if (::fstat(it->second.host_fd, &st) != 0 || st.st_size > UINT32_MAX) return kUnknown;
    *length = static_cast<uint32_t>(st.st_size);
    return kOk;
}

int32_t Nand::create(std::string_view path) {
    const auto guest = absolute(path);
    if (!guest || *guest == "/") return kInvalid;
    const fs::file_type kind = host_type(*guest);
    if (kind == fs::file_type::symlink) return kAccess;
    if (kind != fs::file_type::not_found) return kExists;
    if (host_type(fs::path(*guest).parent_path().string()) != fs::file_type::directory) return kNoExists;
    const int fd = ::open(host_path(*guest).c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return kAccess;
    ::close(fd);
    stats_.created.push_back(*guest);
    return kOk;
}

int32_t Nand::create_dir(std::string_view path) {
    const auto guest = absolute(path);
    if (!guest || *guest == "/") return kInvalid;
    const fs::file_type kind = host_type(*guest);
    if (kind == fs::file_type::symlink) return kAccess;
    if (kind != fs::file_type::not_found) return kExists;
    if (host_type(fs::path(*guest).parent_path().string()) != fs::file_type::directory) return kNoExists;
    std::error_code error;
    fs::create_directory(host_path(*guest), error);
    if (error) return kAccess;
    stats_.created.push_back(*guest + "/");
    return kOk;
}

int32_t Nand::remove(std::string_view path) {
    const auto guest = absolute(path);
    if (!guest || *guest == "/") return kInvalid;
    const fs::file_type kind = host_type(*guest);
    if (kind == fs::file_type::symlink) return kAccess;
    if (kind == fs::file_type::not_found) return kNoExists;
    std::error_code error;
    fs::remove_all(host_path(*guest), error);
    return error ? kAccess : kOk;
}

int32_t Nand::rename_host(const std::string& from, const std::string& to) {
    if (from == "/" || to == "/") return kInvalid;
    const fs::file_type from_kind = host_type(from);
    if (from_kind == fs::file_type::symlink) return kAccess;
    if (from_kind == fs::file_type::not_found) return kNoExists;
    if (from == to) return kOk;
    // A directory cannot move below itself.
    if (to.size() > from.size() && to.compare(0, from.size(), from) == 0 && to[from.size()] == '/') return kInvalid;
    const fs::file_type to_kind = host_type(to);
    if (to_kind == fs::file_type::symlink) return kAccess;
    if (to_kind != fs::file_type::not_found) return kExists;
    if (host_type(fs::path(to).parent_path().string()) != fs::file_type::directory) return kNoExists;
    std::error_code error;
    fs::rename(host_path(from), host_path(to), error);
    return error ? kAccess : kOk;
}

int32_t Nand::move(std::string_view path, std::string_view destination_dir) {
    const auto from = absolute(path);
    const auto to_dir = absolute(destination_dir);
    if (!from || !to_dir || *from == "/") return kInvalid;
    const fs::file_type dir_kind = host_type(*to_dir);
    if (dir_kind == fs::file_type::symlink) return kAccess;
    if (dir_kind != fs::file_type::directory) return kNoExists;
    const std::string name = fs::path(*from).filename().string();
    const std::string to = *to_dir == "/" ? "/" + name : *to_dir + "/" + name;
    if (to.size() >= kMaxPath) return kInvalid;
    return rename_host(*from, to);
}

int32_t Nand::rename(std::string_view path, std::string_view destination) {
    const auto from = absolute(path);
    const auto to = absolute(destination);
    if (!from || !to) return kInvalid;
    return rename_host(*from, *to);
}

int32_t Nand::type(std::string_view path, uint8_t* type) const {
    const auto guest = absolute(path);
    if (!guest) return kInvalid;
    switch (host_type(*guest)) {
        case fs::file_type::directory: *type = kTypeDir; return kOk;
        case fs::file_type::regular: *type = kTypeFile; return kOk;
        case fs::file_type::symlink: return kAccess;
        default: return kNoExists;
    }
}

int32_t Nand::read_dir(std::string_view path, std::vector<std::string>* names) const {
    const auto guest = absolute(path);
    if (!guest) return kInvalid;
    const fs::file_type kind = host_type(*guest);
    if (kind == fs::file_type::symlink) return kAccess;
    if (kind != fs::file_type::directory) return kNoExists;
    names->clear();
    std::error_code error;
    for (fs::directory_iterator it(host_path(*guest), error), end; !error && it != end; it.increment(error)) {
        // Like every other lookup, entries that are links (or anything but files and
        // directories) do not exist inside the sandbox.
        const fs::file_type type = it->symlink_status(error).type();
        if (type == fs::file_type::regular || type == fs::file_type::directory) {
            names->push_back(it->path().filename().string());
        }
    }
    if (error) return kUnknown;
    std::sort(names->begin(), names->end());
    return kOk;
}

// ---------------------------------------------------------------- handlers

namespace {

constexpr uint32_t kFileInfoSize = 0x8C;  // NANDFileInfo; the descriptor is its first word

Nand& nand() { return System::get().nand(); }

// The descriptor stored in a NANDFileInfo; 0 (never a valid descriptor) for a bad pointer.
int32_t fd_of(Memory& mem, uint32_t info) {
    return valid_guest_ptr(info, kFileInfoSize) ? static_cast<int32_t>(mem.read32(info)) : 0;
}

// A guest path; empty (which every Nand call rejects) if it is unreadable or too long.
std::string path_arg(Memory& mem, uint32_t address) {
    return read_bounded_string(mem, address, Nand::kMaxPath).value_or(std::string());
}

// Async NAND calls complete through their callback(result, NANDCommandBlock*).
void finish_async(PpcContext& ctx, Memory& mem, int32_t result, uint32_t callback, uint32_t block) {
    if (callback != 0) {
        Kernel::get().schedule_now([&mem, result, callback, block](PpcContext& irq) {
            call_guest(irq, mem, callback, {static_cast<uint32_t>(result), block});
        });
    }
    return_s32(ctx, Nand::kOk);
}

int32_t open_into(Memory& mem, uint32_t path, uint32_t info, uint32_t access) {
    if (!valid_guest_ptr(info, kFileInfoSize)) return Nand::kInvalid;
    const int32_t fd = nand().open(path_arg(mem, path), static_cast<uint8_t>(access));
    if (fd < 0) return fd;
    fill(mem, info, kFileInfoSize, 0);
    mem.write32(info, static_cast<uint32_t>(fd));
    mem.write8(info + 0x88, access);
    return Nand::kOk;
}

int32_t read_from(Memory& mem, uint32_t info, uint32_t buffer, uint32_t length) {
    if (!valid_guest_ptr(buffer, length)) return Nand::kInvalid;
    return nand().read(fd_of(mem, info), std::span(mem.host(buffer), length));
}

int32_t write_to(Memory& mem, uint32_t info, uint32_t buffer, uint32_t length) {
    if (!valid_guest_ptr(buffer, length)) return Nand::kInvalid;
    return nand().write(fd_of(mem, info), std::span<const uint8_t>(mem.host(buffer), length));
}

int32_t length_of(Memory& mem, uint32_t info, uint32_t out) {
    if (!valid_guest_ptr(out, 4)) return Nand::kInvalid;
    uint32_t length = 0;
    const int32_t result = nand().length(fd_of(mem, info), &length);
    if (result == Nand::kOk) mem.write32(out, length);
    return result;
}

int32_t type_of(Memory& mem, uint32_t path, uint32_t out) {
    if (!valid_guest_ptr(out, 1)) return Nand::kInvalid;
    uint8_t type = 0;
    const int32_t result = nand().type(path_arg(mem, path), &type);
    if (result == Nand::kOk) mem.write8(out, type);
    return result;
}

// NANDStatus { u32 ownerId; u16 groupId; u8 attribute; u8 permission }
int32_t status_of(Memory& mem, uint32_t path, uint32_t out) {
    if (!valid_guest_ptr(out, 8)) return Nand::kInvalid;
    uint8_t type = 0;
    const int32_t result = nand().type(path_arg(mem, path), &type);
    if (result != Nand::kOk) return result;
    mem.write32(out, 0x00001000);
    mem.write16(out + 4, 0x3031);  // group: maker code "01"
    mem.write8(out + 6, 0);
    mem.write8(out + 7, 0x3F);  // owner/group/other read+write
    return Nand::kOk;
}

// Like the SDK's NANDInit, this opens the ISFS library (/dev/fs and its IPC heap), so
// code calling ISFS_* directly, such as Pulsar's NAND I/O, reaches the IOS HLE.
void nand_init(PpcContext& ctx, Memory& mem) {
    System::get().milestone("NANDInit");
    System::get().call_symbol(ctx, mem, "ISFS_OpenLib");
    return_s32(ctx, Nand::kOk);
}

void nand_open(PpcContext& ctx, Memory& mem) { return_s32(ctx, open_into(mem, ctx.r[3], ctx.r[4], ctx.r[5])); }
// NANDOpenAsync(path, info, access, callback, block)
void nand_open_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, open_into(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]);
}
// NANDSafeOpen(path, info, access, buffer, length): the temporary copy is not modelled.
void nand_safe_open(PpcContext& ctx, Memory& mem) { nand_open(ctx, mem); }
void nand_safe_open_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, open_into(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[8], ctx.r[9]);
}
void nand_close(PpcContext& ctx, Memory& mem) { return_s32(ctx, nand().close(fd_of(mem, ctx.r[3]))); }
void nand_close_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, nand().close(fd_of(mem, ctx.r[3])), ctx.r[4], ctx.r[5]);
}
void nand_read(PpcContext& ctx, Memory& mem) { return_s32(ctx, read_from(mem, ctx.r[3], ctx.r[4], ctx.r[5])); }
void nand_read_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, read_from(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]);
}
void nand_write(PpcContext& ctx, Memory& mem) { return_s32(ctx, write_to(mem, ctx.r[3], ctx.r[4], ctx.r[5])); }
void nand_write_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, write_to(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]);
}
void nand_seek(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, nand().seek(fd_of(mem, ctx.r[3]), static_cast<int32_t>(ctx.r[4]), static_cast<int32_t>(ctx.r[5])));
}
void nand_seek_async(PpcContext& ctx, Memory& mem) {
    const int32_t result =
        nand().seek(fd_of(mem, ctx.r[3]), static_cast<int32_t>(ctx.r[4]), static_cast<int32_t>(ctx.r[5]));
    finish_async(ctx, mem, result, ctx.r[6], ctx.r[7]);
}
void nand_get_length(PpcContext& ctx, Memory& mem) { return_s32(ctx, length_of(mem, ctx.r[3], ctx.r[4])); }
void nand_get_length_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, length_of(mem, ctx.r[3], ctx.r[4]), ctx.r[5], ctx.r[6]);
}
// NANDCreate(path, permission, attribute)
void nand_create(PpcContext& ctx, Memory& mem) { return_s32(ctx, nand().create(path_arg(mem, ctx.r[3]))); }
void nand_create_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, nand().create(path_arg(mem, ctx.r[3])), ctx.r[6], ctx.r[7]);
}
void nand_create_dir(PpcContext& ctx, Memory& mem) { return_s32(ctx, nand().create_dir(path_arg(mem, ctx.r[3]))); }
void nand_create_dir_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, nand().create_dir(path_arg(mem, ctx.r[3])), ctx.r[6], ctx.r[7]);
}
void nand_delete(PpcContext& ctx, Memory& mem) { return_s32(ctx, nand().remove(path_arg(mem, ctx.r[3]))); }
void nand_delete_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, nand().remove(path_arg(mem, ctx.r[3])), ctx.r[4], ctx.r[5]);
}
void nand_move(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, nand().move(path_arg(mem, ctx.r[3]), path_arg(mem, ctx.r[4])));
}
void nand_get_type(PpcContext& ctx, Memory& mem) { return_s32(ctx, type_of(mem, ctx.r[3], ctx.r[4])); }
void nand_get_type_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, type_of(mem, ctx.r[3], ctx.r[4]), ctx.r[5], ctx.r[6]);
}
void nand_get_status(PpcContext& ctx, Memory& mem) { return_s32(ctx, status_of(mem, ctx.r[3], ctx.r[4])); }
void nand_get_status_async(PpcContext& ctx, Memory& mem) {
    finish_async(ctx, mem, status_of(mem, ctx.r[3], ctx.r[4]), ctx.r[5], ctx.r[6]);
}
void nand_set_status(PpcContext& ctx, Memory& mem) {
    uint8_t type = 0;
    return_s32(ctx, nand().type(path_arg(mem, ctx.r[3]), &type));
}
void nand_get_home_dir(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], Nand::kMaxPath)) return return_s32(ctx, Nand::kInvalid);
    write_string(mem, ctx.r[3], nand().home_dir(), Nand::kMaxPath);
    return_s32(ctx, Nand::kOk);
}
void nand_get_current_dir(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], Nand::kMaxPath)) return return_s32(ctx, Nand::kInvalid);
    write_string(mem, ctx.r[3], nand().current_dir(), Nand::kMaxPath);
    return_s32(ctx, Nand::kOk);
}
void nand_change_dir(PpcContext& ctx, Memory& mem) { return_s32(ctx, nand().change_dir(path_arg(mem, ctx.r[3]))); }
// NANDCheck(fsBlocks, inodes, u32* answer): 0 means the space is available.
void nand_check(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[5], 4)) return return_s32(ctx, Nand::kInvalid);
    mem.write32(ctx.r[5], 0);
    return_s32(ctx, Nand::kOk);
}
// NANDSecretGetUsage(path, u32* fsBlocks, u32* inodes)
void nand_get_usage(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[4], 4) || !valid_guest_ptr(ctx.r[5], 4)) return return_s32(ctx, Nand::kInvalid);
    mem.write32(ctx.r[4], 0);
    mem.write32(ctx.r[5], 0);
    return_s32(ctx, Nand::kOk);
}
void nand_logging(PpcContext& ctx, Memory&) { return_bool(ctx, false); }

constexpr HandlerEntry kHandlers[] = {
    {"NANDInit", &nand_init},
    {"NANDOpen", &nand_open},
    {"NANDPrivateOpen", &nand_open},
    {"NANDOpenAsync", &nand_open_async},
    {"NANDPrivateOpenAsync", &nand_open_async},
    {"NANDSafeOpen", &nand_safe_open},
    {"NANDPrivateSafeOpenAsync", &nand_safe_open_async},
    {"NANDClose", &nand_close},
    {"NANDCloseAsync", &nand_close_async},
    {"NANDSafeClose", &nand_close},
    {"NANDSafeCloseAsync", &nand_close_async},
    {"NANDRead", &nand_read},
    {"NANDReadAsync", &nand_read_async},
    {"NANDWrite", &nand_write},
    {"NANDWriteAsync", &nand_write_async},
    {"NANDSeek", &nand_seek},
    {"NANDSeekAsync", &nand_seek_async},
    {"NANDGetLength", &nand_get_length},
    {"NANDGetLengthAsync", &nand_get_length_async},
    {"NANDCreate", &nand_create},
    {"NANDPrivateCreate", &nand_create},
    {"NANDPrivateCreateAsync", &nand_create_async},
    {"NANDCreateDir", &nand_create_dir},
    {"NANDPrivateCreateDir", &nand_create_dir},
    {"NANDPrivateCreateDirAsync", &nand_create_dir_async},
    {"NANDDelete", &nand_delete},
    {"NANDPrivateDelete", &nand_delete},
    {"NANDPrivateDeleteAsync", &nand_delete_async},
    {"NANDMove", &nand_move},
    {"NANDGetType", &nand_get_type},
    {"NANDPrivateGetTypeAsync", &nand_get_type_async},
    {"NANDGetStatus", &nand_get_status},
    {"NANDPrivateGetStatus", &nand_get_status},
    {"NANDPrivateGetStatusAsync", &nand_get_status_async},
    {"NANDSetStatus", &nand_set_status},
    {"NANDPrivateSetStatus", &nand_set_status},
    {"NANDGetHomeDir", &nand_get_home_dir},
    {"NANDGetCurrentDir", &nand_get_current_dir},
    {"NANDChangeDir", &nand_change_dir},
    {"NANDCheck", &nand_check},
    {"NANDSecretGetUsage", &nand_get_usage},
    {"NANDLoggingAddMessageAsync", &nand_logging},
};

}  // namespace

std::span<const HandlerEntry> nand_handlers() { return kHandlers; }

}  // namespace redshell::hle
