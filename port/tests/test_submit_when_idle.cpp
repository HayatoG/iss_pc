// SPDX-License-Identifier: GPL-2.0-or-later
// The ISS_SUBMIT_WHEN_IDLE_US decisions (gpu_v2/gpu/submit_when_idle.h).
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "../gpu_v2/gpu/submit_when_idle.h"

using namespace iss::submit_when_idle;

int main() {
    const Config off{0, 20'000};
    const Config on{250'000, 20'000};

    // Off: never polls.
    assert(!ShouldPoll(off, 10'000'000, 0, 0, true));
    // A batch younger than the minimum is not polled; at the minimum it is.
    assert(!ShouldPoll(on, 1'249'999, 1'000'000, 0, true));
    assert(ShouldPoll(on, 1'250'000, 1'000'000, 0, true));
    // An empty batch is never handed over.
    assert(!ShouldPoll(on, 2'000'000, 1'000'000, 0, false));
    // At most one GPU query per poll interval.
    assert(!ShouldPoll(on, 2'000'000, 1'000'000, 1'990'000, true));
    assert(ShouldPoll(on, 2'000'000, 1'000'000, 1'980'000, true));

    std::uint64_t finished = 0;
    const auto is_free = [&](std::uint64_t t) { return t <= finished; };
    // The first batch: nothing before it to have finished.
    assert(!RanDry(1, 0, is_free));
    // Batch 5 open, 4 submitted and finished: dry.
    finished = 4;
    assert(RanDry(5, 4, is_free));
    // Batch 4 still with the recording thread (submitted only up to 3): not dry, even if 3 is finished.
    finished = 3;
    assert(!RanDry(5, 3, is_free));
    // Batch 4 submitted but the GPU still runs it: not dry.
    assert(!RanDry(5, 4, is_free));
    // Once the GPU finishes it: dry.
    finished = 4;
    assert(RanDry(5, 4, is_free));

    std::puts("submit_when_idle: all checks passed");
    return 0;
}
