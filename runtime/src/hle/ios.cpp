// IOS inter-processor calls and the system libraries built on them. IOS_* is the
// boundary: device nodes under /dev are stubs that accept every request (with a few
// answers games depend on, like the title ID from /dev/es), and file paths go to the
// sandboxed NAND. SC (system settings) answers with fixed console defaults, except for
// the video settings System::Options selects.

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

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
    if (path.rfind("/dev/", 0) == 0) {
        System::get().log("IOS_Open(\"%s\"): stub device", path.c_str());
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

int32_t ios_ioctl(Memory& mem, uint32_t fd, uint32_t command, uint32_t in, uint32_t in_length, uint32_t out,
                  uint32_t out_length) {
    Handle* handle = find(fd);
    if (handle == nullptr) return kIosInvalid;
    if (out != 0 && !fill(mem, out, out_length, 0)) return kIosInvalid;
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

// IOS_Ioctlv(fd, command, inputs, outputs, IOVector* vectors); vectors are { base, length }.
int32_t ios_ioctlv(Memory& mem, uint32_t fd, uint32_t command, uint32_t inputs, uint32_t outputs, uint32_t vectors) {
    Handle* handle = find(fd);
    if (handle == nullptr || inputs > kMaxVectors || outputs > kMaxVectors) return kIosInvalid;
    const uint32_t count = inputs + outputs;
    if (count != 0 && !valid_guest_ptr(vectors, 8 * count)) return kIosInvalid;
    for (uint32_t i = inputs; i < count; ++i) {
        const uint32_t base = mem.read32(vectors + 8 * i), length = mem.read32(vectors + 8 * i + 4);
        if (length != 0 && !fill(mem, base, length, 0)) return kIosInvalid;
    }
    if (handle->path == "/dev/es" && command == 0x20 && outputs >= 1) {  // GetTitleID
        const uint32_t out = mem.read32(vectors + 8 * inputs);
        if (mem.read32(vectors + 8 * inputs + 4) < 8 || !valid_guest_ptr(out, 8)) return kIosInvalid;
        mem.write64(out, (uint64_t{0x00010004} << 32) | System::get().env().title_id_low);
    }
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
void h_ioctl_async(PpcContext& ctx, Memory& mem) {
    complete(ctx, mem, ios_ioctl(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.r[8]), ctx.r[9], ctx.r[10]);
}
void h_ioctlv(PpcContext& ctx, Memory& mem) {
    return_s32(ctx, ios_ioctlv(mem, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7]));
}
void h_ioctlv_async(PpcContext& ctx, Memory& mem) {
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

// ---------------------------------------------------------------- ES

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
void sc_language(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }       // English

// Settings from System::Options; the console defaults (50 Hz, 4:3) without a system.
bool option(bool System::Options::*setting) { return System::active() && System::get().options().*setting; }
void sc_aspect_ratio(PpcContext& ctx, Memory&) { return_u32(ctx, option(&System::Options::widescreen)); }  // 1: 16:9
void sc_eurgb60(PpcContext& ctx, Memory&) { return_u32(ctx, option(&System::Options::pal60)); }  // 1: 60 Hz
void sc_sound_mode(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }     // stereo
void sc_product_area(PpcContext& ctx, Memory&) { return_s32(ctx, 2); }   // Europe
void sc_game_region(PpcContext& ctx, Memory&) { return_s32(ctx, 2); }    // Europe
void sc_screen_saver(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void sc_dpd_sensibility(PpcContext& ctx, Memory&) { return_u32(ctx, 3); }
void sc_motor_mode(PpcContext& ctx, Memory&) { return_u32(ctx, 1); }
void sc_speaker_volume(PpcContext& ctx, Memory&) { return_u32(ctx, 0x58); }
// Getters that fill a caller structure report "not set".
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
    {"SCGetProductCode", &return_false},
    {"SCGetProductSN", &return_false},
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
