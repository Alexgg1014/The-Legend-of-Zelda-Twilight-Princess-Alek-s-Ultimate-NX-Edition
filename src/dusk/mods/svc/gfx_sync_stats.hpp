#pragma once
// aleks2 (renut.9): how often the mod gfx service makes the game thread wait for the FIFO worker (AuroraGXSync), and
// for how long, per kind of call. Logged by the heartbeat (session_log.cpp) as "mod gfx:".
#include <cstddef>
#include <string>

namespace dusk::mods {

enum class GfxSyncKind : unsigned char {
    SceneLayout, ResizePresent, Present, Draw, Verts, Indices, Uniform, Storage, Resolve, CreatePass, Compute,
    StageBefore, StageAfter,
};
inline constexpr size_t kGfxSyncKinds = 13;

/// Counts and wait since the last call ("" when none), then starts again.
std::string take_gfx_sync_report();

}  // namespace dusk::mods
