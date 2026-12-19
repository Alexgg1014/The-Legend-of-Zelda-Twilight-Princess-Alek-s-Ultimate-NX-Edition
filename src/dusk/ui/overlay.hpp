#pragma once

#include "document.hpp"

#include <chrono>

namespace dusk::ui {

class Overlay : public Document {
public:
    Overlay();

    void show() override;
    void update() override;

protected:
    bool handle_nav_command(Rml::Event& event, NavCommand cmd) override;

private:
    void update_pipeline_progress();

    Rml::Element* mFpsCounter = nullptr;
    Rml::Element* mPipelineProgress = nullptr;
    Rml::Element* mPipelineProgressLabel = nullptr;
    Rml::Element* mPipelineProgressBar = nullptr;
    Rml::Element* mCurrentToast = nullptr;
    Rml::Element* mControllerWarning = nullptr;
    Rml::Element* mMenuNotification = nullptr;
    Rml::Element* mSpeedrunTimer = nullptr;
    Rml::Element* mSpeedrunRta = nullptr;
    Rml::Element* mSpeedrunIgt = nullptr;
    Rml::Element* mModsDisplay = nullptr;
    clock::time_point mCurrentToastStartTime;
    clock::time_point mMenuNotificationStartTime;
    clock::time_point mPipelineProgressStartTime;
    Uint64 mFpsLastUpdate = 0;
    uint32_t mPipelineBatchCreatedBase = 0;
    uint32_t mLastQueuedPipelines = 0;
    bool mPipelineProgressActive = false;
    // aleks2 (720p60 step 10b): since when nothing in the overlay is open (zero: something is). See update().
    clock::time_point mIdleSince{};
    // 720p60 step 12: what the passive overlay looks like (which of its elements are open, the counter's corner and
    // offset), since when, and the counter's label as last set: Aurora may reuse the RmlUi layer while none changes.
    std::string mPassiveShape;
    clock::time_point mPassiveShapeSince{};
    std::string mFpsLabel;
    uint64_t mModsNsAtLabel = 0;    // renut-lab: g_duskModsLiveNs at the last label
    uint64_t mFramesSinceLabel = 0;
    bool mFpsLabelChanged = false;
};

}  // namespace dusk::ui
