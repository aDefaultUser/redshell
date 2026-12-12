// IOS inter-processor calls and the system libraries built on them. IOS_* is the
// boundary: file paths go to the sandboxed NAND, the network devices (/dev/net/ncd/manage,
// /dev/net/ip/top) to the host's sockets (hle/net.h), and other device nodes under /dev
// are stubs that accept every request, with the answers games depend on: the title ID
// and the console's certificate and signatures from /dev/es, the Wii number from
// /dev/net/kd/request, the directory listings of /dev/fs and Dolphin's /dev/dolphin
// queries mods use. /dev/usb/hid is absent, so USB adapter drivers in mods stay idle. SC
// (system settings) answers with fixed console defaults, except for the video settings
// System::Options selects and the product code and serial number, which the SDK reads
// from the setting.txt System leaves in low memory.

#include <chrono>
#include <cstring>

#include "hle/abi.h"
#include "hle/es.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/net.h"
#include "hle/system.h"
#include "hle/wc24.h"

namespace redshell::hle {
namespace {

// IOS error codes.
constexpr int32_t kIosOk = 0;
constexpr int32_t kIosInvalid = -4;
constexpr int32_t kFsNoEntry = -106;
constexpr int32_t kFsExists = -105;
constexpr int32_t kFsAccess = -102;

constexpr size_t kMaxPath = 64;  // terminator included
constexpr uint32_t kMaxVectors = 32;

using Handle = IosHandle;

std::unordered_map<int32_t, Handle>& handles() { return System::get().ios().handles; }

// A request path; empty (rejected by the NAND) if it is unreadable or too long.
std::string path_at(Memory& mem, uint32_t address) {
    return read_bounded_string(mem, address, kMaxPath).value_or(std::string());
}

int32_t fs_result(int32_t nand_result) {
    switch (nand_result) {
        case Nand::kOk: return kIosOk;
        case Nand::kNoExists: return kFsNoEntry;
        case Nand::kExists: return kFsExists;
        case Nand::kAccess: return kFsAccess;
        default: return nand_result < 0 ? kIosInvalid : nand_result;
    }
}

int32_t ios_open(Memory& mem, uint32_t path_address, uint32_t mode) {
    const auto read_path = read_bounded_string(mem, path_address, kMaxPath);
    if (!read_path || read_path->empty()) return kIosInvalid;
    const std::string& path = *read_path;
    Handle handle{path};
    if (path == "/dev/usb/hid") return kFsNoEntry;
    if (path.rfind("/dev/", 0) == 0) {
        if (!Net::is_device(path)) System::get().log("IOS_Open(\"%s\"): stub device", path.c_str());
    } else {
        handle.nand_fd = System::get().nand().open(path, static_cast<uint8_t>(mode == 0 ? 1 : mode));
        if (handle.nand_fd < 0) return fs_result(handle.nand_fd);
    }
    IosState& ios = System::get().ios();
    const int32_t fd = ios.next_handle++;
    ios.handles[fd] = std::move(handle);
    return fd;
}

Handle* find(uint32_t fd) {
    const auto it = handles().find(static_cast<int32_t>(fd));
    return it == handles().end() ? nullptr : &it->second;
}

int32_t ios_close(uint32_t fd) {
    Handle* handle = find(fd);
    if (handle == nullptr) return kIosInvalid;
    if (handle->nand_fd >= 0) System::get().nand().close(handle->nand_fd);
    if (Net::is_device(handle->path)) System::get().net().close_handle(static_cast<int32_t>(fd));
    handles().erase(static_cast<int32_t>(fd));
    return kIosOk;
}

int32_t ios_read(Memory& mem, uint32_t fd, uint32_t buffer, uint32_t length) {
    Handle* handle = find(fd);
    if (handle == nullptr || !valid_guest_ptr(buffer, length) || length > INT32_MAX) return kIosInvalid;
    if (handle->nand_fd < 0) return fill(mem, buffer, length, 0) ? static_cast<int32_t>(length) : kIosInvalid;
    return fs_result(System::get().nand().read(handle->nand_fd, std::span(mem.host(buffer), length)));
}

int32_t ios_write(Memory& mem, uint32_t fd, uint32_t buffer, uint32_t length) {
    Handle* handle = find(fd);
    if (handle == nullptr || !valid_guest_ptr(buffer, length) || length > INT32_MAX) return kIosInvalid;
    if (handle->nand_fd < 0) return static_cast<int32_t>(length);
    return fs_result(System::get().nand().write(handle->nand_fd, std::span<const uint8_t>(mem.host(buffer), length)));
}

int32_t ios_seek(uint32_t fd, uint32_t offset, uint32_t whence) {
    Handle* handle = find(fd);
    if (handle == nullptr) return kIosInvalid;
    if (handle->nand_fd < 0) return kIosOk;
    return fs_result(System::get().nand().seek(handle->nand_fd, static_cast<int32_t>(offset), static_cast<int32_t>(whence)));
}

// /dev/fs requests carry paths at fixed offsets of their input buffers.
int32_t fs_ioctl(Memory& mem, uint32_t command, uint32_t in, uint32_t in_length) {
    Nand& nand = System::get().nand();
    // The path field at `offset` must lie inside the declared, mapped input buffer, so a
    // null or wrapping `in` cannot be offset into low (physical) memory.
    const auto path_field = [&](uint32_t offset) -> std::optional<std::string> {
        const uint32_t size = offset + kMaxPath;
        if (in_length < size || !valid_guest_ptr(in, size)) return std::nullopt;
        return path_at(mem, in + offset);
    };
    switch (command) {
        case 3:    // CreateDir(attr block)
        case 9: {  // CreateFile(attr block)
            const auto path = path_field(6);
            if (!path) return kIosInvalid;
            return fs_result(command == 3 ? nand.create_dir(*path) : nand.create(*path));
        }
        case 6:    // GetAttr(path)
        case 7: {  // Delete(path)
            const auto path = path_field(0);
            if (!path) return kIosInvalid;
            uint8_t type = 0;
            return fs_result(command == 7 ? nand.remove(*path) : nand.type(*path, &type));
        }
        case 8: {  // Rename(old path, new path): two 64-byte paths; the second is the full new path.
            const auto from = path_field(0), to = path_field(kMaxPath);
            return from && to ? fs_result(nand.rename(*from, *to)) : kIosInvalid;
        }
        default: return kIosOk;
    }
}

// KD's request for the console's Wii number: out {s32 result, u64 user ID, u32 stage}.
constexpr uint32_t kKdGenerateUserId = 0x0F;

NetRequest net_ioctl(const Handle& handle, uint32_t fd, uint32_t command, uint32_t in, uint32_t in_length, uint32_t out,
                     uint32_t out_length) {
    NetRequest request;
    request.fd = static_cast<int32_t>(fd);
    request.ncd = handle.path == Net::kNcdPath;
    request.command = command;
    request.in = {in, in_length};
    request.out = {out, out_length};
    return request;
}

int32_t ios_ioctl(Memory& mem, uint32_t fd, uint32_t command, uint32_t in, uint32_t in_length, uint32_t out,
                  uint32_t out_length) {
    Handle* handle = find(fd);
    if (handle == nullptr) return kIosInvalid;
    if (Net::is_device(handle->path)) {
        return System::get().net().call(net_ioctl(*handle, fd, command, in, in_length, out, out_length));
    }
    if (out != 0 && !fill(mem, out, out_length, 0)) return kIosInvalid;
    if (handle->path == "/dev/net/kd/request" && command == kKdGenerateUserId && valid_guest_ptr(out, 16) &&
        out_length >= 16) {
        const uint64_t user_id = System::get().wii_number();
        mem.write32(out + 4, static_cast<uint32_t>(user_id >> 32));
        mem.write32(out + 8, static_cast<uint32_t>(user_id));
        mem.write32(out + 12, kNwc24StageRegistered);
        return kIosOk;
    }
    if (handle->nand_fd >= 0 && command == 11 && out != 0 && out_length >= 8) {  // GetFileStats: { size, position }
        uint32_t length = 0;
        System::get().nand().length(handle->nand_fd, &length);
        mem.write32(out, length);
        mem.write32(out + 4, static_cast<uint32_t>(System::get().nand().seek(handle->nand_fd, 0, 1)));
        return kIosOk;
    }
    if (handle->path == "/dev/fs") return fs_ioctl(mem, command, in, in_length);
    return kIosOk;
}

// ISFS_ReadDir arguments, read before the output vectors are cleared: the SDK passes the
// same word as the input entry limit and the output entry count.
struct ReadDirRequest {
    std::string path;
    uint32_t max_entries = 0;
};

constexpr uint32_t kFsReadDir = 4;
constexpr size_t kMaxNameSize = 13;  // ISFS names: 12 characters and the terminator

// Vectors: (path) -> (count), or (path, max_entries) -> (names, count).
int32_t fs_read_dir(Memory& mem, std::span<const IoVector> in, std::span<const IoVector> out,
                    const ReadDirRequest& request) {
    if (in.empty() || out.empty() || out.back().length < 4 || !valid_guest_ptr(out.back().base, 4)) return kIosInvalid;
    std::vector<std::string> names;
    const int32_t result = System::get().nand().read_dir(request.path, &names);
    if (result != Nand::kOk) return fs_result(result);
    uint32_t count = static_cast<uint32_t>(names.size());
    if (out.size() == 2) {
        const IoVector buffer = out.front();
        uint32_t used = 0;
        count = 0;
        for (const std::string& name : names) {
            const auto size = static_cast<uint32_t>(std::min(name.size() + 1, kMaxNameSize));
            if (count == request.max_entries || used + size > buffer.length ||
                !valid_guest_ptr(buffer.base + used, size))
                break;
            write_string(mem, buffer.base + used, name, size);
            used += size;
            ++count;
        }
    }
    mem.write32(out.back().base, count);
    return kIosOk;
}

// Dolphin's /dev/dolphin queries; Pulsar uses it to tell an emulator from a console.
int32_t dolphin_ioctlv(Memory& mem, uint32_t command, std::span<const IoVector> out) {
    const auto output = [&](uint32_t size) {
        return !out.empty() && out[0].length >= size && valid_guest_ptr(out[0].base, size);
    };
    switch (command) {
        case 0x01: {  // GET_ELAPSED_TIME: milliseconds since boot, on the virtual clock
            if (!output(4)) return kIosInvalid;
            const Ticks elapsed = Kernel::active() ? Kernel::get().now() - Kernel::get().config().start_time : 0;
            mem.write32(out[0].base, static_cast<uint32_t>(elapsed * 1000 / kTicksPerSecond));
            return kIosOk;
        }
        case 0x02:  // GET_VERSION
            if (!output(1)) return kIosInvalid;
            write_string(mem, out[0].base, "RedShell", out[0].length);
            return kIosOk;
        case 0x0A: {  // GET_SYSTEM_TIME: milliseconds since the Unix epoch
            if (!output(8)) return kIosInvalid;
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            mem.write64(out[0].base,
                        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count()));
            return kIosOk;
        }
        default:
            return kIosOk;  // speed limits, Discord presence (0x07-0x09): accepted, nothing to do
    }
}

// ---------------------------------------------------------------- ES

constexpr uint32_t kEsGetDeviceId = 0x1D;    // out u32 NG ID
constexpr uint32_t kEsGetDeviceCert = 0x1E;  // out the NG certificate (0x180 bytes)
constexpr uint32_t kEsGetTitleId = 0x20;     // out u64
constexpr uint32_t kEsSign = 0x30;           // in data; out signature (0x3C), AP certificate (0x180)

uint64_t title_id() { return (uint64_t{0x00010004} << 32) | System::get().env().title_id_low; }

bool es_has_keys() {
    if (System::get().es().has_keys()) return true;
    System::get().log(
        "/dev/es: the console certificate and signatures need the console's keys; pass --keys-bin with a "
        "BootMii/Dolphin keys.bin (or put it at keys/keys.bin) for online play");
    return false;
}

// `data` is ES_Sign's input, read before the outputs were cleared.
int32_t es_ioctlv(Memory& mem, uint32_t command, std::span<const IoVector> out, std::span<const uint8_t> data) {
    const auto output = [&](size_t index, uint32_t size) {
        return index < out.size() && out[index].length >= size && valid_guest_ptr(out[index].base, size);
    };
    const Es& es = System::get().es();
    switch (command) {
        case kEsGetDeviceId:
            if (!output(0, 4)) return kIosInvalid;
            mem.write32(out[0].base, es.has_keys() ? es.keys()->ng_id : System::get().identity().device_id);
            return kIosOk;
        case kEsGetDeviceCert: {
            if (!output(0, kEccCertSize)) return kIosInvalid;
            if (!es_has_keys()) return kIosInvalid;
            const EccCert cert = es.device_cert();
            mem.copy_in(out[0].base, cert);
            return kIosOk;
        }
        case kEsGetTitleId:
            if (!output(0, 8)) return kIosInvalid;
            mem.write64(out[0].base, title_id());
            return kIosOk;
        case kEsSign: {
            if (!output(0, 60) || !output(1, kEccCertSize)) return kIosInvalid;
            if (!es_has_keys()) return kIosInvalid;
            EccSignature signature{};
            EccCert cert{};
            es.sign(title_id(), data, &signature, &cert);
            mem.copy_in(out[0].base, signature);
            mem.copy_in(out[1].base, cert);
            return kIosOk;
        }
        default:
            return kIosOk;
    }
}

// The vectors of an IOS_Ioctlv(fd, command, inputs, outputs, IOVector* vectors); each is
// { base, length }.
std::optional<std::vector<IoVector>> read_vectors(Memory& mem, uint32_t inputs, uint32_t outputs, uint32_t vectors) {
    if (inputs > kMaxVectors || outputs > kMaxVectors) return std::nullopt;
    const uint32_t count = inputs + outputs;
    if (count != 0 && !valid_guest_ptr(vectors, 8 * count)) return std::nullopt;
    std::vector<IoVector> list(count);
    for (uint32_t i = 0; i < count; ++i) list[i] = {mem.read32(vectors + 8 * i), mem.read32(vectors + 8 * i + 4)};
    return list;
}

NetRequest net_ioctlv(const Handle& handle, uint32_t fd, uint32_t command, uint32_t inputs,
                      const std::vector<IoVector>& list) {
    NetRequest request;
    request.fd = static_cast<int32_t>(fd);
    request.ncd = handle.path == Net::kNcdPath;
    request.vectored = true;
    request.command = command;
    request.inputs.assign(list.begin(), list.begin() + inputs);
    request.outputs.assign(list.begin() + inputs, list.end());
    return request;
}

int32_t ios_ioctlv(Memory& mem, uint32_t fd, uint32_t command, uint32_t inputs, uint32_t outputs, uint32_t vectors) {
    Handle* handle = find(fd);
    const auto list = read_vectors(mem, inputs, outputs, vectors);
    if (handle == nullptr || !list) return kIosInvalid;
    if (Net::is_device(handle->path)) return System::get().net().call(net_ioctlv(*handle, fd, command, inputs, *list));
    const std::span<const IoVector> in = std::span(*list).first(inputs), out = std::span(*list).subspan(inputs);

    const bool read_dir = handle->path == "/dev/fs" && command == kFsReadDir;
    ReadDirRequest request;
    if (read_dir) {
        // (path) -> (count), or (path, max_entries) -> (names, count); nothing else.
        const bool listing = in.size() == 2 && out.size() == 2;
        if (!listing && !(in.size() == 1 && out.size() == 1)) return kIosInvalid;
        if (in[0].length == 0 || !valid_guest_ptr(in[0].base, in[0].length)) return kIosInvalid;
        const auto path = read_bounded_string(mem, in[0].base, std::min<size_t>(in[0].length, kMaxPath));
        if (!path) return kIosInvalid;
        request.path = *path;
        if (listing) {
            if (in[1].length < 4 || !valid_guest_ptr(in[1].base, 4)) return kIosInvalid;
            request.max_entries = mem.read32(in[1].base);
        }
    }
    std::vector<uint8_t> sign_data;
    if (handle->path == "/dev/es" && command == kEsSign && !in.empty() && in[0].length != 0) {
        if (!valid_guest_ptr(in[0].base, in[0].length)) return kIosInvalid;
        sign_data.assign(mem.host(in[0].base), mem.host(in[0].base) + in[0].length);
    }
    for (const IoVector& vector : out) {
        if (vector.length != 0 && !fill(mem, vector.base, vector.length, 0)) return kIosInvalid;
    }
    if (read_dir) return fs_read_dir(mem, in, out, request);
    if (handle->path == "/dev/dolphin") return dolphin_ioctlv(mem, command, out);
    if (handle->path == "/dev/es") return es_ioctlv(mem, command, out, sign_data);
    return kIosOk;
}

// Async requests complete through callback(result, user_data).
void complete(PpcContext& ctx, Memory& mem, int32_t result, uint32_t callback, uint32_t user_data) {
    Kernel::get().schedule_now([&mem, result, callback, user_data](PpcContext& irq) {
        if (callback != 0) call_guest(irq, mem, callback, {static_cast<uint32_t>(result), user_data});
    });
    return_s32(ctx, kIosOk);
}

void h_open(PpcContext& ctx, Memory& mem) { return_s32(ctx, ios_open(mem, ctx.r[3], ctx.r[4])); }
// IOS_Open past its first instruction (0x801938FC on PAL): callers such as Pulsar's
// IO::OpenFix run that `stwu r1, -0x20(r1)` themselves, so the frame is popped here.
void h_open_2nd_inst(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, ios_open(mem, ctx.r[3], ctx.r[4]));
    ctx.r[1] += 0x20;
}
void h_open_async(PpcContext& ctx, Memory& mem) { complete(ctx, mem, ios_open(mem, ctx.r[3], ctx.r[4]), ctx.r[5], ctx.r[6]); }
void h_close(PpcContext& ctx, Memory&) { return_s32(ctx, ios_close(ctx.r[3])); }
void h_close_async(PpcContext& ctx, Memory& mem) { complete(ctx, mem, ios_close(ctx.r[3]), ctx.r[4], ctx.r[5]); }
void h_read(PpcContext& ctx, Memory& mem) { return_s32(ctx, ios_read(mem, ctx.r[3], ctx.r[4], ctx.r[5])); }
void h_read_async(PpcContext& ctx, Memory& mem) {
    complete(ctx, mem, ios_read(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]);
}
void h_write(PpcContext& ctx, Memory& mem) { return_s32(ctx, ios_write(mem, ctx.r[3], ctx.r[4], ctx.r[5])); }
void h_write_async(PpcContext& ctx, Memory& mem) {
    complete(ctx, mem, ios_write(mem, ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]);
}
void h_seek(PpcContext& ctx, Memory&) { return_s32(ctx, ios_seek(ctx.r[3], ctx.r[4], ctx.r[5])); }
void h_seek_async(PpcContext& ctx, Memory& mem) { complete(ctx, mem, ios_seek(ctx.r[3], ctx.r[4], ctx.r[5]), ctx.r[6], ctx.r[7]); }
// IOS_Ioctl(fd, command, in, in_length, out, out_length)
void h_ioctl(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, ios_ioctl(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.r[8]));
}
// Network requests may finish later; they call back when they do.
void h_ioctl_async(PpcContext& ctx, Memory& mem) {
    if (const Handle* handle = find(ctx.r[3]); handle != nullptr && Net::is_device(handle->path)) {
        System::get().net().call_async(net_ioctl(*handle, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.r[8]),
                                       ctx.r[9], ctx.r[10]);
        return return_s32(ctx, kIosOk);
    }
    complete(ctx, mem, ios_ioctl(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.r[8]), ctx.r[9], ctx.r[10]);
}
void h_ioctlv(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, ios_ioctlv(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7]));
}
void h_ioctlv_async(PpcContext& ctx, Memory& mem) {
    if (const Handle* handle = find(ctx.r[3]); handle != nullptr && Net::is_device(handle->path)) {
        const auto list = read_vectors(mem, ctx.r[5], ctx.r[6], ctx.r[7]);
        if (!list) return return_s32(ctx, kIosInvalid);
        System::get().net().call_async(net_ioctlv(*handle, ctx.r[3], ctx.r[4], ctx.r[5], *list), ctx.r[8], ctx.r[9]);
        return return_s32(ctx, kIosOk);
    }
    complete(ctx, mem, ios_ioctlv(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7]), ctx.r[8], ctx.r[9]);
}
void h_ioctlv_reboot(PpcContext& ctx, Memory&) { return_s32(ctx, kIosInvalid); }

void nothing(PpcContext&, Memory&) {}

// IPCInit/IPCReInit only record the IPC buffer bounds the boot environment left in
// low memory; libraries such as NCD then reserve their heaps from that arena.
void ipc_init(PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original("IPCInit")) original(ctx, mem);
}
void ipc_reinit(PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original("IPCReInit")) original(ctx, mem);
}
void return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }
void return_false(PpcContext& ctx, Memory&) { return_bool(ctx, false); }
void return_true(PpcContext& ctx, Memory&) { return_bool(ctx, true); }

// ---------------------------------------------------------------- ES library

void es_get_title_id(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], 8)) return return_s32(ctx, kIosInvalid);
    mem.write64(ctx.r[3], (uint64_t{0x00010004} << 32) | System::get().env().title_id_low);
    return_s32(ctx, kIosOk);
}

// ESP_GetDataDir(u64 title (r3:r4), char* dir)
void es_get_data_dir(PpcContext& ctx, Memory& mem) {
    char dir[64];
    std::snprintf(dir, sizeof(dir), "/title/%08x/%08x/data", ctx.r[3], ctx.r[4]);
    if (!valid_guest_ptr(ctx.r[5], 30)) return return_s32(ctx, kIosInvalid);
    write_string(mem, ctx.r[5], dir, 30);
    return_s32(ctx, kIosOk);
}

// ---------------------------------------------------------------- SC (SYSCONF)

void sc_init(PpcContext&, Memory&) { System::get().milestone("SCInit"); }
// The console's region settings; a European English console without a system.
void sc_language(PpcContext& ctx, Memory&) {
    return_u32(ctx, System::active() ? System::get().identity().language : kLanguageEnglish);
}
void sc_product_area(PpcContext& ctx, Memory&) {
    return_s32(ctx, System::active() ? product_area(System::get().identity().area) : product_area("EUR"));
}
void sc_game_region(PpcContext& ctx, Memory&) {
    return_s32(ctx, System::active() ? product_game_region(System::get().identity().game) : product_game_region("EU"));
}

// Settings from System::Options; the console defaults (50 Hz, 4:3) without a system.
bool option(bool System::Options::*setting) { return System::active() && System::get().options().*setting; }
void sc_aspect_ratio(PpcContext& ctx, Memory&) { return_u32(ctx, option(&System::Options::widescreen)); }  // 1: 16:9
void sc_eurgb60(PpcContext& ctx, Memory&) { return_u32(ctx, option(&System::Options::pal60)); }  // 1: 60 Hz
void sc_sound_mode(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }     // stereo
void sc_screen_saver(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void sc_dpd_sensibility(PpcContext& ctx, Memory&) { return_u32(ctx, 3); }
void sc_motor_mode(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void sc_speaker_volume(PpcContext& ctx, Memory&) { return_u32(ctx, 0x58); }
// Getters that fill a caller structure report "not set".
// const char* SCGetProductCode(void) and BOOL SCGetProductSN(u32* serial) parse the
// setting.txt System left at 0x80003800, as on a console; their own code does it, and
// SCGetProductCode returns its static buffer. Without the lifted bodies (tests), the
// serial still comes from the console identity.
void sc_product_code(PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original("SCGetProductCode")) return original(ctx, mem);
    return_u32(ctx, 0);
}
void sc_product_sn(PpcContext& ctx, Memory& mem) {
    if (GuestFunction original = hle::original("SCGetProductSN")) return original(ctx, mem);
    if (!System::active() || !valid_guest_ptr(ctx.r[3], 4)) return return_bool(ctx, false);
    mem.write32(ctx.r[3], static_cast<uint32_t>(std::stoul(System::get().identity().serial)));
    return_bool(ctx, true);
}
void sc_counter_bias(PpcContext& ctx, Memory& mem) {
    if (!valid_guest_ptr(ctx.r[3], 4)) return return_bool(ctx, false);
    mem.write32(ctx.r[3], 0);
    return_bool(ctx, true);
}
void sc_flush_async(PpcContext& ctx, Memory& mem) {
    // SCFlushAsync(callback): callback(SC_STATUS_OK)
    const uint32_t callback = ctx.r[3];
    Kernel::get().schedule_now([&mem, callback](PpcContext& irq) {
        if (callback != 0) call_guest(irq, mem, callback, {0});
    });
}

constexpr HandlerEntry kHandlers[] = {
    {"IOS_Open", &h_open},
    {"IOS_Open_2ndInst", &h_open_2nd_inst},
    {"IOS_OpenAsync", &h_open_async},
    {"IOS_Close", &h_close},
    {"IOS_CloseAsync", &h_close_async},
    {"IOS_Read", &h_read},
    {"IOS_ReadAsync", &h_read_async},
    {"IOS_Write", &h_write},
    {"IOS_WriteAsync", &h_write_async},
    {"IOS_Seek", &h_seek},
    {"IOS_SeekAsync", &h_seek_async},
    {"IOS_Ioctl", &h_ioctl},
    {"IOS_IoctlAsync", &h_ioctl_async},
    {"IOS_Ioctlv", &h_ioctlv},
    {"IOS_IoctlvAsync", &h_ioctlv_async},
    {"IOS_IoctlvReboot", &h_ioctlv_reboot},
    {"IPCInit", &ipc_init},
    {"IPCReInit", &ipc_reinit},
    {"ESP_GetTitleId", &es_get_title_id},
    {"ESP_GetDataDir", &es_get_data_dir},
    {"SCInit", &sc_init},
    {"SCCheckStatus", &return_zero},  // SC_STATUS_READY
    {"SCReloadConfFileAsync", &nothing},
    {"SCFlushAsync", &sc_flush_async},
    {"SCFindBoolItem", &return_false},
    {"SCFindByteArrayItem", &return_false},
    {"SCFindS8Item", &return_false},
    {"SCFindU8Item", &return_false},
    {"SCFindU32Item", &return_false},
    {"SCReplaceByteArrayItem", &return_false},
    {"SCReplaceIntegerItem", &return_false},
    {"SCReplaceU8Item", &return_false},
    {"SCGetAspectRatio", &sc_aspect_ratio},
    {"SCGetDisplayOffsetH", &return_zero},
    {"SCGetEuRgb60Mode", &sc_eurgb60},
    {"SCGetProgressiveMode", &return_zero},  // interlaced, as VIGetDTVStatus() reports no component cable
    {"SCGetLanguage", &sc_language},
    {"SCGetSoundMode", &sc_sound_mode},
    {"SCGetScreenSaverMode", &sc_screen_saver},
    {"SCGetProductArea", &sc_product_area},
    {"SCGetProductGameRegion", &sc_game_region},
    {"SCGetProductCode", &sc_product_code},
    {"SCGetProductSN", &sc_product_sn},
    {"SCGetCounterBias", &sc_counter_bias},
    {"SCGetIdleMode", &return_false},
    {"SCGetParentalControl", &return_false},
    {"SCGetSimpleAddressData", &return_false},
    {"SCGetNetContentRestrictions", &return_false},
    {"SCGetEULA", &return_false},
    {"SCGetWCFlags", &return_false},
    {"SCGetFreeChannelAppCount", &return_false},
    {"SCGetBtDeviceInfoArray", &return_false},
    {"SCSetBtDeviceInfoArray", &return_false},
    {"SCGetBtCmpDevInfoArray", &return_false},
    {"SCSetBtCmpDevInfoArray", &return_false},
    {"SCGetBtDpdSensibility", &sc_dpd_sensibility},
    {"SCGetWpadMotorMode", &sc_motor_mode},
    {"SCSetWpadMotorMode", &return_true},
    {"SCGetWpadSensorBarPosition", &return_zero},
    {"SCGetWpadSpeakerVolume", &sc_speaker_volume},
    {"SCSetWpadSpeakerVolume", &return_true},
};

}  // namespace

std::span<const HandlerEntry> ios_handlers() { return kHandlers; }

}  // namespace redshell::hle
