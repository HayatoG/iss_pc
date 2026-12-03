// SPDX-License-Identifier: GPL-2.0-or-later
// Which colour-target descriptors of a draw are the current pipeline's.
#pragma once

#include <algorithm>
#include <bit>

// PrepareRenderState writes cb_descs[0 .. bit_width(mrt_mask)) only, clearing the inactive slots
// inside that range (sparse masks). The slots above it keep the image ids of earlier draws. A live
// resize frees those images and the cache reuses their ids, so they must not be read.
inline unsigned iss_color_slot_count(unsigned mrt_mask, unsigned slots) {
    return std::min<unsigned>(static_cast<unsigned>(std::bit_width(mrt_mask)), slots);
}
