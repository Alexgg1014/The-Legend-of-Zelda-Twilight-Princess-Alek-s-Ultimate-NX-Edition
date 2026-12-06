#include "dusk/frame_kind_waits.hpp"

#ifdef __SWITCH__
#include <aurora/tuning.h>
#include <atomic>

#include <chrono>
#endif

namespace dusk::frame_kind_waits {

const char* kind_key(Kind kind) {
    switch (kind) {
    case Kind::Normal:
        return "normal";
    case Kind::InterpOnly:
        return "interpolated_only";
    case Kind::WithTick:
        return "with_sim_tick";
    }
    return "normal";
}

Counters delta(const Counters& before, const Counters& after) {
    Counters d;
    for (std::size_t i = 0; i < kKindCount; ++i) {
        const PerKind& a = before.kinds[i];
        const PerKind& b = after.kinds[i];
        d.kinds[i] = {
            .frames = b.frames - a.frames,
            .frameNs = b.frameNs - a.frameNs,
            .overBudget = b.overBudget - a.overBudget,
            .over20 = b.over20 - a.over20,
            .over25 = b.over25 - a.over25,
            .endDrainNs = b.endDrainNs - a.endDrainNs,
            .otherDrainNs = b.otherDrainNs - a.otherDrainNs,
            .stagingNs = b.stagingNs - a.stagingNs,
            .frameSlotNs = b.frameSlotNs - a.frameSlotNs,
        };
    }
    return d;
}

void Tracker::end(Kind kind, const Reading& r) {
    if (!m_open) {
        return;
    }
    m_open = false;
    // Counters only grow; a reading out of step (or a clock that did not move) counts as zero, never as a wrap.
    const auto since = [](std::uint64_t now, std::uint64_t then) { return now > then ? now - then : 0; };
    const std::uint64_t frameNs = since(r.nowNs, m_begin.nowNs);
    const std::uint64_t endDrain = since(r.endDrainNs, m_begin.endDrainNs);
    const std::uint64_t allDrain = since(r.allDrainNs, m_begin.allDrainNs);
    PerKind& k = m_counters.kinds[static_cast<std::size_t>(kind)];
    ++k.frames;
    k.frameNs += frameNs;
    k.overBudget += frameNs > kBudgetNs ? 1 : 0;
    k.over20 += frameNs > kOver20Ns ? 1 : 0;
    k.over25 += frameNs > kOver25Ns ? 1 : 0;
    k.endDrainNs += endDrain;
    k.otherDrainNs += since(allDrain, endDrain);
    k.stagingNs += since(r.stagingNs, m_begin.stagingNs);
    k.frameSlotNs += since(r.frameSlotNs, m_begin.frameSlotNs);
}

#ifdef __SWITCH__
namespace {
Tracker g_tracker;  // main loop only
std::atomic<std::uint8_t> g_phase{static_cast<std::uint8_t>(Phase::Between)};  // 720p60 step 3: written by the main loop
void set_phase(Phase phase) { g_phase.store(static_cast<std::uint8_t>(phase), std::memory_order_relaxed); }

Reading read_now() {
    AuroraFifoStats fifo{};
    aurora_gx_fifo_stats(&fifo);
    AuroraFrameWaitStats waits{};
    aurora_gfx_frame_wait_stats(&waits);
    return {
        .nowNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count()),
        .endDrainNs = fifo.drain_sites[AURORA_FIFO_DRAIN_END_FRAME].wait_ns,
        .allDrainNs = fifo.drains.wait_ns,
        // 720p60 step 2: only what the game thread waited; with end_frame_mode async the FIFO worker waits instead.
        .stagingNs = waits.staging_wait_ns - waits.staging_wait_ns_worker,
        .frameSlotNs = waits.frame_slot_wait_ns - waits.frame_slot_wait_ns_worker,
    };
}
}  // namespace

void frame_begin() {
    set_phase(Phase::Start);
    g_tracker.begin(read_now());
}
void frame_kind_known(Kind kind) { set_phase(phase_of(kind)); }
void frame_end(Kind kind) {
    g_tracker.end(kind, read_now());
    set_phase(Phase::Between);
}
Phase current_phase() { return static_cast<Phase>(g_phase.load(std::memory_order_relaxed)); }
const Counters& counters() { return g_tracker.counters(); }
#endif

}  // namespace dusk::frame_kind_waits
