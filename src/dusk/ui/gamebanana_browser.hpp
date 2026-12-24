#pragma once
// aleks2 (gamebanana-mods): GameBanana's Dusklight mods, opened from the mod browser. The catalog's own windows
// (mod_browser.cpp) are not involved; only their styles are shared.

#include "dusk/gamebanana/gamebanana.hpp"
#include "window.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dusk::ui {

class GameBananaBrowser final : public Window {
public:
    GameBananaBrowser();
    ~GameBananaBrowser() override;

    void update() override;

private:
    enum class State { Loading, Ready, Error, Unavailable };
    enum class FocusTarget { None, Search, Category, Sort, Installed, Results, Retry };

    void build_content(Rml::Element* content);
    void begin_fetch(FocusTarget focusTarget);
    void update_image_hints(bool force);

    gamebanana::Query mQuery;
    bool mInstalledOnly = false;
    std::optional<gamebanana::Page> mPage;
    std::vector<gamebanana::Category> mCategories;
    borealis::Task<gamebanana::PageResult> mFetch;
    std::string mError;
    State mState = State::Loading;
    FocusTarget mFocusTarget = FocusTarget::Search;
    bool mRebuildRequested = false;

    std::uint64_t mImageOwner = 0;
    std::unordered_map<std::string, std::string> mCardImages;
    bool mHintsCovered = false;
    float mHintsScrollTop = -1.0f;
    float mHintsClientHeight = -1.0f;
};

}  // namespace dusk::ui
