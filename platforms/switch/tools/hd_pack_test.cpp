// aleks2 (hd-pack-lab): host test for src/dusk/hd_pack/hd_pack_core.cpp.
// A fake GameBanana + transfer.it (MEGA) serving an AES-CTR encrypted zip built here: first install, nothing to
// do on a second run, an update that only fetches what changed, a hotfix, a cut in the middle and a resume,
// unsafe and inactive entries, removal. With --real: check() against the real pack and a partial install
// (one folder) whose CRCs must match.
#include "dusk/hd_pack/hd_pack_core.hpp"

#include <miniz.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>

namespace fs = std::filesystem;
using namespace dusk::hd_pack;

static int g_failures = 0;
#define EXPECT(cond)                                                                    \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << __FILE__ << ":" << __LINE__ << ": FAILED: " #cond << "\n";     \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

static std::string base64url(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : in) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(t[(acc >> bits) & 63]);
        }
    }
    if (bits > 0) out.push_back(t[(acc << (6 - bits)) & 63]);
    return out;
}

static std::string texture(int seed, std::size_t size) {
    std::mt19937 rng(static_cast<unsigned>(seed));
    std::string s(size, '\0');
    for (std::size_t i = 0; i < size; ++i) s[i] = static_cast<char>((i % 97 < 60) ? 'A' + (i % 7) : rng() & 0xff);
    return s;
}

struct ZipFile {
    std::string name;
    std::string data;
    bool store = false;
};
static std::string make_zip(const std::vector<ZipFile>& files) {
    mz_zip_archive zip{};
    EXPECT(mz_zip_writer_init_heap(&zip, 0, 1 << 20));
    for (const auto& f : files) {
        EXPECT(mz_zip_writer_add_mem(&zip, f.name.c_str(), f.data.data(), f.data.size(),
                                     f.store ? MZ_NO_COMPRESSION : MZ_DEFAULT_LEVEL));
    }
    void* buf = nullptr;
    size_t size = 0;
    EXPECT(mz_zip_writer_finalize_heap_archive(&zip, &buf, &size));
    std::string out(static_cast<char*>(buf), size);
    mz_free(buf);
    mz_zip_writer_end(&zip);
    return out;
}

// --- fake servers -------------------------------------------------------------------------------------------
struct FakeWorld final : Net {
    struct Pack {
        std::string handle, node, encrypted, url;
        std::uint8_t key[16], nonce[8];
    };
    std::string gbJson;
    std::map<std::uint64_t, std::string> gbFiles;  // GameBanana id -> bytes
    std::map<std::string, Pack> packs;             // transfer handle -> pack
    int rangeReads = 0;
    int failAfterRanges = -1;  // a cut in the middle
    std::uint64_t rangeBytes = 0;

    void add_pack(const std::string& handle, const std::string& zip, int seed) {
        Pack p;
        p.handle = handle;
        p.node = "N" + handle.substr(0, 7);
        p.url = "https://fake.mega/dl/" + handle;
        std::mt19937 rng(static_cast<unsigned>(seed));
        std::string raw(32, '\0');
        for (auto& c : raw) c = static_cast<char>(rng() & 0xff);
        for (int i = 0; i < 16; ++i) p.key[i] = static_cast<std::uint8_t>(raw[i] ^ raw[i + 16]);
        std::memcpy(p.nonce, raw.data() + 16, 8);
        p.encrypted = zip;
        ctr_xor(p.key, p.nonce, 0, reinterpret_cast<std::uint8_t*>(p.encrypted.data()), p.encrypted.size());
        packs[handle] = p;
        packKeys[handle] = "xyz:" + base64url(raw);
    }
    std::map<std::string, std::string> packKeys;

    bool get(const std::string& url, std::size_t maxBytes, std::string& body, std::string& error) override {
        if (url.find("gamebanana.com/apiv11") != std::string::npos) {
            body = gbJson;
            return true;
        }
        if (const auto at = url.find("gamebanana.com/dl/"); at != std::string::npos) {
            const auto it = gbFiles.find(std::stoull(url.substr(at + 18)));
            if (it == gbFiles.end()) {
                error = "404";
                return false;
            }
            body = it->second;
            return body.size() <= maxBytes;
        }
        for (auto& [h, p] : packs) {
            if (url.rfind(p.url + "/", 0) != 0) continue;
            const std::string range = url.substr(p.url.size() + 1);
            const auto dash = range.find('-');
            const std::uint64_t a = std::stoull(range.substr(0, dash)), b = std::stoull(range.substr(dash + 1));
            if (failAfterRanges >= 0 && rangeReads >= failAfterRanges) {
                error = "connection reset";
                return false;
            }
            ++rangeReads;
            if (b >= p.encrypted.size() || a > b) {
                error = "416";
                return false;
            }
            body = p.encrypted.substr(a, b - a + 1);
            rangeBytes += body.size();
            return true;
        }
        error = "unknown url " + url;
        return false;
    }
    bool post(const std::string& url, const std::string& payload, std::size_t, std::string& body,
              std::string& error) override {
        const auto at = url.find("x=");
        const auto it = packs.find(url.substr(at + 2));
        if (it == packs.end()) {
            body = "-9";
            return true;
        }
        const Pack& p = it->second;
        if (payload.find("\"a\":\"f\"") != std::string::npos) {
            body = R"([{"f":[{"h":"F)" + p.handle + R"(","t":1},{"h":")" + p.node + R"(","t":0,"s":)" +
                   std::to_string(p.encrypted.size()) + R"(,"k":")" + packKeys[p.handle] + R"("}]}])";
            return true;
        }
        if (payload.find("\"a\":\"g\"") != std::string::npos && payload.find(p.node) != std::string::npos) {
            body = R"([{"s":)" + std::to_string(p.encrypted.size()) + R"(,"g":")" + p.url + R"("}])";
            return true;
        }
        error = "bad request";
        return false;
    }
};

static std::string shortcut_zip(const std::string& handle) {
    return make_zip({{"Dusklight HD PC.url", "[InternetShortcut]\r\nURL=https://transfer.it/t/" + handle + "\r\n"}});
}

static std::string gb_json(const std::string& files) {
    return R"({"_sName":"Dusklight HD","_sVersion":"0.9.3","_aFiles":[)" + files + "]}";
}
static std::string gb_file(std::uint64_t id, const std::string& name, const std::string& desc, std::size_t size,
                           long added) {
    return R"({"_idRow":)" + std::to_string(id) + R"(,"_sFile":")" + name + R"(","_nFilesize":)" +
           std::to_string(size) + R"(,"_sDescription":")" + desc + R"(","_tsDateAdded":)" + std::to_string(added) +
           "}";
}

static std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void unit_tests() {
    EXPECT(aes_self_test());
    // CTR at an offset equals the same bytes of a full pass.
    std::uint8_t key[16] = {1, 2, 3}, nonce[8] = {9, 8, 7};
    std::string all = texture(1, 5000), part;
    std::string enc = all;
    ctr_xor(key, nonce, 0, reinterpret_cast<std::uint8_t*>(enc.data()), enc.size());
    part = enc.substr(4096, 500);
    ctr_xor(key, nonce, 4096, reinterpret_cast<std::uint8_t*>(part.data()), part.size());
    EXPECT(part == all.substr(4096, 500));

    EXPECT(transfer_handle("https://transfer.it/t/eaIw3e5VlDZC") == std::string("eaIw3e5VlDZC"));
    EXPECT(!transfer_handle("https://transfer.it/t/eaIw3e5VlDZC?password=x"));
    EXPECT(!transfer_handle("https://evil.example/t/eaIw3e5VlDZC"));
    EXPECT(url_from_shortcut_zip(shortcut_zip("abcdEFGH1234")) == "https://transfer.it/t/abcdEFGH1234");

    EXPECT(safe_relative_path("1 - Characters & Enemies/Misc/tex1_8x8_ab_0.dds"));
    EXPECT(!safe_relative_path("../x.dds"));
    EXPECT(!safe_relative_path("a/../../x.dds"));
    EXPECT(!safe_relative_path("/abs.dds"));
    EXPECT(!safe_relative_path("C:/x.dds"));

    // The real GameBanana listing as of 2026-12-14.
    std::string error;
    const auto real = pick_pc_release(
        gb_json(gb_file(1919813, "dusklight_hd_installer_v52.zip", "Windows Easy Installer V5.2", 14000000, 1) + "," +
                gb_file(1919574, "dusklight_hd_20_pc.zip", "MANUAL INSTALL PC 2.0", 323, 2) + "," +
                gb_file(1919760, "android_easy_installer_apk.zip", "Android Easy Installer 2.0", 15000000, 3) + "," +
                gb_file(1919564, "dusklight_hd_android-mobile_20.zip", "Dusklight HD Android Mobile 2.0", 347, 4) +
                "," + gb_file(1919685, "dusklight_hd_20_pbr.zip", "PBR 2.0 PC (ALL TEXTURES)", 325, 5) + "," +
                gb_file(1926250, "pbr_mod_167b3.zip", "PBR.dusk MOD (Win/Linux/mac/Android)", 7000000, 6)),
        error);
    EXPECT(real && real->manual.id == 1919574 && real->versionText == "2.0" && real->hotfixes.empty());
    // Version from the file name only, hotfixes of the same version only, newest copy of each number.
    const auto picked = pick_pc_release(
        gb_json(gb_file(1, "dusklight_hd_124_pc.zip", "manual install pc", 300, 1) + "," +
                gb_file(2, "fix.zip", "Hotfix 1.24 WINDOWS 2", 100, 2) + "," +
                gb_file(3, "fix1.zip", "Hotfix 1.24 WINDOWS 1", 100, 3) + "," +
                gb_file(4, "fix1b.7z", "Latest Hotfix 1.24 WINDOWS 1", 100, 4) + "," +
                gb_file(5, "old.zip", "Hotfix 1.23 WINDOWS 3", 100, 5) + "," +
                gb_file(6, "and.zip", "Hotfix 1.24 ANDROID 1", 100, 6)),
        error);
    EXPECT(picked && picked->versionText == "1.24+h1+h2" && picked->hotfixes.size() == 2 &&
           picked->hotfixes[0].id == 4 && picked->hotfixes[1].id == 2);
}

static Config test_config(const fs::path& root) {
    Config c;
    c.installDir = root / "texture_replacements" / "Dusklight HD";
    c.manifestPath = root / "hd_pack" / "manifest.json";
    c.chunkBytes = 64 * 1024;  // many chunks, so the streamer crosses entry and chunk borders
    c.gapBytes = 4096;
    c.spaceMargin = 0;
    return c;
}

static void world_tests() {
    const fs::path root = fs::temp_directory_path() / "dusk-hd-pack-world";
    std::error_code ec;
    fs::remove_all(root, ec);
    Config config = test_config(root);

    // v2.0
    std::vector<ZipFile> v1 = {
        {"1 - Characters & Enemies/", ""},
        {"1 - Characters & Enemies/Link/tex1_64x64_aaaa_0.dds", texture(1, 300000)},
        {"1 - Characters & Enemies/Link/tex1_64x64_bbbb_0.dds", texture(2, 150000)},
        {"2 - Environments & Objects/Field/tex1_256x256_cccc_14.dds", texture(3, 700000)},
        {"2 - Environments & Objects/Field/stored.png", texture(4, 20000), true},
        {"2 - Environments & Objects/Field/empty.dds", "", true},
        {"6 - Inactive Alt Textures/Grass/tex1_64x64_dddd_0.dds", texture(5, 80000)},
        {"readme.txt", "hello"},
        {"x/../../evil.dds", "boom"},
    };
    FakeWorld world;
    world.add_pack("eaIw3e5VlDZC", make_zip(v1), 11);
    world.gbFiles[1919574] = shortcut_zip("eaIw3e5VlDZC");
    world.gbJson = gb_json(gb_file(1919574, "dusklight_hd_20_pc.zip", "MANUAL INSTALL PC 2.0", 323, 100));

    Progress progress;
    const Check before = check(config, world, progress);
    EXPECT(before.ok && before.version == "2.0" && before.files == 5 && before.installedVersion.empty());

    Outcome first = install(config, world, progress);
    if (!first.ok) std::cerr << "first install: " << first.error << "\n";
    EXPECT(first.ok && first.written == 5 && first.removed == 0);
    const fs::path hd = config.installDir;
    EXPECT(read_file(hd / "1 - Characters & Enemies/Link/tex1_64x64_aaaa_0.dds") == texture(1, 300000));
    EXPECT(read_file(hd / "2 - Environments & Objects/Field/tex1_256x256_cccc_14.dds") == texture(3, 700000));
    EXPECT(read_file(hd / "2 - Environments & Objects/Field/stored.png") == texture(4, 20000));
    EXPECT(fs::exists(hd / "2 - Environments & Objects/Field/empty.dds"));
    EXPECT(!fs::exists(hd / "6 - Inactive Alt Textures"));
    EXPECT(!fs::exists(hd / "readme.txt"));
    EXPECT(!fs::exists(root / "texture_replacements" / "evil.dds") && !fs::exists(root / "evil.dds"));
    Manifest m;
    EXPECT(load_manifest(config.manifestPath, m) && m.complete && m.version == "2.0" && m.files.size() == 5);

    // Second run: nothing to download.
    world.rangeBytes = 0;
    Outcome again = install(config, world, progress);
    EXPECT(again.ok && again.upToDate && again.written == 0 && again.kept == 5);
    EXPECT(world.rangeBytes < 70000);  // only the end of the zip (directory)

    // A file deleted by hand comes back on the next run.
    fs::remove(hd / "1 - Characters & Enemies/Link/tex1_64x64_bbbb_0.dds");
    Outcome repair = install(config, world, progress);
    EXPECT(repair.ok && repair.written == 1);

    // v2.1: b changed, a removed, e added; only those are fetched.
    std::vector<ZipFile> v2 = {
        {"1 - Characters & Enemies/Link/tex1_64x64_bbbb_0.dds", texture(22, 150000)},
        {"2 - Environments & Objects/Field/tex1_256x256_cccc_14.dds", texture(3, 700000)},
        {"2 - Environments & Objects/Field/stored.png", texture(4, 20000), true},
        {"2 - Environments & Objects/Field/empty.dds", "", true},
        {"texture_replacements/4 - UI & HUD/tex1_32x32_eeee_0.dds", texture(6, 40000)},
    };
    world.packs.clear();
    world.add_pack("u2GbCDhh0JBL", make_zip(v2), 12);
    world.gbFiles[2000001] = shortcut_zip("u2GbCDhh0JBL");
    world.gbJson = gb_json(gb_file(1919574, "dusklight_hd_20_pc.zip", "MANUAL INSTALL PC 2.0", 323, 100) + "," +
                           gb_file(2000001, "dusklight_hd_21_pc.zip", "MANUAL INSTALL PC 2.1", 323, 200));
    world.rangeBytes = 0;
    Outcome update = install(config, world, progress);
    if (!update.ok) std::cerr << "update: " << update.error << "\n";
    EXPECT(update.ok && update.version == "2.1" && update.written == 2 && update.removed == 1 && update.kept == 3);
    EXPECT(!fs::exists(hd / "1 - Characters & Enemies/Link/tex1_64x64_aaaa_0.dds"));
    EXPECT(read_file(hd / "1 - Characters & Enemies/Link/tex1_64x64_bbbb_0.dds") == texture(22, 150000));
    EXPECT(read_file(hd / "4 - UI & HUD/tex1_32x32_eeee_0.dds") == texture(6, 40000));
    EXPECT(world.rangeBytes < 300000);  // not the 700 KB texture again

    // A hotfix (a plain zip on GameBanana) overrides one file.
    world.gbFiles[2000002] = make_zip({{"2 - Environments & Objects/Field/tex1_256x256_cccc_14.dds", texture(33, 9000)}});
    world.gbJson = gb_json(gb_file(2000001, "dusklight_hd_21_pc.zip", "MANUAL INSTALL PC 2.1", 323, 200) + "," +
                           gb_file(2000002, "hotfix.zip", "Hotfix 2.1 WINDOWS 1", 9000, 300));
    Outcome hot = install(config, world, progress);
    if (!hot.ok) std::cerr << "hotfix: " << hot.error << "\n";
    EXPECT(hot.ok && hot.version == "2.1+h1" && hot.written == 1);
    EXPECT(read_file(hd / "2 - Environments & Objects/Field/tex1_256x256_cccc_14.dds") == texture(33, 9000));

    // A cut in the middle of a fresh install, then a resume that only fetches the rest.
    fs::remove_all(root, ec);
    std::vector<ZipFile> big;
    for (int i = 0; i < 40; ++i) {
        big.push_back({"2 - Environments & Objects/Big/tex1_128x128_" + std::to_string(1000 + i) + "_0.dds",
                       texture(100 + i, 90000)});
    }
    world.packs.clear();
    world.add_pack("eaIw3e5VlDZC", make_zip(big), 13);
    world.gbJson = gb_json(gb_file(1919574, "dusklight_hd_20_pc.zip", "MANUAL INSTALL PC 2.0", 323, 100));
    world.rangeReads = 0;
    world.failAfterRanges = 20;
    Outcome cut = install(config, world, progress);
    EXPECT(!cut.ok && cut.written > 0 && cut.written < 40);
    Manifest partial;
    EXPECT(load_manifest(config.manifestPath, partial) && !partial.complete);
    int parts = 0;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator(); ++it) {
        if (it->path().extension() == ".part") ++parts;
    }
    EXPECT(parts == 0);
    world.failAfterRanges = -1;
    world.rangeBytes = 0;
    Outcome resume = install(config, world, progress);
    if (!resume.ok) std::cerr << "resume: " << resume.error << "\n";
    EXPECT(resume.ok && resume.written + cut.written >= 40 && resume.kept + resume.written == 40);
    for (int i = 0; i < 40; ++i) {
        EXPECT(read_file(config.installDir / ("2 - Environments & Objects/Big/tex1_128x128_" + std::to_string(1000 + i) +
                                              "_0.dds")) == texture(100 + i, 90000));
    }

    // Not enough space: nothing written.
    fs::remove_all(root, ec);
    Config tight = config;
    tight.freeSpace = [](const fs::path&) { return std::uint64_t{1000}; };
    Outcome full = install(tight, world, progress);
    EXPECT(!full.ok && full.error.find("space") != std::string::npos && !fs::exists(config.installDir / "2 - Environments & Objects"));

    // Cancel.
    progress.cancel = true;
    Outcome canceled = install(config, world, progress);
    EXPECT(!canceled.ok && canceled.error == "canceled");
    progress.cancel = false;

    // Remove: only what it installed; another texture next to it stays.
    EXPECT(install(config, world, progress).ok);
    fs::create_directories(root / "texture_replacements" / "Mine");
    std::ofstream(root / "texture_replacements" / "Mine" / "tex1_8x8_ffff_0.dds") << "mine";
    std::ofstream(config.installDir / "user-note.txt") << "keep";
    Outcome gone = remove(config);
    EXPECT(gone.ok && gone.removed == 40);
    EXPECT(!fs::exists(config.installDir / "2 - Environments & Objects"));
    EXPECT(fs::exists(config.installDir / "user-note.txt"));
    EXPECT(fs::exists(root / "texture_replacements" / "Mine" / "tex1_8x8_ffff_0.dds"));
    EXPECT(!fs::exists(config.manifestPath));
    fs::remove_all(root, ec);
}

// --- real network (curl), only with --real ---------------------------------------------------------------------
struct CurlNet final : Net {
    static bool run(const std::string& args, std::string& body, std::string& error) {
        const fs::path out = fs::temp_directory_path() / "dusk-hd-pack-curl.bin";
        const std::string cmd = "curl -sSfL --max-time 600 -A 'Mozilla/5.0' -o '" + out.string() + "' " + args;
        if (std::system(cmd.c_str()) != 0) {
            error = "curl failed";
            return false;
        }
        body = read_file(out);
        return true;
    }
    bool get(const std::string& url, std::size_t, std::string& body, std::string& error) override {
        return run("'" + url + "'", body, error);
    }
    bool post(const std::string& url, const std::string& payload, std::size_t, std::string& body,
              std::string& error) override {
        return run("-H 'Content-Type: application/json' --data '" + payload + "' '" + url + "'", body, error);
    }
};

static void real_tests(const std::string& folder) {
    CurlNet net;
    Config config = test_config(fs::temp_directory_path() / "dusk-hd-pack-real");
    config.chunkBytes = 8u << 20;
    config.gapBytes = 1u << 20;
    config.spaceMargin = 0;
    Progress progress;
    const Check c = check(config, net, progress);
    std::cout << "real check: ok=" << c.ok << " version=" << c.version << " files=" << c.files
              << " download=" << (c.bytes >> 20) << " MB " << c.error << "\n";
    EXPECT(c.ok && c.files > 4000);
    config.filter = [&](const std::string& name) { return name.rfind(folder, 0) == 0; };
    const Outcome o = install(config, net, progress);
    std::cout << "real partial install (" << folder << "): ok=" << o.ok << " written=" << o.written
              << " downloaded=" << (o.downloadedBytes >> 20) << " MB " << o.error << "\n";
    EXPECT(o.ok && o.written > 0);
    const Outcome again = install(config, net, progress);
    EXPECT(again.ok && again.upToDate);
    remove(config);
}

int main(int argc, char** argv) {
    unit_tests();
    world_tests();
    if (argc > 1 && std::string(argv[1]) == "--real") {
        real_tests(argc > 2 ? argv[2] : "4 - UI & HUD/Menus");
    }
    if (g_failures == 0) std::cout << "hd_pack: all passed\n";
    return g_failures == 0 ? 0 : 1;
}
