// aleks2 (hd-pack-lab): see hd_pack_core.hpp and docs/investigaciones/hd-pack-instalador.md.
#include "dusk/hd_pack/hd_pack_core.hpp"

#include <miniz.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <system_error>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace dusk::hd_pack {
namespace fs = std::filesystem;

// --- AES-128 (encryption only: CTR needs nothing else) ------------------------------------------------------
namespace {

constexpr std::uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82,
    0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96,
    0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb,
    0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff,
    0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32,
    0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
    0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e,
    0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16};

std::uint8_t xtime(std::uint8_t v) { return static_cast<std::uint8_t>((v << 1) ^ ((v & 0x80) ? 0x1b : 0)); }

struct Aes128 {
    std::uint8_t rk[176];
    explicit Aes128(const std::uint8_t key[16]) {
        std::memcpy(rk, key, 16);
        std::uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4) {
            std::uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
            if (i % 16 == 0) {
                const std::uint8_t first = t[0];
                t[0] = static_cast<std::uint8_t>(kSbox[t[1]] ^ rcon);
                t[1] = kSbox[t[2]];
                t[2] = kSbox[t[3]];
                t[3] = kSbox[first];
                rcon = xtime(rcon);
            }
            for (int j = 0; j < 4; ++j) {
                rk[i + j] = static_cast<std::uint8_t>(rk[i - 16 + j] ^ t[j]);
            }
        }
    }
    void encrypt(const std::uint8_t in[16], std::uint8_t out[16]) const {
        std::uint8_t s[16];
        for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(in[i] ^ rk[i]);
        for (int round = 1; round <= 10; ++round) {
            std::uint8_t t[16];
            // SubBytes + ShiftRows (column-major state)
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    t[c * 4 + r] = kSbox[s[((c + r) % 4) * 4 + r]];
                }
            }
            if (round != 10) {
                for (int c = 0; c < 4; ++c) {
                    std::uint8_t* col = t + c * 4;
                    const std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                    const std::uint8_t all = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
                    col[0] = static_cast<std::uint8_t>(a0 ^ all ^ xtime(static_cast<std::uint8_t>(a0 ^ a1)));
                    col[1] = static_cast<std::uint8_t>(a1 ^ all ^ xtime(static_cast<std::uint8_t>(a1 ^ a2)));
                    col[2] = static_cast<std::uint8_t>(a2 ^ all ^ xtime(static_cast<std::uint8_t>(a2 ^ a3)));
                    col[3] = static_cast<std::uint8_t>(a3 ^ all ^ xtime(static_cast<std::uint8_t>(a3 ^ a0)));
                }
            }
            for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(t[i] ^ rk[round * 16 + i]);
        }
        std::memcpy(out, s, 16);
    }
};

void make_counter(const std::uint8_t nonce[8], std::uint64_t block, std::uint8_t ctr[16]) {
    std::memcpy(ctr, nonce, 8);
    for (int i = 0; i < 8; ++i) ctr[15 - i] = static_cast<std::uint8_t>(block >> (8 * i));
}

}  // namespace

void ctr_xor(const std::uint8_t key[16], const std::uint8_t nonce[8], std::uint64_t offset, std::uint8_t* data,
             std::size_t size) {
    std::uint8_t ctr[16];
    make_counter(nonce, offset / 16, ctr);
#ifdef __SWITCH__
    Aes128CtrContext context;
    aes128CtrContextCreate(&context, key, ctr);
    aes128CtrCrypt(&context, data, data, size);
#else
    const Aes128 aes(key);
    std::uint64_t block = offset / 16;
    std::uint8_t stream[16];
    for (std::size_t at = 0; at < size; at += 16, ++block) {
        make_counter(nonce, block, ctr);
        aes.encrypt(ctr, stream);
        const std::size_t n = std::min<std::size_t>(16, size - at);
        for (std::size_t i = 0; i < n; ++i) data[at + i] ^= stream[i];
    }
#endif
}

bool aes_self_test() {
    // FIPS-197 appendix C.1
    const std::uint8_t key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    const std::uint8_t plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    const std::uint8_t expect[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                     0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    std::uint8_t out[16];
    Aes128(key).encrypt(plain, out);
    return std::memcmp(out, expect, 16) == 0;
}

// --- MEGA / transfer.it -------------------------------------------------------------------------------------
namespace {

std::string base64url_decode(std::string_view text) {
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '-' || c == '+') v = 62;
        else if (c == '_' || c == '/') v = 63;
        else if (c == '=') break;
        else continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xff));
        }
    }
    return out;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool ends_with_ci(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && lower(text.substr(text.size() - suffix.size())) == lower(suffix);
}

}  // namespace

bool parse_mega_key(std::string_view text, std::uint8_t key[16], std::uint8_t nonce[8]) {
    if (const auto colon = text.rfind(':'); colon != std::string_view::npos) text.remove_prefix(colon + 1);
    const std::string raw = base64url_decode(text);
    if (raw.size() < 32) return false;
    for (int i = 0; i < 16; ++i) key[i] = static_cast<std::uint8_t>(raw[i] ^ raw[i + 16]);
    std::memcpy(nonce, raw.data() + 16, 8);
    return true;
}

std::optional<std::string> transfer_handle(std::string_view url) {
    for (const std::string_view host : {"https://transfer.it/t/", "https://transfer.io/t/"}) {
        if (url.substr(0, host.size()) != host) continue;
        std::string_view rest = url.substr(host.size());
        const auto end = rest.find_first_of("?#/");
        const std::string_view handle = rest.substr(0, end);
        if (end != std::string_view::npos && lower(rest.substr(end)).find("password") != std::string::npos) {
            return std::nullopt;
        }
        if (handle.size() < 8 || handle.size() > 32) return std::nullopt;
        for (const char c : handle) {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') return std::nullopt;
        }
        return std::string(handle);
    }
    return std::nullopt;
}

std::string url_from_shortcut_zip(const std::string& zipBytes) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, zipBytes.data(), zipBytes.size(), 0)) return {};
    std::string found;
    int files = 0;
    for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&zip); i < n; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
        ++files;
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip, i, &stat) || !ends_with_ci(stat.m_filename, ".url") ||
            stat.m_uncomp_size > 4096)
        {
            continue;
        }
        std::size_t size = 0;
        void* data = mz_zip_reader_extract_to_heap(&zip, i, &size, 0);
        if (data == nullptr) continue;
        const std::string text(static_cast<const char*>(data), size);
        mz_free(data);
        std::size_t at = 0;
        while (at < text.size()) {
            std::size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(at, end - at);
            at = end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (lower(line.substr(0, 4)) == "url=") found = line.substr(4);
        }
    }
    mz_zip_reader_end(&zip);
    return files == 1 ? found : std::string{};
}

// --- GameBanana ---------------------------------------------------------------------------------------------
namespace {

std::vector<std::string> words(std::string_view text) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '.') {
            cur.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::optional<std::vector<int>> parse_version(std::string word) {
    while (!word.empty() && word.back() == '.') word.pop_back();
    if (word.empty() || !std::isdigit(static_cast<unsigned char>(word[0]))) return std::nullopt;
    std::vector<int> out;
    int value = 0;
    bool digit = false;
    for (const char c : word) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            value = value * 10 + (c - '0');
            digit = true;
            if (value > 100000) return std::nullopt;
        } else if (c == '.' && digit) {
            out.push_back(value);
            value = 0;
            digit = false;
        } else {
            return std::nullopt;
        }
    }
    if (!digit) return std::nullopt;
    out.push_back(value);
    return out;
}

std::string version_text(const std::vector<int>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? "." : "") + std::to_string(v[i]);
    return out;
}

int compare_versions(std::vector<int> a, std::vector<int> b) {
    const std::size_t n = std::max(a.size(), b.size());
    a.resize(n, 0);
    b.resize(n, 0);
    return a < b ? -1 : (a > b ? 1 : 0);
}

bool archive_name(std::string_view name) { return ends_with_ci(name, ".zip") || ends_with_ci(name, ".7z"); }

// "MANUAL INSTALL PC 2.0" (or dusklight_hd_20_pc.zip): PC, not PBR, not Android/mobile, not an installer.
std::optional<std::vector<int>> manual_pc_version(const PackFile& file) {
    if (!archive_name(file.name)) return std::nullopt;
    const auto w = words(file.description + " " + file.name);
    auto has = [&](std::string_view word) { return std::find(w.begin(), w.end(), word) != w.end(); };
    const std::string all = lower(file.description + " " + file.name);
    if (!has("manual") || has("pbr") || has("android") || has("mobile") || has("hotfix") ||
        all.find("installer") != std::string::npos || all.find("pbr") != std::string::npos)
    {
        return std::nullopt;
    }
    if (!has("pc") && all.find("_pc") == std::string::npos) return std::nullopt;
    for (const auto& word : words(file.description)) {
        if (word.find('.') != std::string::npos) {
            if (auto v = parse_version(word)) return v;
        }
    }
    // dusklight_hd_20_pc.zip: the first digit is the major version, the rest the minor.
    for (const auto& word : words(file.name)) {
        std::string digits;
        for (const char c : word) {
            if (std::isdigit(static_cast<unsigned char>(c))) digits.push_back(c);
        }
        if (digits.size() >= 2 && digits.size() <= 4 && digits.size() == word.size()) {
            return std::vector<int>{digits[0] - '0', std::stoi(digits.substr(1))};
        }
    }
    return std::nullopt;
}

// "Hotfix 2.0 WINDOWS 1"
std::optional<std::pair<std::vector<int>, int>> windows_hotfix(const PackFile& file) {
    if (!archive_name(file.name)) return std::nullopt;
    const auto w = words(file.description);
    for (std::size_t i = 0; i + 3 < w.size(); ++i) {
        if (w[i] != "hotfix") continue;
        const auto version = parse_version(w[i + 1]);
        if (!version || version->size() < 2 || w[i + 2] != "windows") continue;
        const auto number = parse_version(w[i + 3]);
        if (!number || number->size() != 1 || (*number)[0] < 1) continue;
        return std::make_pair(*version, (*number)[0]);
    }
    return std::nullopt;
}

}  // namespace

std::optional<Release> pick_pc_release(std::string_view json, std::string& error) {
    const auto doc = nlohmann::json::parse(json, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("_aFiles") || !doc["_aFiles"].is_array()) {
        error = "GameBanana did not list the pack's files";
        return std::nullopt;
    }
    std::vector<PackFile> files;
    for (const auto& f : doc["_aFiles"]) {
        if (!f.is_object()) continue;
        PackFile file;
        file.id = f.value("_idRow", std::uint64_t{0});
        file.name = f.value("_sFile", std::string{});
        file.description = f.contains("_sDescription") && f["_sDescription"].is_string()
                               ? f["_sDescription"].get<std::string>()
                               : std::string{};
        file.size = f.value("_nFilesize", std::uint64_t{0});
        file.added = f.value("_tsDateAdded", std::int64_t{0});
        if (file.id != 0 && !file.name.empty()) files.push_back(std::move(file));
    }
    std::optional<Release> best;
    for (const auto& file : files) {
        const auto version = manual_pc_version(file);
        if (!version) continue;
        if (!best || compare_versions(*version, best->version) > 0 ||
            (compare_versions(*version, best->version) == 0 && file.added > best->manual.added))
        {
            best = Release{*version, version_text(*version), file, {}};
        }
    }
    if (!best) {
        error = "GameBanana has no PC manual install of the pack";
        return std::nullopt;
    }
    std::map<int, PackFile> hotfixes;
    for (const auto& file : files) {
        const auto hit = windows_hotfix(file);
        if (!hit || compare_versions(hit->first, best->version) != 0) continue;
        auto it = hotfixes.find(hit->second);
        if (it == hotfixes.end() || file.added > it->second.added) hotfixes[hit->second] = file;
    }
    for (auto& [number, file] : hotfixes) {
        best->hotfixes.push_back(file);
        best->versionText += "+h" + std::to_string(number);
    }
    return best;
}

// --- Sources ------------------------------------------------------------------------------------------------
namespace {

class MemorySource final : public Source {
public:
    explicit MemorySource(std::string bytes) : m_bytes(std::move(bytes)) {}
    std::uint64_t size() const override { return m_bytes.size(); }
    bool read(std::uint64_t offset, std::size_t size, std::string& out, std::string& error) override {
        if (offset > m_bytes.size() || size > m_bytes.size() - offset) {
            error = "read past the end of the archive";
            return false;
        }
        out.assign(m_bytes, static_cast<std::size_t>(offset), size);
        return true;
    }

private:
    std::string m_bytes;
};

class MegaSource final : public Source {
public:
    MegaSource(Net& net, std::string url, std::uint64_t size, const std::uint8_t key[16], const std::uint8_t nonce[8])
        : m_net(net), m_url(std::move(url)), m_size(size) {
        std::memcpy(m_key, key, 16);
        std::memcpy(m_nonce, nonce, 8);
    }
    std::uint64_t size() const override { return m_size; }
    bool read(std::uint64_t offset, std::size_t size, std::string& out, std::string& error) override {
        if (size == 0) {
            out.clear();
            return true;
        }
        if (offset > m_size || size > m_size - offset) {
            error = "read past the end of the archive";
            return false;
        }
        const std::uint64_t begin = offset & ~std::uint64_t{15};
        const std::uint64_t end = offset + size - 1;
        const std::size_t want = static_cast<std::size_t>(end - begin + 1);
        std::string body;
        for (int attempt = 0;; ++attempt) {
            if (m_net.get(m_url + "/" + std::to_string(begin) + "-" + std::to_string(end), want + 1024, body, error) &&
                body.size() == want)
            {
                break;
            }
            if (error.empty()) error = "short read (" + std::to_string(body.size()) + " of " + std::to_string(want) + ")";
            if (attempt == 2) return false;
            error.clear();
        }
        ctr_xor(m_key, m_nonce, begin, reinterpret_cast<std::uint8_t*>(body.data()), body.size());
        out.assign(body, static_cast<std::size_t>(offset - begin), size);
        return true;
    }

private:
    Net& m_net;
    std::string m_url;
    std::uint64_t m_size;
    std::uint8_t m_key[16];
    std::uint8_t m_nonce[8];
};

bool mega_call(Net& net, const Config& config, const std::string& handle, const std::string& payload,
               nlohmann::json& reply, std::string& error) {
    std::string body;
    if (!net.post(config.megaApi + handle, payload, 4u << 20, body, error)) {
        error = "transfer.it: " + error;
        return false;
    }
    reply = nlohmann::json::parse(body, nullptr, false);
    if (reply.is_number_integer()) {
        error = "transfer.it error " + std::to_string(reply.get<std::int64_t>());
        return false;
    }
    if (reply.is_discarded() || !reply.is_array() || reply.empty()) {
        error = "transfer.it sent an unexpected reply";
        return false;
    }
    if (reply[0].is_number_integer()) {
        error = "transfer.it error " + std::to_string(reply[0].get<std::int64_t>());
        return false;
    }
    reply = reply[0];
    return true;
}

std::unique_ptr<Source> open_transfer(const Config& config, Net& net, const std::string& handle, std::string& error) {
    nlohmann::json list;
    if (!mega_call(net, config, handle, R"([{"a":"f","c":1,"r":1}])", list, error)) return nullptr;
    if (!list.contains("f") || !list["f"].is_array()) {
        error = "transfer.it did not list the pack";
        return nullptr;
    }
    const nlohmann::json* best = nullptr;
    for (const auto& node : list["f"]) {
        if (!node.is_object() || node.value("t", -1) != 0 || !node.contains("h") || !node.contains("k")) continue;
        if (best == nullptr || node.value("s", std::uint64_t{0}) > best->value("s", std::uint64_t{0})) best = &node;
    }
    if (best == nullptr) {
        error = "transfer.it listed no file";
        return nullptr;
    }
    std::uint8_t key[16], nonce[8];
    if (!parse_mega_key((*best)["k"].get<std::string>(), key, nonce)) {
        error = "transfer.it gave no usable key";
        return nullptr;
    }
    nlohmann::json link;
    const std::string node = (*best)["h"].get<std::string>();
    if (!mega_call(net, config, handle, R"([{"a":"g","n":")" + node + R"(","g":1,"ssl":1}])", link, error)) {
        return nullptr;
    }
    if (!link.contains("g") || !link["g"].is_string() || link["g"].get<std::string>().rfind("https://", 0) != 0) {
        error = "transfer.it gave no download link";
        return nullptr;
    }
    return std::make_unique<MegaSource>(net, link["g"].get<std::string>(), link.value("s", std::uint64_t{0}), key,
                                        nonce);
}

}  // namespace

std::unique_ptr<Source> memory_source(std::string bytes) { return std::make_unique<MemorySource>(std::move(bytes)); }

std::unique_ptr<Source> open_pack_source(const Config& config, Net& net, const PackFile& file, std::string& error) {
    constexpr std::uint64_t kInMemory = 256ull << 20;
    if (file.size > kInMemory) {
        error = file.name + " is too big to read straight from GameBanana";
        return nullptr;
    }
    std::string bytes;
    if (!net.get(config.gamebananaDownload + std::to_string(file.id), static_cast<std::size_t>(kInMemory), bytes,
                 error))
    {
        error = "GameBanana: " + error;
        return nullptr;
    }
    if (bytes.size() <= (1u << 20)) {
        const std::string url = url_from_shortcut_zip(bytes);
        if (!url.empty()) {
            const auto handle = transfer_handle(url);
            if (!handle) {
                error = "the pack link is not a public transfer.it link: " + url;
                return nullptr;
            }
            return open_transfer(config, net, *handle, error);
        }
    }
    return memory_source(std::move(bytes));
}

// --- Zip index ----------------------------------------------------------------------------------------------
namespace {
std::uint16_t le16(const char* p) {
    return static_cast<std::uint16_t>(static_cast<std::uint8_t>(p[0]) | (static_cast<std::uint8_t>(p[1]) << 8));
}
std::uint32_t le32(const char* p) { return le16(p) | (static_cast<std::uint32_t>(le16(p + 2)) << 16); }
std::uint64_t le64(const char* p) { return le32(p) | (static_cast<std::uint64_t>(le32(p + 4)) << 32); }
}  // namespace

bool read_zip_index(Source& source, ZipIndex& index, std::string& error) {
    index = {};
    const std::uint64_t size = source.size();
    if (size < 22) {
        error = "the pack is not a zip";
        return false;
    }
    const std::size_t tailSize = static_cast<std::size_t>(std::min<std::uint64_t>(size, 65557 + 20));
    std::string tail;
    if (!source.read(size - tailSize, tailSize, tail, error)) return false;
    std::size_t eocd = std::string::npos;
    for (std::size_t i = tail.size() - 22 + 1; i-- > 0;) {
        if (le32(tail.data() + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos) {
        error = "the pack is not a zip (no end record)";
        return false;
    }
    std::uint64_t count = le16(tail.data() + eocd + 10);
    std::uint64_t cdSize = le32(tail.data() + eocd + 12);
    std::uint64_t cdOffset = le32(tail.data() + eocd + 16);
    if (eocd >= 20 && le32(tail.data() + eocd - 20) == 0x07064b50) {
        const std::uint64_t z64 = le64(tail.data() + eocd - 20 + 8);
        std::string rec;
        if (!source.read(z64, 56, rec, error)) return false;
        if (le32(rec.data()) != 0x06064b50) {
            error = "bad zip64 end record";
            return false;
        }
        count = le64(rec.data() + 32);
        cdSize = le64(rec.data() + 40);
        cdOffset = le64(rec.data() + 48);
    }
    if (cdOffset > size || cdSize > size - cdOffset || cdSize > (256ull << 20)) {
        error = "the pack's directory is out of range";
        return false;
    }
    std::string cd;
    if (!source.read(cdOffset, static_cast<std::size_t>(cdSize), cd, error)) return false;
    std::size_t p = 0;
    index.entries.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(count, 1u << 20)));
    for (std::uint64_t i = 0; i < count; ++i) {
        if (p + 46 > cd.size() || le32(cd.data() + p) != 0x02014b50) {
            error = "the pack's directory is damaged";
            return false;
        }
        const char* h = cd.data() + p;
        ZipEntry e;
        e.method = le16(h + 10);
        e.crc = le32(h + 16);
        e.compressedSize = le32(h + 20);
        e.size = le32(h + 24);
        const std::size_t nameLen = le16(h + 28), extraLen = le16(h + 30), commentLen = le16(h + 32);
        e.localOffset = le32(h + 42);
        if (p + 46 + nameLen + extraLen + commentLen > cd.size()) {
            error = "the pack's directory is damaged";
            return false;
        }
        e.name.assign(h + 46, nameLen);
        // zip64 extra field: the 0xFFFFFFFF values, in order
        const char* x = h + 46 + nameLen;
        for (std::size_t at = 0; at + 4 <= extraLen;) {
            const std::uint16_t id = le16(x + at), len = le16(x + at + 2);
            if (at + 4 + len > extraLen) break;
            if (id == 0x0001) {
                std::size_t q = at + 4;
                auto take = [&](std::uint64_t& field) {
                    if (field == 0xffffffffu && q + 8 <= at + 4 + len) {
                        field = le64(x + q);
                        q += 8;
                    }
                };
                take(e.size);
                take(e.compressedSize);
                take(e.localOffset);
            }
            at += 4 + len;
        }
        e.directory = !e.name.empty() && (e.name.back() == '/' || e.name.back() == '\\');
        index.entries.push_back(std::move(e));
        p += 46 + nameLen + extraLen + commentLen;
    }
    index.centralOffset = cdOffset;
    return true;
}

bool safe_relative_path(std::string_view name) {
    if (name.empty() || name.size() > 512 || name[0] == '/' || name[0] == '\\') return false;
    if (name.find(':') != std::string_view::npos) return false;
    std::size_t at = 0;
    while (at <= name.size()) {
        std::size_t end = name.find_first_of("/\\", at);
        if (end == std::string_view::npos) end = name.size();
        const std::string_view part = name.substr(at, end - at);
        if (part == "." || part == "..") return false;
        for (const char c : part) {
            if (static_cast<unsigned char>(c) < 32) return false;
        }
        at = end + 1;
    }
    return true;
}

namespace {
std::string relative_name(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    if (lower(name.substr(0, 21)) == "texture_replacements/") name.erase(0, 21);
    return name;
}
}  // namespace

bool wanted_entry(const ZipEntry& entry, bool includeInactive) {
    if (entry.directory || (entry.method != 0 && entry.method != 8)) return false;
    const std::string name = relative_name(entry.name);
    if (!safe_relative_path(name) || (!ends_with_ci(name, ".dds") && !ends_with_ci(name, ".png"))) return false;
    if (!includeInactive && lower(name).find("inactive alt textures/") != std::string::npos) return false;
    return true;
}

// --- Manifest -----------------------------------------------------------------------------------------------
bool load_manifest(const fs::path& path, Manifest& manifest) {
    manifest = {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    const auto doc = nlohmann::json::parse(in, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return false;
    manifest.version = doc.value("version", std::string{});
    manifest.complete = doc.value("complete", false);
    if (doc.contains("files") && doc["files"].is_object()) {
        for (const auto& [name, f] : doc["files"].items()) {
            if (f.is_array() && f.size() == 2) {
                manifest.files[name] = {f[0].get<std::uint32_t>(), f[1].get<std::uint64_t>()};
            }
        }
    }
    return true;
}

bool save_manifest(const fs::path& path, const Manifest& manifest) {
    nlohmann::json doc;
    doc["format"] = 1;
    doc["version"] = manifest.version;
    doc["complete"] = manifest.complete;
    auto& files = doc["files"] = nlohmann::json::object();
    for (const auto& [name, f] : manifest.files) files[name] = {f.crc, f.size};
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << doc.dump();
        if (!out.flush()) return false;
    }
    fs::remove(path, ec);
    fs::rename(temp, path, ec);
    return !ec;
}

// --- Install ------------------------------------------------------------------------------------------------
namespace {

fs::path to_path(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

struct Want {
    std::size_t source = 0;
    const ZipEntry* entry = nullptr;
};

struct Plan {
    Release release;
    std::string apiBody;
    std::vector<std::unique_ptr<Source>> sources;
    std::vector<ZipIndex> indexes;
    std::map<std::string, Want> wanted;  // relative name -> where it comes from
    std::vector<std::string> todo;       // names to write
    std::vector<std::string> stale;      // names in the manifest no longer in the pack
    std::uint64_t todoBytes = 0;         // compressed
    std::uint64_t todoSize = 0;          // uncompressed
    Manifest manifest;
};

bool on_disk(const fs::path& path, std::uint64_t size) {
    std::error_code ec;
    const auto s = fs::file_size(path, ec);
    return !ec && s == size;
}

bool make_plan(const Config& config, Net& net, Progress& progress, Plan& plan, std::string& error) {
    progress.set_status("Checking GameBanana");
    std::string body;
    if (!net.get(config.gamebananaApi, 4u << 20, body, error)) {
        error = "GameBanana: " + error;
        return false;
    }
    const auto release = pick_pc_release(body, error);
    if (!release) return false;
    plan.release = *release;
    plan.apiBody = body;
    std::vector<PackFile> parts{release->manual};
    parts.insert(parts.end(), release->hotfixes.begin(), release->hotfixes.end());
    for (const PackFile& part : parts) {
        progress.set_status("Opening " + part.name);
        auto source = config.openSource ? config.openSource(part, error) : open_pack_source(config, net, part, error);
        if (!source) return false;
        ZipIndex index;
        if (!read_zip_index(*source, index, error)) {
            error = part.name + ": " + error;
            return false;
        }
        plan.sources.push_back(std::move(source));
        plan.indexes.push_back(std::move(index));
    }
    for (std::size_t s = 0; s < plan.indexes.size(); ++s) {
        for (const ZipEntry& e : plan.indexes[s].entries) {
            if (!wanted_entry(e, config.includeInactive)) continue;
            std::string name = relative_name(e.name);
            if (!config.filter || config.filter(name)) plan.wanted[std::move(name)] = {s, &e};
        }
    }
    load_manifest(config.manifestPath, plan.manifest);
    for (const auto& [name, want] : plan.wanted) {
        const auto it = plan.manifest.files.find(name);
        const bool same = it != plan.manifest.files.end() && it->second.crc == want.entry->crc &&
                          it->second.size == want.entry->size &&
                          on_disk(config.installDir / to_path(name), want.entry->size);
        if (!same) {
            plan.todo.push_back(name);
            plan.todoBytes += want.entry->compressedSize;
            plan.todoSize += want.entry->size;
        }
    }
    for (const auto& [name, f] : plan.manifest.files) {
        if (!plan.wanted.contains(name)) plan.stale.push_back(name);
    }
    return true;
}

// Feeds a run of the archive (in order) and writes the entries it was given as they go by.
class Streamer {
public:
    using Job = ExtractJob;
    using Done = std::function<void(const Job&)>;

    Streamer(const fs::path& root, std::vector<Job> jobs, std::uint64_t start, Done done)
        : m_root(root), m_jobs(std::move(jobs)), m_pos(start), m_done(std::move(done)) {}
    ~Streamer() { abandon(); }

    bool feed(const std::uint8_t* p, std::size_t n, std::string& error) {
        while (n > 0 && m_index < m_jobs.size()) {
            const ZipEntry& e = *m_jobs[m_index].entry;
            switch (m_state) {
            case State::Seek: {
                if (m_pos > e.localOffset) {
                    error = "the pack's entries overlap";
                    return false;
                }
                const std::size_t skip = static_cast<std::size_t>(std::min<std::uint64_t>(n, e.localOffset - m_pos));
                p += skip;
                n -= skip;
                m_pos += skip;
                if (m_pos == e.localOffset) {
                    m_state = State::Header;
                    m_header.clear();
                    m_headerNeed = 30;
                }
                break;
            }
            case State::Header: {
                const std::size_t take = std::min(n, m_headerNeed - m_header.size());
                m_header.append(reinterpret_cast<const char*>(p), take);
                p += take;
                n -= take;
                m_pos += take;
                if (m_header.size() < m_headerNeed) break;
                if (m_headerNeed == 30) {
                    if (le32(m_header.data()) != 0x04034b50) {
                        error = "bad local header for " + m_jobs[m_index].name;
                        return false;
                    }
                    m_headerNeed = 30 + le16(m_header.data() + 26) + le16(m_header.data() + 28);
                    if (m_headerNeed > 30) break;
                }
                if (!open(error)) return false;
                m_state = State::Data;
                m_left = e.compressedSize;
                if (m_left == 0 && !finish(error)) return false;
                break;
            }
            case State::Data: {
                const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(n, m_left));
                m_left -= take;
                if (!consume(p, take, m_left > 0, error)) return false;
                p += take;
                n -= take;
                m_pos += take;
                if (m_left == 0 && !finish(error)) return false;
                break;
            }
            }
        }
        m_pos += n;  // bytes after the last job
        return true;
    }
    bool finished() const { return m_index == m_jobs.size(); }

private:
    enum class State { Seek, Header, Data };

    bool open(std::string& error) {
        const Job& job = m_jobs[m_index];
        m_dest = m_root / to_path(job.name);
        m_temp = m_dest;
        m_temp += ".part";
        std::error_code ec;
        const fs::path dir = m_dest.parent_path();
        if (!m_dirs.contains(dir.native())) {
            fs::create_directories(dir, ec);
            m_dirs.insert(dir.native());
        }
        m_file = std::fopen(m_temp.string().c_str(), "wb");
        if (m_file == nullptr) {
            error = "cannot write " + job.name;
            return false;
        }
        std::setvbuf(m_file, nullptr, _IOFBF, 256 * 1024);
        tinfl_init(&m_inflate);
        m_dictAt = 0;
        m_crc = MZ_CRC32_INIT;
        m_written = 0;
        m_inflateDone = false;
        return true;
    }

    bool write(const std::uint8_t* p, std::size_t n, std::string& error) {
        if (n == 0) return true;
        if (std::fwrite(p, 1, n, m_file) != n) {
            error = "the card is full or cannot be written";
            return false;
        }
        m_crc = static_cast<std::uint32_t>(mz_crc32(m_crc, p, n));
        m_written += n;
        return true;
    }

    bool consume(const std::uint8_t* p, std::size_t n, bool more, std::string& error) {
        const ZipEntry& e = *m_jobs[m_index].entry;
        if (e.method == 0) return write(p, n, error);
        while (!m_inflateDone) {
            std::size_t in = n, out = TINFL_LZ_DICT_SIZE - m_dictAt;
            const tinfl_status status = tinfl_decompress(&m_inflate, p, &in, m_dict, m_dict + m_dictAt, &out,
                                                         more ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            p += in;
            n -= in;
            if (!write(m_dict + m_dictAt, out, error)) return false;
            m_dictAt = (m_dictAt + out) & (TINFL_LZ_DICT_SIZE - 1);
            if (status < TINFL_STATUS_DONE) {
                error = "corrupt data in " + m_jobs[m_index].name;
                return false;
            }
            if (status == TINFL_STATUS_DONE) {
                m_inflateDone = true;
                break;
            }
            if (status == TINFL_STATUS_NEEDS_MORE_INPUT && n == 0) break;
        }
        return true;
    }

    bool finish(std::string& error) {
        const Job& job = m_jobs[m_index];
        const ZipEntry& e = *job.entry;
        const bool closed = std::fclose(m_file) == 0;
        m_file = nullptr;
        std::error_code ec;
        if (!closed || m_written != e.size || m_crc != e.crc || (e.method == 8 && !m_inflateDone)) {
            fs::remove(m_temp, ec);
            error = closed ? "check failed for " + job.name : "the card is full or cannot be written";
            return false;
        }
        fs::remove(m_dest, ec);
        fs::rename(m_temp, m_dest, ec);
        if (ec) {
            fs::remove(m_temp, ec);
            error = "cannot place " + job.name;
            return false;
        }
        m_done(job);
        ++m_index;
        m_state = State::Seek;
        return true;
    }

    void abandon() {
        if (m_file != nullptr) {
            std::fclose(m_file);
            m_file = nullptr;
            std::error_code ec;
            fs::remove(m_temp, ec);
        }
    }

    fs::path m_root;
    std::vector<Job> m_jobs;
    std::uint64_t m_pos;
    Done m_done;
    std::size_t m_index = 0;
    State m_state = State::Seek;
    std::string m_header;
    std::size_t m_headerNeed = 30;
    std::uint64_t m_left = 0;
    fs::path m_dest, m_temp;
    std::set<fs::path::string_type> m_dirs;
    std::FILE* m_file = nullptr;
    tinfl_decompressor m_inflate{};
    std::uint8_t m_dict[TINFL_LZ_DICT_SIZE];
    std::size_t m_dictAt = 0;
    std::uint32_t m_crc = 0;
    std::uint64_t m_written = 0;
    bool m_inflateDone = false;
};

std::uint64_t free_bytes(const Config& config) {
    if (config.freeSpace) return config.freeSpace(config.installDir);
    std::error_code ec;
    fs::path probe = config.installDir;
    while (!probe.empty() && !fs::exists(probe, ec)) probe = probe.parent_path();
    const auto info = fs::space(probe.empty() ? fs::path(".") : probe, ec);
    return ec ? 0 : info.available;
}

}  // namespace

bool extract_entries(Source& source, const ZipIndex& index, std::vector<ExtractJob> jobs, const fs::path& root,
                     const ExtractOptions& options, std::string& error) {
    // Where each entry's bytes end: the next entry's header (or the directory).
    std::vector<std::uint64_t> starts;
    for (const ZipEntry& e : index.entries) starts.push_back(e.localOffset);
    starts.push_back(index.centralOffset);
    std::sort(starts.begin(), starts.end());
    auto span_end = [&](const ZipEntry& e) {
        const auto it = std::upper_bound(starts.begin(), starts.end(), e.localOffset);
        return it == starts.end() ? index.centralOffset : *it;
    };
    std::sort(jobs.begin(), jobs.end(),
              [](const auto& a, const auto& b) { return a.entry->localOffset < b.entry->localOffset; });
    // Runs of jobs whose bytes are close enough to read in one pass.
    std::size_t i = 0;
    while (i < jobs.size()) {
        std::size_t j = i + 1;
        std::uint64_t runEnd = span_end(*jobs[i].entry);
        while (j < jobs.size() && jobs[j].entry->localOffset <= runEnd + options.gapBytes) {
            runEnd = std::max(runEnd, span_end(*jobs[j].entry));
            ++j;
        }
        const std::uint64_t runStart = jobs[i].entry->localOffset;
        std::vector<ExtractJob> runJobs(jobs.begin() + static_cast<std::ptrdiff_t>(i),
                                        jobs.begin() + static_cast<std::ptrdiff_t>(j));
        // On the heap: tinfl's state and window are ~45 KB, too much for a worker's stack on Switch.
        auto streamer = std::make_unique<Streamer>(root, std::move(runJobs), runStart, [&](const ExtractJob& job) {
            if (options.done) options.done(job);
        });
        std::string chunk;
        for (std::uint64_t at = runStart; at < runEnd && !streamer->finished();) {
            if (options.canceled && options.canceled()) {
                error = "canceled";
                return false;
            }
            const std::size_t want =
                static_cast<std::size_t>(std::min<std::uint64_t>(options.chunkBytes, runEnd - at));
            if (options.beforeRead) options.beforeRead();
            if (!source.read(at, want, chunk, error) ||
                !streamer->feed(reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size(), error))
            {
                return false;
            }
            at += want;
            if (options.read) options.read(want);
        }
        if (!streamer->finished()) {
            error = "the pack ended early";
            return false;
        }
        i = j;
    }
    return true;
}

Check check(const Config& config, Net& net, Progress& progress) {
    Check result;
    Plan plan;
    if (!make_plan(config, net, progress, plan, result.error)) return result;
    result.ok = true;
    result.version = plan.release.versionText;
    result.installedVersion = plan.manifest.version;
    result.files = static_cast<std::uint32_t>(plan.todo.size());
    result.bytes = plan.todoBytes;
    preview_image(plan.apiBody, result.previewUrl, result.previewWidth, result.previewHeight);
    return result;
}

void preview_image(const std::string& apiBody, std::string& url, std::uint32_t& width, std::uint32_t& height) {
    url.clear();
    width = height = 0;
    const auto doc = nlohmann::json::parse(apiBody, nullptr, false);
    if (!doc.is_object() || !doc.contains("_aPreviewMedia")) return;
    const auto& media = doc["_aPreviewMedia"];
    if (!media.is_object() || !media.contains("_aImages") || !media["_aImages"].is_array()) return;
    for (const auto& img : media["_aImages"]) {
        if (!img.is_object()) continue;
        const std::string base = img.value("_sBaseUrl", std::string{});
        if (base.rfind("https://", 0) != 0) continue;
        std::string file = img.value("_sFile530", std::string{});
        if (!file.empty()) {
            width = img.value("_wFile530", 0u);
            height = img.value("_hFile530", 0u);
        } else {
            file = img.value("_sFile", std::string{});
        }
        if (file.empty() || file.find('/') != std::string::npos) continue;
        url = base + "/" + file;
        return;
    }
}

Outcome install(const Config& config, Net& net, Progress& progress) {
    Outcome result;
    Plan plan;
    if (!make_plan(config, net, progress, plan, result.error)) return result;
    result.version = plan.release.versionText;
    Manifest& manifest = plan.manifest;
    if (manifest.version != plan.release.versionText) manifest.complete = false;

    std::error_code ec;
    for (const std::string& name : plan.stale) {
        fs::remove(config.installDir / to_path(name), ec);
        manifest.files.erase(name);
        ++result.removed;
    }
    result.kept = static_cast<std::uint32_t>(plan.wanted.size() - plan.todo.size());
    if (plan.todo.empty()) {
        manifest.version = plan.release.versionText;
        manifest.complete = true;
        save_manifest(config.manifestPath, manifest);
        result.ok = true;
        result.upToDate = result.removed == 0;
        progress.set_status("Up to date");
        return result;
    }
    const std::uint64_t free = free_bytes(config);
    if (free < plan.todoSize + config.spaceMargin) {
        result.error = "not enough free space: needs " + std::to_string((plan.todoSize + config.spaceMargin) >> 20) +
                       " MB, has " + std::to_string(free >> 20) + " MB";
        return result;
    }

    progress.totalBytes = plan.todoBytes;
    progress.totalFiles = static_cast<std::uint32_t>(plan.todo.size());
    progress.doneBytes = 0;
    progress.doneFiles = 0;
    std::uint32_t sinceSave = 0;

    for (std::size_t s = 0; s < plan.sources.size(); ++s) {
        std::vector<ExtractJob> jobs;
        for (const std::string& name : plan.todo) {
            const Want& want = plan.wanted[name];
            if (want.source == s) jobs.push_back({want.entry, name});
        }
        ExtractOptions options;
        options.chunkBytes = config.chunkBytes;
        options.gapBytes = config.gapBytes;
        options.canceled = [&] { return progress.cancel.load(); };
        options.beforeRead = [&] { progress.set_status("Downloading " + plan.release.versionText); };
        options.read = [&](std::size_t bytes) {
            result.downloadedBytes += bytes;
            progress.doneBytes += bytes;
        };
        options.done = [&](const ExtractJob& job) {
            manifest.files[job.name] = {job.entry->crc, job.entry->size};
            ++result.written;
            ++progress.doneFiles;
            if (++sinceSave >= 64) {
                save_manifest(config.manifestPath, manifest);
                sinceSave = 0;
            }
        };
        if (!extract_entries(*plan.sources[s], plan.indexes[s], std::move(jobs), config.installDir, options,
                             result.error))
        {
            save_manifest(config.manifestPath, manifest);
            return result;
        }
    }
    manifest.version = plan.release.versionText;
    manifest.complete = true;
    if (!save_manifest(config.manifestPath, manifest)) {
        result.error = "cannot save the pack's manifest";
        return result;
    }
    progress.set_status("Installed " + plan.release.versionText);
    result.ok = true;
    return result;
}

Outcome remove(const Config& config) {
    Outcome result;
    Manifest manifest;
    load_manifest(config.manifestPath, manifest);
    std::error_code ec;
    for (const auto& [name, f] : manifest.files) {
        if (fs::remove(config.installDir / to_path(name), ec)) ++result.removed;
    }
    // Empty folders left behind, deepest first.
    std::vector<fs::path> dirs;
    for (auto it = fs::recursive_directory_iterator(config.installDir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (it->is_directory(ec)) dirs.push_back(it->path());
    }
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
        return a.native().size() > b.native().size();
    });
    for (const auto& dir : dirs) fs::remove(dir, ec);  // only succeeds when empty
    fs::remove(config.installDir, ec);
    fs::remove(config.manifestPath, ec);
    result.ok = true;
    return result;
}

}  // namespace dusk::hd_pack
