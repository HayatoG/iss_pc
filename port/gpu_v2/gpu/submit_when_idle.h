// SPDX-License-Identifier: GPL-2.0-or-later
// ISS_SUBMIT_WHEN_IDLE_US: when the command processor hands the open batch to the GPU early because the graphics
// queue has run dry. Pure decisions (no Vulkan), shared by PeriodicSubmit and its test.
#pragma once

#include <cstdint>

namespace iss::submit_when_idle {

struct Config {
    std::uint64_t min_ns{};  ///< the batch must have been recorded for at least this long (0 = off)
    std::uint64_t poll_ns{}; ///< at most one GPU progress query per this many ns
};

/// Whether to query the GPU's progress now: the trigger is on, the open batch is old enough and holds commands,
/// and the last query was at least poll_ns ago.
inline bool ShouldPoll(const Config& config, std::uint64_t now_ns, std::uint64_t batch_start_ns,
                       std::uint64_t last_poll_ns, bool batch_has_work) {
    return config.min_ns != 0 && batch_has_work && now_ns - batch_start_ns >= config.min_ns &&
           now_ns - last_poll_ns >= config.poll_ns;
}

/// Whether the graphics queue has run dry. open_tick = the tick of the batch being recorded; submitted_tick = the
/// last tick handed to the driver; is_free(t) = the GPU has finished every batch up to t. Every earlier batch must
/// be in the driver's hands (none still waiting for the recording thread) and finished by the GPU.
template <typename IsFree>
bool RanDry(std::uint64_t open_tick, std::uint64_t submitted_tick, IsFree&& is_free) {
    return open_tick > 1 && submitted_tick + 1 >= open_tick && is_free(open_tick - 1);
}

} // namespace iss::submit_when_idle
