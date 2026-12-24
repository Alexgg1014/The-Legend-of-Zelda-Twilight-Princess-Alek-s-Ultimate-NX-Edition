// aleks2 (gamebanana-mods): GameBanana's mods on the console: the API (cached, backing off when told to), one install at
// a time on a worker thread, and the record of what came from there. The work itself is gb_core.cpp; the .dusk packages
// go through mods::queue as local files, so the loader's own checks decide. Main thread only.
#pragma once

#include "dusk/gamebanana/gb_core.hpp"

#include <borealis/task.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dusk::gamebanana {

struct PageResult {
    std::optional<Page> page;
    std::vector<Category> categories;  // empty when they could not be read
    std::string error;
};
struct DetailResult {
    std::optional<Detail> detail;
    std::string error;
};
borealis::Task<PageResult> fetch_page(Query query);
// The mods something is installed from, as their pages are today.
borealis::Task<PageResult> fetch_installed();
borealis::Task<DetailResult> fetch_detail(std::uint64_t modId);

struct Job {
    enum class State { Idle, Working, Choosing, Installing, Failed };
    State state = State::Idle;
    std::uint64_t modId = 0, fileId = 0;
    std::string modName;
    std::string status;        // Working, Installing: one line. Failed: why
    bool unsupported = false;  // Failed: about the file itself, trying again will not help
    std::vector<Package> packages;       // Choosing one of several .dusk ...
    std::vector<TextureFolder> folders;  // ... or which folders of textures
    std::string note;                    // Choosing: what to know before
};
Job job();
// What this console found out about a file by itself: it could not be installed, or the mod loader took it or not.
CompatLabel console_compat(std::uint64_t fileId);
[[nodiscard]] bool busy();  // working, choosing or installing: nothing else can start

// `replaces`: the installed file (its id) this one updates, 0 if none.
bool start(const Mod& mod, const File& file, std::uint64_t replaces);
void stop();  // while working; what was downloaded is kept for the next try
void choose_package(std::size_t index);
void toggle_choice(std::size_t folder);
void confirm_folders();
void dismiss();  // leaves the choice, or the message of a failure

const Records& records();
struct Installed {
    bool installed = false;
    bool enabled = true;
    bool restart = false;  // a change is waiting for it
    std::string version;   // running, or installed for the next start
};
Installed installed(const Record& record);
void uninstall(std::uint64_t fileId);

// Every frame, next to mods::queue::update().
void poll();

}  // namespace dusk::gamebanana
