// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// ISS_RAM_TRACE=1 (diagnostics, 2026-11-26): the process's committed memory and RAM at a named
// point of renderer start-up, to find which part commits the most (RAM cap work). Defined in
// host_hooks.cpp (which includes <windows.h>; its macros clash with Vulkan names here).
namespace iss {
void CommitNote(const char* where);
} // namespace iss
