// aleks2 (gamebanana-mods): see gb_core.hpp and docs/investigaciones/gamebanana-mods.md.
#include "dusk/gamebanana/gb_core.hpp"

#include "dusk/gamebanana/gb_archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <system_error>

namespace dusk::gamebanana {
namespace fs = std::filesystem;
using hd_pack::ExtractJob;
using hd_pack::ExtractOptions;
using hd_pack::Net;
using hd_pack::Progress;
using hd_pack::Source;
using hd_pack::ZipEntry;
using hd_pack::ZipIndex;
using json = nlohmann::json;

namespace {

constexpr std::string_view kApi = "https://gamebanana.com/apiv11";

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool ends_with_ci(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && lower(text.substr(text.size() - suffix.size())) == suffix;
}

std::string url_encode(std::string_view value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out += {'%', hex[c >> 4], hex[c & 15]};
        }
    }
    return out;
}

// The API leaves fields out, or sends null, false or "" for "none": never throw on a type.
std::string str(const json& o, const char* name) {
    const auto it = o.is_object() ? o.find(name) : o.end();
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
std::uint64_t num(const json& o, const char* name) {
    const auto it = o.is_object() ? o.find(name) : o.end();
    if (it == o.end()) return 0;
    if (it->is_number_unsigned()) return it->get<std::uint64_t>();
    if (it->is_number_integer()) return static_cast<std::uint64_t>(std::max<std::int64_t>(0, it->get<std::int64_t>()));
    return 0;
}
bool flag(const json& o, const char* name) {
    const auto it = o.is_object() ? o.find(name) : o.end();
    return it != o.end() && it->is_boolean() && it->get<bool>();
}
const json& child(const json& o, const char* name) {
    static const json none;
    const auto it = o.is_object() ? o.find(name) : o.end();
    return it != o.end() ? *it : none;
}

bool api_failed(const json& doc, std::string& error) {
    if (doc.is_discarded()) {
        error = "GameBanana sent a reply that could not be read";
        return true;
    }
    if (doc.is_object() && doc.contains("_sErrorCode")) {
        error = "GameBanana: " + str(doc, "_sErrorCode");
        return true;
    }
    return false;
}

std::vector<Picture> parse_pictures(const json& media) {
    std::vector<Picture> out;
    const json& images = child(media, "_aImages");
    if (!images.is_array()) return out;
    for (const auto& image : images) {
        const std::string base = str(image, "_sBaseUrl");
        if (base.rfind("https://images.gamebanana.com/", 0) != 0) continue;
        Picture p;
        std::string file = str(image, "_sFile530");
        if (!file.empty()) {
            p.width = static_cast<std::uint32_t>(num(image, "_wFile530"));
            p.height = static_cast<std::uint32_t>(num(image, "_hFile530"));
        } else {
            file = str(image, "_sFile");
        }
        if (file.empty() || file.find_first_of("/\\\"()") != std::string::npos) continue;
        p.url = base + "/" + file;
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<File> parse_files(const json& list) {
    std::vector<File> out;
    if (!list.is_array() && !list.is_object()) return out;
    for (const auto& f : list) {  // an array, or an object keyed by id
        File file;
        file.id = num(f, "_idRow");
        file.name = str(f, "_sFile");
        file.description = str(f, "_sDescription");
        file.version = str(f, "_sVersion");
        file.md5 = lower(str(f, "_sMd5Checksum"));
        file.size = num(f, "_nFilesize");
        file.added = static_cast<std::int64_t>(num(f, "_tsDateAdded"));
        file.archived = flag(f, "_bIsArchived");
        const std::string av = str(f, "_sAvResult"), analysis = str(f, "_sAnalysisResult");
        file.flagged = (!av.empty() && av != "clean" && str(f, "_sAvState") == "done") || analysis == "malicious";
        if (file.id != 0 && !file.name.empty()) out.push_back(std::move(file));
    }
    std::stable_sort(out.begin(), out.end(), [](const File& a, const File& b) {
        return a.archived != b.archived ? !a.archived : a.added > b.added;
    });
    return out;
}

std::string page_url(std::uint64_t id) { return "https://gamebanana.com/mods/" + std::to_string(id); }

Mod parse_mod(const json& r) {
    Mod mod;
    mod.id = num(r, "_idRow");
    mod.name = str(r, "_sName");
    mod.author = str(child(r, "_aSubmitter"), "_sName");
    if (mod.author.empty()) mod.author = "unknown";
    mod.category = str(child(r, "_aRootCategory"), "_sName");
    if (mod.category.empty()) mod.category = str(child(r, "_aCategory"), "_sName");
    mod.version = str(r, "_sVersion");
    mod.summary = str(r, "_sDescription");
    mod.pageUrl = page_url(mod.id);
    mod.added = static_cast<std::int64_t>(num(r, "_tsDateAdded"));
    mod.updated = static_cast<std::int64_t>(
        std::max({num(r, "_tsDateUpdated"), num(r, "_tsDateAdded"), std::uint64_t{0}}));
    mod.downloads = num(r, "_nDownloadCount");
    mod.likes = num(r, "_nLikeCount");
    const std::string visibility = str(r, "_sInitialVisibility");
    mod.contentWarning = flag(r, "_bHasContentRatings") || (!visibility.empty() && visibility != "show");
    mod.pictures = parse_pictures(child(r, "_aPreviewMedia"));
    if (r.is_object() && r.contains("_aFiles")) {
        mod.files = parse_files(r["_aFiles"]);
        mod.filesKnown = true;
    }
    return mod;
}

bool hidden(const json& r) { return flag(r, "_bIsTrashed") || flag(r, "_bIsWithheld") || flag(r, "_bIsPrivate"); }

}  // namespace

// --- API ----------------------------------------------------------------------------------------------------
Format file_format(std::string_view name) {
    if (ends_with_ci(name, ".zip") || ends_with_ci(name, ".dusk")) return Format::Zip;
    if (ends_with_ci(name, ".7z")) return Format::SevenZip;
    if (ends_with_ci(name, ".rar")) return Format::Rar;
    return Format::Other;
}

std::string index_url(const Query& query) {
    std::string_view sort = "Generic_LatestModified";  // LatestUpdated leaves out mods never updated (108 of 267)
    switch (query.sort) {
    case Sort::Updated: break;
    case Sort::Newest: sort = "Generic_Newest"; break;
    case Sort::Downloads: sort = "Generic_MostDownloaded"; break;
    case Sort::Likes: sort = "Generic_MostLiked"; break;
    case Sort::Name: sort = "Generic_Alphabetically"; break;
    }
    std::string url{kApi};
    url += "/Mod/Index?_nPerpage=" + std::to_string(kPageSize) + "&_nPage=" + std::to_string(std::max(1, query.page));
    url += "&_sSort=";
    url += sort;
    url += "&_aFilters%5BGeneric_Game%5D=" + std::to_string(kGameId);
    if (query.category != 0) url += "&_aFilters%5BGeneric_Category%5D=" + std::to_string(query.category);
    // A comma separates the filter's operator from its value, so one typed by the player becomes a space.
    std::string text = query.search;
    std::replace(text.begin(), text.end(), ',', ' ');
    const auto first = text.find_first_not_of(' ');
    if (first != std::string::npos) {
        text = text.substr(first, text.find_last_not_of(' ') - first + 1);
        url += "&_aFilters%5BGeneric_Name%5D=contains," + url_encode(text);
    }
    return url;
}

std::string categories_url() {
    return std::string{kApi} + "/Mod/Categories?_idGameRow=" + std::to_string(kGameId) +
           "&_sSort=a_to_z&_bShowEmpty=false";
}

namespace {
constexpr std::string_view kModProperties =
    "_idRow,_sName,_sVersion,_sDescription,_aFiles,_aPreviewMedia,_aSubmitter,_aCategory,_tsDateAdded,"
    "_tsDateUpdated,_nDownloadCount,_nLikeCount,_bIsTrashed,_bIsWithheld,_bIsPrivate";
}

std::string detail_url(std::uint64_t modId) {
    return std::string{kApi} + "/Mod/" + std::to_string(modId) + "?_csvProperties=" + std::string{kModProperties} +
           ",_sText";
}

std::string mods_url(const std::vector<std::uint64_t>& modIds) {
    std::string url = std::string{kApi} + "/Mod/Multi?_csvRowIds=";
    for (std::size_t i = 0; i < modIds.size() && i < 50; ++i) url += (i ? "," : "") + std::to_string(modIds[i]);
    return url + "&_csvProperties=" + std::string{kModProperties};
}

std::string download_url(const File& file) { return "https://gamebanana.com/dl/" + std::to_string(file.id); }
std::string direct_url(const File& file) { return "https://files.gamebanana.com/mods/" + url_encode(file.name); }

std::optional<Page> parse_index(std::string_view body, int page, std::string& error) {
    const json doc = json::parse(body, nullptr, false);
    if (api_failed(doc, error)) return std::nullopt;
    if (!child(doc, "_aRecords").is_array()) {
        error = "GameBanana did not list any mods";
        return std::nullopt;
    }
    Page out;
    for (const auto& r : doc["_aRecords"]) {
        Mod mod = parse_mod(r);
        if (mod.id != 0 && !mod.name.empty() && !hidden(r)) out.mods.push_back(std::move(mod));
    }
    const json& meta = child(doc, "_aMetadata");
    out.total = num(meta, "_nRecordCount");
    const std::uint64_t per = std::max<std::uint64_t>(1, num(meta, "_nPerpage"));
    out.pageCount = static_cast<int>(std::clamp<std::uint64_t>((out.total + per - 1) / per, 1, 100000));
    out.page = std::clamp(page, 1, out.pageCount);
    return out;
}

std::optional<std::vector<Category>> parse_categories(std::string_view body, std::string& error) {
    const json doc = json::parse(body, nullptr, false);
    if (api_failed(doc, error)) return std::nullopt;
    if (!doc.is_array()) {
        error = "GameBanana did not list its categories";
        return std::nullopt;
    }
    std::vector<Category> out;
    for (const auto& c : doc) {
        Category category{num(c, "_idRow"), str(c, "_sName")};
        if (category.id != 0 && !category.name.empty() && num(c, "_nItemCount") > 0) out.push_back(std::move(category));
    }
    return out;
}

std::optional<Detail> parse_detail(std::string_view body, std::string& error) {
    const json doc = json::parse(body, nullptr, false);
    if (api_failed(doc, error)) return std::nullopt;
    Detail out;
    out.mod = parse_mod(doc);
    if (out.mod.id == 0 || out.mod.name.empty()) {
        error = "GameBanana did not describe this mod";
        return std::nullopt;
    }
    if (hidden(doc)) {
        error = "This mod is no longer available on GameBanana";
        return std::nullopt;
    }
    out.description = html_to_paragraphs(str(doc, "_sText"));
    return out;
}

std::optional<std::vector<Mod>> parse_mods(std::string_view body, std::string& error) {
    const json doc = json::parse(body, nullptr, false);
    if (api_failed(doc, error)) return std::nullopt;
    if (!doc.is_array()) {
        error = "GameBanana did not describe these mods";
        return std::nullopt;
    }
    std::vector<Mod> out;
    for (const auto& r : doc) {
        Mod mod = parse_mod(r);
        if (mod.id != 0 && !hidden(r)) out.push_back(std::move(mod));
    }
    return out;
}

namespace {

void append_utf8(std::string& out, std::uint32_t c) {
    if (c == 0 || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return;
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out += {static_cast<char>(0xc0 | (c >> 6)), static_cast<char>(0x80 | (c & 63))};
    } else if (c < 0x10000) {
        out += {static_cast<char>(0xe0 | (c >> 12)), static_cast<char>(0x80 | ((c >> 6) & 63)),
                static_cast<char>(0x80 | (c & 63))};
    } else {
        out += {static_cast<char>(0xf0 | (c >> 18)), static_cast<char>(0x80 | ((c >> 12) & 63)),
                static_cast<char>(0x80 | ((c >> 6) & 63)), static_cast<char>(0x80 | (c & 63))};
    }
}

// The entity at text[at] ('&'); returns how much it takes (0: not one).
std::size_t entity(std::string_view text, std::size_t at, std::string& out) {
    const std::size_t end = text.find(';', at);
    if (end == std::string_view::npos || end - at > 10 || end - at < 2) return 0;
    const std::string_view name = text.substr(at + 1, end - at - 1);
    if (name[0] == '#') {
        const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
        std::uint32_t value = 0;
        std::size_t digits = 0;
        for (const char c : name.substr(hex ? 2 : 1)) {
            const int d = c >= '0' && c <= '9' ? c - '0'
                          : hex && std::isxdigit(static_cast<unsigned char>(c))
                              ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                              : -1;
            if (d < 0) return 0;
            value = value * (hex ? 16 : 10) + static_cast<std::uint32_t>(d);
            ++digits;
        }
        if (digits == 0) return 0;
        append_utf8(out, value == 160 ? ' ' : value);
        return end - at + 1;
    }
    static const std::map<std::string_view, std::string_view> kNames = {
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", " "},
        {"rsquo", "\u2019"}, {"lsquo", "\u2018"}, {"rdquo", "\u201d"}, {"ldquo", "\u201c"},
        {"ndash", "\u2013"}, {"mdash", "\u2014"}, {"hellip", "\u2026"}, {"bull", "\u2022"},
    };
    const auto it = kNames.find(name);
    if (it == kNames.end()) return 0;
    out += it->second;
    return end - at + 1;
}

}  // namespace

std::vector<std::string> html_to_paragraphs(std::string_view html, std::size_t maxBytes) {
    static const std::set<std::string_view> kBreaks = {"br", "p", "div", "li", "ul", "ol", "h1", "h2", "h3", "h4",
                                                       "h5", "h6", "tr", "table", "hr", "blockquote", "pre"};
    static const std::set<std::string_view> kSkipped = {"script", "style", "iframe", "noscript"};
    std::vector<std::string> out;
    std::string line;
    std::size_t total = 0;
    bool full = false;
    auto flush = [&] {
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (!line.empty() && line != "\u2022") {
            total += line.size();
            out.push_back(line);
            full = total >= maxBytes;
        }
        line.clear();
    };
    for (std::size_t i = 0; i < html.size() && !full;) {
        const char c = html[i];
        if (c == '<') {
            if (html.substr(i, 4) == "<!--") {
                const std::size_t end = html.find("-->", i);
                i = end == std::string_view::npos ? html.size() : end + 3;
                continue;
            }
            const bool closing = i + 1 < html.size() && html[i + 1] == '/';
            std::size_t n = i + (closing ? 2 : 1);
            std::string tag;
            while (n < html.size() && std::isalnum(static_cast<unsigned char>(html[n]))) {
                tag.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(html[n++]))));
            }
            if (tag.empty() && !(n < html.size() && html[n] == '!')) {  // "a < b"
                line.push_back('<');
                ++i;
                continue;
            }
            const std::size_t end = html.find('>', n);
            i = end == std::string_view::npos ? html.size() : end + 1;
            if (!closing && kSkipped.contains(tag)) {
                const std::string rest = lower(html.substr(i));
                const std::size_t stop = rest.find("</" + tag);
                i = stop == std::string::npos ? html.size() : i + stop;
                continue;
            }
            if (kBreaks.contains(tag)) {
                flush();
                if (tag == "li" && !closing) line = "\u2022 ";
            }
            continue;
        }
        if (c == '&') {
            if (const std::size_t used = entity(html, i, line); used != 0) {
                i += used;
                continue;
            }
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!line.empty() && line.back() != ' ') line.push_back(' ');
        } else if (static_cast<unsigned char>(c) >= 32) {
            line.push_back(c);
        }
        ++i;
    }
    if (!full) flush();
    if (full) out.push_back("\u2026");
    return out;
}

std::string date_text(std::int64_t unixSeconds) {
    if (unixSeconds <= 0) return {};
    const std::time_t t = static_cast<std::time_t>(unixSeconds);
    const std::tm* utc = std::gmtime(&t);
    char text[16] = {};
    if (utc == nullptr || std::strftime(text, sizeof text, "%Y-%m-%d", utc) == 0) return {};
    return text;
}

Support mod_support(const std::vector<File>& files) {
    bool any = false;
    for (const File& file : files) {
        if (file.archived) continue;
        any = true;
        if (file_format(file.name) != Format::Other) return Support::Yes;
    }
    return any ? Support::OtherFormat : Support::NoFiles;
}

std::string_view support_text(Support support) {
    switch (support) {
    case Support::Yes: return {};
    case Support::OtherFormat: return "Not installable";
    case Support::NoFiles: return "No files";
    }
    return {};
}

std::string file_block_reason(const File& file) {
    if (file.flagged) return "GameBanana's virus scan did not pass this file.";
    if (file_format(file.name) == Format::Other) return "The game only installs .zip, .rar and .7z files.";
    return file.size == 0 ? "This file is empty." : std::string{};
}

// --- Will it work here? -------------------------------------------------------------------------------------
std::string_view compat_text(Compat state) {
    switch (state) {
    case Compat::Compatible: return "Compatible";
    case Compat::Incompatible: return "Incompatible";
    case Compat::Unknown: break;
    }
    return "Unknown";
}

const std::vector<CompatEntry>& compat_table() {
    static const std::vector<CompatEntry> table = {
#define GB_COMPAT(id, state, reason) {id, Compat::state, reason},
#include "compat_table.inc"
#undef GB_COMPAT
    };
    return table;
}

CompatLabel file_compat(const File& file, const CompatLabel& console, const std::vector<CompatEntry>& table) {
    if (console.state == Compat::Incompatible) return console;
    if (!file_block_reason(file).empty()) {
        return {Compat::Incompatible, file.flagged                             ? "Did not pass GameBanana's virus scan" :
                                      file_format(file.name) == Format::Other ? "Not a .zip, .rar or .7z" :
                                                                                "Empty file"};
    }
    for (const CompatEntry& entry : table) {
        if (entry.file == file.id) return {entry.state, entry.reason};
    }
    return console.state == Compat::Compatible ? console : CompatLabel{Compat::Unknown, "Not checked yet"};
}

CompatLabel mod_compat(const std::vector<CompatLabel>& files) {
    if (files.empty()) return {Compat::Incompatible, "No files"};
    for (const Compat state : {Compat::Compatible, Compat::Unknown, Compat::Incompatible}) {
        const CompatLabel* first = nullptr;
        std::size_t count = 0;
        for (const CompatLabel& label : files) {
            if (label.state != state) continue;
            if (first == nullptr) first = &label;
            ++count;
        }
        if (first == nullptr) continue;
        if (count == files.size() || state != Compat::Compatible) return *first;
        return {state, std::to_string(count) + " of " + std::to_string(files.size()) + " files"};
    }
    return {};
}

// --- What an archive holds ----------------------------------------------------------------------------------
namespace {

std::string slashes(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}
std::string base_name(const std::string& path) {
    const auto at = path.rfind('/');
    return at == std::string::npos ? path : path.substr(at + 1);
}
std::string dir_name(const std::string& path) {
    const auto at = path.rfind('/');
    return at == std::string::npos ? std::string{} : path.substr(0, at);
}

bool safe_entry(const ZipEntry& e) {
    if (e.directory || (e.method != 0 && e.method != 8)) return false;
    // No drive, root, "..", control characters; and none of the characters the card's filesystem refuses.
    return hd_pack::safe_relative_path(e.name) && e.name.find_first_of("<>\"|?*") == std::string::npos;
}

// macOS leaves "__MACOSX/x/._name" next to every file.
bool litter(const std::string& path) { return lower(path).rfind("__macosx/", 0) == 0 || base_name(path)[0] == '.'; }

bool is_texture(const std::string& lowerName) {
    return lowerName.rfind("tex1_", 0) == 0 && (lowerName.ends_with(".dds") || lowerName.ends_with(".png"));
}

bool overlaps(const TextureFolder& a, const TextureFolder& b) {
    std::size_t i = 0, j = 0;
    while (i < a.names.size() && j < b.names.size()) {
        const int c = a.names[i].compare(b.names[j]);
        if (c == 0) return true;
        (c < 0 ? i : j)++;
    }
    return false;
}

}  // namespace

bool installable_name(const std::string& path) {
    const std::string name = lower(base_name(path));
    return !name.empty() && !litter(path) && (name.ends_with(".dusk") || is_texture(name));
}

Contents classify(const ZipIndex& index) {
    Contents out;
    std::map<std::string, TextureFolder> folders;
    bool unsafe = false, encodedOdd = false, gameFiles = false, reshade = false, nested = false, program = false,
         link = false, save = false;
    for (std::size_t i = 0; i < index.entries.size(); ++i) {
        const ZipEntry& e = index.entries[i];
        if (e.directory || e.name.empty()) continue;
        if (!hd_pack::safe_relative_path(e.name)) {
            unsafe = true;
            continue;
        }
        const std::string path = slashes(e.name);
        if (base_name(path).empty() || litter(path)) continue;
        if (!safe_entry(e)) {
            encodedOdd = true;
            continue;
        }
        const std::string name = lower(base_name(path));
        if (name == "mod.json" && path == base_name(path)) out.wholeFileIsDusk = true;
        const auto has = [&](std::initializer_list<std::string_view> list) {
            return std::any_of(list.begin(), list.end(), [&](std::string_view x) { return name.ends_with(x); });
        };
        if (has({".dusk"})) {
            out.packages.push_back(i);
        } else if (is_texture(name)) {
            TextureFolder& folder = folders[dir_name(path)];
            folder.entries.push_back(i);
            folder.names.push_back(name.substr(0, name.rfind('.')));
            folder.bytes += e.size;
        }
        gameFiles |= has({".arc", ".bmd", ".bti", ".rarc", ".iso", ".rvz", ".xdelta", ".thp", ".ast"});
        reshade |= has({".fx", ".fxh"}) || (has({".ini"}) && name.find("shade") != std::string::npos);
        nested |= has({".zip", ".7z", ".rar"});
        program |= has({".exe", ".dll", ".appimage", ".apk", ".dmg", ".ipa"});
        link |= has({".url"});
        save |= has({".gci", ".sav"});
    }
    if (unsafe) {
        // One is enough: an archive that tries to write elsewhere is not trusted for the rest either.
        out.packages.clear();
        out.wholeFileIsDusk = false;
        out.reason = "This archive has unsafe file paths, so nothing in it was installed.";
        return out;
    }
    if (out.wholeFileIsDusk) {
        out.kind = Kind::Dusk;
        out.packages.clear();
        return out;
    }
    if (!out.packages.empty()) {
        out.kind = Kind::Dusk;
        for (const std::size_t i : out.packages) out.unpackedBytes += index.entries[i].size;
        return out;
    }
    if (!folders.empty()) {
        out.kind = Kind::Textures;
        for (auto& [path, folder] : folders) {
            folder.path = path;
            std::sort(folder.names.begin(), folder.names.end());
            folder.selected = std::none_of(out.folders.begin(), out.folders.end(), [&](const TextureFolder& other) {
                return other.selected && overlaps(other, folder);
            });
            out.variants |= !folder.selected;
            out.unpackedBytes += folder.bytes;
            out.folders.push_back(std::move(folder));
        }
        return out;
    }
    out.reason = program      ? "This is a program for PC or phones, not a mod the Switch can load."
                 : gameFiles  ? "This mod replaces files of the game disc: it needs a PC to build it into the game."
                 : reshade    ? "This is a ReShade preset, which only works on PC."
                 : nested     ? "This file holds other archives. Unpack it on a PC and copy the mod to the card."
                 : save       ? "This is a saved game, not a mod."
                 : link       ? "This file is only a link to another site."
                 : encodedOdd ? "This zip uses a compression or password the game cannot open."
                              : "There is no .dusk mod or texture in this file.";
    return out;
}

void toggle_folder(std::vector<TextureFolder>& folders, std::size_t i) {
    if (i >= folders.size()) return;
    folders[i].selected = !folders[i].selected;
    if (!folders[i].selected) return;
    for (std::size_t j = 0; j < folders.size(); ++j) {
        if (j != i && folders[j].selected && overlaps(folders[i], folders[j])) folders[j].selected = false;
    }
}

// --- Packages -----------------------------------------------------------------------------------------------
namespace {

class FileSource final : public Source {
public:
    explicit FileSource(const fs::path& path) {
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (ec) return;
        m_size = size;
        m_file.reset(std::fopen(path.string().c_str(), "rb"));
    }
    bool open() const { return m_file != nullptr; }
    std::uint64_t size() const override { return m_size; }
    bool read(std::uint64_t offset, std::size_t size, std::string& out, std::string& error) override {
        if (!m_file || offset > m_size || size > m_size - offset) {
            error = "read past the end of the archive";
            return false;
        }
        out.resize(size);
#if defined(_WIN32)
        const bool placed = _fseeki64(m_file.get(), static_cast<long long>(offset), SEEK_SET) == 0;
#else
        const bool placed = fseeko(m_file.get(), static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
        if (!placed || std::fread(out.data(), 1, size, m_file.get()) != size) {
            error = "the card could not be read";
            return false;
        }
        return true;
    }

private:
    struct Close {
        void operator()(std::FILE* f) const { std::fclose(f); }
    };
    std::unique_ptr<std::FILE, Close> m_file;
    std::uint64_t m_size = 0;
};

// Bytes of a file: `counted` through the page's own download link, which counts a download for its author; the rest
// (a zip's directory, later chunks) straight from where that link leads, so one install does not count many times.
bool fetch(Net& net, const File& file, std::uint64_t begin, std::uint64_t end, bool counted, std::string& out,
           std::string& error) {
    if (!counted && net.get_range(direct_url(file), begin, end, out, error)) return true;
    if (!counted && (error == "canceled" || error == "HTTP 429")) return false;
    return net.get_range(download_url(file), begin, end, out, error);
}

// GameBanana's file by ranges, to read a zip's directory before downloading all of it.
class RemoteSource final : public Source {
public:
    RemoteSource(Net& net, const File& file) : m_net(net), m_file(file) {}
    std::uint64_t size() const override { return m_file.size; }
    bool read(std::uint64_t offset, std::size_t size, std::string& out, std::string& error) override {
        if (size == 0) {
            out.clear();
            return true;
        }
        if (offset > m_file.size || size > m_file.size - offset) {
            error = "read past the end of the archive";
            return false;
        }
        return fetch(m_net, m_file, offset, offset + size - 1, false, out, error);
    }

private:
    Net& m_net;
    const File& m_file;
};

fs::path unpack_dir(const Config& config, const File& file) {
    return config.workDir / "unpack" / std::to_string(file.id);
}

std::uint64_t free_bytes(const Config& config, fs::path probe) {
    if (config.freeSpace) return config.freeSpace(probe);
    std::error_code ec;
    while (!probe.empty() && !fs::exists(probe, ec)) probe = probe.parent_path();
    const auto info = fs::space(probe.empty() ? fs::path(".") : probe, ec);
    return ec ? 0 : info.available;
}

bool enough_space(const Config& config, const fs::path& where, std::uint64_t bytes, std::string& error) {
    const std::uint64_t need = bytes + config.spaceMargin, free = free_bytes(config, where);
    if (free >= need) return true;
    error = "not enough free space: needs " + std::to_string(need >> 20) + " MB, has " + std::to_string(free >> 20) +
            " MB";
    return false;
}

}  // namespace

bool inspect_package(const fs::path& path, Package& package, std::string& error) {
    package.path = path;
    FileSource source(path);
    ZipIndex index;
    if (!source.open() || source.size() > kMaxDuskBytes) {
        error = source.open() ? "the .dusk is over 2 GB, which the game cannot open" : "the .dusk cannot be opened";
        return false;
    }
    if (!hd_pack::read_zip_index(source, index, error)) {
        error = "the .dusk is damaged";
        return false;
    }
    const ZipEntry* manifest = nullptr;
    std::set<std::string> platforms;
    for (const ZipEntry& e : index.entries) {
        if (e.name == "mod.json") manifest = &e;
        // lib/<platform>/mod.so, as the loader looks for it (switch_native_loader.cpp check_package)
        if (e.name.rfind("lib/", 0) == 0 && (e.name.ends_with("/mod.so") || e.name.ends_with("/mod.dll"))) {
            platforms.insert(e.name.substr(4, e.name.find('/', 4) - 4));
        }
    }
    if (manifest == nullptr || manifest->size > (1u << 20) || (manifest->method != 0 && manifest->method != 8)) {
        error = "the .dusk has no mod.json";
        return false;
    }
    const fs::path temp = path.parent_path() / (path.stem().string() + "-manifest");
    const bool read = hd_pack::extract_entries(source, index, {{manifest, "mod.json"}}, temp, {}, error);
    std::string text;
    if (read) {
        std::ifstream in(temp / "mod.json", std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::error_code ec;
    fs::remove(temp / "mod.json", ec);
    fs::remove(temp, ec);
    if (!read) return false;
    const json doc = json::parse(text, nullptr, false);
    package.id = str(doc, "id");
    package.name = str(doc, "name");
    package.version = str(doc, "version");
    if (package.id.empty()) {
        error = "the .dusk's mod.json cannot be read";
        return false;
    }
    if (package.name.empty()) package.name = package.id;
    package.platforms.clear();
    for (const auto& p : platforms) package.platforms += (package.platforms.empty() ? "" : ", ") + p;
    package.code = platforms.empty()                     ? Package::Code::Assets
                   : platforms.contains("switch-arm64")  ? Package::Code::Switch
                   : platforms.contains("linux-aarch64") ? Package::Code::Linux
                                                         : Package::Code::OtherPlatforms;
    return true;
}

std::vector<Package> choose_packages(std::vector<Package> packages) {
    std::erase_if(packages, [](const Package& p) { return !p.usable(); });
    std::vector<Package> out;
    for (const Package& p : packages) {
        // The same mod and version built twice, once for the Switch and once for Linux: the Switch one.
        const bool covered = p.code == Package::Code::Linux &&
                             std::any_of(packages.begin(), packages.end(), [&](const Package& other) {
                                 return other.code == Package::Code::Switch && other.id == p.id &&
                                        other.version == p.version;
                             });
        if (!covered) out.push_back(p);
    }
    return out;
}

// --- Records ------------------------------------------------------------------------------------------------
const Record* Records::find_file(std::uint64_t fileId) const {
    const auto it = std::find_if(items.begin(), items.end(), [&](const Record& r) { return r.fileId == fileId; });
    return it == items.end() ? nullptr : &*it;
}
std::vector<const Record*> Records::of_mod(std::uint64_t modId) const {
    std::vector<const Record*> out;
    for (const Record& r : items) {
        if (r.modId == modId) out.push_back(&r);
    }
    return out;
}
void Records::put(Record record) {
    std::erase_if(items, [&](const Record& r) {
        return r.fileId == record.fileId || (!record.duskId.empty() && r.duskId == record.duskId);
    });
    items.push_back(std::move(record));
}
void Records::erase(std::uint64_t fileId) {
    std::erase_if(items, [&](const Record& r) { return r.fileId == fileId; });
}

bool load_records(const fs::path& path, Records& records) {
    records = {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    const json doc = json::parse(in, nullptr, false);
    const json& list = child(doc, "installed");
    if (!list.is_array()) return false;
    for (const auto& r : list) {
        Record record;
        record.modId = num(r, "mod");
        record.fileId = num(r, "file");
        record.modName = str(r, "name");
        record.author = str(r, "author");
        record.pageUrl = page_url(record.modId);
        record.fileName = str(r, "fileName");
        record.added = static_cast<std::int64_t>(num(r, "added"));
        record.duskId = str(r, "duskId");
        record.duskVersion = str(r, "duskVersion");
        if (const json& folders = child(r, "folders"); folders.is_array()) {
            for (const auto& f : folders) {
                if (f.is_string()) record.folders.push_back(f.get<std::string>());
            }
        }
        if (const json& files = child(r, "files"); files.is_object()) {
            for (const auto& [name, f] : files.items()) {
                // This list is what an uninstall deletes: a path out of the folder is never one of ours.
                if (hd_pack::safe_relative_path(name) && f.is_array() && f.size() == 2 && f[0].is_number_unsigned() &&
                    f[1].is_number_unsigned())
                {
                    record.files[name] = {f[0].get<std::uint32_t>(), f[1].get<std::uint64_t>()};
                }
            }
        }
        if (record.modId != 0 && record.fileId != 0) records.items.push_back(std::move(record));
    }
    return true;
}

bool save_records(const fs::path& path, const Records& records) {
    json list = json::array();
    for (const Record& r : records.items) {
        json files = json::object();
        for (const auto& [name, f] : r.files) files[name] = {f.crc, f.size};
        list.push_back({{"mod", r.modId}, {"file", r.fileId}, {"name", r.modName}, {"author", r.author},
                        {"fileName", r.fileName}, {"added", r.added}, {"duskId", r.duskId},
                        {"duskVersion", r.duskVersion}, {"folders", r.folders}, {"files", std::move(files)}});
    }
    const json doc = {{"format", 1}, {"installed", std::move(list)}};
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << doc.dump(-1, ' ', false, json::error_handler_t::replace);
        if (!out.flush()) return false;
    }
    fs::remove(path, ec);
    fs::rename(temp, path, ec);
    return !ec;
}

namespace {
// "cool_sword_v1.2_a83dd.zip" -> "coolswordv": the name without GameBanana's suffix, digits and punctuation.
std::string family(std::string_view fileName, bool keepDigits) {
    std::string name = lower(fileName.substr(0, fileName.rfind('.')));
    if (name.size() > 6 && name[name.size() - 6] == '_' &&
        std::all_of(name.end() - 5, name.end(), [](unsigned char c) { return std::isxdigit(c); }))
    {
        name.resize(name.size() - 6);
    }
    std::string out;
    for (const unsigned char c : name) {
        if (std::isalpha(c) || c >= 128 || (keepDigits && std::isdigit(c))) out.push_back(static_cast<char>(c));
    }
    return out;
}
}  // namespace

UpdateHint find_update(const Record& record, const std::vector<File>& files, const Records& records) {
    std::vector<const File*> candidates;
    for (const File& file : files) {
        if (file.id == record.fileId && !file.archived) return {};
        if (!file.archived && file.added > record.added && file_block_reason(file).empty() &&
            records.find_file(file.id) == nullptr)
        {
            candidates.push_back(&file);
        }
    }
    if (candidates.empty()) return {};
    for (const bool digits : {true, false}) {
        std::vector<const File*> same;
        for (const File* file : candidates) {
            if (family(file->name, digits) == family(record.fileName, digits)) same.push_back(file);
        }
        if (same.size() == 1) return {UpdateHint::State::Update, *same.front()};
        if (same.size() > 1) return {UpdateHint::State::Ambiguous, std::nullopt};
    }
    if (candidates.size() == 1 && records.of_mod(record.modId).size() == 1) {
        return {UpdateHint::State::Update, *candidates.front()};
    }
    return {UpdateHint::State::Ambiguous, std::nullopt};
}

// --- Download -----------------------------------------------------------------------------------------------
fs::path part_path(const Config& config, const File& file) {
    return config.workDir / "downloads" / (std::to_string(file.id) + ".zip.part");
}
fs::path repacked_path(const Config& config, const File& file) {
    return config.workDir / "downloads" / (std::to_string(file.id) + ".repacked.zip");
}
fs::path texture_dir(const Config& config, std::uint64_t modId, std::uint64_t fileId) {
    return config.texturesDir / std::to_string(modId) / std::to_string(fileId);
}

void discard_download(const Config& config, const File& file) {
    std::error_code ec;
    fs::remove(part_path(config, file), ec);
    fs::remove(repacked_path(config, file), ec);
    fs::remove_all(unpack_dir(config, file), ec);
}

namespace {

// Appends to `part` until it has the whole file; what an earlier run left is kept. A file on GameBanana never changes
// under its id, and the MD5 is checked at the end anyway.
bool download(const Config& config, Net& net, const File& file, Progress& progress, std::string& error) {
    const fs::path part = part_path(config, file);
    std::error_code ec;
    fs::create_directories(part.parent_path(), ec);
    std::uint64_t have = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
    if (ec || have > file.size) {
        fs::remove(part, ec);
        have = 0;
    }
    progress.totalBytes = file.size;
    progress.doneBytes = have;
    if (have == file.size) return true;
    if (!enough_space(config, part, file.size - have, error)) return false;
    std::FILE* out = std::fopen(part.string().c_str(), have ? "ab" : "wb");
    if (out == nullptr) {
        error = "the card cannot be written";
        return false;
    }
    std::string chunk;
    bool ok = true;
    while (ok && have < file.size) {
        const std::uint64_t end = std::min<std::uint64_t>(file.size, have + config.chunkBytes) - 1;
        for (int attempt = 0;; ++attempt) {
            if (progress.cancel) {
                error = "canceled";
                ok = false;
                break;
            }
            if (fetch(net, file, have, end, have == 0, chunk, error)) break;
            // Told to slow down, or the file is gone: asking again at once would only make it worse.
            if (progress.cancel || attempt == 2 || error.find("HTTP 4") != std::string::npos) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
        if (std::fwrite(chunk.data(), 1, chunk.size(), out) != chunk.size()) {
            error = "the card is full or cannot be written";
            ok = false;
            break;
        }
        have += chunk.size();
        progress.doneBytes = have;
    }
    if (std::fclose(out) != 0 && ok) {
        error = "the card is full or cannot be written";
        ok = false;
    }
    return ok;
}

// A .rar or .7z as a zip of our own, with only what can be installed. False: `out` says why.
bool repack(const Config& config, const File& file, const fs::path& part, Progress& progress, Prepared& out) {
    const fs::path zip = repacked_path(config, file);
    progress.set_status("Unpacking");
    progress.totalBytes = file.size;
    progress.doneBytes = 0;
    RepackOptions options;
    options.wanted = installable_name;
    options.canceled = [&] { return progress.cancel.load(); };
    options.position = [&](std::uint64_t at) { progress.doneBytes = at; };
    options.hasSpace = [&](std::uint64_t bytes, std::string& error) { return enough_space(config, zip, bytes, error); };
    RepackResult result = repack_archive(part, zip, options);
    if (result.ok) {
        const Contents contents = classify(result.listing);
        if (contents.kind == Kind::Unsupported || contents.wholeFileIsDusk) {
            result.ok = false;
            result.unsupported = true;
            result.error = contents.wholeFileIsDusk ? "This is a mod's folder, not packed as a .dusk the game can load."
                                                    : contents.reason;
        }
    }
    if (result.ok) {
        out.archive = zip;
        return true;
    }
    std::error_code ec;
    fs::remove(zip, ec);
    if (result.unsupported) discard_download(config, file);
    out.error = result.error;
    out.unsupported = result.unsupported;
    return false;
}

}  // namespace

Prepared prepare(const Config& config, Net& net, const File& file, Progress& progress) {
    Prepared out;
    out.error = file_block_reason(file);
    if (!out.error.empty()) {
        out.unsupported = true;
        return out;
    }
    const fs::path part = part_path(config, file);
    std::error_code ec;
    progress.set_status("Checking");
    // A look at the remote directory: 1 in 3 files on GameBanana is not something the game can install.
    if (file_format(file.name) == Format::Zip && file.size > (1u << 20) && !fs::exists(part, ec)) {
        RemoteSource remote(net, file);
        ZipIndex index;
        std::string ignored;
        if (hd_pack::read_zip_index(remote, index, ignored)) {
            const Contents contents = classify(index);
            if (contents.kind == Kind::Unsupported) {
                out.error = contents.reason;
                out.unsupported = true;
                return out;
            }
            if (!enough_space(config, part, file.size + contents.unpackedBytes, out.error)) return out;
        }
        if (progress.cancel) {
            out.error = "canceled";
            return out;
        }
    }
    progress.set_status("Downloading");
    if (!download(config, net, file, progress, out.error)) return out;
    progress.set_status("Verifying");
    if (!file.md5.empty()) {
        const std::string md5 = md5_file(part, [&] { return progress.cancel.load(); });
        if (progress.cancel) {
            out.error = "canceled";
            return out;
        }
        if (md5 != file.md5) {
            fs::remove(part, ec);
            out.error = "the download is damaged (its checksum does not match); try again";
            return out;
        }
    }
    out.archive = part;
    if (archive_type(part) != ArchiveType::Other && !repack(config, file, part, progress, out)) return out;
    std::unique_ptr<FileSource> source = std::make_unique<FileSource>(out.archive);
    if (!hd_pack::read_zip_index(*source, out.index, out.error)) {
        discard_download(config, file);
        out.error = "this file is not an archive the game can open";
        out.unsupported = true;
        return out;
    }
    out.contents = classify(out.index);
    if (out.contents.kind == Kind::Unsupported) {
        discard_download(config, file);
        out.error = out.contents.reason;
        out.unsupported = true;
        return out;
    }
    if (out.contents.kind == Kind::Textures) {
        out.ok = true;
        return out;
    }

    const fs::path dir = unpack_dir(config, file);
    fs::remove_all(dir, ec);
    std::vector<Package> found;
    std::string packageError;
    if (out.contents.wholeFileIsDusk) {
        Package package;
        package.fileName = file.name;
        if (inspect_package(out.archive, package, packageError)) found.push_back(std::move(package));
    } else {
        progress.set_status("Unpacking");
        if (!enough_space(config, dir, out.contents.unpackedBytes, out.error)) return out;
        // Our own names on the card; the author's is only shown.
        std::vector<ExtractJob> jobs;
        for (std::size_t i = 0; i < out.contents.packages.size(); ++i) {
            jobs.push_back({&out.index.entries[out.contents.packages[i]], std::to_string(i) + ".dusk"});
        }
        ExtractOptions options;
        options.canceled = [&] { return progress.cancel.load(); };
        if (!hd_pack::extract_entries(*source, out.index, jobs, dir, options, out.error)) {
            fs::remove_all(dir, ec);
            return out;
        }
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            Package package;
            package.fileName = base_name(slashes(jobs[i].entry->name));
            if (inspect_package(dir / jobs[i].name, package, packageError)) found.push_back(std::move(package));
        }
    }
    source.reset();
    if (found.empty()) {
        discard_download(config, file);
        out.error = packageError.empty() ? "there is no usable .dusk in this file" : packageError;
        out.unsupported = true;
        return out;
    }
    out.packages = choose_packages(found);
    if (out.packages.empty()) {
        discard_download(config, file);
        out.error = "No Switch-compatible version: this mod's code is built only for " + found.front().platforms + ".";
        out.unsupported = true;
        return out;
    }
    out.ok = true;
    return out;
}

// --- Textures -----------------------------------------------------------------------------------------------
Outcome install_textures(const Config& config, const Mod& mod, const File& file, const Prepared& prepared,
                         Progress& progress) {
    Outcome out;
    Record& record = out.record;
    record.modId = mod.id;
    record.fileId = file.id;
    record.modName = mod.name;
    record.author = mod.author;
    record.pageUrl = mod.pageUrl;
    record.fileName = file.name;
    record.added = file.added;

    std::vector<ExtractJob> jobs;
    std::set<std::string> used;  // the card's filesystem does not tell upper from lower case
    std::uint64_t bytes = 0;
    for (const TextureFolder& folder : prepared.contents.folders) {
        if (!folder.selected) continue;
        record.folders.push_back(folder.path);
        for (const std::size_t i : folder.entries) {
            const ZipEntry& entry = prepared.index.entries[i];
            std::string name = slashes(entry.name);
            if (!used.insert(lower(name)).second) continue;
            bytes += entry.size;
            jobs.push_back({&entry, std::move(name)});
        }
    }
    if (jobs.empty()) {
        out.error = "no folder is selected";
        return out;
    }
    const fs::path dir = texture_dir(config, mod.id, file.id);
    if (!enough_space(config, dir, bytes, out.error)) return out;
    std::error_code ec;
    FileSource source(prepared.archive);
    fs::remove_all(dir, ec);  // a reinstall with other folders starts clean; the folder is only ours
    progress.set_status("Unpacking");
    progress.totalBytes = prepared.archive.empty() ? 0 : source.size();
    progress.doneBytes = 0;
    ExtractOptions options;
    options.canceled = [&] { return progress.cancel.load(); };
    options.read = [&](std::size_t n) { progress.doneBytes += n; };
    options.done = [&](const ExtractJob& job) {
        record.files[job.name] = {job.entry->crc, job.entry->size};
        ++out.written;
    };
    if (!hd_pack::extract_entries(source, prepared.index, std::move(jobs), dir, options, out.error)) {
        fs::remove_all(dir, ec);
        fs::remove(dir.parent_path(), ec);
        return out;
    }
    out.ok = true;
    return out;
}

bool remove_textures(const Config& config, const Record& record) {
    const fs::path root = texture_dir(config, record.modId, record.fileId);
    std::error_code ec;
    bool ok = true;
    std::set<fs::path> dirs;
    for (const auto& [name, f] : record.files) {
        if (!hd_pack::safe_relative_path(name)) continue;
        const fs::path path = root / fs::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size()));
        fs::remove(path, ec);
        ok = ok && !fs::exists(path, ec);
        for (fs::path dir = path.parent_path(); dir != root && dir.native().size() > root.native().size();
             dir = dir.parent_path())
        {
            dirs.insert(dir);
        }
    }
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) fs::remove(*it, ec);  // only when empty; deepest first
    fs::remove(root, ec);
    fs::remove(root.parent_path(), ec);
    return ok;
}

// --- MD5 (RFC 1321) -----------------------------------------------------------------------------------------
namespace {

// GameBanana publishes MD5 only. It guards against a damaged download, not against an attacker.
class Md5 {
public:
    void update(const std::uint8_t* p, std::size_t n) {
        m_total += n;
        while (n > 0) {
            const std::size_t take = std::min(n, sizeof m_block - m_used);
            std::memcpy(m_block + m_used, p, take);
            m_used += take;
            p += take;
            n -= take;
            if (m_used == sizeof m_block) {
                transform();
                m_used = 0;
            }
        }
    }
    std::string finish() {
        const std::uint64_t bits = m_total * 8;
        const std::uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (m_used != 56) update(&zero, 1);
        std::uint8_t length[8];
        for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>(bits >> (8 * i));
        update(length, 8);
        std::string out;
        for (const std::uint32_t word : m_state) {
            for (int i = 0; i < 4; ++i) {
                const std::uint8_t b = static_cast<std::uint8_t>(word >> (8 * i));
                out += {"0123456789abcdef"[b >> 4], "0123456789abcdef"[b & 15]};
            }
        }
        return out;
    }

private:
    void transform() {
        static constexpr std::uint8_t kShift[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
        static constexpr std::array<std::uint32_t, 64> kTable = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
        std::uint32_t m[16];
        for (int i = 0; i < 16; ++i) {
            m[i] = m_block[i * 4] | (m_block[i * 4 + 1] << 8) | (m_block[i * 4 + 2] << 16) |
                   (static_cast<std::uint32_t>(m_block[i * 4 + 3]) << 24);
        }
        std::uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t f;
            int g;
            switch (i / 16) {
            case 0: f = (b & c) | (~b & d); g = i; break;
            case 1: f = (d & b) | (~d & c); g = (5 * i + 1) % 16; break;
            case 2: f = b ^ c ^ d; g = (3 * i + 5) % 16; break;
            default: f = c ^ (b | ~d); g = (7 * i) % 16; break;
            }
            const std::uint32_t sum = a + f + kTable[static_cast<std::size_t>(i)] + m[g];
            const int s = kShift[i / 16][i % 4];
            a = d;
            d = c;
            c = b;
            b += (sum << s) | (sum >> (32 - s));
        }
        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
    }
    std::uint32_t m_state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::uint8_t m_block[64] = {};
    std::size_t m_used = 0;
    std::uint64_t m_total = 0;
};

}  // namespace

std::string md5_text(std::string_view data) {
    Md5 md5;
    md5.update(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    return md5.finish();
}

std::string md5_file(const fs::path& path, const std::function<bool()>& canceled) {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) return {};
    Md5 md5;
    std::vector<std::uint8_t> buffer(1u << 20);
    for (std::size_t n; (n = std::fread(buffer.data(), 1, buffer.size(), f)) > 0;) {
        if (canceled && canceled()) break;
        md5.update(buffer.data(), n);
    }
    std::fclose(f);
    return md5.finish();
}

}  // namespace dusk::gamebanana
