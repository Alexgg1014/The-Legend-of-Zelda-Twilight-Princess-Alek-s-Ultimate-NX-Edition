// aleks2 (hd-pack-lab): the Dusklight HD installer on the console (worker thread, borealis::http, the main menu's
// button). The work itself is hd_pack_core.cpp.
#pragma once

#include <string>

namespace dusk::hd_pack {

enum class State { Idle, Checking, NeedsInstall, NeedsUpdate, UpToDate, Working, Done, Failed };

State state();
// What the main menu's button says.
std::string button_label();
// Press: check -> install or update -> (while working) cancel -> check again.
void press();
// renut-lab: what the mod browser's pinned card shows.
struct Card {
    State state = State::Idle;
    std::string status;      // one line under the title
    std::string action;      // what pressing it does ("Install 2.8 GB", "Stop", ...)
    float progress = -1.0f;  // 0..1 while installing, -1 otherwise
    std::string previewUrl;  // GameBanana screenshot, empty until the first check
    unsigned previewWidth = 0, previewHeight = 0;
};
Card card();
// Starts a check if nothing has been checked yet (the browser opening).
void check_once();
// Main thread, every frame of the menu: picks up a finished job (reloads textures when files changed).
void poll();

}  // namespace dusk::hd_pack
