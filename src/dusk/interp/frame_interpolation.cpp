#include "dusk/interp/frame_interpolation.h"

#include "dusk/settings.h"

#include "dusk/game_clock.h"
#include "dusk/interp/lerp.h"
#include "dusk/interp/material.h"
#include "dusk/interp/mtx_table.hpp"
#include "dusk/interp/particle.h"
#include "dusk/interp/samples.h"
#include "dusk/interp/vertex.h"

#include "mtx.h"

#include <algorithm>
#include <vector>

namespace dusk::interp {
void camera_on_sim_tick();
void camera_on_begin_record();
bool camera_apply_presentation();
void camera_restore_presentation();
void camera_invalidate_snapshots();
void clear_weather_samples();
}  // namespace dusk::interp

namespace {

bool s_recording = false;
bool s_replacementsActive = false;
bool s_syncPresentation = false;

float s_step = 0.0f;
uint64_t s_simTickSeq = 0;
uint64_t s_observedPresentationEpoch = 0;

// aleks2 (1.2.2): last tick's matrices, this tick's and their blend (mtx_table.hpp).
dusk::interp::MtxTable s_matrices;

int s_presentationDepth = 0;
bool s_cameraPresentationActive = false;

void interpolate_replacements() {
    s_replacementsActive = dusk::interp::is_enabled() && !s_recording && !s_syncPresentation &&
                           s_matrices.has_recording();
    if (!s_replacementsActive) {
        s_matrices.drop_blends();
        return;
    }
    s_matrices.blend([step = s_step](Mtx& out, const Mtx& last, const Mtx& current) {
        dusk::interp::lerp(out, last, current, step);
    });
}

struct InterpolationCallBackWork {
    dusk::interp::InterpolationCallBack pCallBack;
    void* pUserWork;
    std::shared_ptr<void> owner;
};

std::vector<InterpolationCallBackWork> s_interpolationCallBackWork;

void clear_callbacks() {
    s_interpolationCallBackWork.clear();
}

void callbacks_run() {
    for (const auto& work : s_interpolationCallBackWork) {
        if (work.pCallBack != nullptr) {
            work.pCallBack(work.pUserWork);
        }
    }
}

void clear_interpolation_history() {
    s_recording = false;
    s_replacementsActive = false;
    s_syncPresentation = false;
    s_matrices.clear();
    clear_callbacks();
    dusk::interp::camera_invalidate_snapshots();
    dusk::interp::clear_owned_samples();
    dusk::interp::clear_weather_samples();
    dusk::interp::material::clear();
    dusk::interp::particle::clear();
    dusk::interp::vertex::clear();
    s_presentationDepth = 0;
    s_cameraPresentationActive = false;
}

}  // namespace

namespace dusk::interp {

void begin_sim_tick() {
    if (!is_enabled()) {
        return;
    }

    clear_callbacks();
    camera_on_sim_tick();
    ++s_simTickSeq;
    material::prune();
    particle::prune();
    vertex::prune();
}

uint64_t sim_tick_seq() {
    return s_simTickSeq;
}

DUSK_NOINLINE void begin_frame(float step) {
    const game_clock::FrameTiming& timing = game_clock::g_frameTiming;
    if (s_observedPresentationEpoch != timing.presentationEpoch) {
        s_observedPresentationEpoch = timing.presentationEpoch;
        clear_interpolation_history();
    }

    s_step = std::clamp(step, 0.0f, 1.0f);
    if (!is_enabled()) {
        clear_interpolation_history();
    }
}

DUSK_NOINLINE bool is_enabled() {
    return game_clock::g_frameTiming.interpolating;
}

bool fancy_recording() {
    return is_enabled() &&
           getSettings().game.interpolationQuality.getValue() == InterpQuality::Fancy;
}

bool should_capture() {
    return is_enabled() && game_clock::is_sim_frame();
}

void begin_record() {
    if (!is_enabled()) {
        clear_interpolation_history();
        return;
    }

    s_syncPresentation = false;
    s_matrices.begin_tick();
    s_recording = true;
    s_replacementsActive = false;
    camera_on_begin_record();
}

void end_record() {
    s_recording = false;
}

void request_presentation_sync() {
    if (!is_enabled()) {
        return;
    }
    s_syncPresentation = true;
}

DUSK_NOINLINE bool presentation_sync_active() {
    if (!is_enabled()) {
        return false;
    }
    return s_syncPresentation;
}

float get_interpolation_step() {
    return presentation_sync_active() ? 1.0f : s_step;
}

void record_final_mtx(Mtx m, const void* key) {
    if (!s_recording || m == nullptr) {
        return;
    }

    s_matrices.record(reinterpret_cast<uintptr_t>(key), *reinterpret_cast<const Mtx*>(m));
}

void record_final_mtx(Mtx m) {
    record_final_mtx(m, m);
}

void forget_mtx(const void* key) {
    s_matrices.forget(reinterpret_cast<uintptr_t>(key));
}

bool lookup_replacement(const void* key, Mtx out) {
    if (presentation_sync_active() || !s_replacementsActive || key == nullptr) {
        return false;
    }

    const Mtx* blended = s_matrices.blended(reinterpret_cast<uintptr_t>(key));
    if (blended == nullptr) {
        return false;
    }

    MTXCopy(*blended, out);
    return true;
}

bool lookup_concat_replacement(const void* lhs, const void* rhs, Mtx out) {
    if (presentation_sync_active() || !s_replacementsActive || lhs == nullptr || rhs == nullptr) {
        return false;
    }

    const Mtx* blended_lhs = s_matrices.blended(reinterpret_cast<uintptr_t>(lhs));
    const Mtx* blended_rhs = s_matrices.blended(reinterpret_cast<uintptr_t>(rhs));
    if (blended_lhs == nullptr && blended_rhs == nullptr) {
        return false;
    }

    MTXConcat(blended_lhs != nullptr ? *blended_lhs : *static_cast<const Mtx*>(lhs),
              blended_rhs != nullptr ? *blended_rhs : *static_cast<const Mtx*>(rhs), out);
    return true;
}

void begin_presentation(float step) {
    begin_frame(step);
    if (!is_enabled()) {
        return;
    }

    interpolate_replacements();

    if (s_presentationDepth > 0) {
        s_presentationDepth++;
        return;
    }
    s_presentationDepth = 1;
    s_cameraPresentationActive = camera_apply_presentation();
    if (s_cameraPresentationActive) {
        callbacks_run();
    }
}

void end_presentation() {
    if (s_presentationDepth == 0) {
        return;
    }
    s_presentationDepth--;
    if (s_presentationDepth > 0) {
        return;
    }

    if (s_cameraPresentationActive) {
        camera_restore_presentation();
        s_cameraPresentationActive = false;
    }
}

bool is_presentation_active() {
    return s_presentationDepth > 0;
}

void add_interpolation_callback(InterpolationCallBack pCallBack, void* pUserWork) {
    if (!is_enabled() || is_presentation_active() || !game_clock::is_sim_frame()) {
        return;
    }
    if (pCallBack == nullptr) {
        return;
    }

    s_interpolationCallBackWork.push_back({pCallBack, pUserWork});
}

void add_interpolation_callback(InterpolationCallBack pCallBack, void* pUserWork,
                                std::shared_ptr<void> owner) {
    if (!should_capture() || is_presentation_active() || pCallBack == nullptr) {
        return;
    }
    s_interpolationCallBackWork.push_back({pCallBack, pUserWork, std::move(owner)});
}

}  // namespace dusk::interp
