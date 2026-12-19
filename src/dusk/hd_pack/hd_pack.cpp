// aleks2 (hd-pack-lab): see hd_pack.hpp.
#include "dusk/hd_pack/hd_pack.hpp"

#include "dusk/hd_pack/hd_pack_core.hpp"
#include "dusk/logging.h"
#include "dusk/main.h"
#include "dusk/texture_replacements.hpp"

#include <borealis/http.hpp>
#include <fmt/format.h>

#include <atomic>
#include <cstdio>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

namespace dusk::hd_pack {
namespace {

namespace fs = std::filesystem;

class BorealisNet final : public Net {
public:
    explicit BorealisNet(Progress& progress) : m_progress(progress) {}
    bool get(const std::string& url, std::size_t maxBytes, std::string& body, std::string& error) override {
        return run(borealis::http::Method::Get, url, {}, maxBytes, body, error);
    }
    bool post(const std::string& url, const std::string& payload, std::size_t maxBytes, std::string& body,
              std::string& error) override {
        return run(borealis::http::Method::Post, url, payload, maxBytes, body, error);
    }

private:
    bool run(borealis::http::Method method, const std::string& url, const std::string& payload, std::size_t maxBytes,
             std::string& body, std::string& error) {
        borealis::http::Request request;
        request.method = method;
        request.url = url;
        request.body = payload;
        if (method == borealis::http::Method::Post) {
            request.headers.push_back({"Content-Type", "application/json"});
        }
        request.connectTimeout = std::chrono::milliseconds{15000};
        request.idleTimeout = std::chrono::milliseconds{30000};
        request.maxBodyBytes = maxBytes;
        auto task = borealis::http::start(std::move(request));
        while (!task.ready()) {
            if (m_progress.cancel) {
                task.cancel();
                error = "canceled";
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        auto result = task.try_take();
        if (!result) {
            error = "no reply";
            return false;
        }
        if (result->error != borealis::http::Error::None) {
            error = result->message.empty() ? "network error" : result->message;
            return false;
        }
        const int status = result->response.statusCode;
        if (status != 200 && status != 206) {
            error = fmt::format("HTTP {}", status);
            return false;
        }
        body = std::move(result->response.body);
        return true;
    }
    Progress& m_progress;
};

std::mutex s_mutex;
State s_state = State::Idle;
std::string s_version;  // what GameBanana offers
std::string s_message;  // last error or result
std::uint32_t s_files = 0;
std::uint64_t s_bytes = 0;
bool s_reload = false;
std::string s_previewUrl;
std::uint32_t s_previewW = 0, s_previewH = 0;
std::unique_ptr<Progress> s_progress;
std::thread s_worker;
// Quitting while it works: stop it and wait (a joinable std::thread at exit would abort).
struct StopAtExit {
    ~StopAtExit() {
        if (s_progress) s_progress->cancel = true;
        if (s_worker.joinable()) s_worker.join();
    }
} s_stopAtExit;

Config config() {
    Config c;
    c.installDir = ConfigPath / "texture_replacements" / "Dusklight HD";
    c.manifestPath = ConfigPath / "hd_pack" / "manifest.json";
    return c;
}

// renut.8: the card's picture as the last check saw it, so the next card shows it at once instead of after the whole
// check (GameBanana's API and the archive's listing behind transfer.it; it can take long or time out).
fs::path preview_cache_path() {
    return ConfigPath / "hd_pack" / "card-preview.txt";
}

void load_preview_cache() {
    std::FILE* f = std::fopen(preview_cache_path().string().c_str(), "rb");
    if (f == nullptr) return;
    char url[1024] = {};
    unsigned w = 0, h = 0;
    if (std::fscanf(f, "%u %u %1023s", &w, &h, url) == 3 && std::string_view{url}.rfind("https://", 0) == 0) {
        std::lock_guard lock{s_mutex};
        if (s_previewUrl.empty()) {
            s_previewUrl = url;
            s_previewW = w;
            s_previewH = h;
        }
    }
    std::fclose(f);
}

void save_preview_cache(const std::string& url, std::uint32_t w, std::uint32_t h) {
    std::error_code ec;
    fs::create_directories(preview_cache_path().parent_path(), ec);
    if (std::FILE* f = std::fopen(preview_cache_path().string().c_str(), "wb")) {
        std::fprintf(f, "%u %u %s\n", w, h, url.c_str());
        std::fclose(f);
    }
}

std::string megabytes(std::uint64_t bytes) {
    if (bytes >= (1ull << 30)) return fmt::format("{:.1f} GB", static_cast<double>(bytes) / (1ull << 30));
    return fmt::format("{} MB", (bytes + (1u << 20) - 1) >> 20);
}

void join() {
    if (s_worker.joinable()) s_worker.join();
}

void start(bool doInstall) {
    join();
    s_progress = std::make_unique<Progress>();
    {
        std::lock_guard lock{s_mutex};
        s_state = doInstall ? State::Working : State::Checking;
        s_message.clear();
    }
    Progress* progress = s_progress.get();
    s_worker = std::thread([doInstall, progress] {
        BorealisNet net(*progress);
        const Config cfg = config();
        if (!doInstall) {
            const Check c = check(cfg, net, *progress);
            std::lock_guard lock{s_mutex};
            if (!c.ok) {
                s_state = State::Failed;
                s_message = c.error;
                DuskLog.warn("Dusklight HD: check failed: {}", c.error);
                return;
            }
            s_version = c.version;
            if (!c.previewUrl.empty()) {
                if (c.previewUrl != s_previewUrl) save_preview_cache(c.previewUrl, c.previewWidth, c.previewHeight);
                s_previewUrl = c.previewUrl;
                s_previewW = c.previewWidth;
                s_previewH = c.previewHeight;
            }
            s_files = c.files;
            s_bytes = c.bytes;
            s_state = c.files == 0 ? State::UpToDate
                      : c.installedVersion.empty() ? State::NeedsInstall
                                                   : State::NeedsUpdate;
            DuskLog.info("Dusklight HD: {} on GameBanana, installed '{}', {} file(s) / {} to fetch", c.version,
                         c.installedVersion, c.files, megabytes(c.bytes));
            return;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const Outcome o = install(cfg, net, *progress);
        const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard lock{s_mutex};
        s_reload = o.written > 0 || o.removed > 0;
        if (o.ok) {
            s_state = State::Done;
            s_message = fmt::format("{} file(s) written, {} removed", o.written, o.removed);
        } else {
            s_state = State::Failed;
            // MEGA (behind transfer.it) answers 509 once a connection has used its free transfer quota (~2.4 GB on
            // 2026-12-15); it comes back after some hours, and the manifest resumes where it stopped.
            s_message = o.error.find("509") != std::string::npos ? "MEGA limit, retry in a few hours" : o.error;
        }
        DuskLog.info("Dusklight HD: install {} ok={} written={} removed={} kept={} downloaded={} in {} s {}",
                     o.version, o.ok, o.written, o.removed, o.kept, megabytes(o.downloadedBytes), seconds, o.error);
    });
}

}  // namespace

State state() {
    std::lock_guard lock{s_mutex};
    return s_state;
}

std::string button_label() {
    std::lock_guard lock{s_mutex};
    switch (s_state) {
    case State::Idle:
        return "HD Pack: check GameBanana";
    case State::Checking:
        return "HD Pack: checking...";
    case State::NeedsInstall:
        return fmt::format("HD Pack: install {} ({})", s_version, megabytes(s_bytes));
    case State::NeedsUpdate:
        return fmt::format("HD Pack: update to {} ({})", s_version, megabytes(s_bytes));
    case State::UpToDate:
        return fmt::format("HD Pack {}: up to date", s_version);
    case State::Working: {
        const std::uint64_t total = s_progress ? s_progress->totalBytes.load() : 0;
        const std::uint64_t done = s_progress ? s_progress->doneBytes.load() : 0;
        if (total == 0) return "HD Pack: preparing (A: stop)";
        return fmt::format("HD Pack: {}% of {} (A: stop)", done * 100 / total, megabytes(total));
    }
    case State::Done:
        return fmt::format("HD Pack {} installed", s_version);
    case State::Failed:
        return "HD Pack failed: " + s_message.substr(0, 40);
    }
    return "Dusklight HD Pack";
}

Card card() {
    std::lock_guard lock{s_mutex};
    Card c;
    c.state = s_state;
    c.previewUrl = s_previewUrl;
    c.previewWidth = s_previewW;
    c.previewHeight = s_previewH;
    switch (s_state) {
    case State::Idle:
        c.status = "Storm's HD texture pack, from GameBanana";
        c.action = "Check";
        break;
    case State::Checking:
        c.status = "Checking GameBanana...";
        break;
    case State::NeedsInstall:
        c.status = fmt::format("Version {} - not installed", s_version);
        c.action = fmt::format("Install ({})", megabytes(s_bytes));
        break;
    case State::NeedsUpdate:
        c.status = fmt::format("Update to {} available", s_version);
        c.action = fmt::format("Update ({})", megabytes(s_bytes));
        break;
    case State::UpToDate:
        c.status = fmt::format("Version {} - installed", s_version);
        c.action = "Check again";
        break;
    case State::Working: {
        const std::uint64_t total = s_progress ? s_progress->totalBytes.load() : 0;
        const std::uint64_t done = s_progress ? s_progress->doneBytes.load() : 0;
        if (total == 0) {
            c.status = "Preparing...";
            c.progress = 0.0f;
        } else {
            c.progress = static_cast<float>(static_cast<double>(done) / static_cast<double>(total));
            c.status = fmt::format("{} of {} ({}%)", megabytes(done), megabytes(total), done * 100 / total);
        }
        c.action = "Stop";
        break;
    }
    case State::Done:
        c.status = fmt::format("Version {} installed", s_version);
        c.action = "Check again";
        break;
    case State::Failed:
        c.status = "Failed: " + s_message.substr(0, 60);
        c.action = "Retry";
        break;
    }
    return c;
}

void check_once() {
    static bool s_checked = false;
    if (s_checked) return;
    s_checked = true;
    load_preview_cache();  // renut.8
    if (state() == State::Idle) start(false);
}

void press() {
    State current;
    {
        std::lock_guard lock{s_mutex};
        current = s_state;
    }
    switch (current) {
    case State::Checking:
        return;
    case State::Working:
        if (s_progress) s_progress->cancel = true;
        return;
    case State::NeedsInstall:
    case State::NeedsUpdate:
        start(true);
        return;
    default:
        start(false);
        return;
    }
}

void poll() {
    bool reload = false;
    {
        std::lock_guard lock{s_mutex};
        if (s_state == State::Working || s_state == State::Checking) return;
        reload = s_reload;
        s_reload = false;
    }
    join();
    if (reload) texture_replacements::reload();
}

}  // namespace dusk::hd_pack
