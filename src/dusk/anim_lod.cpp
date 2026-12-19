// aleks2 (renut.8): skeleton animation level of detail (anim_lod.hpp).
#include "dusk/anim_lod.hpp"

#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "SSystem/SComponent/c_counter.h"
#include "d/d_com_inf_game.h"
#include "dusk/interp/frame_interpolation.h"
#include "f_op/f_op_actor.h"
#include "f_op/f_op_actor_mng.h"

#include <fmt/format.h>

#include <unordered_map>

namespace dusk::anim_lod {

bool g_enabled = true;

namespace {

constexpr float kFarUnits = 2500.0f;     // ~25 m: posed every second tick
constexpr float kNearHidden = 1000.0f;   // not drawn last frame and past ~10 m: every fourth tick
constexpr std::uint32_t kFarPeriod = 2;
constexpr std::uint32_t kHiddenPeriod = 4;

void* s_actor = nullptr;

struct State {
    std::uint32_t lastPose = 0;
    std::uint32_t actorId = 0;
};
std::unordered_map<const J3DModel*, State> s_models;
std::uint32_t s_lastPrune = 0;

struct Counts {
    std::uint64_t poses = 0, skippedFar = 0, skippedHidden = 0;
} s_counts;

float dist2(const cXyz& a, const cXyz& b) {
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

// What the joint calc leaves in the model, recorded again as it is (J3DModel::calc's TARGET_PC tail).
void record_still(J3DModel* model) {
    J3DModelData* data = model->getModelData();
    for (u16 i = 0; i < data->getJointNum(); ++i) {
        dusk::interp::record_final_mtx(model->getAnmMtx(i));
    }
    for (u16 i = 0; i < data->getWEvlpMtxNum(); ++i) {
        dusk::interp::record_final_mtx(model->getWeightAnmMtx(i));
    }
}

}  // namespace

ActorScope::ActorScope(void* actor) : previous{s_actor} {
    s_actor = actor;
}

ActorScope::~ActorScope() {
    s_actor = previous;
}

bool skip(J3DModel* model) {
    ++s_counts.poses;
    const std::uint32_t tick = g_Counter.mCounter0;
    if (tick - s_lastPrune > 600) {
        s_lastPrune = tick;
        for (auto it = s_models.begin(); it != s_models.end();) {
            it = tick - it->second.lastPose > 600 ? s_models.erase(it) : std::next(it);
        }
    }
    auto* actor = static_cast<fopAc_ac_c*>(s_actor);
    const std::uint32_t id = actor != nullptr ? static_cast<std::uint32_t>(fopAcM_GetID(actor)) : 0;
    State& st = s_models[model];
    const bool known = st.actorId == id && id != 0 && tick - st.lastPose <= 8;

    std::uint32_t period = 1;
    bool hidden = false;
    if (g_enabled && known && model->mDeformData == nullptr && model->mSkinDeform == nullptr &&
        model->mVtxColorCalc == nullptr && model->mUnkCalc1 == nullptr && model->mUnkCalc2 == nullptr &&
        !dComIfGp_event_runCheck())
    {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        view_class* view = dComIfGd_getView();
        if (player != nullptr && actor != player && view != nullptr) {
            const float d2 = std::min(dist2(actor->current.pos, player->current.pos),
                dist2(actor->current.pos, view->lookat.eye));
            hidden = fopAcM_CheckCondition(actor, fopAcCnd_NODRAW_e) && d2 > kNearHidden * kNearHidden;
            if (hidden) {
                period = kHiddenPeriod;
            } else if (d2 > kFarUnits * kFarUnits) {
                period = kFarPeriod;
            }
        }
    }
    if (period > 1 && tick - st.lastPose < period) {
        ++(hidden ? s_counts.skippedHidden : s_counts.skippedFar);
        record_still(model);
        return true;
    }
    st.lastPose = tick;
    st.actorId = id;
    return false;
}

std::string take() {
    const Counts c = s_counts;
    s_counts = {};
    if (c.poses == 0) {
        return {};
    }
    const std::uint64_t skipped = c.skippedFar + c.skippedHidden;
    return fmt::format("anim lod {}: {} of {} skeleton poses skipped ({:.0f} %; far {}, hidden {}), {} models tracked",
        g_enabled ? "on" : "off", skipped, c.poses, 100.0 * static_cast<double>(skipped) / static_cast<double>(c.poses),
        c.skippedFar, c.skippedHidden, s_models.size());
}

}  // namespace dusk::anim_lod
