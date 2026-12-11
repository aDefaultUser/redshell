// Controllers: GameCube pads, Wii Remotes and the serial/EXI buses behind them.
// The host's controller (keyboard, gamepad or a script, see redshell/input.h)
// appears as a GameCube controller in port 0 and/or a Wii Remote on channel 0;
// every other port reports "no controller". The Bluetooth stack (WUD) is never
// started: WPAD and KPAD calls are answered here.

#include <algorithm>
#include <cmath>
#include <utility>

#include "hle/abi.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

constexpr int32_t kPadNoController = -1;
constexpr int32_t kWpadNoController = -1;
constexpr int32_t kWpadOk = 0;
constexpr uint32_t kWpadStatusDevice = 0x28;  // u8 dev in WPADStatus
constexpr uint32_t kWpadStatusError = 0x29;   // s8 err in WPADStatus
constexpr uint32_t kWpadDeviceCore = 0;
constexpr uint32_t kWpadDeviceNone = 253;
constexpr uint32_t kWpadStateSetup = 3;
constexpr uint32_t kSiErrorNoResponse = 0x08;
constexpr uint32_t kKpadStatusSize = 0x84;
constexpr uint32_t kWpadChannels = 4;
constexpr float kWpadAccPerG = 104.0f;  // raw WPADStatus accelerometer counts for 1 g

InputHle& input() { return System::get().input(); }

bool connected(uint32_t chan) { return chan == 0 && input().wiimote(); }

int8_t axis(float value, float range) { return static_cast<int8_t>(std::clamp(value, -1.0f, 1.0f) * range); }

uint8_t trigger(float value) { return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255); }

// The remote is held sideways as a Wii Wheel, so the stick turns it. The d-pad stays a
// separate input: a gamepad's d-pad (tricks in Mario Kart Wii) never steers.
Accel wheel_accel() { return wii_wheel_accel(input().host.stick_x); }

uint16_t wpad_acc(float g) { return static_cast<uint16_t>(static_cast<int16_t>(std::lround(g * kWpadAccPerG))); }

// Runs a WPAD completion callback(chan, result) as the Bluetooth interrupt would.
void complete(uint32_t callback, uint32_t chan, int32_t result, Memory& mem) {
    if (callback == 0 || !Kernel::active()) return;
    Kernel::get().schedule_now([&mem, callback, chan, result](PpcContext& irq) {
        call_guest(irq, mem, callback, {chan, static_cast<uint32_t>(result)});
    });
}

// Latches the Wii Remote buttons once per retrace (see InputHle::previous).
void latch_wiimote() {
    InputHle& in = input();
    const uint32_t retrace = System::get().vi().retraces;
    if (in.read_retrace == retrace) return;
    in.read_retrace = retrace;
    in.previous = in.current;
    in.current = wiimote_buttons(in.host, true);
}

// PADRead(PADStatus status[4]): 12-byte entries {u16 button; s8 stick x, y, substick x, y;
// u8 trigger l, r, analog a, b; s8 err}.
void pad_read(PpcContext& ctx, Memory& mem) {
    const uint32_t status = ctx.r[3];
    if (fill(mem, status, 4 * 12, 0)) {
        for (uint32_t i = 0; i < 4; ++i) mem.write8(status + 12 * i + 10, static_cast<uint8_t>(kPadNoController));
        if (input().gamecube()) {
            const InputState& host = input().host;
            mem.write16(status, gamecube_buttons(host));
            mem.write8(status + 2, static_cast<uint8_t>(axis(host.stick_x, 100)));
            mem.write8(status + 3, static_cast<uint8_t>(axis(host.stick_y, 100)));
            mem.write8(status + 4, static_cast<uint8_t>(axis(host.substick_x, 100)));
            mem.write8(status + 5, static_cast<uint8_t>(axis(host.substick_y, 100)));
            mem.write8(status + 6, trigger(host.trigger_l));
            mem.write8(status + 7, trigger(host.trigger_r));
            mem.write8(status + 10, 0);
        }
    }
    return_u32(ctx, input().gamecube() ? 0x80000000u : 0);
}

// WPADProbe(chan, u32* type)
void wpad_probe(PpcContext& ctx, Memory& mem) {
    const bool present = connected(ctx.r[3]);
    if (valid_guest_ptr(ctx.r[4], 4)) mem.write32(ctx.r[4], present ? kWpadDeviceCore : kWpadDeviceNone);
    return_s32(ctx, present ? kWpadOk : kWpadNoController);
}

// WPADRead(chan, WPADStatus*): {u16 button; s16 acc x, y, z; DPD objects; u8 dev; s8 err}.
void wpad_read(PpcContext& ctx, Memory& mem) {
    const uint32_t chan = ctx.r[3], status = ctx.r[4];
    if (!valid_guest_ptr(status, kWpadStatusError + 1)) return;
    if (!connected(chan)) {
        mem.write8(status + kWpadStatusError, static_cast<uint8_t>(kWpadNoController));
        return;
    }
    latch_wiimote();
    fill(mem, status, kWpadStatusError + 1, 0);
    mem.write16(status, input().current);
    const Accel acc = wheel_accel();
    mem.write16(status + 2, wpad_acc(acc.x));
    mem.write16(status + 4, wpad_acc(acc.y));
    mem.write16(status + 6, wpad_acc(acc.z));
    mem.write8(status + kWpadStatusDevice, kWpadDeviceCore);
}

// KPADRead(chan, KPADStatus samples[], u32 length) -> number of samples written.
void kpad_read(PpcContext& ctx, Memory& mem) {
    const uint32_t chan = ctx.r[3], samples = ctx.r[4], length = ctx.r[5];
    if (!connected(chan) || length == 0 || !valid_guest_ptr(samples, kKpadStatusSize)) {
        // A zero-length buffer has no room for even the error sample.
        if (length > 0 && valid_guest_ptr(samples, kKpadStatusSize)) {
            fill(mem, samples, kKpadStatusSize, 0);
            mem.write8(samples + 0x5D, static_cast<uint8_t>(kWpadNoController));
        }
        return_s32(ctx, 0);
        return;
    }
    latch_wiimote();
    const InputHle& in = input();
    fill(mem, samples, kKpadStatusSize, 0);
    mem.write32(samples + 0x00, in.current);                 // hold
    mem.write32(samples + 0x04, in.current & ~in.previous);  // trig
    mem.write32(samples + 0x08, in.previous & ~in.current);  // release
    const Accel acc = wheel_accel();
    mem.write_f32(samples + 0x0C, acc.x);
    mem.write_f32(samples + 0x10, acc.y);
    mem.write_f32(samples + 0x14, acc.z);
    mem.write_f32(samples + 0x18, 1.0f);  // acc_value: |acc|, only gravity
    mem.write_f32(samples + 0x34, 1.0f);  // horizon.x
    mem.write_f32(samples + 0x48, 1.0f);  // dist
    mem.write8(samples + 0x5C, kWpadDeviceCore);
    mem.write8(samples + 0x5D, 0);  // wpad_err
    mem.write8(samples + 0x5E, 0);  // dpd_valid_fg: not pointing at the screen
    mem.write8(samples + 0x5F, static_cast<uint8_t>(in.data_format[0]));
    return_s32(ctx, 1);
}

void wpad_get_status(PpcContext& ctx, Memory&) { return_u32(ctx, kWpadStateSetup); }

// Callback setters return the previous callback. Channels outside 0-3 have none and
// keep none.
void wpad_set_connect_callback(PpcContext& ctx, Memory& mem) {
    const uint32_t chan = ctx.r[3], callback = ctx.r[4];
    if (chan >= kWpadChannels) return return_u32(ctx, 0);
    return_u32(ctx, std::exchange(input().connect_callback[chan], callback));
    if (connected(chan)) complete(callback, chan, kWpadOk, mem);
}

void wpad_set_extension_callback(PpcContext& ctx, Memory&) {
    const uint32_t chan = ctx.r[3];
    if (chan >= kWpadChannels) return return_u32(ctx, 0);
    return_u32(ctx, std::exchange(input().extension_callback[chan], ctx.r[4]));
}

void wpad_set_sampling_callback(PpcContext& ctx, Memory&) {
    const uint32_t chan = ctx.r[3];
    if (chan >= kWpadChannels) return return_u32(ctx, 0);
    return_u32(ctx, std::exchange(input().sampling_callback[chan], ctx.r[4]));
}

void wpad_get_data_format(PpcContext& ctx, Memory&) {
    const uint32_t chan = ctx.r[3];
    return_u32(ctx, chan < kWpadChannels ? input().data_format[chan] : 0);
}

void wpad_set_data_format(PpcContext& ctx, Memory&) {
    const uint32_t chan = ctx.r[3];
    if (!connected(chan)) return return_s32(ctx, kWpadNoController);
    input().data_format[chan] = ctx.r[4];
    return_s32(ctx, kWpadOk);
}

// WPADControlDpd/Led/Speaker(chan, value, callback): done at once.
void wpad_control(PpcContext& ctx, Memory& mem) {
    const uint32_t chan = ctx.r[3];
    if (!connected(chan)) return return_s32(ctx, kWpadNoController);
    complete(ctx.r[5], chan, kWpadOk, mem);
    return_s32(ctx, kWpadOk);
}

void wpad_control_dpd(PpcContext& ctx, Memory& mem) {
    if (connected(ctx.r[3])) input().dpd_enabled[ctx.r[3]] = ctx.r[4] != 0;
    wpad_control(ctx, mem);
}

void wpad_is_dpd_enabled(PpcContext& ctx, Memory&) {
    const uint32_t chan = ctx.r[3];
    return_bool(ctx, chan < kWpadChannels && input().dpd_enabled[chan]);
}

// WPADGetInfoAsync(chan, WPADInfo*, callback): {BOOL dpd, speaker, attach, lowBat,
// nearempty; u8 battery; u8 led}.
void wpad_get_info_async(PpcContext& ctx, Memory& mem) {
    const uint32_t chan = ctx.r[3], info = ctx.r[4];
    if (!connected(chan)) return return_s32(ctx, kWpadNoController);
    if (fill(mem, info, 0x18, 0)) {
        mem.write32(info, input().dpd_enabled[chan]);
        mem.write8(info + 0x14, 4);  // battery level: full
        mem.write8(info + 0x15, 1);  // LED 1
    }
    complete(ctx.r[5], chan, kWpadOk, mem);
    return_s32(ctx, kWpadOk);
}

void wpad_init(PpcContext&, Memory&) {
    System::get().milestone(input().wiimote() ? "WPADInit (Wii Remote on channel 0)" : "WPADInit (no remotes)");
}
void wpad_no_controller(PpcContext& ctx, Memory&) { return_s32(ctx, kWpadNoController); }
// Callback setters return the previous callback, which is always "none" here.
void return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }
void return_true(PpcContext& ctx, Memory&) { return_bool(ctx, true); }
void return_false(PpcContext& ctx, Memory&) { return_bool(ctx, false); }
void si_no_response(PpcContext& ctx, Memory&) { return_u32(ctx, kSiErrorNoResponse); }
void nothing(PpcContext&, Memory&) {}

constexpr HandlerEntry kHandlers[] = {
    {"PADInit", &return_true},
    {"PADRead", &pad_read},
    {"PADReset", &return_true},
    {"PADRecalibrate", &return_true},
    {"PADControlMotor", &nothing},
    {"SIInit", &nothing},
    {"SIBusy", &return_false},
    {"SIIsChanBusy", &return_false},
    {"SIGetStatus", &return_zero},
    {"SISetCommand", &nothing},
    {"SITransferCommands", &nothing},
    {"SISetXY", &nothing},
    {"SIEnablePolling", &return_zero},
    {"SIDisablePolling", &return_zero},
    {"SIGetResponse", &return_false},
    {"SITransfer", &return_false},
    {"SIGetType", &si_no_response},
    {"SIGetTypeAsync", &si_no_response},
    {"SISetSamplingRate", &nothing},
    {"SIRefreshSamplingRate", &nothing},
    {"SIUnregisterPollingHandler", &return_false},
    {"EXIInit", &nothing},
    {"EXIAttach", &return_false},
    {"EXIDetach", &return_true},
    {"EXILock", &return_false},
    {"EXIUnlock", &return_true},
    {"EXISelect", &return_false},
    {"EXIDeselect", &return_true},
    {"EXIImm", &return_false},
    {"EXIImmEx", &return_false},
    {"EXIDma", &return_false},
    {"EXISync", &return_false},
    {"EXIGetID", &return_false},
    {"EXISetExiCallback", &return_zero},
    {"WPADInit", &wpad_init},
    {"WPADGetStatus", &wpad_get_status},
    {"WPADProbe", &wpad_probe},
    {"WPADRead", &wpad_read},
    {"WPADSetConnectCallback", &wpad_set_connect_callback},
    {"WPADSetExtensionCallback", &wpad_set_extension_callback},
    {"WPADSetSamplingCallback", &wpad_set_sampling_callback},
    {"WPADSetSyncDeviceCallback", &return_zero},
    {"WPADSetAutoSamplingBuf", &nothing},
    {"WPADGetDataFormat", &wpad_get_data_format},
    {"WPADSetDataFormat", &wpad_set_data_format},
    {"WPADGetInfoAsync", &wpad_get_info_async},
    {"WPADControlMotor", &nothing},
    {"WPADEnableMotor", &nothing},
    {"WPADIsMotorEnabled", &return_false},
    {"WPADControlLed", &wpad_control},
    {"WPADControlDpd", &wpad_control_dpd},
    {"WPADControlSpeaker", &wpad_control},
    {"WPADIsSpeakerEnabled", &return_false},
    {"WPADIsDpdEnabled", &wpad_is_dpd_enabled},
    {"WPADCanSendStreamData", &return_false},
    {"WPADSendStreamData", &wpad_no_controller},
    {"WPADGetSpeakerVolume", &return_zero},
    {"WPADSetSpeakerVolume", &nothing},
    {"WPADGetDpdSensitivity", &return_zero},
    {"WPADGetRadioSensitivity", &return_zero},
    {"WPADGetSensorBarPosition", &return_zero},
    {"WPADGetAccGravityUnit", &nothing},
    {"WPADDisconnect", &nothing},
    {"WPADSaveConfig", &return_false},
    {"WPADRegisterAllocator", &nothing},
    {"WPADGetWorkMemorySize", &return_zero},
    {"WPADStartSimpleSync", &return_false},
    {"WPADStartSyncSimple", &return_false},
    {"WPADStopSimpleSync", &return_false},
    {"KPADInit", &nothing},
    {"KPADRead", &kpad_read},
    {"KPADDisableDPD", &nothing},
    {"KPADEnableDPD", &nothing},
};

}  // namespace

std::span<const HandlerEntry> input_handlers() { return kHandlers; }

}  // namespace redshell::hle
