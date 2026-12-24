// aleks2 (gamebanana-mods): see gb_archive.hpp and docs/investigaciones/gamebanana-mods.md.
#include "dusk/gamebanana/gb_archive.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <miniz.h>

extern "C" {  // platforms/switch/third_party/libarchive/la_guard.h, without its liblzma part
void dusk_la_set_budget(std::size_t bytes, std::size_t* peak);
}

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <string_view>
#include <system_error>
#include <vector>

namespace dusk::gamebanana {
namespace fs = std::filesystem;
namespace {

struct Close {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using FilePtr = std::unique_ptr<std::FILE, Close>;

constexpr std::size_t kReadBytes = 256u << 10, kDataBytes = 128u << 10;

bool seek_to(std::FILE* f, std::int64_t offset, int whence) {
#if defined(_WIN32)
    return _fseeki64(f, offset, whence) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), whence) == 0;
#endif
}

// --- What libarchive reads from -----------------------------------------------------------------------------
struct Input {
    FilePtr file;
    std::vector<char> buffer = std::vector<char>(kReadBytes);
    std::int64_t size = 0, at = 0;
    const RepackOptions* options = nullptr;
    bool canceled = false, failed = false;
};

la_ssize_t on_read(archive* a, void* data, const void** out) {
    auto& in = *static_cast<Input*>(data);
    if (in.options->canceled && in.options->canceled()) {
        in.canceled = true;
        archive_set_error(a, EIO, "canceled");
        return ARCHIVE_FATAL;
    }
    const std::size_t n = std::fread(in.buffer.data(), 1, in.buffer.size(), in.file.get());
    if (n == 0 && std::ferror(in.file.get())) {
        in.failed = true;
        archive_set_error(a, EIO, "read error");
        return ARCHIVE_FATAL;
    }
    in.at += static_cast<std::int64_t>(n);
    if (in.options->position) in.options->position(static_cast<std::uint64_t>(in.at));
    *out = in.buffer.data();
    return static_cast<la_ssize_t>(n);
}

la_int64_t on_seek(archive*, void* data, la_int64_t offset, int whence) {
    auto& in = *static_cast<Input*>(data);
    const std::int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? in.at : in.size;
    if (offset < -base || offset > in.size - base) return ARCHIVE_FATAL;  // never outside the file
    if (!seek_to(in.file.get(), base + offset, SEEK_SET)) return ARCHIVE_FATAL;
    return in.at = base + offset;
}

la_int64_t on_skip(archive* a, void* data, la_int64_t request) {
    auto& in = *static_cast<Input*>(data);
    const std::int64_t n = std::clamp<std::int64_t>(request, 0, in.size - in.at);
    return n != 0 && on_seek(a, data, n, SEEK_CUR) < 0 ? 0 : n;
}

struct FreeArchive {
    void operator()(archive* a) const { archive_read_free(a); }
};

// --- The .zip it writes: every file stored, no zip64 --------------------------------------------------------
class ZipWriter {
public:
    explicit ZipWriter(const fs::path& path) : m_file(std::fopen(path.string().c_str(), "wb")) {}
    bool open() const { return m_file != nullptr; }
    std::uint64_t size() const { return m_at; }

    bool begin(const std::string& name) {
        m_entries.push_back({name, m_at, 0, 0});
        const std::string header = local_header(m_entries.back());
        return put(header.data(), header.size());
    }
    bool data(const void* p, std::size_t n) {
        Entry& e = m_entries.back();
        e.crc = static_cast<std::uint32_t>(mz_crc32(e.crc, static_cast<const unsigned char*>(p), n));
        e.size += n;
        return put(p, n);
    }
    bool end() {  // the header again, now with the size and the CRC-32
        const std::string header = local_header(m_entries.back());
        return seek_to(m_file.get(), static_cast<std::int64_t>(m_entries.back().offset), SEEK_SET) &&
               std::fwrite(header.data(), 1, header.size(), m_file.get()) == header.size() &&
               seek_to(m_file.get(), 0, SEEK_END);
    }
    bool finish() {
        const std::uint64_t start = m_at;
        for (const Entry& e : m_entries) {
            std::string h;
            le(h, 0x02014b50, 4);
            le(h, 20, 2);
            fields(h, e);
            for (const int zeros : {2, 2, 2, 4}) le(h, 0, zeros);  // comment, disk, attributes
            le(h, e.offset, 4);
            h += e.name;
            if (!put(h.data(), h.size())) return false;
        }
        std::string tail;
        le(tail, 0x06054b50, 4);
        le(tail, 0, 4);
        le(tail, m_entries.size(), 2);
        le(tail, m_entries.size(), 2);
        le(tail, m_at - start, 4);
        le(tail, start, 4);
        le(tail, 0, 2);
        return put(tail.data(), tail.size()) && std::fclose(m_file.release()) == 0;
    }

private:
    struct Entry {
        std::string name;
        std::uint64_t offset = 0, size = 0;
        std::uint32_t crc = 0;
    };
    static void le(std::string& out, std::uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>(value >> (8 * i) & 0xff));
    }
    // What both headers share: version, UTF-8 names, stored, 1980-01-01, CRC, sizes, name length, no extra field.
    static void fields(std::string& h, const Entry& e) {
        le(h, 20, 2);
        le(h, 0x0800, 2);
        le(h, 0, 2);
        le(h, 0, 2);
        le(h, 0x21, 2);
        le(h, e.crc, 4);
        le(h, e.size, 4);
        le(h, e.size, 4);
        le(h, e.name.size(), 2);
        le(h, 0, 2);
    }
    static std::string local_header(const Entry& e) {
        std::string h;
        le(h, 0x04034b50, 4);
        fields(h, e);
        return h + e.name;
    }
    bool put(const void* p, std::size_t n) {
        m_at += n;
        return std::fwrite(p, 1, n, m_file.get()) == n;
    }

    FilePtr m_file;
    std::uint64_t m_at = 0;
    std::vector<Entry> m_entries;
};

constexpr std::string_view kUnsafe = "This archive has unsafe file paths, so nothing in it was installed.";
constexpr std::string_view kDamaged = "This archive is damaged or packed in a way the game cannot open.";
constexpr std::string_view kPassword = "This archive has a password, so the game cannot open it.";
constexpr std::string_view kLinks = "This archive stores files as links to others, which the game cannot unpack.";
constexpr std::string_view kTooBig = "This archive is too big to unpack on the console.";
constexpr std::string_view kWrite = "the card is full or cannot be written";

}  // namespace

ArchiveType archive_type(const fs::path& path) {
    const FilePtr file(std::fopen(path.string().c_str(), "rb"));
    char head[8] = {};
    const std::string_view got(head, file ? std::fread(head, 1, sizeof(head), file.get()) : 0);
    using namespace std::string_view_literals;
    if (got.starts_with("Rar!\x1a\x07\x01\x00"sv)) return ArchiveType::Rar5;
    if (got.starts_with("Rar!\x1a\x07\x00"sv)) return ArchiveType::Rar4;
    if (got.starts_with("7z\xbc\xaf\x27\x1c"sv)) return ArchiveType::SevenZip;
    return ArchiveType::Other;
}

RepackResult repack_archive(const fs::path& path, const fs::path& outPath, const RepackOptions& options) {
    RepackResult result;
    const ArchiveType type = archive_type(path);
    Input in;
    in.options = &options;
    in.file.reset(std::fopen(path.string().c_str(), "rb"));
    std::error_code ec;
    fs::remove(outPath, ec);
    in.size = static_cast<std::int64_t>(fs::file_size(path, ec));
    const auto bad = [&](std::string_view why) {
        result.error = why;
        result.unsupported = true;
    };
    if (type == ArchiveType::Other || !in.file || ec) {
        if (type == ArchiveType::Other && in.file && !ec) {
            bad(kDamaged);
        } else {
            result.error = "the card could not be read";
        }
        return result;
    }

    dusk_la_set_budget(options.memory, nullptr);
    ZipWriter zip(outPath);
    const auto run = [&] {
        if (!zip.open()) {
            result.error = "the card cannot be written";
            return;
        }
        const std::unique_ptr<archive, FreeArchive> a(archive_read_new());
        // One reader, the one its signature names: none of them gets to guess.
        const int registered = !a                             ? ARCHIVE_FATAL
                               : type == ArchiveType::Rar5     ? archive_read_support_format_rar5(a.get())
                               : type == ArchiveType::Rar4     ? archive_read_support_format_rar(a.get())
                                                               : archive_read_support_format_7zip(a.get());
        // Why libarchive gave up, in the player's words.
        const auto stopped = [&] {
            if (in.canceled) {
                result.error = "canceled";
            } else if (in.failed) {
                result.error = "the card could not be read";
            } else if (!a || archive_errno(a.get()) == ENOMEM) {
                result.error = "there is not enough free memory to unpack it";
            } else {
                bad(archive_read_has_encrypted_entries(a.get()) > 0 ? kPassword : kDamaged);
            }
        };
        if (registered != ARCHIVE_OK) return stopped();
        archive_read_set_callback_data(a.get(), &in);
        archive_read_set_read_callback(a.get(), on_read);
        archive_read_set_skip_callback(a.get(), on_skip);
        archive_read_set_seek_callback(a.get(), on_seek);
        if (archive_read_open1(a.get()) != ARCHIVE_OK) return stopped();

        const auto buffer = std::make_unique<char[]>(kDataBytes);
        for (std::size_t count = 0;; ++count) {
            archive_entry* e = nullptr;
            const int r = archive_read_next_header(a.get(), &e);
            if (r == ARCHIVE_EOF) break;
            if (r != ARCHIVE_OK && r != ARCHIVE_WARN) return stopped();
            if (options.canceled && options.canceled()) {
                in.canceled = true;
                return stopped();
            }
            if (count >= options.maxEntries) return bad(kTooBig);
            const char* raw = archive_entry_pathname_utf8(e);
            if (raw == nullptr) return bad(kUnsafe);
            std::string name(raw);
            std::replace(name.begin(), name.end(), '\\', '/');
            if (archive_entry_filetype(e) == AE_IFDIR) {
                while (!name.empty() && name.back() == '/') name.pop_back();
                if (!name.empty() && !hd_pack::safe_relative_path(name)) return bad(kUnsafe);
                continue;
            }
            if (!hd_pack::safe_relative_path(name)) return bad(kUnsafe);
            const bool sized = archive_entry_size_is_set(e) != 0;
            const std::uint64_t size = sized ? static_cast<std::uint64_t>(std::max<la_int64_t>(0, archive_entry_size(e))) : 0;
            hd_pack::ZipEntry listed;
            listed.name = name;
            listed.size = listed.compressedSize = size;
            result.listing.entries.push_back(listed);
            if (!options.wanted || !options.wanted(name)) continue;
            // rar5 keeps equal files once, the others as references without a size: they would come out empty.
            if (archive_entry_filetype(e) != AE_IFREG || archive_entry_hardlink_utf8(e) != nullptr || !sized) {
                return bad(kLinks);
            }
            if (archive_entry_is_encrypted(e)) return bad(kPassword);
            const std::uint64_t overhead = 1200;  // both headers with a 512-byte name
            if (size > options.maxBytes || zip.size() + size + overhead * (result.written + 2) > options.maxBytes) {
                return bad(kTooBig);
            }
            if (options.hasSpace && !options.hasSpace(size, result.error)) return;
            if (!zip.begin(name)) {
                result.error = kWrite;
                return;
            }
            std::uint64_t got = 0;
            for (;;) {
                const la_ssize_t n = archive_read_data(a.get(), buffer.get(), kDataBytes);
                if (n == 0) break;
                if (n < 0) return stopped();  // a warning too: that is how a bad CRC in a .7z shows
                got += static_cast<std::uint64_t>(n);
                if (got > size) return bad(kDamaged);
                if (!zip.data(buffer.get(), static_cast<std::size_t>(n))) {
                    result.error = kWrite;
                    return;
                }
                if (options.canceled && options.canceled()) {
                    in.canceled = true;
                    return stopped();
                }
            }
            if (got != size) return bad(kDamaged);
            if (!zip.end()) {
                result.error = kWrite;
                return;
            }
            ++result.written;
        }
        if (!zip.finish()) {
            result.error = kWrite;
            return;
        }
        result.ok = true;
    };
    run();
    dusk_la_set_budget(options.memory, &result.peakMemory);
    if (!result.ok) {
        { ZipWriter closed(std::move(zip)); }
        fs::remove(outPath, ec);
    }
    return result;
}

}  // namespace dusk::gamebanana
