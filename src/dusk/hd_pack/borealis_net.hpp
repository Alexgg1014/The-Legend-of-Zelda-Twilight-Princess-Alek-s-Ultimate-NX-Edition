// aleks2: the blocking Net of the installers (HD pack, GameBanana) over borealis::http, for their worker threads.
#pragma once

#include "dusk/app_info.hpp"
#include "dusk/hd_pack/hd_pack_core.hpp"

#include <borealis/http.hpp>
#include <fmt/format.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <utility>

namespace dusk::hd_pack {

class BorealisNet final : public Net {
public:
    explicit BorealisNet(const std::atomic<bool>& cancel) : m_cancel(cancel) {}
    bool get(const std::string& url, std::size_t maxBytes, std::string& body, std::string& error) override {
        return run(borealis::http::Method::Get, url, {}, {}, maxBytes, body, error);
    }
    bool post(const std::string& url, const std::string& payload, std::size_t maxBytes, std::string& body,
              std::string& error) override {
        return run(borealis::http::Method::Post, url, payload, {}, maxBytes, body, error);
    }
    bool get_range(const std::string& url, std::uint64_t begin, std::uint64_t end, std::string& body,
                   std::string& error) override {
        const std::size_t want = static_cast<std::size_t>(end - begin + 1);
        if (!run(borealis::http::Method::Get, url, {}, fmt::format("bytes={}-{}", begin, end), want + 1024, body,
                 error))
        {
            return false;
        }
        if (body.size() != want) {
            error = fmt::format("short read ({} of {})", body.size(), want);
            return false;
        }
        return true;
    }

private:
    bool run(borealis::http::Method method, const std::string& url, const std::string& payload,
             const std::string& range, std::size_t maxBytes, std::string& body, std::string& error) {
        borealis::http::Request request;
        request.method = method;
        request.url = url;
        request.body = payload;
        request.headers.push_back({"User-Agent", borealis::user_agent(dusk::AppInfo)});  // app and version, no more
        if (method == borealis::http::Method::Post) {
            request.headers.push_back({"Content-Type", "application/json"});
        }
        if (!range.empty()) request.headers.push_back({"Range", range});
        request.connectTimeout = std::chrono::milliseconds{15000};
        request.idleTimeout = std::chrono::milliseconds{30000};
        request.maxBodyBytes = maxBytes;
        auto task = borealis::http::start(std::move(request));
        while (!task.ready()) {
            if (m_cancel) {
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
        if (!range.empty() ? status != 206 : (status != 200 && status != 206)) {
            error = fmt::format("HTTP {}", status);
            return false;
        }
        body = std::move(result->response.body);
        return true;
    }
    const std::atomic<bool>& m_cancel;
};

}  // namespace dusk::hd_pack
