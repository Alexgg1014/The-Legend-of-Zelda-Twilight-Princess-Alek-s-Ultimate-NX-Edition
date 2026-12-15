#pragma once
// aleks2 (720p60 step 0): the game thread's frame, split by the kind of frame the game clock made: interpolated only,
// with a simulation tick, or normal. For each kind, how long the frame took on the game thread (aurora_begin_frame to the
// end of aurora_end_frame) and how much of it was waiting: for the FIFO worker at the end of the frame
// (fifo::drain(EndFrame)), for it anywhere else (GXDrawDone, aux passes...), for a staging slot the GPU still reads, for a
// frame slot. It says where the end-of-frame wait falls, which sizes the asynchronous end of frame
// (docs/investigaciones/720p60-async-end-frame.md). Measuring only: nothing here changes what a frame does.
//
// Pure (no Aurora, no game headers) so the host tests can use it; frame_kind_waits.cpp reads Aurora's cumulative counters
// on the console and owns the one Tracker, fed from the main loop (m_Do_main.cpp).
#include <array>
#include <cstddef>
#include <cstdint>

namespace dusk::frame_kind_waits {

enum class Kind : std::uint8_t {
    Normal = 0,      // drawn from the simulation state as is (interpolation off, not wanted, or stalled)
    InterpOnly = 1,  // interpolating, no tick due: a frame that exists only because of interpolation
    WithTick = 2,    // interpolating, with one or more simulation ticks run in the frame
};
inline constexpr std::size_t kKindCount = 3;

// The kind of a frame from the game clock's answer (game_clock::FrameTiming).
constexpr Kind kind_of(bool interpolating, int numSimTicks) {
    if (!interpolating) {
        return Kind::Normal;
    }
    return numSimTicks > 0 ? Kind::WithTick : Kind::InterpOnly;
}

// "normal", "interpolated_only", "with_sim_tick".
const char* kind_key(Kind kind);

// One reading of the clock and of Aurora's cumulative wait counters (nanoseconds).
struct Reading {
    std::uint64_t nowNs = 0;
    std::uint64_t endDrainNs = 0;   // fifo drain_sites[END_FRAME].wait_ns
    std::uint64_t allDrainNs = 0;   // fifo drains.wait_ns (every site)
    std::uint64_t stagingNs = 0;    // frame waits staging_wait_ns
    std::uint64_t frameSlotNs = 0;  // frame waits frame_slot_wait_ns
};

// Frames longer than these on the game thread, for a 60 FPS budget.
inline constexpr std::uint64_t kBudgetNs = 16'666'667;
inline constexpr std::uint64_t kOver20Ns = 20'000'000;
inline constexpr std::uint64_t kOver25Ns = 25'000'000;

struct PerKind {
    std::uint64_t frames = 0;
    std::uint64_t frameNs = 0;  // begin_frame to the end of end_frame, waits included
    std::uint64_t overBudget = 0;
    std::uint64_t over20 = 0;
    std::uint64_t over25 = 0;
    std::uint64_t endDrainNs = 0;
    std::uint64_t otherDrainNs = 0;  // every drain site but the end of frame
    std::uint64_t stagingNs = 0;
    std::uint64_t frameSlotNs = 0;
};

// Cumulative since launch, by kind (index = Kind).
struct Counters {
    std::array<PerKind, kKindCount> kinds{};
};

// Later minus earlier, field by field.
Counters delta(const Counters& before, const Counters& after);

// begin() before aurora_begin_frame, end() after aurora_end_frame with the kind the game clock gave that frame. A begin
// without an end (aurora_begin_frame returned false) is replaced by the next begin.
class Tracker {
public:
    void begin(const Reading& r) {
        m_begin = r;
        m_open = true;
    }
    void end(Kind kind, const Reading& r);
    const Counters& counters() const { return m_counters; }

private:
    Reading m_begin{};
    bool m_open = false;
    Counters m_counters{};
};

// 720p60 step 3 (profiling): where the main loop is, so the sampler can tag every sample with it
// (src/dusk/sampler.cpp; platforms/switch/tools/profile_report.py --phase). The kind of a frame is known only once the
// game clock has advanced, a little after aurora_begin_frame: the part before is Start.
enum class Phase : std::uint8_t {
    Between = 0,  // 'b' after aurora_end_frame, before the next frame_begin: events, the frame limiter, the UI
    Start = 1,    // 's' frame_begin until the game clock answered (aurora_begin_frame, the UI update)
    Normal = 2,   // 'n' the rest of a normal frame
    Interp = 3,   // 'i' the rest of an interpolated-only frame
    Tick = 4,     // 't' the rest of a frame with a simulation tick
};
constexpr Phase phase_of(Kind kind) {
    return kind == Kind::WithTick ? Phase::Tick : kind == Kind::InterpOnly ? Phase::Interp : Phase::Normal;
}
constexpr char phase_tag(Phase phase) {
    constexpr char tags[] = {'b', 's', 'n', 'i', 't'};
    return static_cast<std::size_t>(phase) < sizeof tags ? tags[static_cast<std::size_t>(phase)] : '?';
}

#ifdef __SWITCH__
// Console: the main loop's tracker, reading Aurora (frame_kind_waits.cpp). frame_begin/frame_end also set the phase
// (Start, Between); frame_kind_known sets it from the game clock's answer.
void frame_begin();
void frame_kind_known(Kind kind);
void frame_end(Kind kind);
const Counters& counters();
// The phase now, from any thread (one relaxed atomic load: the sampler reads it while the main thread is paused).
Phase current_phase();
#endif

}  // namespace dusk::frame_kind_waits
