// Controllers: GameCube pads, Wii Remotes and the serial/EXI buses behind them.
// Headless boot has no input devices, so every port reports "no controller" and
// the Bluetooth stack (WUD) is never started.

#include "hle/abi.h"
#include "hle/modules.h"
#include "hle/system.h"

namespace redshell::hle {
namespace {

constexpr int32_t kPadNoController = -1;
constexpr int32_t kWpadNoController = -1;
constexpr uint32_t kWpadStatusError = 0x29;  // s8 err in WPADStatus
constexpr uint32_t kWpadDeviceNone = 253;
constexpr uint32_t kWpadStateSetup = 3;
constexpr uint32_t kSiErrorNoResponse = 0x08;

// PADRead(PADStatus status[4]): 12-byte entries, `err` is the last byte.
void pad_read(PpcContext& ctx, Memory& mem) {
    if (fill(mem, ctx.r[3], 4 * 12, 0)) {
        for (uint32_t i = 0; i < 4; ++i) mem.write8(ctx.r[3] + 12 * i + 10, static_cast<uint8_t>(kPadNoController));
    }
    return_u32(ctx, 0);
}

// WPADProbe(chan, u32* type)
void wpad_probe(PpcContext& ctx, Memory& mem) {
    if (valid_guest_ptr(ctx.r[4], 4)) mem.write32(ctx.r[4], kWpadDeviceNone);
    return_s32(ctx, kWpadNoController);
}

// WPADRead(chan, WPADStatus*): leaves the status untouched except for its error byte.
void wpad_read(PpcContext& ctx, Memory& mem) {
    if (valid_guest_ptr(ctx.r[4], kWpadStatusError + 1)) {
        mem.write8(ctx.r[4] + kWpadStatusError, static_cast<uint8_t>(kWpadNoController));
    }
}

void wpad_init(PpcContext&, Memory&) { System::get().milestone("WPADInit (no remotes connected)"); }
void wpad_get_status(PpcContext& ctx, Memory&) { return_u32(ctx, kWpadStateSetup); }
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
    {"WPADSetConnectCallback", &return_zero},
    {"WPADSetExtensionCallback", &return_zero},
    {"WPADSetSamplingCallback", &return_zero},
    {"WPADSetSyncDeviceCallback", &return_zero},
    {"WPADSetAutoSamplingBuf", &nothing},
    {"WPADGetDataFormat", &return_zero},
    {"WPADSetDataFormat", &wpad_no_controller},
    {"WPADGetInfoAsync", &wpad_no_controller},
    {"WPADControlMotor", &nothing},
    {"WPADEnableMotor", &nothing},
    {"WPADIsMotorEnabled", &return_false},
    {"WPADControlLed", &wpad_no_controller},
    {"WPADControlDpd", &wpad_no_controller},
    {"WPADControlSpeaker", &wpad_no_controller},
    {"WPADIsSpeakerEnabled", &return_false},
    {"WPADIsDpdEnabled", &return_false},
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
    {"KPADRead", &return_zero},  // no samples
    {"KPADDisableDPD", &nothing},
    {"KPADEnableDPD", &nothing},
};

}  // namespace

std::span<const HandlerEntry> input_handlers() { return kHandlers; }

}  // namespace redshell::hle
