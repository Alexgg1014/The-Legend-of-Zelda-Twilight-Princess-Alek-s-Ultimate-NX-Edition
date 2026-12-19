#pragma once
// aleks2 (720p60 step 7b): a way out of the predictive interpolation's lock (game_clock.cpp).
//
// Predictive interpolation sleeps to the next sim tick instead of drawing an interpolated frame when
// that frame is predicted not to fit (p90 of the last interpolated-only frames, the EMA of every frame
// before there are 8 of them). Its estimate only learns from interpolated frames it lets through, so an
// estimate that starts high -- a load, a hitch or the first frames of a scene -- can reject every frame
// for good: on the console, 720p60-9 stayed at 15 fps from the title screen on (each frame slept to a
// tick, then ran two ticks; 100 % of the frames rejected, the CPU and the GPU at about 20 %).
//
// After kRejectRunToProbe rejects in a row with no interpolated-only frame drawn, the next kProbeFrames
// interpolated-only frames are drawn whatever the prediction says, and the caller drops the old samples
// (the p90 ring) so the prediction is made again from those. Where interpolation really does not fit,
// that costs kProbeFrames frames every few seconds; where the estimate was stale, 60 comes back.
// Pure and host tested (platforms/switch/tools/test-interp-probe.sh).

namespace dusk::interp_probe {

constexpr int kRejectRunToProbe = 60;  // about 2 s at 30 frames a second, 4 s in the 15 fps lock
// hd-pack-lab (15 fps lock, console 2026-12-14): 8 was exactly kInterpCostMinSamples, and the first probe frame's
// sample is always discarded (it follows a predictive sleep), so the p90 never came back and the prediction fell to
// the EMA frozen during the rejects (178.3 ms four probes in a row). 12 leaves room for discarded samples.
constexpr int kProbeFrames = 12;

struct Probe {
    int rejectRun = 0;    // predictive rejects since the last interpolated-only frame drawn
    int probesLeft = 0;   // interpolated-only frames still to draw without asking the prediction
    unsigned long long probes = 0;  // probe runs started (telemetry)

    // May the prediction reject this frame? Not while probing.
    [[nodiscard]] bool may_reject() const { return probesLeft == 0; }

    // The prediction rejected a frame. True when a probe run starts: drop the samples it learnt from.
    bool on_reject() {
        if (++rejectRun < kRejectRunToProbe) return false;
        rejectRun = 0;
        probesLeft = kProbeFrames;
        ++probes;
        return true;
    }

    // An interpolated-only frame was drawn (a probe or one the prediction let through).
    void on_interp_only_frame() {
        rejectRun = 0;
        if (probesLeft > 0) --probesLeft;
    }

    // A break in the loop (game_clock reset): the samples are dropped anyway.
    void reset() {
        rejectRun = 0;
        probesLeft = 0;
    }
};

}  // namespace dusk::interp_probe
