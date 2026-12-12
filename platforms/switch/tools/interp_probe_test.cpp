// aleks2 (720p60 step 7b): host test for src/dusk/interp_probe.hpp, the way out of the predictive
// interpolation's lock. A small model of game_clock.cpp's decision: a p90 ring of interpolated-only
// frame costs, a frame rejected when the prediction does not fit before the tick.
#include "dusk/interp_probe.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

using dusk::interp_probe::kProbeFrames;
using dusk::interp_probe::kRejectRunToProbe;
using dusk::interp_probe::Probe;

void test_counts() {
    Probe p;
    check(p.may_reject(), "a new probe lets the prediction decide");
    for (int i = 1; i < kRejectRunToProbe; i++) check(!p.on_reject(), "no probe before the run is long enough");
    check(p.on_reject(), "the run's last reject starts a probe");
    check(p.probes == 1 && p.probesLeft == kProbeFrames && p.rejectRun == 0, "probe state after the start");
    for (int i = 0; i < kProbeFrames; i++) {
        check(!p.may_reject(), "no reject while probing");
        p.on_interp_only_frame();
    }
    check(p.may_reject(), "the prediction decides again after the probe frames");

    // a drawn interpolated-only frame breaks the run
    Probe q;
    for (int i = 0; i < kRejectRunToProbe - 1; i++) q.on_reject();
    q.on_interp_only_frame();
    check(!q.on_reject() && q.rejectRun == 1, "a drawn frame restarts the run");

    // reset drops a probe in progress
    Probe r;
    for (int i = 0; i < kRejectRunToProbe; i++) r.on_reject();
    r.reset();
    check(r.may_reject() && r.rejectRun == 0, "reset ends the probe");
}

// The model: each frame with no tick due asks the prediction (p90 of the ring, 8 samples at least);
// a frame that fits is drawn and its real cost goes in the ring.
struct Model {
    std::vector<float> ring;  // the last 32 interpolated-only costs, ms
    Probe probe;
    int drawn = 0, rejected = 0;
    float p90() const {
        std::vector<float> s = ring;
        const size_t at = s.size() * 9 / 10;
        std::nth_element(s.begin(), s.begin() + at, s.end());
        return s[at];
    }
    void frame(float realCostMs, float dueMs, bool withProbe) {
        const bool canReject = !withProbe || probe.may_reject();
        if (canReject && ring.size() >= 8 && dueMs < p90()) {
            ++rejected;
            if (withProbe && probe.on_reject()) ring.clear();
            return;
        }
        ++drawn;
        if (withProbe) probe.on_interp_only_frame();
        ring.push_back(realCostMs);
        if (ring.size() > 32) ring.erase(ring.begin());
    }
};

void test_lock_and_way_out() {
    for (const bool withProbe : {false, true}) {
        Model m;
        // the estimate starts high: the ring is full of 40 ms frames (a load, a hitch)
        m.ring.assign(32, 40.f);
        // the scene really costs 12 ms an interpolated frame, with 25 ms before the tick
        for (int i = 0; i < 600; i++) m.frame(12.f, 25.f, withProbe);
        if (!withProbe) {
            check(m.drawn == 0 && m.rejected == 600, "without the probe the lock holds for good");
        } else {
            check(m.probe.probes == 1, "one probe is enough when the scene is cheap");
            check(m.drawn >= 600 - kRejectRunToProbe, "after the probe the frames are drawn");
            check(m.rejected == kRejectRunToProbe, "the lock costs one run of rejects");
        }
    }
    // where interpolation really does not fit, the probe draws its frames and the rejects come back
    Model m;
    m.ring.assign(32, 40.f);
    for (int i = 0; i < 600; i++) m.frame(40.f, 25.f, true);
    check(m.probe.probes >= 8 && m.probe.probes <= 10, "a probe every run where nothing fits");
    check(m.drawn == static_cast<int>(m.probe.probes) * kProbeFrames, "each probe draws its frames, no more");
}
}  // namespace

int main() {
    test_counts();
    test_lock_and_way_out();
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("interp_probe: all checks passed\n");
    return EXIT_SUCCESS;
}
