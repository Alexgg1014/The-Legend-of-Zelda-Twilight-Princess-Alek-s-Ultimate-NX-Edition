#pragma once
// aleks2 (720p60 step 11): the cap's frame limiter on a fixed grid.
//
// The original Limiter::Sleep makes every frame last at least 1/cap from the end of the previous sleep: a frame that
// ran late (a simulation-tick frame of 18 ms) is never made up, even when the next frame (interpolated only, 9 ms) has
// time to spare, so each late frame costs a displayed image. On a grid, each frame's start is due one period after the
// previous one's due time: a late frame shortens the next one's sleep (down to none), so two frames of 18 + 9 ms still
// fit in two periods. The debt is bounded to one period: further behind (a load, a hitch), the grid restarts at now,
// so the loop never runs several frames back to back to catch up. Never faster than the cap on average: one frame per
// period. Pure arithmetic, no clock, so it is host tested (perf_core_test).
#include <cstdint>

namespace dusk::frame_pacing {

struct GridStep {
    std::uint64_t due;    // when the next frame may start (the new grid mark)
    std::uint64_t sleep;  // how long to sleep from now (0 when the frame is already due)
};

// mark: the previous frame's due time (0 before the first frame); now: the time the frame ended; period: 1/cap.
inline GridStep grid_step(std::uint64_t mark, std::uint64_t now, std::uint64_t period) {
    if (period == 0) {
        return {now, 0};
    }
    std::uint64_t due = mark + period;
    if (mark == 0 || now > due + period || due > now + period) {
        return {now, 0};  // first frame, more than one period behind, or the clock went back: the grid restarts here
    }
    return {due, now < due ? due - now : 0};
}

}  // namespace dusk::frame_pacing
