// aleks2 (gamebanana-mods): see gamebanana.hpp.
#include "dusk/gamebanana/gamebanana.hpp"

#include "dusk/hd_pack/borealis_net.hpp"
#include "dusk/logging.h"
#include "dusk/main.h"
#include "dusk/mod_loader.hpp"
#include "dusk/mods/hardware_findings.hpp"
#include "dusk/mods/loader/packages.hpp"
#include "dusk/mods/queue.hpp"
#include "dusk/settings.h"
#include "dusk/texture_replacements.hpp"
#include "dusk/ui/ui.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

namespace dusk::gamebanana {
namespace {

namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

// --- API ----------------------------------------------------------------------------------------------------
// Going back and forth in the browser asks GameBanana once; told to slow down, nothing is asked for a while.
constexpr auto kCacheTime = std::chrono::minutes{10};
constexpr auto kBackOff = std::chrono::seconds{60};
constexpr std::size_t kCacheEntries = 40;

struct Cached {
    std::string body;
    steady::time_point when;
};
std::mutex s_apiMutex;
std::map<std::string, Cached> s_cache;
steady::time_point s_quietUntil{};

bool api_get(const std::string& url, borealis::TaskContext& context, std::string& body, std::string& error) {
    if (context.cancel_requested()) {
        error = "canceled";
        return false;
    }
    {
        std::lock_guard lock{s_apiMutex};
        const auto now = steady::now();
        if (const auto it = s_cache.find(url); it != s_cache.end() && now - it->second.when < kCacheTime) {
            body = it->second.body;
            return true;
        }
        if (now < s_quietUntil) {
            error = fmt::format("GameBanana asked to slow down. Try again in {} s.",
                                std::chrono::duration_cast<std::chrono::seconds>(s_quietUntil - now).count() + 1);
            return false;
        }
    }
    const std::atomic<bool> never{false};  // the net's idle timeout ends it; a closed window drops the reply
    hd_pack::BorealisNet net(never);
    const bool ok = net.get(url, 8u << 20, body, error);
    std::lock_guard lock{s_apiMutex};
    if (!ok) {
        DuskLog.warn("GameBanana: request failed: {}", error);
        if (error == "HTTP 429" || error == "HTTP 503") {
            s_quietUntil = steady::now() + kBackOff;
            error = "GameBanana is busy. Try again in a minute.";
        }
        return false;
    }
    if (s_cache.size() >= kCacheEntries) {
        s_cache.erase(std::min_element(s_cache.begin(), s_cache.end(),
                                       [](const auto& a, const auto& b) { return a.second.when < b.second.when; }));
    }
    s_cache[url] = {body, steady::now()};
    return true;
}

void add_categories(PageResult& result, borealis::TaskContext& context) {
    std::string body, ignored;
    if (!api_get(categories_url(), context, body, ignored)) return;
    if (auto categories = parse_categories(body, ignored)) result.categories = std::move(*categories);
}

// --- Jobs ---------------------------------------------------------------------------------------------------
Config config() {
    Config c;
    c.workDir = ConfigPath / "gamebanana";
    c.texturesDir = ConfigPath / "texture_replacements" / "!GameBanana";
    return c;
}
fs::path records_path() { return ConfigPath / "gamebanana" / "installed.json"; }

enum class Step { None, Prepare, Choose, Unpack, Queue, Failed };
Step s_step = Step::None;
Mod s_mod;
File s_file;
std::uint64_t s_replaces = 0;
std::string s_error, s_note, s_queueKey;
bool s_unsupported = false;
std::map<std::uint64_t, std::string> s_refused;  // file id -> why it can never be installed here
Package s_package;    // the one handed to the queue
Prepared s_prepared;  // the worker's while it runs
Outcome s_outcome;    // likewise
std::atomic<bool> s_finished{false};
std::unique_ptr<hd_pack::Progress> s_progress;
std::thread s_worker;
// Quitting while it works: stop it and wait (a joinable std::thread at exit would abort).
struct StopAtExit {
    ~StopAtExit() {
        if (s_progress) s_progress->cancel = true;
        if (s_worker.joinable()) s_worker.join();
    }
} s_stopAtExit;

Records s_records;
bool s_recordsLoaded = false;
std::uint64_t s_recordsGeneration = ~0ull;

Records& loaded_records() {
    if (!s_recordsLoaded) {
        s_recordsLoaded = true;
        std::error_code ec;
        if (!load_records(records_path(), s_records) && fs::exists(records_path(), ec)) {
            DuskLog.warn("GameBanana: the list of installed files could not be read");
        }
    }
    return s_records;
}
void save() {
    if (!save_records(records_path(), s_records)) DuskLog.warn("GameBanana: the list of installed files was not saved");
}

void fail(std::string error, bool unsupported) {
    DuskLog.warn("GameBanana: {} ({}): {}", s_mod.name, s_file.name, error);
    s_step = Step::Failed;
    s_error = std::move(error);
    s_unsupported = unsupported;
    if (unsupported) s_refused[s_file.id] = s_error;
}

void run(Step step) {
    if (s_worker.joinable()) s_worker.join();
    s_progress = std::make_unique<hd_pack::Progress>();
    s_finished = false;
    s_step = step;
    s_worker = std::thread([step, progress = s_progress.get()] {
        if (step == Step::Prepare) {
            hd_pack::BorealisNet net(progress->cancel);
            s_prepared = prepare(config(), net, s_file, *progress);
        } else {
            s_outcome = install_textures(config(), s_mod, s_file, s_prepared, *progress);
        }
        s_finished = true;
    });
}

std::string installed_version(const std::string& id) {
    const auto& loader = mods::ModLoader::instance();
    if (const auto staged = loader.staged_version(id); !staged.empty()) return std::string{staged};
    const auto* mod = loader.find_mod(id);
    return mod != nullptr ? mod->metadata.version : std::string{};
}

void hand_over(const Package& package) {
    // The queue checks these only for the catalog's own downloads.
    if (mods::hardware::kApplies) {
        const auto reason =
            mods::hardware::catalog_block_reason(package.id, package.version, {}, installed_version(package.id));
        if (!reason.empty()) {
            discard_download(config(), s_file);
            fail(std::string{reason}, true);
            return;
        }
    }
    s_package = package;
    mods::queue::Request request;
    request.id = package.id;
    request.name = package.name;
    request.version = package.version.empty() ? "0" : package.version;
    request.source = mods::queue::LocalFile{package.path};
    if (!mods::queue::enqueue(std::move(request), &s_queueKey)) {
        fail("This mod is already being installed. Wait for it to finish.", false);
        return;
    }
    s_step = Step::Queue;
}

void prepared() {
    if (!s_prepared.ok) {
        fail(s_prepared.error, s_prepared.unsupported);
        return;
    }
    s_note.clear();
    if (s_prepared.contents.kind == Kind::Dusk) {
        if (s_prepared.packages.size() == 1) {
            const Package only = s_prepared.packages.front();
            const std::string current = installed_version(only.id);
            if (current.empty() || mods::compare_package_versions(only.version, current) >= 0) {
                hand_over(only);
                return;
            }
            s_note = fmt::format("Version {} is already installed, and this file is older.", current);
        } else {
            s_note = "This file has several mods or versions. Choose one; you can come back for another.";
        }
        s_step = Step::Choose;
        return;
    }
    // An update keeps the folders chosen before, when they are still there.
    auto& folders = s_prepared.contents.folders;
    const Record* old = s_replaces != 0 ? loaded_records().find_file(s_replaces) : nullptr;
    if (old != nullptr && !old->folders.empty()) {
        const auto chosen = [&](const TextureFolder& f) {
            return std::ranges::find(old->folders, f.path) != old->folders.end();
        };
        if (static_cast<std::size_t>(std::ranges::count_if(folders, chosen)) == old->folders.size()) {
            for (auto& f : folders) f.selected = chosen(f);
            run(Step::Unpack);
            return;
        }
    }
    if (s_prepared.contents.variants) {
        s_note = "This texture pack has alternatives. Folders that replace the same textures turn each other off.";
        s_step = Step::Choose;
        return;
    }
    run(Step::Unpack);
}

void textures_installed() {
    if (!s_outcome.ok) {
        fail(s_outcome.error, false);
        texture_replacements::reload();  // a reinstall that failed took the old files with it
        return;
    }
    Records& records = loaded_records();
    const Config cfg = config();
    if (s_replaces != 0 && s_replaces != s_file.id) {
        if (const Record* old = records.find_file(s_replaces); old != nullptr && old->textures()) {
            remove_textures(cfg, *old);
            records.erase(s_replaces);
        }
    }
    records.put(s_outcome.record);
    save();
    discard_download(cfg, s_file);
    texture_replacements::reload();
    DuskLog.info("GameBanana: {} ({}): {} texture(s) installed", s_mod.name, s_file.name, s_outcome.written);
    const bool shown = getSettings().game.enableTextureReplacements;
    ui::push_toast({
        .type = shown ? "success" : "warning",
        .title = fmt::format("{} installed", s_mod.name),
        .content = shown ? fmt::format("{} textures", s_outcome.written)
                         : "Turn on Texture Replacements in the settings to see it.",
        .duration = std::chrono::seconds{5},
    });
    s_step = Step::None;
}

void queue_progress() {
    using State = mods::queue::State;
    const auto item = mods::queue::find(s_queueKey);
    if (item && !mods::queue::is_terminal(item->state)) return;
    if (item && item->state == State::Installed) {
        Record record;
        record.modId = s_mod.id;
        record.fileId = s_file.id;
        record.modName = s_mod.name;
        record.author = s_mod.author;
        record.pageUrl = s_mod.pageUrl;
        record.fileName = s_file.name;
        record.added = s_file.added;
        record.duskId = s_package.id;
        record.duskVersion = s_package.version;
        loaded_records().put(std::move(record));
        save();
        s_step = Step::None;
        DuskLog.info("GameBanana: {} ({}): {} {} installed", s_mod.name, s_file.name, s_package.id, s_package.version);
    } else if (!item || item->state == State::Canceled) {
        fail("The install was canceled.", false);
    } else {
        fail(item->message.empty() ? "The mod loader did not accept this mod." : item->message, true);
    }
    discard_download(config(), s_file);
}

// A .dusk removed in the mod manager is no longer ours to list.
void drop_uninstalled() {
    const auto& loader = mods::ModLoader::instance();
    if (!loader.initialized() || loader.generation() == s_recordsGeneration) return;
    s_recordsGeneration = loader.generation();
    if (std::erase_if(loaded_records().items, [&](const Record& r) {
            return !r.textures() && loader.find_mod(r.duskId) == nullptr && loader.staged_version(r.duskId).empty();
        }) != 0)
    {
        save();
    }
}

}  // namespace

borealis::Task<PageResult> fetch_page(Query query) {
    return borealis::spawn([query = std::move(query)](borealis::TaskContext& context) {
        PageResult result;
        std::string body;
        if (!api_get(index_url(query), context, body, result.error)) return result;
        result.page = parse_index(body, query.page, result.error);
        if (!result.page) return result;
        add_categories(result, context);
        if (result.page->mods.empty()) return result;
        // One more request says which of them the game can install; without it the cards just do not say.
        std::vector<std::uint64_t> ids;
        for (const Mod& mod : result.page->mods) ids.push_back(mod.id);
        std::string ignored;
        if (!api_get(mods_url(ids), context, body, ignored)) return result;
        const auto more = parse_mods(body, ignored);
        if (!more) return result;
        for (Mod& mod : result.page->mods) {
            const auto it = std::ranges::find(*more, mod.id, &Mod::id);
            if (it == more->end()) continue;
            mod.files = it->files;
            mod.filesKnown = it->filesKnown;
            mod.summary = it->summary;
            mod.downloads = it->downloads;
            mod.updated = it->updated;
        }
        return result;
    });
}

borealis::Task<PageResult> fetch_installed() {
    std::vector<std::uint64_t> ids;
    for (const Record& r : loaded_records().items) {
        if (std::ranges::find(ids, r.modId) == ids.end()) ids.push_back(r.modId);
    }
    return borealis::spawn([ids = std::move(ids)](borealis::TaskContext& context) {
        PageResult result;
        Page page;
        for (std::size_t at = 0; at < ids.size(); at += 50) {
            const std::vector<std::uint64_t> part(ids.begin() + static_cast<std::ptrdiff_t>(at),
                                                  ids.begin() + static_cast<std::ptrdiff_t>(std::min(ids.size(), at + 50)));
            std::string body;
            if (!api_get(mods_url(part), context, body, result.error)) return result;
            auto mods = parse_mods(body, result.error);
            if (!mods) return result;
            std::ranges::move(*mods, std::back_inserter(page.mods));
        }
        page.total = page.mods.size();
        result.page = std::move(page);
        add_categories(result, context);
        return result;
    });
}

borealis::Task<DetailResult> fetch_detail(std::uint64_t modId) {
    return borealis::spawn([modId](borealis::TaskContext& context) {
        DetailResult result;
        std::string body;
        if (api_get(detail_url(modId), context, body, result.error)) result.detail = parse_detail(body, result.error);
        return result;
    });
}

Job job() {
    Job out;
    if (s_step == Step::None) return out;
    out.modId = s_mod.id;
    out.fileId = s_file.id;
    out.modName = s_mod.name;
    switch (s_step) {
    case Step::None:
        break;
    case Step::Prepare:
    case Step::Unpack: {
        out.state = Job::State::Working;
        const std::uint64_t total = s_progress->totalBytes, done = s_progress->doneBytes;
        out.status = s_progress->get_status();
        if (total != 0) out.status += fmt::format(" {}%", std::min<std::uint64_t>(100, done * 100 / total));
        break;
    }
    case Step::Choose:
        out.state = Job::State::Choosing;
        out.note = s_note;
        if (s_prepared.contents.kind == Kind::Dusk) {
            out.packages = s_prepared.packages;
        } else {
            out.folders = s_prepared.contents.folders;
        }
        break;
    case Step::Queue:
        out.state = Job::State::Installing;
        break;
    case Step::Failed:
        out.state = Job::State::Failed;
        out.status = s_error;
        out.unsupported = s_unsupported;
        break;
    }
    return out;
}

CompatLabel console_compat(std::uint64_t fileId) {
    if (const auto it = s_refused.find(fileId); it != s_refused.end()) return {Compat::Incompatible, it->second};
    const Record* record = loaded_records().find_file(fileId);
    if (record == nullptr || record->textures()) return {};
    const auto& loader = mods::ModLoader::instance();
    const auto* mod = loader.find_mod(record->duskId);
    if (mod == nullptr || mod->metadata.version != record->duskVersion || !loader.staged_version(record->duskId).empty()) {
        return {};
    }
    if (mod->loadFailed) return {Compat::Incompatible, "Did not load here: " + mod->failureReason};
    return mod->active ? CompatLabel{Compat::Compatible, "Loaded on this console"} : CompatLabel{};
}

bool busy() { return s_step != Step::None && s_step != Step::Failed; }

bool start(const Mod& mod, const File& file, std::uint64_t replaces) {
    if (busy()) return false;
    if (s_worker.joinable()) s_worker.join();
    s_mod = mod;
    s_file = file;
    s_replaces = replaces;
    s_error.clear();
    // Only one unfinished download is kept: these two folders hold nothing but this installer's own temporary files.
    const Config cfg = config();
    const fs::path keep = part_path(cfg, file);
    std::vector<fs::path> old;
    std::error_code ec;
    for (fs::directory_iterator it(keep.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() != keep.filename()) old.push_back(it->path());
    }
    for (const auto& path : old) fs::remove(path, ec);
    fs::remove_all(cfg.workDir / "unpack", ec);
    DuskLog.info("GameBanana: installing {} by {} ({}, {} bytes)", mod.name, mod.author, file.name, file.size);
    run(Step::Prepare);
    return true;
}

void stop() {
    if (s_progress && (s_step == Step::Prepare || s_step == Step::Unpack)) s_progress->cancel = true;
}

void choose_package(std::size_t index) {
    if (s_step != Step::Choose || index >= s_prepared.packages.size()) return;
    const Package package = s_prepared.packages[index];
    hand_over(package);
}

void toggle_choice(std::size_t folder) {
    if (s_step == Step::Choose) toggle_folder(s_prepared.contents.folders, folder);
}

void confirm_folders() {
    if (s_step == Step::Choose && s_prepared.contents.kind == Kind::Textures) run(Step::Unpack);
}

void dismiss() {
    if (s_step == Step::Choose || s_step == Step::Failed) s_step = Step::None;
}

const Records& records() { return loaded_records(); }

Installed installed(const Record& record) {
    Installed out;
    if (record.textures()) {
        out.installed = true;
        return out;
    }
    const auto& loader = mods::ModLoader::instance();
    const auto* mod = loader.find_mod(record.duskId);
    const bool staged = !loader.staged_version(record.duskId).empty();
    out.installed = mod != nullptr || staged;
    out.enabled = mod == nullptr || mod->is_enabled();
    out.restart = staged || loader.restart_required(record.duskId);
    out.version = installed_version(record.duskId);
    return out;
}

void uninstall(std::uint64_t fileId) {
    Records& records = loaded_records();
    const Record* record = records.find_file(fileId);
    if (record == nullptr || busy()) return;
    if (!record->textures()) {
        mods::ModLoader::instance().request_uninstall(record->duskId);  // drop_uninstalled() sees it go
        return;
    }
    const std::string name = record->modName;
    const bool ok = remove_textures(config(), *record);
    if (ok) {
        records.erase(fileId);
        save();
    }
    texture_replacements::reload();
    ui::push_toast({
        .type = ok ? "success" : "warning",
        .title = ok ? fmt::format("{} uninstalled", name) : "Not everything could be removed",
        .content = ok ? "Its textures were removed." : "Some textures could not be deleted. Try again.",
        .duration = std::chrono::seconds{4},
    });
}

void poll() {
    drop_uninstalled();
    if (s_step == Step::Queue) {
        queue_progress();
        return;
    }
    if ((s_step != Step::Prepare && s_step != Step::Unpack) || !s_finished) return;
    s_worker.join();
    const bool unpacked = s_step == Step::Unpack;
    if (s_progress->cancel && !(unpacked && s_outcome.ok)) {
        s_step = Step::None;
        if (unpacked) texture_replacements::reload();
        return;
    }
    if (unpacked) {
        textures_installed();
    } else {
        prepared();
    }
}

}  // namespace dusk::gamebanana
