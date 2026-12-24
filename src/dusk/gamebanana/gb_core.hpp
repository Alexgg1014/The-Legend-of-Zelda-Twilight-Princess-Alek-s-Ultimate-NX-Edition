// aleks2 (gamebanana-mods): the Dusklight mods hosted on GameBanana, for the in-game browser.
// Portable core (no Switch, no UI): the public API's replies, what a zip holds, resumable downloads with their MD5,
// and the record of what was installed. The archive code is the HD pack's (dusk/hd_pack/hd_pack_core.hpp).
// See docs/investigaciones/gamebanana-mods.md.
#pragma once

#include "dusk/hd_pack/hd_pack_core.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dusk::gamebanana {

inline constexpr std::uint64_t kGameId = 24774;
inline constexpr int kPageSize = 16;
// The game's package reader (miniz) does not open zip64, so a .dusk this big can never load.
inline constexpr std::uint64_t kMaxDuskBytes = (2ull << 30) - 1;

// --- API ----------------------------------------------------------------------------------------------------
enum class Sort { Updated, Newest, Downloads, Likes, Name };

struct Query {
    std::string search;          // in the mod's name
    std::uint64_t category = 0;  // 0: all
    Sort sort = Sort::Updated;
    int page = 1;
};

struct Picture {
    std::string url;
    std::uint32_t width = 0, height = 0;
};

enum class Format { Zip, SevenZip, Rar, Other };
Format file_format(std::string_view name);

struct File {
    std::uint64_t id = 0;
    std::string name;
    std::string description;
    std::string version;
    std::string md5;  // lower case, empty when not given
    std::uint64_t size = 0;
    std::int64_t added = 0;
    bool archived = false;  // an old version its author replaced
    bool flagged = false;   // GameBanana's own scan did not pass it
};

struct Mod {
    std::uint64_t id = 0;
    std::string name;
    std::string author;
    std::string category;
    std::string version;
    std::string summary;
    std::string pageUrl;
    std::int64_t added = 0, updated = 0;
    std::uint64_t downloads = 0, likes = 0;
    bool contentWarning = false;
    std::vector<Picture> pictures;
    std::vector<File> files;  // newest first; archived ones last
    bool filesKnown = false;  // the list page does not carry them; files_url() does
};

struct Page {
    std::vector<Mod> mods;
    std::uint64_t total = 0;
    int page = 1, pageCount = 1;
};

struct Category {
    std::uint64_t id = 0;
    std::string name;
};

struct Detail {
    Mod mod;
    std::vector<std::string> description;  // plain text, one paragraph each
};

std::string index_url(const Query& query);
std::string categories_url();
std::string detail_url(std::uint64_t modId);
// Name, author, picture, summary and files of up to 50 mods in one request.
std::string mods_url(const std::vector<std::uint64_t>& modIds);
std::string download_url(const File& file);  // the mod page's own link
std::string direct_url(const File& file);    // where that link leads

std::optional<Page> parse_index(std::string_view body, int page, std::string& error);
std::optional<std::vector<Category>> parse_categories(std::string_view body, std::string& error);
std::optional<Detail> parse_detail(std::string_view body, std::string& error);
std::optional<std::vector<Mod>> parse_mods(std::string_view body, std::string& error);

// The description's HTML as plain paragraphs: no tag, script or attribute survives.
std::vector<std::string> html_to_paragraphs(std::string_view html, std::size_t maxBytes = 6000);
// "2026-12-22" (UTC), empty for 0.
std::string date_text(std::int64_t unixSeconds);

// Whether a file can be installed from the game, or the reason to show.
enum class Support { Yes, OtherFormat, NoFiles };
Support mod_support(const std::vector<File>& files);
std::string_view support_text(Support support);
// Empty when the file can be tried, else why not.
std::string file_block_reason(const File& file);

// --- Will it work here? -------------------------------------------------------------------------------------
// What checking the files on a PC says, never a test on the console. compat_table.inc holds one line per file id,
// so an updated file, which GameBanana gives a new id, is Unknown until it is checked too.
enum class Compat { Unknown, Compatible, Incompatible };
struct CompatLabel {
    Compat state = Compat::Unknown;
    std::string reason;
    bool operator==(const CompatLabel&) const = default;
};
struct CompatEntry {
    std::uint64_t file = 0;
    Compat state = Compat::Unknown;
    const char* reason = "";
};
std::string_view compat_text(Compat state);
const std::vector<CompatEntry>& compat_table();
// `console`: what this console found out by itself, Unknown when it has not tried. That it could not use the file goes
// before the table; that it could counts only for a file the table does not have.
CompatLabel file_compat(const File& file, const CompatLabel& console = {},
    const std::vector<CompatEntry>& table = compat_table());
// The whole mod, from the labels of its current files: one that works is enough.
CompatLabel mod_compat(const std::vector<CompatLabel>& files);

// --- What an archive holds ----------------------------------------------------------------------------------
enum class Kind { Dusk, Textures, Unsupported };

struct TextureFolder {
    std::string path;                  // inside the archive, "" for its root
    std::vector<std::size_t> entries;  // indexes into ZipIndex::entries
    std::vector<std::string> names;    // texture names without extension, sorted
    std::uint64_t bytes = 0;           // unpacked
    bool selected = false;
};

struct Contents {
    Kind kind = Kind::Unsupported;
    std::string reason;                 // Unsupported: why, for the player
    bool wholeFileIsDusk = false;       // the archive itself has mod.json at its root
    std::vector<std::size_t> packages;  // Dusk: the .dusk entries
    std::vector<TextureFolder> folders;
    bool variants = false;              // two folders replace the same texture: the player chooses
    std::uint64_t unpackedBytes = 0;
};
Contents classify(const hd_pack::ZipIndex& index);
// The files of a .rar or .7z worth unpacking: what classify() would install.
bool installable_name(const std::string& path);
// Turns folder `i` on or off; turning it on turns off the ones that replace the same textures.
void toggle_folder(std::vector<TextureFolder>& folders, std::size_t i);

// A .dusk as far as choosing goes; the loader's own checks still decide when it installs.
struct Package {
    enum class Code { Assets, Switch, Linux, OtherPlatforms };
    std::filesystem::path path;
    std::string fileName;  // as the author named it
    std::string id, name, version;
    Code code = Code::Assets;
    std::string platforms;  // for OtherPlatforms: "windows-amd64, macos-arm64"
    bool usable() const { return code != Code::OtherPlatforms; }
};
bool inspect_package(const std::filesystem::path& path, Package& package, std::string& error);
// Drops the packages that cannot run here and, for one mod id, those a better build of the same version covers.
std::vector<Package> choose_packages(std::vector<Package> packages);

// --- Install ------------------------------------------------------------------------------------------------
struct InstalledFile {
    std::uint32_t crc = 0;
    std::uint64_t size = 0;
};
struct Record {
    std::uint64_t modId = 0, fileId = 0;
    std::string modName, author, pageUrl, fileName;
    std::int64_t added = 0;
    std::string duskId, duskVersion;             // a .dusk: it belongs to the mod loader from then on
    std::vector<std::string> folders;            // textures: the archive's folders chosen
    std::map<std::string, InstalledFile> files;  // textures: relative to texture_dir()
    bool textures() const { return duskId.empty(); }
};
struct Records {
    std::vector<Record> items;
    const Record* find_file(std::uint64_t fileId) const;
    std::vector<const Record*> of_mod(std::uint64_t modId) const;
    void put(Record record);  // replaces the one with the same file id, or the same .dusk id
    void erase(std::uint64_t fileId);
};
bool load_records(const std::filesystem::path& path, Records& records);
bool save_records(const std::filesystem::path& path, const Records& records);

struct UpdateHint {
    enum class State { Current, Update, Ambiguous };
    State state = State::Current;
    std::optional<File> file;  // Update
};
// Whether `files` (the mod's page today) replaces the installed file. Ambiguous: it is gone and several could be it.
UpdateHint find_update(const Record& record, const std::vector<File>& files, const Records& records);

struct Config {
    std::filesystem::path workDir;      // downloads and unpacked packages
    std::filesystem::path texturesDir;  // .../texture_replacements/!GameBanana (sorts before the other packs: the first one wins)
    std::size_t chunkBytes = 4u << 20;
    std::uint64_t spaceMargin = 128ull << 20;
    std::function<std::uint64_t(const std::filesystem::path&)> freeSpace;  // tests
};
std::filesystem::path part_path(const Config& config, const File& file);
// What a .rar or .7z is turned into: a plain zip with only what can be installed (gb_archive.hpp).
std::filesystem::path repacked_path(const Config& config, const File& file);
std::filesystem::path texture_dir(const Config& config, std::uint64_t modId, std::uint64_t fileId);

struct Prepared {
    bool ok = false;
    std::string error;
    bool unsupported = false;  // `error` is about the file itself: trying again will not help
    std::filesystem::path archive;
    hd_pack::ZipIndex index;
    Contents contents;
    std::vector<Package> packages;  // Dusk: what can be installed; more than one: the player chooses
};
// Looks inside the remote zip first (a few KB), then downloads it (resuming a cut one), checks its MD5, turns a .rar or
// .7z into a zip and, for .dusk, unpacks the packages to the work folder.
Prepared prepare(const Config& config, hd_pack::Net& net, const File& file, hd_pack::Progress& progress);

struct Outcome {
    bool ok = false;
    std::string error;
    Record record;
    std::uint32_t written = 0;
};
// Unpacks the selected folders of `prepared` into texture_dir(); all or nothing.
Outcome install_textures(const Config& config, const Mod& mod, const File& file, const Prepared& prepared,
                         hd_pack::Progress& progress);
// Deletes the files the record lists and the folders that leaves empty; nothing else.
bool remove_textures(const Config& config, const Record& record);
// Deletes the archive and the unpacked packages of a file (a finished or abandoned install).
void discard_download(const Config& config, const File& file);

std::string md5_file(const std::filesystem::path& path, const std::function<bool()>& canceled = {});
std::string md5_text(std::string_view data);

}  // namespace dusk::gamebanana
