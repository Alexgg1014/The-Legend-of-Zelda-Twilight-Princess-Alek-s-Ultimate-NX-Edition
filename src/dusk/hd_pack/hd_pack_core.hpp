// aleks2 (hd-pack-lab): installs and updates Storm's Dusklight HD texture pack from inside the port.
// Portable core (no Switch headers): GameBanana -> transfer.it (MEGA) -> the zip's central directory by range ->
// only the entries that are missing or changed, decrypted (AES-128-CTR) and inflated on the fly into
// texture_replacements/Dusklight HD/. See docs/investigaciones/hd-pack-instalador.md.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dusk::hd_pack {

// Blocking HTTP, called on the installer's worker thread. A GET with a non-empty range asks for bytes
// [begin, end] (inclusive) through MEGA's "/begin-end" suffix, which the caller has already appended.
struct Net {
    virtual ~Net() = default;
    virtual bool get(const std::string& url, std::size_t maxBytes, std::string& body, std::string& error) = 0;
    virtual bool post(const std::string& url, const std::string& payload, std::size_t maxBytes,
                      std::string& body, std::string& error) = 0;
    // Exactly bytes [begin, end] with a Range header (HTTP 206); false when the server will not.
    virtual bool get_range(const std::string&, std::uint64_t, std::uint64_t, std::string&, std::string& error) {
        error = "ranges are not supported here";
        return false;
    }
};

// AES-128-CTR as MEGA uses it: counter = nonce (8 bytes) || block index (8 bytes, big endian).
// `offset` must be a multiple of 16. The Switch build replaces the portable cipher with libnx's.
void ctr_xor(const std::uint8_t key[16], const std::uint8_t nonce[8], std::uint64_t offset, std::uint8_t* data,
             std::size_t size);
// FIPS-197 check of the portable cipher (host test and first use).
bool aes_self_test();

bool parse_mega_key(std::string_view text, std::uint8_t key[16], std::uint8_t nonce[8]);
// "https://transfer.it/t/<handle>" (no password) -> handle.
std::optional<std::string> transfer_handle(std::string_view url);
// The target of the single ".url" inside a small zip, or empty.
std::string url_from_shortcut_zip(const std::string& zipBytes);

// --- GameBanana ---------------------------------------------------------------------------------------------
struct PackFile {
    std::uint64_t id = 0;
    std::string name;
    std::string description;
    std::uint64_t size = 0;
    std::int64_t added = 0;
};
struct Release {
    std::vector<int> version;
    std::string versionText;
    PackFile manual;
    std::vector<PackFile> hotfixes;  // in order, applied after the manual
};
// From the body of /apiv11/Mod/722358?_csvProperties=...,_aFiles: the newest PC manual and its WINDOWS hotfixes.
std::optional<Release> pick_pc_release(std::string_view json, std::string& error);

// --- Zip ----------------------------------------------------------------------------------------------------
struct ZipEntry {
    std::string name;
    std::uint64_t localOffset = 0;
    std::uint64_t compressedSize = 0;
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    std::uint16_t method = 0;
    bool directory = false;
};
struct ZipIndex {
    std::vector<ZipEntry> entries;  // central directory order
    std::uint64_t centralOffset = 0;
};
// Random access to a (possibly remote, encrypted) archive.
struct Source {
    virtual ~Source() = default;
    virtual std::uint64_t size() const = 0;
    // Exactly [offset, offset + size) into `out`.
    virtual bool read(std::uint64_t offset, std::size_t size, std::string& out, std::string& error) = 0;
};
bool read_zip_index(Source& source, ZipIndex& index, std::string& error);

// Streams entries of an archive (in archive order, close ones in one read) to `root`/<name>: each is written to
// <name>.part, checked (size and CRC-32) and renamed. The names must already be safe relative paths. Shared by the HD
// pack and the GameBanana installer (dusk/gamebanana).
struct ExtractJob {
    const ZipEntry* entry = nullptr;
    std::string name;
};
struct ExtractOptions {
    std::size_t chunkBytes = 1u << 20;
    std::size_t gapBytes = 1u << 20;
    std::function<bool()> canceled;
    std::function<void()> beforeRead;
    std::function<void(std::size_t)> read;
    std::function<void(const ExtractJob&)> done;
};
bool extract_entries(Source& source, const ZipIndex& index, std::vector<ExtractJob> jobs,
                     const std::filesystem::path& root, const ExtractOptions& options, std::string& error);

// Entries the installer keeps: .dds/.png, a safe relative path, not in "6 - Inactive Alt Textures" unless asked.
bool wanted_entry(const ZipEntry& entry, bool includeInactive);
bool safe_relative_path(std::string_view name);

// --- Install ------------------------------------------------------------------------------------------------
struct ManifestFile {
    std::uint32_t crc = 0;
    std::uint64_t size = 0;
};
struct Manifest {
    std::string version;
    std::map<std::string, ManifestFile> files;  // relative to the install folder, '/' separators
    bool complete = false;
};
bool load_manifest(const std::filesystem::path& path, Manifest& manifest);
bool save_manifest(const std::filesystem::path& path, const Manifest& manifest);

struct Progress {
    std::atomic<std::uint64_t> doneBytes{0};    // compressed bytes read for the plan
    std::atomic<std::uint64_t> totalBytes{0};
    std::atomic<std::uint32_t> doneFiles{0};
    std::atomic<std::uint32_t> totalFiles{0};
    std::atomic<bool> cancel{false};
    std::mutex mutex;
    std::string status;  // last human-readable step
    void set_status(std::string text) {
        std::lock_guard lock{mutex};
        status = std::move(text);
    }
    std::string get_status() {
        std::lock_guard lock{mutex};
        return status;
    }
};

struct Config {
    std::string gamebananaApi =
        "https://gamebanana.com/apiv11/Mod/722358?_csvProperties=_sName,_sVersion,_aFiles,_aPreviewMedia";
    std::string gamebananaDownload = "https://gamebanana.com/dl/";
    std::string megaApi = "https://bt7.api.mega.co.nz/cs?id=1&x=";
    std::filesystem::path installDir;    // .../texture_replacements/Dusklight HD
    std::filesystem::path manifestPath;  // .../hd_pack/manifest.json
    bool includeInactive = false;
    std::size_t chunkBytes = 8u << 20;
    std::size_t gapBytes = 1u << 20;     // read through gaps smaller than this
    std::uint64_t spaceMargin = 256ull << 20;
    // Free bytes on the install volume; empty = std::filesystem::space.
    std::function<std::uint64_t(const std::filesystem::path&)> freeSpace;
    // Overrides for tests: open a source for a GameBanana file instead of following the real chain.
    std::function<std::unique_ptr<Source>(const PackFile&, std::string&)> openSource;
    // Optional: keep only these names (tests; a partial install of the real pack).
    std::function<bool(const std::string&)> filter;
};

struct Outcome {
    bool ok = false;
    bool upToDate = false;
    std::string version;
    std::uint32_t written = 0;
    std::uint32_t removed = 0;
    std::uint32_t kept = 0;
    std::uint64_t downloadedBytes = 0;
    std::string error;
};

// Finds what the newest release needs (nothing installed: everything) without changing anything.
struct Check {
    bool ok = false;
    std::string version;
    std::string installedVersion;
    std::uint32_t files = 0;
    std::uint64_t bytes = 0;  // download size of what is missing or changed
    std::string error;
    // The mod page's first screenshot (GameBanana's 530-wide JPEG), for the mod browser's card; empty if none.
    std::string previewUrl;
    std::uint32_t previewWidth = 0, previewHeight = 0;
};
// The first screenshot of a GameBanana apiv11 reply with _aPreviewMedia (530 px version when there is one).
void preview_image(const std::string& apiBody, std::string& url, std::uint32_t& width, std::uint32_t& height);
Check check(const Config& config, Net& net, Progress& progress);
Outcome install(const Config& config, Net& net, Progress& progress);
// Deletes what the manifest lists (and the install folder if empty) and the manifest.
Outcome remove(const Config& config);

// Opens the MEGA file behind a GameBanana "manual" (shortcut zip) or the GameBanana file itself.
std::unique_ptr<Source> open_pack_source(const Config& config, Net& net, const PackFile& file, std::string& error);
// A source over bytes in memory (small hotfixes, tests).
std::unique_ptr<Source> memory_source(std::string bytes);

}  // namespace dusk::hd_pack
