// SPDX-License-Identifier: GPL-2.0-or-later
// The game's frame boundaries for ISS_FRAME_LOG (iss_frame_log.h), without that header's includes.
// 0 = the game thread submits a frame with a flip, 1 = the command processor reaches the flip.
// Does nothing unless ISS_FRAME_LOG is set. Defined in vk_swapchain.cpp.
#pragma once

namespace iss::frame_log {
void Boundary(int kind);
}
