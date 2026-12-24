// aleks2 (gamebanana-mods): .rar and .7z files, turned into a plain .zip of our own that the installer then handles
// like any other. The only code that touches libarchive (platforms/switch/third_party/libarchive).
#pragma once

#include "dusk/hd_pack/hd_pack_core.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace dusk::gamebanana {

enum class ArchiveType { Other, Rar4, Rar5, SevenZip };
// By its first bytes, never by its name.
ArchiveType archive_type(const std::filesystem::path& path);

struct RepackOptions {
    // The files to keep; the rest are only listed. Gets a safe relative path with '/'.
    std::function<bool(const std::string&)> wanted;
    std::function<bool()> canceled;
    std::function<void(std::uint64_t)> position;                // bytes of the archive read so far
    std::function<bool(std::uint64_t, std::string&)> hasSpace;  // for this many more bytes
    std::size_t memory = 96u << 20;            // all the unpacker may use: a 32 MB rar5 or 64 MB 7z dictionary
    std::uint64_t maxBytes = 0xf0000000ull;    // unpacked: one file under 4 GB, so FAT32 and no zip64
    std::size_t maxEntries = 60000;
};
struct RepackResult {
    bool ok = false;
    bool unsupported = false;  // the archive itself is the problem: trying again will not help
    std::string error;
    hd_pack::ZipIndex listing;  // every file's name and size, for classify(); not an index of `out`
    std::uint32_t written = 0;
    std::size_t peakMemory = 0;
};
// All or nothing: the first damaged, unsafe or unreadable file stops it and removes `out`.
RepackResult repack_archive(const std::filesystem::path& archive, const std::filesystem::path& out,
                            const RepackOptions& options);

}  // namespace dusk::gamebanana
