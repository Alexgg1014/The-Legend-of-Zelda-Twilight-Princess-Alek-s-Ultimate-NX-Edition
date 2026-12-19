#include "overlay.hpp"

#include "controller_config.hpp"
#include "popover.hpp"
#include "window.hpp"

#include "dusk/achievements.h"
#include "dusk/action_bindings.h"
#include "dusk/livesplit.h"
#include "dusk/mod_loader.hpp"
#include "dusk/settings.h"
#include "dusk/dualscreen.h"
#include "dusk/speedrun.h"
#ifdef __SWITCH__
#include "dusk/benchmark.hpp"
#include "dusk/director.hpp"
#endif

#include "m_Do/m_Do_main.h"

#include <aurora/gfx.h>
#include <aurora/shader_cache.h>
#include <aurora/tuning.h>
#include <borealis/log.hpp>
#include <dolphin/pad.h>
#include <fmt/format.h>
#include <magic_enum.hpp>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif


extern uint64_t g_duskModsLiveNs;  // renut-lab: mods/svc/hook.cpp
namespace dusk::ui {
namespace {
constexpr borealis::Log Log{"dusk::ui::overlay"};

const Rml::String kDocumentSource = R"RML(
<rml>
<head>
    <link type="text/rcss" href="res/rml/theme.rcss" />
    <link type="text/rcss" href="res/rml/overlay.rcss" />
</head>
<body>
    <fps id="fps" />
    <bench-status id="bench-status" />
    <pipeline-progress id="pipeline-progress">
        <status>
            <icon />
            <status-label id="pipeline-progress-label" />
        </status>
        <progress id="pipeline-progress-bar" />
    </pipeline-progress>
    <speedrun-timer id="speedrun-timer">
        <speedrun-rta id="speedrun-rta" />
        <speedrun-igt id="speedrun-igt" />
    </speedrun-timer>
    <mods-display id="mods-display">
    </mods-display>
</body>
</rml>
)RML";

constexpr std::array<std::pair<const char*, const char*>, 3> kAutoSaveLayers{{
    {"inner", "res/org-icon-inner.png"},
    {"outer", "res/org-icon-outer.png"},
    {"center", "res/org-icon-center.png"},
}};

constexpr auto kMenuNotificationDuration = std::chrono::milliseconds(2500);
constexpr auto kPipelineProgressOpenDelay = std::chrono::milliseconds(250);

constexpr std::array<const char*, 4> kFpsCorners = {"tl", "tr", "bl", "br"};

Rml::Element* create_toast(Rml::Element* parent, const Toast& toast) {
    if (toast.type == "autosave") {
        auto* logo = append(parent, "logo");
        for (const auto [cls, src] : kAutoSaveLayers) {
            auto* img = append(logo, "img");
            img->SetClass(cls, true);
            img->SetAttribute("src", src);
        }
        return logo;
    }

    auto* elem = append(parent, "toast");
    if (!toast.modId.empty()) {
        elem->SetAttribute("mod-id", toast.modId);
    }
    if (!toast.type.empty()) {
        elem->SetClass(toast.type, true);
    }
    {
        auto* heading = append(elem, "heading");
        if (toast.title.starts_with("<")) {
            heading->SetInnerRML(toast.title);
        } else {
            append_text(append(heading, "toast-title"), toast.title);
        }
        if (toast.type == "achievement") {
            auto* icon = append(heading, "icon");
            icon->SetClass("trophy", true);
            mDoAud_seStartMenu(kSoundAchievementUnlock);
        } else if (toast.type == "controller") {
            auto* icon = append(heading, "icon");
            icon->SetClass("controller", true);
        } else if (toast.type == "warning") {
            auto* icon = append(heading, "icon");
            icon->SetClass("warning", true);
        } else if (toast.type == "mod-installed") {
            auto* icon = append(heading, "icon");
            icon->SetClass("download-done", true);
        }
    }
    {
        auto* message = append(elem, "message");
        if (toast.content.starts_with("<")) {
            message->SetInnerRML(toast.content);
        } else {
            append_text(append(message, "toast-message-text"), toast.content);
        }
    }
    {
        auto* progress = append(elem, "progress");
        progress->SetAttribute("value", 1.f);
    }
    return elem;
}

Rml::Element* create_controller_warning(Rml::Element* parent) {
    auto* elem = append(parent, "toast");
    elem->SetClass("controller-warning", true);

    auto* heading = append(elem, "heading");
    append_text(append(heading, "toast-title"), "No Device Assigned");
    auto* icon = append(heading, "icon");
    icon->SetClass("warning", true);

    auto* message = append(elem, "message");
    auto* content = append(message, "toast-message-text");
    append_text(content, "Configure ");
    append_text(append(content, "b"), "Port 1");
    append_text(content, " in Settings.");

    return elem;
}

SDL_Gamepad* gamepad_for_port(u32 port) noexcept {
    const s32 index = PADGetIndexForPort(port);
    if (index < 0) {
        return nullptr;
    }
    return PADGetSDLGamepadForIndex(static_cast<u32>(index));
}

Rml::String back_button_name() {
    if (auto* gamepad = gamepad_for_port(PAD_CHAN0)) {
        switch (SDL_GetGamepadType(gamepad)) {
        case SDL_GAMEPAD_TYPE_PS3:
            return "Select";
        case SDL_GAMEPAD_TYPE_PS4:
            return "Share";
        case SDL_GAMEPAD_TYPE_PS5:
            return "Create";
        case SDL_GAMEPAD_TYPE_XBOX360:
            return "Back";
        case SDL_GAMEPAD_TYPE_XBOXONE:
            return "View";
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
            return "Minus";
        case SDL_GAMEPAD_TYPE_GAMECUBE:
            return "R + Start";
        default:
            break;
        }
    }
    return "Back";
}

Rml::Element* create_menu_notification(Rml::Element* parent) {
    auto* elem = append(parent, "toast");
    elem->SetClass("menu-notification", true);

    // Get name of button for action binding if the action is bound
    Rml::String padButton{};
    SDL_Gamepad* gamepad = gamepad_for_port(PAD_CHAN0);
    if (isActionBound(ActionBinds::OPEN_DUSKLIGHT_MENU, PAD_CHAN0) && gamepad != nullptr) {
        padButton = native_button_name(
            gamepad, getActionBindButton(ActionBinds::OPEN_DUSKLIGHT_MENU, PAD_CHAN0));
    } else {
        padButton = back_button_name();
    }

    auto* message = append(elem, "message");
    auto* row = append(message, "row");
    auto* prefix = append(row, "notification-prefix");
#if defined(TARGET_ANDROID) || (defined(__APPLE__) && TARGET_OS_IOS && !TARGET_OS_MACCATALYST)
    append_text(prefix, "3-finger tap or");
#else
    append_text(prefix, "Press ");
    append_text(append(prefix, "b"), "F1");
    append_text(prefix, " or");
#endif
    auto* icon = append(row, "icon");
    icon->SetClass("controller", true);
    append_text(append(append(row, "notification-button"), "b"), padButton);
    append_text(append(row, "notification-action"), "to open menu");

    return elem;
}

void remove_element(Rml::Element*& elem) noexcept {
    if (elem == nullptr) {
        return;
    }
    if (auto* parent = elem->GetParentNode()) {
        parent->RemoveChild(elem);
    }
    elem = nullptr;
}

}  // namespace

static std::string FormatElapsedTime(OSTime ticksElapsed) {
    using namespace std::chrono;

    milliseconds ms{OSTicksToMilliseconds(ticksElapsed)};

    const hours hr = duration_cast<hours>(ms);
    ms -= hr;
    const minutes min = duration_cast<minutes>(ms);
    ms -= min;
    const seconds sec = duration_cast<seconds>(ms);
    ms -= sec;

    return fmt::format(
        "{0:02}:{1:02}:{2:02}.{3:03}", hr.count(), min.count(), sec.count(), ms.count());
}

Overlay::Overlay() : Document(kDocumentSource, true, DocumentScope::Overlay) {
    mFpsCounter = mDocument->GetElementById("fps");
    mPipelineProgress = mDocument->GetElementById("pipeline-progress");
    mPipelineProgressLabel = mDocument->GetElementById("pipeline-progress-label");
    mPipelineProgressBar = mDocument->GetElementById("pipeline-progress-bar");
    mSpeedrunTimer = mDocument->GetElementById("speedrun-timer");
    mSpeedrunRta = mDocument->GetElementById("speedrun-rta");
    mSpeedrunIgt = mDocument->GetElementById("speedrun-igt");
    mModsDisplay = mDocument->GetElementById("mods-display");

    listen(mDocument, Rml::EventId::Focus, [](Rml::Event&) { Log.warn("Overlay received focus"); });
    listen(mDocument, Rml::EventId::Transitionend, [this](Rml::Event& event) {
        if (event.GetTargetElement() == mCurrentToast) {
            if (get_toasts().empty() ||
                clock::now() >= mCurrentToastStartTime + get_toasts().front().duration)
            {
                mCurrentToast->SetPseudoClass("done", true);
            }
        } else if (mControllerWarning != nullptr &&
                   event.GetTargetElement() == mControllerWarning &&
                   !mControllerWarning->HasAttribute("open"))
        {
            mControllerWarning->SetPseudoClass("done", true);
        } else if (mMenuNotification != nullptr && event.GetTargetElement() == mMenuNotification &&
                   !mMenuNotification->HasAttribute("open"))
        {
            mMenuNotification->SetPseudoClass("done", true);
        }
    });
}

void Overlay::show() {
    if (mDocument != nullptr) {
        mDocument->Show(Rml::ModalFlag::None, Rml::FocusFlag::None, Rml::ScrollFlag::None);
    }
}

void Overlay::update() {
    Document::update();
    if (mDocument == nullptr) {
        return;
    }

    if (mFpsCounter != nullptr) {
        // aleks2 (companion): corner 4 means "the companion draws the counter".
        // It only takes the counter away when a companion is really there;
        // otherwise fall back to a screen corner rather than hiding it with no
        // way for the user to get it back.
        const int cornerIdx = getSettings().video.fpsOverlayCorner.getValue();
        const bool drawnOnCompanion =
            cornerIdx == dusk::kFpsCornerCompanion && dusk::dualscreen::hudOnCompanion();
        // V1: Recording Mode (Interface > Game) is a clean picture -- no counter either.
        if (getSettings().video.enableFpsOverlay.getValue() && !drawnOnCompanion &&
            !getSettings().game.recordingMode)
        {
            const int idx = cornerIdx >= 0 && cornerIdx < static_cast<int>(kFpsCorners.size())
                ? cornerIdx : 0;
            mFpsCounter->SetAttribute("open", "");
            mFpsCounter->RemoveProperty(Rml::PropertyId::Bottom);
            mFpsCounter->SetAttribute("corner", kFpsCorners[idx]);

            if (idx == 2) {
                if (mPipelineProgress && mPipelineProgress->GetAttribute("open")) {
                    // 12 (height of pipeline box off bottom) + height of pipeline box + 3 (padding
                    // space)
                    mFpsCounter->SetProperty(Rml::PropertyId::Bottom,
                        Rml::Property(15 + mPipelineProgress->GetOffsetHeight(), Rml::Unit::PX));
                } else {
                    // Return fps counter to default height off the bottom
                    mFpsCounter->SetProperty(
                        Rml::PropertyId::Bottom, Rml::Property(12, Rml::Unit::PX));
                }
            }

            const Uint64 perfFreq = SDL_GetPerformanceFrequency();
            float fps = aurora_get_fps();
            ++mFramesSinceLabel;  // renut-lab

            const Uint64 now = SDL_GetPerformanceCounter();
            // Limit updates to twice per second
            const bool refreshLabel =
                perfFreq == 0 || mFpsLastUpdate == 0 ||
                static_cast<double>(now - mFpsLastUpdate) >= 0.5 * static_cast<double>(perfFreq);
            if (refreshLabel) {
                mFpsLastUpdate = now;
                // renut-lab: with mods running hooks on the game thread, their cost per frame since the last label
                // (sampled 1 call in 64, as the heartbeat's "mods cpu per frame"): to see what a mod's option costs.
                const uint64_t modsNs = g_duskModsLiveNs;
                const uint64_t frames = mFramesSinceLabel;
                const double modsMs = frames != 0 ? static_cast<double>(modsNs - mModsNsAtLabel) / 1e6 / frames : 0.0;
                mModsNsAtLabel = modsNs;
                mFramesSinceLabel = 0;
                std::string label = modsMs >= 0.05 ? fmt::format("{:.0f} FPS | mods {:.1f} ms", fps, modsMs)
                                                   : fmt::format("{:.0f} FPS", fps);
                if (label != mFpsLabel) {  // 720p60 step 12: an unchanged label needs no new RmlUi layer
                    mFpsLabel = std::move(label);
                    mFpsLabelChanged = true;
                    set_text_content(mFpsCounter, mFpsLabel);
                }
            }
        } else {
            mFpsCounter->RemoveAttribute("open");
            mFpsLastUpdate = 0;
            mFpsLabel.clear();
        }
    }

    update_pipeline_progress();

#ifdef __SWITCH__
    // aleks2 (H28): what the benchmark is doing, while it is doing it.
    if (auto* bench = mDocument->GetElementById("bench-status")) {
        auto text = dusk::benchmark::status_text();
        if (text.empty()) {
            text = dusk::director::check_status_text();  // V1-rc12
        }
        // 720p60 step 10b: not during a measurement window, so the run measures the game as a player has it (with no
        // overlay showing, the frame ends asynchronously; see the end of update()).
        if (text.empty() || getSettings().game.recordingMode || dusk::benchmark::measuring()) {
            bench->RemoveAttribute("open");
        } else {
            bench->SetAttribute("open", "");
            set_text_content(bench, text);
        }
    }
#endif

#if !(defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS && !TARGET_OS_MACCATALYST))
    if (dusk::speedrun::isActive() && getSettings().game.liveSplitEnabled) {
        dusk::speedrun::updateLiveSplit();
        if (dusk::speedrun::consumeConnectedEvent()) {
            push_toast({.title = "LiveSplit connected", .duration = std::chrono::seconds(3)});
        }
        if (dusk::speedrun::consumeDisconnectedEvent()) {
            push_toast({.title = "LiveSplit disconnected", .duration = std::chrono::seconds(3)});
        }
    }
#endif

    if (mSpeedrunTimer != nullptr && mSpeedrunRta != nullptr && mSpeedrunIgt != nullptr) {
        if (dusk::speedrun::isActive()) {
            // L+R+A+Start to reset timer
            if (mDoCPd_c::getHoldL(PAD_1) && mDoCPd_c::getHoldR(PAD_1) &&
                mDoCPd_c::getHoldA(PAD_1) && mDoCPd_c::getTrigZ(PAD_1))
            {
                dusk::speedrun::g_speedrunInfo.reset();
            }

            // L+R+A+Y to manually stop timer
            if (mDoCPd_c::getHoldL(PAD_1) && mDoCPd_c::getHoldR(PAD_1) &&
                mDoCPd_c::getHoldA(PAD_1) && mDoCPd_c::getTrigY(PAD_1))
            {
                if (speedrun::g_speedrunInfo.m_isRunStarted) {
                    speedrun::g_speedrunInfo.stopRun();
                }
            }

            OSTime rtaElapsedTime = 0;
            if (speedrun::g_speedrunInfo.m_isRunStarted) {
                rtaElapsedTime = OSGetNativeTime() - speedrun::g_speedrunInfo.m_rtaStartTimestamp;
            } else if (speedrun::g_speedrunInfo.m_rtaTimer != 0) {
                rtaElapsedTime = speedrun::g_speedrunInfo.m_rtaTimer;
            }

            if (speedrun::g_speedrunInfo.m_isRunStarted && !speedrun::g_speedrunInfo.m_isPauseIGT) {
                speedrun::g_speedrunInfo.m_igtTimer = OSGetTime() -
                                                      speedrun::g_speedrunInfo.m_igtStartTimestamp -
                                                      speedrun::g_speedrunInfo.m_totalLoadTime;
            }

            mSpeedrunTimer->SetAttribute("open", "");

            if (getSettings().game.showSpeedrunRTATimer) {
                mSpeedrunRta->SetAttribute("open", "");
                set_text_content(
                    mSpeedrunRta, fmt::format("RTA  {}", FormatElapsedTime(rtaElapsedTime)));
            } else {
                mSpeedrunRta->RemoveAttribute("open");
            }

            set_text_content(mSpeedrunIgt,
                fmt::format("IGT  {}", FormatElapsedTime(speedrun::g_speedrunInfo.m_igtTimer)));
        } else {
            mSpeedrunTimer->RemoveAttribute("open");
        }
    }

    if (mModsDisplay != nullptr) {
        if (dusk::speedrun::isActive() && !dusk::mods::ModLoader::instance().active_mods().empty()) {
            std::string enabled_mods_list;
            for (const auto& mod : dusk::mods::ModLoader::instance().active_mods()) {
                const std::string& displayName = mod.metadata.name.empty() ? mod.metadata.id : mod.metadata.name;
                if (!enabled_mods_list.empty()) {
                    enabled_mods_list += "\n";
                }
                enabled_mods_list += fmt::format("• {}", displayName);
            }

            mModsDisplay->SetAttribute("open", "");
            set_text_content(mModsDisplay, fmt::format("Enabled Mods:\n{}", enabled_mods_list));
        } else {
            mModsDisplay->RemoveAttribute("open");
        }
    }

    u32 count = 0;
    const bool showControllerWarning = PADGetIndexForPort(PAD_CHAN0) < 0 &&
                                       PADGetKeyButtonBindings(PAD_CHAN0, &count) == nullptr &&
                                       !getSettings().game.enableTouchControls &&
                                       dynamic_cast<Window*>(top_document()) == nullptr &&
                                       dynamic_cast<WindowSmall*>(top_document()) == nullptr &&
                                       dynamic_cast<Popover*>(top_document()) == nullptr;
    if (showControllerWarning && mControllerWarning == nullptr) {
        mControllerWarning = create_controller_warning(mDocument);
    } else if (showControllerWarning && mControllerWarning != nullptr) {
        mControllerWarning->SetAttribute("open", "");
        mControllerWarning->SetPseudoClass("opened", true);
        mControllerWarning->SetPseudoClass("done", false);
    } else if (!showControllerWarning && mControllerWarning != nullptr) {
        if (mControllerWarning->IsPseudoClassSet("done") ||
            !mControllerWarning->IsPseudoClassSet("opened"))
        {
            remove_element(mControllerWarning);
        } else {
            mControllerWarning->RemoveAttribute("open");
        }
    }

    if (mMenuNotification != nullptr) {
        if (clock::now() >= mMenuNotificationStartTime + kMenuNotificationDuration) {
            if (mMenuNotification->IsPseudoClassSet("done") ||
                !mMenuNotification->IsPseudoClassSet("opened"))
            {
                remove_element(mMenuNotification);
            } else {
                mMenuNotification->RemoveAttribute("open");
            }
        } else {
            mMenuNotification->SetAttribute("open", "");
            mMenuNotification->SetPseudoClass("opened", true);
            mMenuNotification->SetPseudoClass("done", false);
        }
    }
    if (consume_menu_notification_request()) {
        if (mMenuNotification == nullptr) {
            mMenuNotification = create_menu_notification(mDocument);
        }
        mMenuNotificationStartTime = clock::now();
    }

    auto& toasts = get_toasts();
    if (mCurrentToast == nullptr) {
        if (!toasts.empty()) {
            const auto& toast = toasts.front();
            mCurrentToast = create_toast(mDocument, toast);
            mCurrentToastStartTime = clock::now();
        }
    } else if (!toasts.empty()) {
        const auto& toast = toasts.front();
        const float duration = std::chrono::duration<float>(toast.duration).count();
        const float elapsed =
            std::chrono::duration<float>(clock::now() - mCurrentToastStartTime).count();
        const float ratio = duration > 0.0f ? std::clamp(elapsed / duration, 0.0f, 1.0f) : 1.0f;
        const auto remaining = 1.f - ratio;
        if (auto* progress = mCurrentToast->QuerySelector("progress")) {
            progress->SetAttribute("value", remaining);
        }
        if (remaining == 0.f) {
            if (mCurrentToast->IsPseudoClassSet("done") ||
                // Fallback for large gaps in time where we never actually opened it
                !mCurrentToast->IsPseudoClassSet("opened"))
            {
                remove_element(mCurrentToast);
                toasts.pop_front();
            } else {
                mCurrentToast->RemoveAttribute("open");
            }
        } else {
            mCurrentToast->SetAttribute("open", "");
            mCurrentToast->SetPseudoClass("opened", true);
        }
    }

    // aleks2 (720p60 step 10b): the overlay document is shown from start-up, so Aurora saw an RmlUi document showing
    // on every frame (rmlui::is_showing) and ended every frame synchronously (aurora.cpp can_end_frame_async): the
    // asynchronous end of frame of 720p60 steps 2-6 never ran, in play or in a tour (one FIFO job a frame, the begin,
    // in every tour since 720p60-5). With nothing open the document is hidden, after 1 s so that a fade-out (0.5 s at
    // most in overlay.rcss) finishes; it is shown again as soon as anything opens. update() runs for hidden passive
    // documents too (ui.cpp update_documents).
    const auto isOpen = [](const Rml::Element* element) {
        return element != nullptr && element->HasAttribute("open");
    };
    const bool anythingOpen = isOpen(mFpsCounter) || isOpen(mPipelineProgress) ||
                              isOpen(mDocument->GetElementById("bench-status")) || isOpen(mSpeedrunTimer) ||
                              isOpen(mModsDisplay) || mControllerWarning != nullptr || mMenuNotification != nullptr ||
                              mCurrentToast != nullptr || !toasts.empty();
    if (anythingOpen) {
        mIdleSince = {};
        if (!mDocument->IsVisible()) {
            mDocument->Show(Rml::ModalFlag::None, Rml::FocusFlag::None, Rml::ScrollFlag::None);
        }
    } else if (mIdleSince == clock::time_point{}) {
        mIdleSince = clock::now();
    } else if (mDocument->IsVisible() && clock::now() - mIdleSince >= std::chrono::seconds(1)) {
        mDocument->Hide();
    }

    // aleks2 (720p60 step 12): with the FPS counter (or the mods list) showing, a frame still ends synchronously
    // (RmlUi records on the game thread once the FIFO worker is done), which costs what step 10b gained. When only
    // those passive elements are open and nothing about them changed, the layer Aurora recorded last is the same
    // picture: it may stand for this frame, which then ends asynchronously (aurora_rmlui_set_layer_reusable). Their
    // shape (open elements, corner, offset) must have held 0.6 s, longer than a fade (0.5 s at most, overlay.rcss), and
    // the label not changed this frame (it changes at most twice a second): those frames record a new layer.
    const bool passiveOnly = !isOpen(mPipelineProgress) && !isOpen(mDocument->GetElementById("bench-status")) &&
                             !isOpen(mSpeedrunTimer) && mControllerWarning == nullptr && mMenuNotification == nullptr &&
                             mCurrentToast == nullptr && toasts.empty();
    std::string shape = fmt::format("{}{}{}|{}|{}", isOpen(mFpsCounter) ? 'f' : '-', isOpen(mModsDisplay) ? 'm' : '-',
        mDocument->IsVisible() ? 'v' : '-', mFpsCounter != nullptr ? mFpsCounter->GetAttribute<Rml::String>("corner", "") : "",
        mFpsCounter != nullptr && mFpsCounter->GetLocalProperty(Rml::PropertyId::Bottom) != nullptr
            ? mFpsCounter->GetLocalProperty(Rml::PropertyId::Bottom)->ToString() : "");
    const auto shapeNow = clock::now();
    if (shape != mPassiveShape) {
        mPassiveShape = std::move(shape);
        mPassiveShapeSince = shapeNow;
    }
    aurora_rmlui_set_layer_reusable(anythingOpen && passiveOnly && mDocument->IsVisible() && !mFpsLabelChanged &&
                                    shapeNow - mPassiveShapeSince >= std::chrono::milliseconds(600));
    mFpsLabelChanged = false;
}

void Overlay::update_pipeline_progress() {
    if (mPipelineProgress == nullptr || mPipelineProgressLabel == nullptr ||
        mPipelineProgressBar == nullptr)
    {
        return;
    }

    const auto* stats = aurora_get_stats();
    // V1-rc6: the scoped background warmup (normal starts, scene changes) shows too, as "Preparing shaders", and
    // only while it has work queued; what the game is waiting for shows as "Compiling".
    const uint32_t queuedPipelines = stats != nullptr ? stats->queuedPipelines : 0;
    const uint32_t backgroundPipelines = std::min(queuedPipelines, aurora_scoped_warmup_pending());
    if (queuedPipelines == 0) {
        mPipelineProgress->RemoveAttribute("open");
        mPipelineProgressActive = false;
        mPipelineBatchCreatedBase = 0;
        mLastQueuedPipelines = 0;
        return;
    }

    const uint32_t createdPipelines = stats->createdPipelines;
    if (!mPipelineProgressActive || createdPipelines < mPipelineBatchCreatedBase) {
        mPipelineProgressActive = true;
        mPipelineBatchCreatedBase = createdPipelines;
        mPipelineProgressStartTime = clock::now();
        mLastQueuedPipelines = 0;
    }

    const uint32_t builtPipelines = createdPipelines - mPipelineBatchCreatedBase;
    const uint32_t totalPipelines = queuedPipelines + builtPipelines;
    const float progress = totalPipelines > 0 ? static_cast<float>(builtPipelines) /
                                                    static_cast<float>(totalPipelines) :
                                                0.0f;

    if (queuedPipelines != mLastQueuedPipelines) {
        mLastQueuedPipelines = queuedPipelines;
        const auto noun = queuedPipelines == 1 ? "shader" : "shaders";
        set_text_content(mPipelineProgressLabel,
            backgroundPipelines == queuedPipelines ? fmt::format("Preparing shaders ({})", queuedPipelines) :
                                                     fmt::format("Compiling {} {}", queuedPipelines, noun));
    }
    mPipelineProgressBar->SetAttribute("value", progress);

    if (getSettings().backend.showPipelineCompilation.getValue() && !getSettings().game.recordingMode &&
        clock::now() >= mPipelineProgressStartTime + kPipelineProgressOpenDelay)
    {
        mPipelineProgress->SetAttribute("open", "");
    } else {
        mPipelineProgress->RemoveAttribute("open");
    }
}

bool Overlay::handle_nav_command(Rml::Event& event, NavCommand cmd) {
    Log.warn("Overlay received nav command: {}", magic_enum::enum_name(cmd));
    return false;
}

}  // namespace dusk::ui
