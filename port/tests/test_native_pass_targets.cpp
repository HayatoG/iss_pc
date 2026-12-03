// SPDX-License-Identifier: GPL-2.0-or-later
// Colour slots a native pass may read (native_pass_targets.h): inactive slots, reused image ids and
// resolution changes. argv[1] = port folder; the source checks keep the real loops on the helper.
// c++ -std=c++20 -I port/gpu_v2/gpu port/tests/test_native_pass_targets.cpp
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "native_pass_targets.h"

static int failures = 0, checks = 0;
#define CHECK(x) \
    do { ++checks; if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

constexpr unsigned Slots = 8;
constexpr int None = -1;

// A slot table that reuses freed ids, as Common::SlotVector does.
struct Image { bool allocated = false, backing = false; unsigned width = 0; };
struct Cache {
    std::array<Image, 64> images{};
    std::vector<int> free_ids;
    int next = 0;
    int insert(unsigned width, bool backing) {
        int id;
        if (free_ids.empty()) id = next++;
        else { id = free_ids.back(); free_ids.pop_back(); }
        images[id] = {true, backing, width};
        return id;
    }
    void erase(int id) { images[id] = {}; free_ids.push_back(id); }
};

// PrepareRenderState's rule: slots below bit_width(mask) are rewritten (inactive ones cleared),
// the others are left as they were.
static void prepare(std::array<int, Slots>& descs, unsigned mask, const std::array<int, Slots>& bound) {
    for (unsigned cb = 0; cb < iss_color_slot_count(mask, Slots); ++cb)
        descs[cb] = (mask & (1u << cb)) ? bound[cb] : None;
}

// The attach loop over `count` slots: how many entries it reads that are not the pipeline's, and how
// many of those have no backing (the crash).
struct Read { unsigned attached = 0, foreign = 0, no_backing = 0; };
static Read attach(const std::array<int, Slots>& descs, const Cache& cache, unsigned mask, unsigned count) {
    Read r;
    for (unsigned cb = 0; cb < count; ++cb) {
        if (descs[cb] == None) continue;
        ++r.attached;
        if (!(mask & (1u << cb))) ++r.foreign;
        if (!cache.images[descs[cb]].backing) ++r.no_backing;
    }
    return r;
}

static std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv) {
    // The bound: zero, dense, sparse and out-of-range masks.
    CHECK(iss_color_slot_count(0x00, Slots) == 0);
    CHECK(iss_color_slot_count(0x01, Slots) == 1);
    CHECK(iss_color_slot_count(0x0f, Slots) == 4);
    CHECK(iss_color_slot_count(0x05, Slots) == 3);
    CHECK(iss_color_slot_count(0x80, Slots) == 8);
    CHECK(iss_color_slot_count(0xff, Slots) == 8);
    CHECK(iss_color_slot_count(0x1ff, Slots) == 8);
    // Every mask covers each of its own slots.
    for (unsigned mask = 0; mask < 256; ++mask)
        for (unsigned cb = 0; cb < Slots; ++cb)
            if (mask & (1u << cb)) CHECK(cb < iss_color_slot_count(mask, Slots));

    // Wide pass at the old size, then narrower ones: the upper slots stay stale.
    Cache cache;
    std::array<int, Slots> descs;
    descs.fill(None);
    std::array<int, Slots> wide{};
    wide.fill(None);
    for (unsigned cb = 0; cb < 4; ++cb) wide[cb] = cache.insert(3440, true);
    prepare(descs, 0x0f, wide);

    // Sparse mask inside the range: slot 1 is cleared, slots 0 and 2 kept, slot 3 stale.
    prepare(descs, 0x05, wide);
    CHECK(descs[1] == None && descs[0] == wide[0] && descs[2] == wide[2] && descs[3] == wide[3]);
    Read r = attach(descs, cache, 0x05, iss_color_slot_count(0x05, Slots));
    CHECK(r.attached == 2 && r.foreign == 0);

    // Zero colour targets (depth only): nothing is read although four ids remain.
    prepare(descs, 0x00, wide);
    CHECK(descs[0] == wide[0]);
    r = attach(descs, cache, 0x00, iss_color_slot_count(0x00, Slots));
    CHECK(r.attached == 0);

    // Live resizes in both directions: purge the old targets, then the depth buffer's stencil
    // placeholder (no backing) and new targets reuse their ids.
    unsigned sizes[2] = {2554, 3440};
    bool old_loop_hit_no_backing = false;
    for (int change = 0; change < 40; ++change) {
        const unsigned width = sizes[change & 1];
        for (unsigned cb = 0; cb < 4; ++cb) cache.erase(wide[cb]);
        const int stencil = cache.insert(width, false);
        for (unsigned cb = 0; cb < 4; ++cb) wide[cb] = cache.insert(width, true);
        // A depth-only pass right after the resize, before any wide pass rewrites the slots.
        prepare(descs, 0x00, wide);
        const Read all = attach(descs, cache, 0x00, Slots);
        old_loop_hit_no_backing |= all.no_backing != 0;
        const Read bounded = attach(descs, cache, 0x00, iss_color_slot_count(0x00, Slots));
        CHECK(bounded.attached == 0 && bounded.no_backing == 0);
        // A one-target pass: only its own, live, image.
        prepare(descs, 0x01, wide);
        const Read one = attach(descs, cache, 0x01, iss_color_slot_count(0x01, Slots));
        CHECK(one.attached == 1 && one.foreign == 0 && one.no_backing == 0);
        prepare(descs, 0x0f, wide);
        cache.erase(stencil);
    }
    CHECK(old_loop_hit_no_backing);  // the model reproduces the fault the all-slot loop had

    // The real sources.
    if (argc > 1) {
        const std::string port = argv[1];
        const std::string passes = read_file(port + "/gpu_v2/gpu/native_passes_rasterizer.inl");
        const std::string raster = read_file(port + "/gpu_v2/gpu/overrides/vk_rasterizer.cpp");
        CHECK(!passes.empty() && !raster.empty());
        CHECK(raster.find("cb < std::bit_width(key.mrt_mask); ++cb)") != std::string::npos);
        CHECK(passes.find("attach(cb_descs[cb].first, false)") != std::string::npos);
        const auto bounded_loop = [&](const char* body) {
            const auto at = passes.find(body);
            if (at == std::string::npos) return false;
            const auto loop = passes.rfind("for (u32 cb = 0;", at);
            return loop != std::string::npos &&
                   passes.compare(loop, 37, "for (u32 cb = 0; cb < color_slots; ++") == 0;
        };
        CHECK(bounded_loop("texture_cache.IsMetaCleared(regs.color_buffers[cb].CmaskAddress()"));
        CHECK(bounded_loop("attach(cb_descs[cb].first, false)"));
    }
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
