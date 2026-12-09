// SPDX-License-Identifier: GPL-2.0-or-later
// Moving the descriptors of a native compute segment whose dirty reads are bound elsewhere now
// (native_compute_rasterizer.inl). No Vulkan here, so tests/test_native_compute_moves.cpp can
// use it. A Replay has: infos[k] (buffer, offset, range), push.buf_offsets[binding] and
// t->buffers (size(), [k].binding). `buffer` is an 8 byte handle.
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

namespace iss::compute_moves {

// Every descriptor equal to `from` takes `to`; its binding's push offset becomes `push_offset`.
template <class Info>
struct ReadMove {
    Info from, to;
    std::uint8_t push_offset{};
};

template <class Info>
std::tuple<std::uint64_t, std::uint64_t, std::uint64_t> KeyOf(const Info& i) {
    return {std::bit_cast<std::uint64_t>(i.buffer), static_cast<std::uint64_t>(i.offset),
            static_cast<std::uint64_t>(i.range)};
}

// One move, by a scan of every dispatch's buffers.
template <class Replays, class Info>
void ScanReadMove(Replays& replays, const ReadMove<Info>& m) {
    for (auto& d : replays)
        for (std::uint32_t k = 0; k < d.t->buffers.size(); ++k) {
            auto& info = d.infos[k];
            if (KeyOf(info) != KeyOf(m.from)) continue;
            info = m.to;
            d.push.buf_offsets[d.t->buffers[k].binding] = m.push_offset;
        }
}

struct Applied {
    std::uint64_t patches{}; ///< descriptor writes
    std::uint64_t chained{}; ///< writes to a descriptor an earlier move had already written
};

// All moves of a segment in one pass over the buffers, through an index of the moves by `from`.
// Same result as ScanReadMove for each move in order, including a descriptor that a move brings
// onto a later move's `from`.
template <class Replays, class Info>
Applied ApplyReadMoves(Replays& replays, const ReadMove<Info>* moves, std::uint32_t count) {
    using Key = std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>;
    thread_local std::vector<std::pair<Key, std::uint32_t>> index;
    index.clear();
    for (std::uint32_t j = 0; j < count; ++j) index.emplace_back(KeyOf(moves[j].from), j);
    std::sort(index.begin(), index.end());
    // The scans write a binding's push offset move by move: if two slots share a binding, the
    // later move wins, not the later slot. Per binding: (dispatch serial, move) of its last write.
    thread_local std::vector<std::uint64_t> written;
    thread_local std::uint64_t serial = 0;
    Applied applied;
    for (auto& d : replays) {
        written.resize(std::size(d.push.buf_offsets));
        ++serial;
        for (std::uint32_t k = 0; k < d.t->buffers.size(); ++k) {
            auto& info = d.infos[k];
            for (std::uint32_t next = 0;;) {
                const Key key = KeyOf(info);
                const auto it = std::lower_bound(index.begin(), index.end(),
                                                 std::pair<Key, std::uint32_t>{key, next});
                if (it == index.end() || it->first != key) break;
                const auto& m = moves[it->second];
                info = m.to;
                const std::uint32_t binding = d.t->buffers[k].binding;
                const std::uint64_t order = serial << 32 | it->second;
                if (order >= written[binding]) {
                    written[binding] = order;
                    d.push.buf_offsets[binding] = m.push_offset;
                }
                ++applied.patches;
                applied.chained += next != 0;
                next = it->second + 1;
            }
        }
    }
    return applied;
}

} // namespace iss::compute_moves
