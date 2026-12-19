// aleks2 (renut.8): skeleton animation level of detail for actors far from the camera and the player.
//
// An actor's McaMorf modelCalc poses its whole skeleton every game tick (40 us for a Castle Town passer, 1.6 ms/frame
// for a crowd of 39 on the 2017 Switch). Far away, a pose one tick old cannot be seen: the skeleton is posed every
// second tick past kFarUnits, every fourth past kNearHidden when the actor was not drawn last frame. Never during an
// event, never for a model the game has not posed in the last few ticks, never for models whose calc does more than
// pose joints (deformers, CPU skinning, vertex colour). On a skipped tick the joint matrices are recorded again as
// they are, so frame interpolation sees a still pose rather than a missing one.
//
// perf-lab key anim_lod = 1 | 0 (runtime; the Performance Tour switches it). On by default in renut.8.
#pragma once

#include <cstdint>
#include <string>

class J3DModel;

namespace dusk::anim_lod {

extern bool g_enabled;

// The actor whose execute or draw is running (game thread). Set by fopAc_Execute / fopAc_Draw.
struct ActorScope {
    void* previous;
    explicit ActorScope(void* actor);
    ~ActorScope();
};

// Called by McaMorf*::modelCalc before posing `model`. true: skip the pose this tick (the joint matrices were recorded
// again for the interpolation already).
bool skip(J3DModel* model);

// "anim lod: N of M skeleton poses skipped (far K, hidden H)" since the last call; empty if no pose was counted.
std::string take();

}  // namespace dusk::anim_lod
