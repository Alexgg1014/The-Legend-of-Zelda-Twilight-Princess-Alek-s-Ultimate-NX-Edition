#include "gamebanana_browser.hpp"

#include "bool_button.hpp"
#include "button.hpp"
#include "dropdown_button.hpp"
#include "fmt/format.h"
#include "format.hpp"
#include "icon_button.hpp"
#include "modal.hpp"
#include "nav_group.hpp"
#include "remote_texture_provider.hpp"
#include "string_button.hpp"
#include "ui.hpp"

#include <SDL3/SDL_misc.h>
#include <borealis/http.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>

namespace dusk::ui {
namespace {

namespace gb = gamebanana;

constexpr std::uint64_t kHdPackMod = 722358;  // Storm's pack has its own installer, pinned in the mod browser

struct SortOption {
    gb::Sort value;
    const char* label;
};
constexpr std::array gbSortOptions{
    SortOption{gb::Sort::Updated, "Recently updated"},
    SortOption{gb::Sort::Newest, "Newest"},
    SortOption{gb::Sort::Downloads, "Most downloaded"},
    SortOption{gb::Sort::Likes, "Most liked"},
    SortOption{gb::Sort::Name, "Name"},
};

void set_button_content(Button& button, std::string_view icon, const Rml::String& label) {
    clear_children(button.root());
    button.root()->SetClass("with-icon", true);
    append_text(append(button.root(), "icon"), material_icon(icon));
    append_text_element(button.root(), "span", label);
}

void append_status(Rml::Element* parent, const Rml::String& title, const Rml::String& message) {
    append_text_element(parent, "h2", title);
    append_text_element(parent, "p", message);
}

std::string set_picture(Rml::Element* element, const gb::Picture& picture) {
    const std::string key = escape(remote_image_source(picture.url, picture.width, picture.height, 530));
    element->SetProperty("decorator", fmt::format(R"(image-effects("{}" cover))", key));
    element->SetClass("has-image", true);
    return key;
}

struct ModStatus {
    std::string text;
    bool installed = false;
    bool update = false;
};

ModStatus mod_status(const gb::Mod& mod) {
    bool installed = false;
    for (const gb::Record* record : gb::records().of_mod(mod.id)) {
        if (!gb::installed(*record).installed) {
            continue;
        }
        installed = true;
        if (mod.filesKnown &&
            gb::find_update(*record, mod.files, gb::records()).state != gb::UpdateHint::State::Current)
        {
            return {"Update available", true, true};
        }
    }
    if (installed) {
        return {"Installed", true, false};
    }
    return {};  // whether it can be installed is the label's to say
}

// "Compatible" and why: from the file's id, or from what this console said of it. The HD pack has its own installer.
gb::CompatLabel compat_of(const gb::File& file) {
    return gb::file_compat(file, gb::console_compat(file.id));
}
gb::CompatLabel compat_of(const gb::Mod& mod) {
    std::vector<gb::CompatLabel> labels;
    for (const gb::File& file : mod.files) {
        if (!file.archived) {
            labels.push_back(compat_of(file));
        }
    }
    return gb::mod_compat(labels);
}
bool has_compat(const gb::Mod& mod) {
    return mod.filesKnown && mod.id != kHdPackMod;
}
void show_compat(Rml::Element* element, const gb::CompatLabel& label) {
    set_text_content(element, label.reason.empty() ? std::string{gb::compat_text(label.state)} :
                                                    fmt::format("{} · {}", gb::compat_text(label.state), label.reason));
    element->SetClass("compatible", label.state == gb::Compat::Compatible);
    element->SetClass("incompatible", label.state == gb::Compat::Incompatible);
}

class GameBananaCard final : public Button {
public:
    GameBananaCard(Rml::Element* parent, const gb::Mod& mod, std::function<void()> onOpen)
        : Button{parent, Props{}}, mMod{mod} {
        mRoot->SetClass("catalog-card", true);
        mRoot->SetAttribute("mod-id", std::to_string(mod.id));
        mArt = append(mRoot, "catalog-card-art");
        auto* image = append(mArt, "catalog-card-art-image");
        auto* placeholder = append(mArt, "catalog-card-art-placeholder");
        append_text(
            append(placeholder, "icon"), material_icon(mod.contentWarning ? "warning" : "image_not_supported"));
        if (!mod.contentWarning && !mod.pictures.empty()) {
            mImage = set_picture(image, mod.pictures.front());
        } else {
            mArt->SetClass("image-failed", true);
        }
        auto* body = append(mRoot, "catalog-card-body");
        append_text_element(body, "small", relative_date(gb::date_text(mod.updated)));
        auto* identity = append(body, "section");
        append_text_element(identity, "b", mod.category.empty() ? "Mod" : mod.category);
        append_text_element(identity, "h2", mod.name);
        append_text_element(identity, "small", fmt::format("by {}", mod.author));
        append_text_element(body, "p",
            mod.contentWarning ? std::string{"GameBanana marks this mod with a content warning."} :
                                 snippet(mod.summary, 126));
        auto* meta = append(body, "footer");
        auto* stat = append(meta, "stat");
        append_text(append(stat, "icon"), material_icon(mod.filesKnown ? "download" : "favorite"));
        append_text_element(stat, "span", format_count(mod.filesKnown ? mod.downloads : mod.likes));
        mStatus = append(meta, "small");
        mStatus->SetClass("size", true);
        if (has_compat(mod)) {
            mCompat = append(body, "gamebanana-compat");
        }
        on_pressed(std::move(onOpen));
        update();
    }

    void update() override {
        // What is installed changes a few times in a session: look again only then.
        const bool busy = gb::busy();
        const std::size_t records = gb::records().items.size();
        if (!mDrawn || busy != mBusy || records != mRecords) {
            mDrawn = true;
            mBusy = busy;
            mRecords = records;
            const auto status = mod_status(mMod);
            set_text_content(mStatus, status.text);
            if (mCompat != nullptr) {
                show_compat(mCompat, compat_of(mMod));
            }
            mStatus->SetClass("installed", status.installed && !status.update);
            mStatus->SetClass("update-available", status.update);
        }
        if (!mImage.empty()) {
            if (const bool failed = remote_image_failed(mImage); failed != mFailed) {
                mFailed = failed;
                mArt->SetClass("image-failed", failed);
            }
        }
        Button::update();
    }

    const std::string& image() const { return mImage; }

private:
    gb::Mod mMod;
    Rml::Element* mArt = nullptr;
    Rml::Element* mStatus = nullptr;
    Rml::Element* mCompat = nullptr;
    std::string mImage;
    bool mDrawn = false;
    bool mBusy = false;
    bool mFailed = false;
    std::size_t mRecords = 0;
};

// Which .dusk of several, or which folders of a texture pack.
class GameBananaChoice final : public Window {
public:
    explicit GameBananaChoice(gb::Job job)
        : Window{Props{.tabBar = false, .styleSheets = {"res/rml/mod_browser.rcss"}}}, mJob{std::move(job)} {
        mRoot->SetClass("mod-browser-detail", true);
        set_content([this](Rml::Element* content) { build_content(content); });
    }
    ~GameBananaChoice() override {
        // Closed without choosing: the other mods can be installed again; the download stays for the next try.
        if (still_ours()) {
            gb::dismiss();
        }
    }

    void update() override {
        if (!mClosing && !still_ours()) {
            mClosing = true;
            pop();
        }
        Window::update();
    }

private:
    bool still_ours() const {
        const auto job = gb::job();
        return job.state == gb::Job::State::Choosing && job.fileId == mJob.fileId;
    }

    void build_content(Rml::Element* content) {
        auto* body = append(append(content, "detail-scroll"), "gamebanana-choice");
        append_text_element(body, "h1", mJob.folders.empty() ? "Choose what to install" : "Choose the textures");
        append_text_element(body, "p", mJob.note);
        auto& list = add_child<NavGroup>(append(body, "gamebanana-choices"),
            NavGroup::Props{
                .layout = NavGroup::Layout::Vertical,
                .horizontalBoundary = NavGroup::Boundary::Stop,
                .verticalBoundary = NavGroup::Boundary::Stop,
            });
        for (std::size_t i = 0; i < mJob.packages.size(); ++i) {
            const auto& package = mJob.packages[i];
            auto& button = list.add_item<Button>(Button::Props{});
            set_button_content(button, "file_download",
                fmt::format("{} {} ({})", package.name, package.version, package.fileName));
            button.on_pressed([i] { gb::choose_package(i); });
        }
        for (std::size_t i = 0; i < mJob.folders.size(); ++i) {
            const auto& folder = mJob.folders[i];
            const auto selected = [i] {
                const auto now = gb::job();
                return i < now.folders.size() && now.folders[i].selected;
            };
            list.add_item<BoolButton>(BoolButton::Props{
                .key = fmt::format("{} ({} textures, {})", folder.path.empty() ? "Main folder" : folder.path,
                    folder.entries.size(), format_bytes(folder.bytes)),
                .getValue = selected,
                .setValue =
                    [i, selected](bool value) {
                        if (selected() != value) {
                            gb::toggle_choice(i);
                        }
                    },
            });
        }
        if (!mJob.folders.empty()) {
            auto& install = list.add_item<ControlledButton>(ControlledButton::Props{
                .text = "Install selected",
                .isDisabled =
                    [] {
                        const auto now = gb::job();
                        return std::ranges::none_of(now.folders, &gb::TextureFolder::selected);
                    },
            });
            install.root()->SetClass("primary", true);
            install.on_pressed([] { gb::confirm_folders(); });
        }
        list.add_item<Button>("Do not install").on_pressed([] { gb::dismiss(); });
        list.focus();
    }

    gb::Job mJob;
    bool mClosing = false;
};

class GbScrollAnchor final : public Component {
public:
    using Component::Component;
};

class GameBananaDetail final : public Window {
public:
    explicit GameBananaDetail(gb::Mod mod)
        : Window{Props{.tabBar = false, .styleSheets = {"res/rml/mod_browser.rcss"}}}, mSummary{std::move(mod)} {
        mRoot->SetClass("mod-browser-detail", true);
        set_content([this](Rml::Element* content) { build_content(content); });
        begin_fetch();
    }

    void update() override;

    void open_choice() { push(std::make_unique<GameBananaChoice>(gb::job())); }

private:
    void begin_fetch() {
        mDetail.reset();
        mError.clear();
        mFetch = gb::fetch_detail(mSummary.id);
        mRebuildRequested = true;
    }
    void build_content(Rml::Element* content);
    void build_detail(NavGroup& page, const gb::Detail& detail);
    void build_files(NavGroup& page, Rml::Element* section, const gb::Mod& mod);
    void add_uninstall(NavGroup& buttons, const gb::Record& record);

    gb::Mod mSummary;
    std::optional<gb::Detail> mDetail;
    borealis::Task<gb::DetailResult> mFetch;
    std::string mError;
    std::uint64_t mOfferedChoice = 0;
    std::string mRecordsShown;
    bool mRebuildRequested = false;
};

constexpr NavGroup::Props bubbling(NavGroup::Layout layout) {
    return NavGroup::Props{
        .layout = layout,
        .horizontalBoundary = NavGroup::Boundary::Bubble,
        .verticalBoundary = NavGroup::Boundary::Bubble,
    };
}

// One file of the page: the button that installs, updates or stops it, and the line that says how it goes.
class FileButton final : public Button {
public:
    FileButton(Rml::Element* parent, GameBananaDetail& window, const gb::Mod& mod, const gb::File& file,
        std::uint64_t replaces, Rml::Element* note, Rml::Element* compat)
        : Button{parent, Props{}}, mWindow{window}, mMod{mod}, mFile{file}, mReplaces{replaces}, mNote{note},
          mCompat{compat} {
        mRoot->SetClass("compact", true);
        mBlocked = mod.id == kHdPackMod ? "Install it from the Dusklight HD card at the top of the mod browser." :
                                          gb::file_block_reason(file);
        on_pressed([this] { press(); });
        update();
    }

    void update() override {
        using State = gb::Job::State;
        const auto job = gb::job();
        const bool mine = job.fileId == mFile.id;
        const bool failed = mine && job.state == State::Failed;
        if (mCompat != nullptr) {
            if (auto found = gb::console_compat(mFile.id); !mCompatShown || found != mConsole) {
                mCompatShown = true;
                mConsole = std::move(found);
                show_compat(mCompat, compat_of(mFile));
            }
        }
        const gb::Record* record = gb::records().find_file(mFile.id);
        std::string label = "Install";
        std::string icon = "file_download";
        std::string note;
        bool disabled = false;
        mAction = Action::Install;
        if (!mBlocked.empty() || (failed && job.unsupported)) {
            label = "Not available";
            icon = "block";
            note = !mBlocked.empty() ? mBlocked : job.status;
            disabled = true;
        } else if (mine && job.state == State::Working) {
            mAction = Action::Stop;
            label = "Stop";
            icon = "stop";
            note = job.status;
        } else if (mine && job.state == State::Installing) {
            label = "Installing";
            icon = "schedule";
            disabled = true;
        } else if (mine && job.state == State::Choosing) {
            mAction = Action::Choose;
            label = "Choose";
            icon = "notes";
        } else {
            if (record != nullptr) {
                const auto now = gb::installed(*record);
                label = "Reinstall";
                icon = "refresh";
                note = now.restart        ? std::string{"Installed. Restart the game to finish."} :
                       !now.enabled       ? std::string{"Installed, but off in the mod manager."} :
                       record->textures() ? std::string{"Installed."} :
                                            fmt::format("Installed (v{}).", now.version);
            } else if (mReplaces != 0) {
                label = "Update";
            }
            if (failed) {
                label = "Retry";
                icon = "refresh";
                note = job.status;
            } else if (gb::busy()) {
                disabled = true;
                if (note.empty()) {
                    note = job.state == State::Choosing ?
                               fmt::format("{} is waiting for a choice, on its page.", job.modName) :
                               fmt::format("Waiting for {}.", job.modName);
                }
            }
        }
        if (label != mLabel) {
            set_button_content(*this, icon, label);
            mLabel = label;
        }
        if (note != mNoteText) {
            set_text_content(mNote, note);
            mNoteText = note;
        }
        mNote->SetClass("failed", failed);
        mRoot->SetClass("primary", mAction == Action::Install && !disabled && record == nullptr);
        set_disabled(disabled);
        Button::update();
    }

private:
    enum class Action { Install, Stop, Choose };

    void press() {
        update();
        switch (mAction) {
        case Action::Install:
            gb::start(mMod, mFile, mReplaces);
            break;
        case Action::Stop:
            gb::stop();
            break;
        case Action::Choose:
            mWindow.open_choice();
            break;
        }
    }

    GameBananaDetail& mWindow;
    gb::Mod mMod;
    gb::File mFile;
    std::uint64_t mReplaces = 0;
    Rml::Element* mNote = nullptr;
    Rml::Element* mCompat = nullptr;
    bool mCompatShown = false;
    gb::CompatLabel mConsole;
    std::string mBlocked;
    std::string mLabel;
    std::string mNoteText;
    Action mAction = Action::Install;
};

// Which files of the mod are installed: when it changes, the other rows of the page change too.
std::string installed_files(std::uint64_t modId) {
    std::string out;
    for (const auto* record : gb::records().of_mod(modId)) {
        out += fmt::format("{},", record->fileId);
    }
    return out;
}

void GameBananaDetail::update() {
    if (mFetch && mFetch.ready()) {
        try {
            if (auto result = mFetch.try_take()) {
                mDetail = std::move(result->detail);
                mError = result->error;
            }
        } catch (const std::exception& exception) {
            mError = fmt::format("The request failed: {}", exception.what());
        }
        if (mDetail) {
            // Only the list has these two.
            mDetail->mod.contentWarning = mDetail->mod.contentWarning || mSummary.contentWarning;
            if (!mSummary.category.empty()) {
                mDetail->mod.category = mSummary.category;
            }
        } else if (mError.empty()) {
            mError = "The request failed.";
        }
        mFetch = {};
        mRebuildRequested = true;
    }
    if (mDetail && installed_files(mSummary.id) != mRecordsShown) {
        mRebuildRequested = true;
    }
    if (mRebuildRequested) {
        mRebuildRequested = false;
        auto* scroll = mContentRoot->QuerySelector("detail-scroll");
        const float top = scroll != nullptr ? scroll->GetScrollTop() : 0.0f;
        rebuild_content();
        if (top > 0.0f) {
            mDocument->UpdateDocument();
            if (auto* restored = mContentRoot->QuerySelector("detail-scroll")) {
                restored->SetScrollTop(top);
            }
        }
    }
    const auto job = gb::job();
    if (job.state != gb::Job::State::Choosing) {
        mOfferedChoice = 0;
    } else if (job.modId == mSummary.id && mOfferedChoice != job.fileId && top_document() == this) {
        mOfferedChoice = job.fileId;
        open_choice();
    }
    Window::update();
}

void GameBananaDetail::build_content(Rml::Element* content) {
    mRecordsShown = installed_files(mSummary.id);
    mRoot->SetClass(
        "image-header", mDetail && !mDetail->mod.pictures.empty() && !mDetail->mod.contentWarning);
    if (mDetail) {
        auto& page = add_child<NavGroup>(append(content, "detail-scroll"),
            NavGroup::Props{
                .layout = NavGroup::Layout::Vertical,
                .horizontalBoundary = NavGroup::Boundary::Stop,
                .verticalBoundary = NavGroup::Boundary::Stop,
            });
        build_detail(page, *mDetail);
        page.focus();
        return;
    }
    auto* status = append(content, "catalog-detail-status");
    if (mError.empty()) {
        append_status(status, fmt::format("Loading {}", mSummary.name), "Asking GameBanana...");
        return;
    }
    append_status(status, fmt::format("Could not load {}", mSummary.name), mError);
    auto& retry = add_child<NavGroup>(append(status, "catalog-retry-actions"), NavGroup::Props{});
    retry.add_item<Button>("Retry").on_pressed([this] { begin_fetch(); });
    retry.focus();
}

void GameBananaDetail::add_uninstall(NavGroup& buttons, const gb::Record& record) {
    auto& remove = buttons.add_item<ControlledButton>(ControlledButton::Props{
        .text = "Uninstall",
        .isDisabled = [] { return gb::busy(); },
    });
    remove.root()->SetClass("compact", true);
    remove.on_pressed([this, id = record.fileId, name = record.fileName] {
        push(std::make_unique<Modal>(Modal::Props{
            .title = "Uninstall?",
            .bodyText = fmt::format("What {} installed will be removed from the card.", name),
            .actions =
                {
                    ModalAction{"Cancel", [](Modal& modal) { modal.pop(); }, {}},
                    ModalAction{"Uninstall",
                        [id](Modal& modal) {
                            gb::uninstall(id);
                            modal.pop();
                        },
                        {}},
                },
            .variant = "danger",
            .icon = "warning",
        }));
    });
}

void GameBananaDetail::build_files(NavGroup& page, Rml::Element* section, const gb::Mod& mod) {
    append_text_element(section, "h2", "Files");
    const auto support = gb::mod_support(mod.files);
    if (support == gb::Support::NoFiles) {
        append_text_element(section, "p", "This page has no files to install.");
    } else if (support != gb::Support::Yes) {
        append_text_element(section, "p",
            "The game can only install .zip, .rar and .7z files, and this mod is not published as one. Get it on a PC, from its page.");
    }
    if (has_compat(mod)) {
        append_text_element(section, "gamebanana-hint",
            "The labels come from checking the files on a PC. Compatible does not mean tested on a Switch.");
    }

    const auto& records = gb::records();
    const auto installedFrom = records.of_mod(mod.id);
    const auto add_row = [&](const std::string& name, const std::string& about, const std::string& description)
        -> std::pair<NavGroup&, Rml::Element*> {
        auto* box = append(section, "gamebanana-file");
        auto* text = append(box, "gamebanana-file-text");
        append_text_element(text, "b", name);
        append_text_element(text, "small", about);
        if (!description.empty()) {
            append_text_element(text, "p", description);
        }
        auto* note = append(text, "gamebanana-file-note");
        return {page.add_existing_item<NavGroup>(
                    append(box, "gamebanana-file-actions"), bubbling(NavGroup::Layout::Horizontal)),
            note};
    };

    bool ambiguous = false;
    for (const gb::File& file : mod.files) {
        const gb::Record* own = records.find_file(file.id);
        if (file.archived && own == nullptr) {
            continue;
        }
        std::uint64_t replaces = 0;
        for (const gb::Record* record : installedFrom) {
            const auto hint = gb::find_update(*record, mod.files, records);
            ambiguous |= hint.state == gb::UpdateHint::State::Ambiguous;
            if (hint.file && hint.file->id == file.id) {
                replaces = record->fileId;
            }
        }
        auto about = fmt::format("{} · {}", format_bytes(file.size), gb::date_text(file.added));
        if (!file.version.empty()) {
            about += fmt::format(" · v{}", file.version);
        }
        if (file.archived) {
            about += " · old version";
        }
        auto [buttons, note] = add_row(file.name, about, file.description);
        auto* compat = has_compat(mod) ? append(note->GetParentNode(), "gamebanana-compat") : nullptr;
        buttons.add_item<FileButton>(*this, mod, file, replaces, note, compat);
        if (own != nullptr) {
            add_uninstall(buttons, *own);
        }
    }
    // Installed from a file the page no longer has.
    for (const gb::Record* record : installedFrom) {
        if (std::ranges::find(mod.files, record->fileId, &gb::File::id) == mod.files.end()) {
            auto [buttons, note] = add_row(record->fileName, "Installed · no longer on the page", {});
            add_uninstall(buttons, *record);
        }
    }
    if (ambiguous) {
        append_text_element(section, "p",
            "The author replaced the file you installed with several others. Uninstall it and choose one of these.");
    }
}

void GameBananaDetail::build_detail(NavGroup& page, const gb::Detail& detail) {
    const gb::Mod& mod = detail.mod;
    auto* hero = append(page.root(), "catalog-detail-hero");
    auto* heroImage = append(hero, "catalog-detail-hero-image");
    if (!mod.pictures.empty() && !mod.contentWarning) {
        set_picture(heroImage, mod.pictures.front());
    }
    auto& actions = page.add_existing_item<NavGroup>(
        append(hero, "catalog-detail-actions"), bubbling(NavGroup::Layout::Horizontal));
    auto& back = actions.add_item<Button>("Back");
    set_button_content(back, "arrow_back", "Back");
    back.on_pressed([this] { pop(); });
    auto& open = actions.add_item<Button>("Open mod page");
    set_button_content(open, "open_in_new", "Open mod page");
    open.on_pressed([url = mod.pageUrl] { SDL_OpenURL(url.c_str()); });
    for (auto* button : {back.root(), open.root()}) {
        button->SetClass("compact", true);
        button->SetClass("overlay", true);
    }
    auto* heading = append(append(hero, "catalog-detail-identity"), "header");
    append_text_element(heading, "b", mod.category.empty() ? "GameBanana" : mod.category);
    auto* title = append(heading, "h1");
    append_text(title, mod.name);
    if (!mod.version.empty()) {
        append_text_element(title, "small", mod.version);
    }
    append_text_element(heading, "p", fmt::format("by {}", mod.author));
    append_text_element(heading, "small", mod.pageUrl);

    auto* body = append(page.root(), "catalog-detail-body");
    auto* main = append(body, "main");
    if (mod.contentWarning) {
        append_text_element(append(main, "section"), "p",
            "GameBanana marks this mod with a content warning, so its picture is not shown here.");
    }
    build_files(page, append(main, "section"), mod);

    auto* description = append(main, "section");
    append_text_element(description, "h2", "Description");
    if (detail.description.empty()) {
        append_text_element(append(description, "catalog-fragment"), "p",
            mod.summary.empty() ? "No description provided." : mod.summary);
    }
    // A few paragraphs per stop, so a long description can be scrolled with the pad.
    constexpr std::size_t kPerStop = 4;
    for (std::size_t i = 0; i < detail.description.size(); i += kPerStop) {
        auto* part = append(description, "section");
        part->SetClass("catalog-scroll-anchor", true);
        page.add_existing_item<GbScrollAnchor>(part);
        auto* fragment = append(part, "catalog-fragment");
        for (std::size_t j = i; j < std::min(i + kPerStop, detail.description.size()); ++j) {
            append_text_element(fragment, "p", detail.description[j]);
        }
    }

    auto* list = append(append(body, "aside"), "dl");
    const auto field = [&](const char* label, const std::string& value) {
        if (!value.empty()) {
            append_text_element(list, "dt", label);
            append_text_element(list, "dd", value);
        }
    };
    field("Author", mod.author);
    field("Updated", gb::date_text(mod.updated));
    field("Published", gb::date_text(mod.added));
    field("Downloads", format_count(mod.downloads));
    field("Likes", format_count(mod.likes));
    field("Source", "GameBanana");
}

}  // namespace

GameBananaBrowser::GameBananaBrowser()
    : Window{Props{.tabBar = false, .styleSheets = {"res/rml/mod_browser.rcss"}}} {
    mRoot->SetClass("mod-browser", true);
    mImageOwner = new_remote_image_owner();
    set_content([this](Rml::Element* content) { build_content(content); });
    begin_fetch(FocusTarget::Search);
}

GameBananaBrowser::~GameBananaBrowser() {
    clear_remote_image_hints(mImageOwner);
}

void GameBananaBrowser::begin_fetch(FocusTarget focusTarget) {
    mFocusTarget = focusTarget;
    mError.clear();
    mRebuildRequested = true;
    if (!borealis::http::available()) {
        mState = State::Unavailable;
        return;
    }
    mState = State::Loading;
    mFetch = mInstalledOnly ? gb::fetch_installed() : gb::fetch_page(mQuery);
}

void GameBananaBrowser::update() {
    if (mFetch && mFetch.ready()) {
        gb::PageResult result;
        try {
            if (auto taken = mFetch.try_take()) {
                result = std::move(*taken);
            }
        } catch (const std::exception& exception) {
            result.error = fmt::format("The request failed: {}", exception.what());
        }
        mFetch = {};
        if (!result.categories.empty()) {
            mCategories = std::move(result.categories);
        }
        if (result.page) {
            mPage = std::move(result.page);
            mState = State::Ready;
            if (mFocusTarget == FocusTarget::Retry) {
                mFocusTarget = FocusTarget::Results;
            }
        } else {
            mState = State::Error;
            mError = result.error.empty() ? "The request failed." : std::move(result.error);
        }
        mRebuildRequested = true;
    }
    const bool rebuilt = mRebuildRequested;
    if (mRebuildRequested) {
        mRebuildRequested = false;
        rebuild_content();
        if (mState == State::Ready) {
            mDocument->UpdateDocument();
        }
    }
    update_image_hints(rebuilt);
    Window::update();
}

// As ModBrowser's: what is on screen first, then one row past it, nothing further down until it is near.
void GameBananaBrowser::update_image_hints(bool force) {
    auto* viewport = mContentRoot->QuerySelector("catalog-viewport");
    const bool covered = top_document() != this;
    const float scrollTop = viewport != nullptr ? viewport->GetScrollTop() : 0.0f;
    const float clientHeight = viewport != nullptr ? viewport->GetClientHeight() : 0.0f;
    if (!force && covered == mHintsCovered && scrollTop == mHintsScrollTop && clientHeight == mHintsClientHeight) {
        return;
    }
    mHintsCovered = covered;
    mHintsScrollTop = scrollTop;
    mHintsClientHeight = clientHeight;
    std::vector<std::pair<std::string, remote_image::Priority>> hints;
    if (viewport != nullptr) {
        const float viewTop = viewport->GetAbsoluteOffset(Rml::BoxArea::Border).y;
        Rml::ElementList cards;
        viewport->QuerySelectorAll(cards, ".catalog-card");
        for (auto* card : cards) {
            const auto image = mCardImages.find(card->GetAttribute<Rml::String>("mod-id", ""));
            if (image == mCardImages.end()) {
                continue;
            }
            const float top = card->GetAbsoluteOffset(Rml::BoxArea::Border).y;
            const float height = card->GetBox().GetSize(Rml::BoxArea::Border).y;
            const auto within = [&](float margin) {
                return top < viewTop + clientHeight + margin && top + height > viewTop - margin;
            };
            auto priority = remote_image::Priority::Deferred;
            if (!covered && within(0.0f)) {
                priority = remote_image::Priority::Visible;
            } else if (!covered && within(height)) {
                priority = remote_image::Priority::Ahead;
            }
            hints.emplace_back(image->second, priority);
        }
    }
    set_remote_image_hints(mImageOwner, hints);
}

void GameBananaBrowser::build_content(Rml::Element* content) {
    mCardImages.clear();
    constexpr NavGroup::Props column{
        .layout = NavGroup::Layout::Vertical,
        .horizontalBoundary = NavGroup::Boundary::Bubble,
        .verticalBoundary = NavGroup::Boundary::Stop,
    };
    auto* filtersRoot = append(content, "catalog-filters");
    auto& filters = add_child<NavGroup>(filtersRoot, column);
    append_text(append(filtersRoot, "h1"), "GameBanana");
    auto& search = filters.add_item<StringButton>(StringButton::Props{
        .key = "Search",
        .getValue = [this] { return mQuery.search; },
        .setValue =
            [this](Rml::String value) {
                if (mQuery.search != value) {
                    mQuery.search = std::move(value);
                    mQuery.page = 1;
                    mInstalledOnly = false;
                    begin_fetch(FocusTarget::Search);
                }
            },
        .maxLength = 60,
    });
    std::vector<DropdownButton::Option> categoryOptions{{"All"}};
    for (const auto& category : mCategories) {
        categoryOptions.push_back({category.name});
    }
    auto& category = filters.add_item<DropdownButton>(DropdownButton::Props{
        .key = "Category",
        .options = std::move(categoryOptions),
        .getValue =
            [this] {
                const auto iter = std::ranges::find(mCategories, mQuery.category, &gb::Category::id);
                return iter == mCategories.end() ? 0 : static_cast<int>(iter - mCategories.begin()) + 1;
            },
        .setValue =
            [this](int index) {
                mQuery.category = index <= 0 ? 0 : mCategories[index - 1].id;
                mQuery.page = 1;
                begin_fetch(FocusTarget::Category);
            },
        .isDisabled = [this] { return mCategories.empty() || mInstalledOnly; },
    });
    std::vector<DropdownButton::Option> sortLabels;
    for (const auto& option : gbSortOptions) {
        sortLabels.push_back({Rml::String{option.label}});
    }
    auto& sort = filters.add_item<DropdownButton>(DropdownButton::Props{
        .key = "Sort by",
        .options = std::move(sortLabels),
        .getValue =
            [this] {
                const auto iter = std::ranges::find(gbSortOptions, mQuery.sort, &SortOption::value);
                return static_cast<int>(iter - gbSortOptions.begin());
            },
        .setValue =
            [this](int index) {
                mQuery.sort = gbSortOptions[index].value;
                mQuery.page = 1;
                begin_fetch(FocusTarget::Sort);
            },
        .isDisabled = [this] { return mInstalledOnly; },
    });
    auto& installedOnly = filters.add_item<BoolButton>(BoolButton::Props{
        .key = "Installed only",
        .getValue = [this] { return mInstalledOnly; },
        .setValue =
            [this](bool value) {
                if (mInstalledOnly != value) {
                    mInstalledOnly = value;
                    mQuery.page = 1;
                    begin_fetch(FocusTarget::Installed);
                }
            },
    });
    for (auto* control : {search.root(), category.root(), sort.root(), installedOnly.root()}) {
        control->SetClass("compact", true);
    }
    append_text_element(filtersRoot, "gamebanana-hint",
        "Mods by their authors, from gamebanana.com. The game can install .zip, .rar and .7z files.");

    auto* resultsRoot = append(content, "catalog-results");
    auto& results = add_child<NavGroup>(resultsRoot, column);
    auto* heading = append(resultsRoot, "header");
    append_text_element(heading, "h1", mInstalledOnly ? "Installed" : "All mods");
    append_text_element(heading, "small",
        mPage && mState == State::Ready ? fmt::format("{} mods", mPage->total) : std::string{});
    auto* viewport = append(resultsRoot, "catalog-viewport");
    Component* resultFocus = nullptr;
    Component* retryFocus = nullptr;
    if (mState == State::Ready && mPage && !mPage->mods.empty()) {
        auto& grid = results.add_existing_item<NavGroup>(append(viewport, "catalog-grid"),
            NavGroup::Props{
                .layout = NavGroup::Layout::Grid,
                .columns = 2,
                .horizontalBoundary = NavGroup::Boundary::Bubble,
                .verticalBoundary = NavGroup::Boundary::Bubble,
            });
        for (const auto& mod : mPage->mods) {
            auto& card = grid.add_item<GameBananaCard>(
                mod, [this, mod] { push(std::make_unique<GameBananaDetail>(mod)); });
            if (!card.image().empty()) {
                mCardImages[std::to_string(mod.id)] = card.image();
            }
            if (resultFocus == nullptr) {
                resultFocus = &card;
            }
        }
        if (mPage->pageCount > 1) {
            auto* paginationRoot = append(resultsRoot, "catalog-pagination");
            auto& pagination = results.add_existing_item<NavGroup>(paginationRoot,
                NavGroup::Props{
                    .layout = NavGroup::Layout::Horizontal,
                    .horizontalBoundary = NavGroup::Boundary::Stop,
                    .verticalBoundary = NavGroup::Boundary::Bubble,
                });
            auto& previous = pagination.add_item<ControlledButton>(ControlledButton::Props{
                .text = "Previous",
                .isDisabled = [this] { return mQuery.page <= 1; },
            });
            previous.on_pressed([this] {
                if (mQuery.page > 1) {
                    --mQuery.page;
                    begin_fetch(FocusTarget::Results);
                }
            });
            append_text_element(paginationRoot, "catalog-pagination-label",
                fmt::format("Page {} of {}", mPage->page, mPage->pageCount));
            auto& next = pagination.add_item<ControlledButton>(ControlledButton::Props{
                .text = "Next",
                .isDisabled = [this] { return !mPage || mQuery.page >= mPage->pageCount; },
            });
            next.on_pressed([this] {
                if (mPage && mQuery.page < mPage->pageCount) {
                    ++mQuery.page;
                    begin_fetch(FocusTarget::Results);
                }
            });
            for (auto* button : {previous.root(), next.root()}) {
                button->SetClass("compact", true);
            }
        }
    } else {
        auto* status = append(viewport, "catalog-results-status");
        switch (mState) {
        case State::Loading:
            append_status(status, "Loading", "Asking GameBanana...");
            break;
        case State::Unavailable:
            append_status(status, "GameBanana unavailable", "This build has no network access.");
            break;
        case State::Error: {
            append_status(status, "Could not load GameBanana's mods", mError);
            auto& retryGroup =
                results.add_existing_item<NavGroup>(append(status, "catalog-retry-actions"), NavGroup::Props{});
            auto& retry = retryGroup.add_item<Button>("Retry");
            retry.on_pressed([this] { begin_fetch(FocusTarget::Retry); });
            retryFocus = &retry;
            break;
        }
        case State::Ready:
            append_status(status, "No mods found",
                mInstalledOnly ? "Nothing from GameBanana is installed yet." : "Try another search or category.");
            break;
        }
    }

    Component* focus = nullptr;
    switch (mFocusTarget) {
    case FocusTarget::Search:
        focus = &search;
        break;
    case FocusTarget::Category:
        focus = &category;
        break;
    case FocusTarget::Sort:
        focus = &sort;
        break;
    case FocusTarget::Installed:
        focus = &installedOnly;
        break;
    case FocusTarget::Results:
        focus = resultFocus != nullptr ? resultFocus : retryFocus;
        break;
    case FocusTarget::Retry:
        focus = retryFocus;
        break;
    case FocusTarget::None:
        break;
    }
    if (mState != State::Loading) {
        mFocusTarget = FocusTarget::None;
    }
    if (focus != nullptr) {
        focus->focus();
    }
}

}  // namespace dusk::ui
