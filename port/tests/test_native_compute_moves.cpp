// SPDX-License-Identifier: GPL-2.0-or-later
// The indexed descriptor moves (gpu_v2/gpu/native_compute_moves.h) against one scan per move.
#include <array>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

#include "../gpu_v2/gpu/native_compute_moves.h"

using namespace iss::compute_moves;

struct Info {
    std::uint64_t buffer{}, offset{}, range{};
    bool operator==(const Info&) const = default;
};
struct Binding {
    std::uint32_t binding;
};
struct Template {
    std::vector<Binding> buffers;
};
struct Push {
    std::array<std::uint8_t, 8> buf_offsets{};
};
struct Replay {
    const Template* t{};
    std::array<Info, 8> infos{};
    Push push{};
};
using Move = ReadMove<Info>;

static bool Same(const std::vector<Replay>& a, const std::vector<Replay>& b) {
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].infos != b[i].infos || a[i].push.buf_offsets != b[i].push.buf_offsets) return false;
    return true;
}

// Runs both methods, asserts they agree, returns the indexed result.
static std::vector<Replay> Both(std::vector<Replay> replays, const std::vector<Move>& moves,
                                Applied* applied = nullptr) {
    auto scanned = replays;
    for (const auto& m : moves) ScanReadMove(scanned, m);
    const auto got = ApplyReadMoves(replays, moves.data(), std::uint32_t(moves.size()));
    assert(Same(replays, scanned));
    if (applied) *applied = got;
    return replays;
}

int main() {
    const Info a{1, 0, 16}, b{2, 64, 16}, c{3, 0, 32}, other{1, 0, 32};
    const Template one{{{0}}}, two{{{0}, {1}}}, shared_binding{{{3}, {3}}};
    const auto replay = [](const Template& t, Info x, Info y = {}) {
        Replay r;
        r.t = &t;
        r.infos[0] = x;
        r.infos[1] = y;
        return r;
    };
    Applied n;
    // No moves; a descriptor differing only in range is left alone.
    assert(Both({replay(one, a)}, {})[0].infos[0] == a);
    assert(Both({replay(one, other)}, {{a, b, 4}})[0].infos[0] == other);
    // Several dispatches and several moves.
    auto out = Both({replay(two, a, c), replay(two, c, a)}, {{a, b, 4}, {c, other, 8}}, &n);
    assert(out[0].infos[0] == b && out[0].infos[1] == other && out[1].infos[0] == other);
    assert(out[0].push.buf_offsets[0] == 4 && out[0].push.buf_offsets[1] == 8);
    assert(n.patches == 4 && n.chained == 0);
    // Ordering: a move landing on a later move's source follows it; on an earlier one's, not.
    out = Both({replay(one, a)}, {{a, b, 4}, {b, c, 8}}, &n);
    assert(out[0].infos[0] == c && out[0].push.buf_offsets[0] == 8 && n.chained == 1);
    out = Both({replay(one, a)}, {{b, c, 8}, {a, b, 4}});
    assert(out[0].infos[0] == b && out[0].push.buf_offsets[0] == 4);
    // The same source twice: the first wins. A cycle ends. A move onto itself ends.
    assert(Both({replay(one, a)}, {{a, b, 4}, {a, c, 8}})[0].infos[0] == b);
    assert(Both({replay(one, a)}, {{a, b, 4}, {b, a, 8}})[0].infos[0] == a);
    assert(Both({replay(one, a)}, {{a, a, 4}, {a, a, 8}})[0].push.buf_offsets[0] == 8);
    // Two slots of one binding: the push offset as the scans leave it.
    Both({replay(shared_binding, a, c)}, {{c, b, 8}, {a, b, 4}});
    // Only the template's buffers are touched.
    assert(Both({replay(one, c, a)}, {{a, b, 4}})[0].infos[1] == a);

    // Random segments over a small set of descriptors, so overlaps, duplicates and chains are
    // frequent.
    std::mt19937 rng(20261208);
    const auto pick = [&](std::uint32_t k) { return std::uint32_t(rng() % k); };
    const auto info = [&] { return Info{1 + pick(3), 64 * pick(2), 16 + 16 * pick(2)}; };
    std::uint64_t patches = 0, chained = 0;
    for (int run = 0; run < 20000; ++run) {
        std::vector<Template> templates(1 + pick(4));
        for (auto& t : templates)
            for (std::uint32_t k = 0, size = pick(9); k < size; ++k) t.buffers.push_back({pick(8)});
        std::vector<Replay> replays(1 + pick(64));
        for (auto& r : replays) {
            r.t = &templates[pick(std::uint32_t(templates.size()))];
            for (auto& i : r.infos) i = info();
        }
        std::vector<Move> moves(pick(run % 10 == 0 ? 200 : 12));
        for (auto& m : moves) m = {info(), info(), std::uint8_t(pick(256))};
        Both(replays, moves, &n);
        patches += n.patches;
        chained += n.chained;
    }
    assert(patches > 100000 && chained > 10000);
    std::printf("native_compute_moves: ok (random: %llu patches, %llu chained)\n",
                static_cast<unsigned long long>(patches), static_cast<unsigned long long>(chained));
    return 0;
}
