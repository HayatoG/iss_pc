// Every combination of the inputs of iss_adaptive.h. Standalone:
//   clang++ -std=c++20 -I ../gpu iss_adaptive_test.cpp -o iss_adaptive_test && ./iss_adaptive_test
#include <cstdio>
#include <cstring>

#include "iss_adaptive.h"

using namespace iss::adaptive;

static int failures = 0;
#define CHECK(x)                                                                                 \
    do {                                                                                         \
        if (!(x)) {                                                                              \
            if (++failures <= 20) std::printf("FAIL line %d mask %u: %s\n", __LINE__, mask, #x); \
        }                                                                                        \
    } while (0)

int main() {
    constexpr unsigned Bits = 12;
    unsigned lean_on = 0, changed = 0;
    for (unsigned mask = 0; mask < (1u << Bits); ++mask) {
        const auto bit = [&](unsigned n) { return (mask >> n & 1) != 0; };
        // Bit set = the value that differs from the usual one.
        Inputs in;
        in.unblock_requested = !bit(0);
        in.prefault_requested = !bit(1);
        in.lean_heap_requested = !bit(2);
        in.lean_lighting = !bit(3);
        in.native_passes = !bit(4);
        in.native_materials = !bit(5);
        in.submit_mode = !bit(6);
        in.native_compute = !bit(7);
        in.unified_memory = bit(8);
        in.compute_queue = bit(9);
        in.dynamic_vertex_input = !bit(10);
        in.baked_vertex_input = bit(11);
        const Result r = Resolve(in);
        const bool supported = in.dynamic_vertex_input || in.baked_vertex_input;

        CHECK(r.unblock.effective == (in.unblock_requested && in.native_passes));
        CHECK(r.prefault.effective == (in.prefault_requested && NativeComputeActive(in) &&
                                       !in.compute_queue && supported));
        // Lean never without its switches, nor where unified memory is on.
        if (r.lean_heap.effective) {
            ++lean_on;
            CHECK(in.lean_heap_requested && in.lean_lighting && in.prefault_requested);
            CHECK(!in.unified_memory);
            // With native passes on it needs a prefault that really runs.
            CHECK(!in.native_passes || r.prefault.effective);
        }
        // The two validated paths stay on.
        const bool asked = in.lean_heap_requested && in.lean_lighting && in.prefault_requested &&
                           !in.unified_memory;
        if (asked && !in.native_passes) CHECK(r.lean_heap.effective);
        if (asked && NativeComputeActive(in) && !in.compute_queue && supported)
            CHECK(r.lean_heap.effective);
        CHECK(r.unblock.reason && r.prefault.reason && r.lean_heap.reason);
        // How many combinations differ from the first release candidate's rule (switches only).
        const bool rc1 = in.lean_heap_requested && in.prefault_requested && in.lean_lighting;
        CHECK(!r.lean_heap.effective || rc1); // never newly enabled
        changed += rc1 != r.lean_heap.effective;
    }

    const unsigned mask = 0; // named cases
    Inputs usual;
    CHECK(Resolve(usual).unblock.effective && Resolve(usual).prefault.effective &&
          Resolve(usual).lean_heap.effective);
    Inputs off = usual;
    off.native_passes = false;
    CHECK(!Resolve(off).prefault.effective && Resolve(off).lean_heap.effective);
    Inputs no_dvi = usual;
    no_dvi.dynamic_vertex_input = false;
    CHECK(!Resolve(no_dvi).prefault.effective && !Resolve(no_dvi).lean_heap.effective &&
          Resolve(no_dvi).unblock.effective);
    Inputs amd = no_dvi;
    amd.baked_vertex_input = true;
    CHECK(Resolve(amd).prefault.effective && Resolve(amd).lean_heap.effective);
    Inputs no_dvi_off = no_dvi;
    no_dvi_off.native_passes = false;
    CHECK(Resolve(no_dvi_off).lean_heap.effective);

    std::printf("%u combinations, lean heap on in %u, off in %u that rc1 had on; %d failures\n",
                1u << Bits, lean_on, changed, failures);
    return failures ? 1 : 0;
}
