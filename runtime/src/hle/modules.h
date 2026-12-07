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

}  // namespace redshell::hle
