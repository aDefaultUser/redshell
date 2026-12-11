#pragma once

// Handler tables of the HLE modules, registered by the boot runner (and tests).

#include <span>

#include "redshell/hle.h"

namespace redshell::hle {

std::span<const HandlerEntry> os_thread_handlers();  // threads, mutexes, conds, queues, alarms
std::span<const HandlerEntry> os_system_handlers();  // OSInit leaves, reports, OSLink, power
std::span<const HandlerEntry> dvd_handlers();
std::span<const HandlerEntry> nand_handlers();
std::span<const HandlerEntry> ios_handlers();  // IOS/IPC, ES, SC
std::span<const HandlerEntry> vi_handlers();
std::span<const HandlerEntry> gx_handlers();
std::span<const HandlerEntry> audio_handlers();  // AI, DSP, AX
std::span<const HandlerEntry> input_handlers();  // PAD, SI, EXI, WPAD, KPAD
// __RedShellKamekInit, which `redshell lift` imports only for images with a Kamek module.
std::span<const HandlerEntry> kamek_handlers();
// The dispatch fallback that hands a downloaded WiiLink WFC payload to the lifted one
// (installed while a System for an image with a WWFC payload exists).
bool wwfc_handoff(PpcContext& ctx, Memory& mem, uint32_t target);

}  // namespace redshell::hle
