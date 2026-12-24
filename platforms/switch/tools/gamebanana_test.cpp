// aleks2 (gamebanana-mods): host test for src/dusk/gamebanana/gb_core.cpp.
// A fake GameBanana serving zips built here: API replies (also malformed ones), what each kind of zip is taken for,
// unsafe paths, a download cut in the middle and resumed, a damaged one, installs, updates and uninstalls.
// With "--real <mod id> <folder>": that mod's page, files and a real install over the network with curl.
#include "dusk/gamebanana/gb_archive.hpp"
#include "dusk/gamebanana/gb_core.hpp"

#include <miniz.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <unistd.h>

namespace fs = std::filesystem;
extern "C" std::size_t dusk_la_in_use(void);

using namespace dusk::gamebanana;
using dusk::hd_pack::Net;
using dusk::hd_pack::memory_source;
using dusk::hd_pack::Progress;
using dusk::hd_pack::read_zip_index;
using dusk::hd_pack::Source;
using dusk::hd_pack::ZipIndex;

static int g_failures = 0;
static int g_checks = 0;
#define EXPECT(cond)                                                                    \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            std::cerr << __FILE__ << ":" << __LINE__ << ": FAILED: " #cond << "\n";     \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

using Files = std::vector<std::pair<std::string, std::string>>;

static std::string make_zip(const Files& files) {
    mz_zip_archive zip{};
    EXPECT(mz_zip_writer_init_heap(&zip, 0, 1 << 16));
    for (const auto& [name, data] : files) {
        EXPECT(mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(), MZ_DEFAULT_LEVEL));
    }
    void* buf = nullptr;
    size_t size = 0;
    EXPECT(mz_zip_writer_finalize_heap_archive(&zip, &buf, &size));
    std::string out(static_cast<char*>(buf), size);
    mz_free(buf);
    mz_zip_writer_end(&zip);
    return out;
}
// miniz refuses to write unsafe names: write a safe one of the same length and patch it.
static std::string rename_in_zip(std::string zip, const std::string& from, const std::string& to) {
    EXPECT(from.size() == to.size());
    int n = 0;
    for (auto at = zip.find(from); at != std::string::npos; at = zip.find(from, at + 1), ++n) zip.replace(at, from.size(), to);
    EXPECT(n == 2);
    return zip;
}
static std::string noise(int seed, std::size_t size) {
    std::mt19937 rng(static_cast<unsigned>(seed));
    std::string s(size, '\0');
    for (char& c : s) c = static_cast<char>(rng());
    return s;
}
static std::string dusk_zip(const std::string& id, const std::string& version, std::vector<std::string> libs = {}) {
    Files files{{"mod.json", R"({"id":")" + id + R"(","name":"N )" + id + R"(","version":")" + version + "\"}"}};
    for (const auto& lib : libs) files.push_back({"lib/" + lib, "code"});
    return make_zip(files);
}
static std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct FakeNet final : Net {
    std::map<std::string, std::string> files;
    std::vector<std::string> log;
    int failAfter = -1;  // calls that still work
    std::string failWith = "network error";
    std::uint64_t served = 0;
    bool get(const std::string&, std::size_t, std::string&, std::string& error) override {
        error = "no";
        return false;
    }
    bool post(const std::string&, const std::string&, std::size_t, std::string&, std::string& error) override {
        error = "no";
        return false;
    }
    bool get_range(const std::string& url, std::uint64_t begin, std::uint64_t end, std::string& body,
                   std::string& error) override {
        log.push_back(url + "@" + std::to_string(begin));
        if (failAfter == 0) {
            error = failWith;
            return false;
        }
        if (failAfter > 0) --failAfter;
        const auto it = files.find(url);
        if (it == files.end() || end >= it->second.size() || end < begin) {
            error = "HTTP 404";
            return false;
        }
        body = it->second.substr(begin, end - begin + 1);
        served += body.size();
        return true;
    }
    void serve(const File& file, const std::string& bytes) {
        files[download_url(file)] = bytes;
        files[direct_url(file)] = bytes;
    }
};

static File make_file(std::uint64_t id, const std::string& name, const std::string& bytes) {
    File f;
    f.id = id;
    f.name = name;
    f.size = bytes.size();
    f.md5 = md5_text(bytes);
    f.added = 1000 + static_cast<std::int64_t>(id);
    return f;
}

struct Rig {
    fs::path root;
    Config config;
    FakeNet net;
    explicit Rig(const std::string& name) : root(fs::temp_directory_path() / ("dusk-gb-" + name)) {
        fs::remove_all(root);
        config.workDir = root / "work";
        config.texturesDir = root / "tex" / "GameBanana";
        config.chunkBytes = 64 << 10;
    }
    ~Rig() { fs::remove_all(root); }
    Prepared prepare(const File& f) {
        Progress p;
        return dusk::gamebanana::prepare(config, net, f, p);
    }
    std::size_t count(const fs::path& where) const {
        std::size_t n = 0;
        if (!fs::exists(where)) return 0;
        for (const auto& e : fs::recursive_directory_iterator(where)) n += e.is_regular_file();
        return n;
    }
};

// --- API ----------------------------------------------------------------------------------------------------
static void test_urls() {
    Query q;
    EXPECT(index_url(q) == "https://gamebanana.com/apiv11/Mod/Index?_nPerpage=16&_nPage=1&_sSort=Generic_LatestModified"
                           "&_aFilters%5BGeneric_Game%5D=24774");
    q.search = "  zora & más,x  ";
    q.category = 45709;
    q.sort = Sort::Downloads;
    q.page = 3;
    EXPECT(index_url(q) == "https://gamebanana.com/apiv11/Mod/Index?_nPerpage=16&_nPage=3&_sSort=Generic_MostDownloaded"
                           "&_aFilters%5BGeneric_Game%5D=24774&_aFilters%5BGeneric_Category%5D=45709"
                           "&_aFilters%5BGeneric_Name%5D=contains,zora%20%26%20m%C3%A1s%20x");
    q.search = "   ";
    EXPECT(index_url(q).find("Generic_Name") == std::string::npos);
    EXPECT(mods_url({1, 22}).find("_csvRowIds=1,22&_csvProperties=_idRow,") != std::string::npos);
    File f;
    f.id = 9;
    f.name = "a b#1.zip";
    EXPECT(download_url(f) == "https://gamebanana.com/dl/9");
    EXPECT(direct_url(f) == "https://files.gamebanana.com/mods/a%20b%231.zip");
}

static void test_parse() {
    std::string error;
    const auto page = parse_index(R"({"_aMetadata":{"_nRecordCount":33,"_nPerpage":16},"_aRecords":[
      {"_idRow":7,"_sName":"Zora","_tsDateAdded":100,"_aSubmitter":{"_sName":"Ana"},"_aRootCategory":{"_sName":"Skins"},
       "_sInitialVisibility":"show","_bHasContentRatings":false,"_nLikeCount":4,"_aPreviewMedia":{"_aImages":[
        {"_sBaseUrl":"https://images.gamebanana.com/img/ss/mods","_sFile":"a.jpg","_sFile530":"530-90_a.jpg","_wFile530":530,"_hFile530":298},
        {"_sBaseUrl":"https://evil.example/x","_sFile":"a.jpg"},
        {"_sBaseUrl":"https://images.gamebanana.com/img/ss/mods","_sFile":"a\") url(b.jpg"},
        {"_sBaseUrl":"https://images.gamebanana.com/img/ss/mods","_sFile":"c.png"}]}},
      {"_idRow":8,"_sName":"Warned","_sInitialVisibility":"warn","_sVersion":null,"_aSubmitter":false,"_aPreviewMedia":[]},
      {"_idRow":9,"_sName":"Gone","_bIsTrashed":true},
      {"_idRow":"x","_sName":5}, 3, null]})", 2, error);
    EXPECT(page && page->mods.size() == 2 && page->total == 33 && page->pageCount == 3 && page->page == 2);
    if (page && page->mods.size() == 2) {
        const Mod& m = page->mods[0];
        EXPECT(m.id == 7 && m.author == "Ana" && m.category == "Skins" && m.likes == 4 && !m.contentWarning);
        EXPECT(m.pageUrl == "https://gamebanana.com/mods/7" && m.updated == 100 && !m.filesKnown);
        EXPECT(m.pictures.size() == 2 && m.pictures[0].width == 530 &&
               m.pictures[0].url == "https://images.gamebanana.com/img/ss/mods/530-90_a.jpg");
        EXPECT(page->mods[1].contentWarning && page->mods[1].author == "unknown");
    }
    EXPECT(!parse_index("<html>busy", 1, error) && !error.empty());
    EXPECT(!parse_index(R"({"_sErrorCode":"RATE_LIMITED"})", 1, error) && error.find("RATE_LIMITED") != std::string::npos);
    EXPECT(!parse_index("[]", 1, error));
    const auto none = parse_index(R"({"_aMetadata":{"_nRecordCount":0,"_nPerpage":16},"_aRecords":[]})", 1, error);
    EXPECT(none && none->mods.empty() && none->pageCount == 1);

    const auto cats = parse_categories(R"([{"_idRow":1,"_sName":"UI","_nItemCount":14},{"_idRow":2,"_sName":"Empty","_nItemCount":0},{}])", error);
    EXPECT(cats && cats->size() == 1 && cats->front().name == "UI");
    EXPECT(!parse_categories("{}", error));

    const char* files = R"("_aFiles":[
      {"_idRow":1,"_sFile":"old.zip","_nFilesize":5,"_tsDateAdded":10,"_bIsArchived":true,"_sAvState":"done","_sAvResult":"clean"},
      {"_idRow":2,"_sFile":"new.zip","_nFilesize":6,"_tsDateAdded":30,"_sMd5Checksum":"ABCDEF","_sAvState":"done","_sAvResult":"clean"},
      {"_idRow":3,"_sFile":"mid.rar","_nFilesize":7,"_tsDateAdded":20,"_sAvState":"done","_sAvResult":"infected"},
      {"_idRow":0,"_sFile":"no.zip"}])";
    const auto detail = parse_detail(std::string(R"({"_idRow":7,"_sName":"Z","_sText":"<p>Hi</p>",)") + files + "}", error);
    EXPECT(detail && detail->mod.files.size() == 3 && detail->mod.filesKnown && detail->description.size() == 1);
    if (detail && detail->mod.files.size() == 3) {
        const auto& f = detail->mod.files;
        EXPECT(f[0].id == 2 && f[1].id == 3 && f[2].id == 1 && f[2].archived);
        EXPECT(f[0].md5 == "abcdef" && !f[0].flagged && f[1].flagged);
        EXPECT(file_block_reason(f[0]).empty() && file_block_reason(f[1]).find("virus") != std::string::npos);
    }
    const auto keyed = parse_detail(R"({"_idRow":7,"_sName":"Z","_aFiles":{"5":{"_idRow":5,"_sFile":"a.zip"}}})", error);
    EXPECT(keyed && keyed->mod.files.size() == 1);
    const auto empty = parse_detail(R"({"_idRow":7,"_sName":"Z","_aFiles":null})", error);
    EXPECT(empty && empty->mod.filesKnown && mod_support(empty->mod.files) == Support::NoFiles);
    EXPECT(!parse_detail(R"({"_idRow":7,"_sName":"Z","_bIsWithheld":true})", error));
    const auto multi = parse_mods(std::string(R"([{"_idRow":7,"_sName":"Z",)") + files + R"(},{"_idRow":8,"_bIsPrivate":true}])", error);
    EXPECT(multi && multi->size() == 1);
}

static void test_support() {
    auto files = [](std::vector<std::string> names) {
        std::vector<File> out;
        for (auto& n : names) {
            File f;
            f.id = 1;
            f.size = 1;
            f.name = n;
            out.push_back(f);
        }
        return out;
    };
    EXPECT(mod_support(files({"a.rar", "b.ZIP"})) == Support::Yes);
    EXPECT(mod_support(files({"a.rar", "b.7z"})) == Support::Yes);
    EXPECT(mod_support(files({"b.7z"})) == Support::Yes);
    EXPECT(mod_support(files({"b.json"})) == Support::OtherFormat);
    auto old = files({"b.zip"});
    old[0].archived = true;
    EXPECT(mod_support(old) == Support::NoFiles);
    EXPECT(file_block_reason(files({"a.rar"})[0]).empty());
    EXPECT(file_block_reason(files({"a.7z"})[0]).empty() && !file_block_reason(files({"a.json"})[0]).empty());
}

// The label of a file is tied to its id: never guessed, never carried over to the next version of it.
static void test_compat() {
    const std::vector<CompatEntry> table = {{10, Compat::Compatible, "Passes every static check"},
        {11, Compat::Incompatible, "No Switch-compatible version"}, {12, Compat::Unknown, "Looks odd"},
        {20, Compat::Compatible, "wrong"}};
    const auto file = [](std::uint64_t id, std::string name) {
        File out;
        out.id = id;
        out.name = std::move(name);
        out.size = 100;
        return out;
    };
    const auto label = [&](const File& f, const CompatLabel& console = {}) { return file_compat(f, console, table); };
    EXPECT(label(file(10, "mod.zip")) == (CompatLabel{Compat::Compatible, "Passes every static check"}));
    EXPECT(label(file(11, "mod.zip")) == (CompatLabel{Compat::Incompatible, "No Switch-compatible version"}));
    EXPECT(label(file(12, "mod.zip")).state == Compat::Unknown && label(file(12, "mod.zip")).reason == "Looks odd");
    // Updated: same name, new id.
    EXPECT(label(file(13, "mod.zip")) == (CompatLabel{Compat::Unknown, "Not checked yet"}));
    // What the installer cannot open is that, checked or not, and whatever the table says.
    // .rar and .7z go by their id like a .zip; what is no archive needs no table.
    EXPECT(label(file(13, "mod.rar")).state == Compat::Unknown && label(file(13, "mod.7z")).state == Compat::Unknown);
    EXPECT(label(file(13, "hud.json")).state == Compat::Incompatible);
    File flagged = file(10, "mod.zip"), none = file(10, "mod.zip");
    flagged.flagged = true;
    none.size = 0;
    EXPECT(label(flagged).state == Compat::Incompatible && label(none).state == Compat::Incompatible);
    // The console's own word: a failure beats the table, a success only fills a gap in it.
    const CompatLabel bad{Compat::Incompatible, "Did not load here"}, good{Compat::Compatible, "Loaded on this console"};
    EXPECT(label(file(10, "mod.zip"), bad) == bad && label(file(13, "mod.zip"), bad) == bad);
    EXPECT(label(file(13, "mod.zip"), good) == good);
    EXPECT(label(file(11, "mod.zip"), good).state == Compat::Incompatible && label(file(12, "mod.zip"), good).state == Compat::Unknown);

    const CompatLabel ok{Compat::Compatible, "fine"}, unknown{Compat::Unknown, "Not checked yet"}, no{Compat::Incompatible, "PC"};
    EXPECT(mod_compat({}).state == Compat::Incompatible);
    EXPECT(mod_compat({ok}) == ok && mod_compat({ok, ok}) == ok && mod_compat({no, no}) == no);
    EXPECT(mod_compat({no, ok, unknown}) == (CompatLabel{Compat::Compatible, "1 of 3 files"}));
    EXPECT(mod_compat({no, unknown}) == unknown);

    // The table that ships: one line per file, every one with a short reason.
    std::set<std::uint64_t> ids;
    for (const auto& entry : compat_table()) {
        const std::string_view reason = entry.reason;
        EXPECT(entry.file != 0 && ids.insert(entry.file).second && !reason.empty() && reason.size() <= 90);
    }
    EXPECT(!compat_table().empty());
    EXPECT(compat_text(Compat::Compatible) == "Compatible" && compat_text(Compat::Incompatible) == "Incompatible" &&
           compat_text(Compat::Unknown) == "Unknown");
}

static void test_html() {
    using V = std::vector<std::string>;
    EXPECT((html_to_paragraphs("<p>A <b>bold</b>&nbsp;x</p><br>\n B &amp; C &#39;q&#x27;") == V{"A bold x", "B & C 'q'"}));
    EXPECT((html_to_paragraphs("<ul><li>one<li>two</ul>") == V{"\u2022 one", "\u2022 two"}));
    EXPECT((html_to_paragraphs("a<script>alert('<p>x</p>')</script>b<!-- <p>no --> c") == V{"ab c"}));
    EXPECT((html_to_paragraphs("1 < 2 &bogus; &#0; &") == V{"1 < 2 &bogus; &"}));
    EXPECT(html_to_paragraphs("<img src=x onerror=1").empty());
    EXPECT(html_to_paragraphs("").empty());
    const auto cut = html_to_paragraphs("<p>aaaaaaaaaa</p><p>bbbbbbbbbb</p><p>c</p>", 15);
    EXPECT(cut.size() == 3 && cut.back() == "\u2026");
    EXPECT(date_text(1797921880) == "2026-12-22" && date_text(0).empty());
}

static void test_md5() {
    EXPECT(md5_text("") == "d41d8cd98f00b204e9800998ecf8427e");
    EXPECT(md5_text("abc") == "900150983cd24fb0d6963f7d28e17f72");
    EXPECT(md5_text("12345678901234567890123456789012345678901234567890123456789012345678901234567890") ==
           "57edf4a22be3c955ac49da2e2107b67a");
}

// --- Archives -----------------------------------------------------------------------------------------------
static Contents classify_zip(const std::string& zip) {
    auto source = dusk::hd_pack::memory_source(zip);
    dusk::hd_pack::ZipIndex index;
    std::string error;
    EXPECT(dusk::hd_pack::read_zip_index(*source, index, error));
    return classify(index);
}

static void test_classify() {
    auto c = classify_zip(make_zip({{"readme.txt", "x"}, {"sub/My Mod.dusk", "x"}, {"__MACOSX/sub/._My Mod.dusk", "x"}}));
    EXPECT(c.kind == Kind::Dusk && c.packages.size() == 1 && !c.wholeFileIsDusk);
    c = classify_zip(dusk_zip("a", "1"));
    EXPECT(c.kind == Kind::Dusk && c.wholeFileIsDusk);
    c = classify_zip(make_zip({{"Red/tex1_1.dds", "x"}, {"Blue/tex1_1.png", "x"}, {"Extra/tex1_2.dds", "x"}, {"Red/prev.png", "x"}}));
    EXPECT(c.kind == Kind::Textures && c.folders.size() == 3 && c.variants);
    if (c.folders.size() == 3) {
        // Blue, Extra, Red
        EXPECT(c.folders[0].selected && c.folders[1].selected && !c.folders[2].selected);
        toggle_folder(c.folders, 2);
        EXPECT(!c.folders[0].selected && c.folders[1].selected && c.folders[2].selected);
        toggle_folder(c.folders, 2);
        EXPECT(!c.folders[2].selected);
    }
    const auto reason = [](const Files& f) { return classify_zip(make_zip(f)).reason; };
    EXPECT(reason({{"files/res/Object/Alink.arc", "x"}}).find("game disc") != std::string::npos);
    EXPECT(reason({{"mod.exe", "x"}}).find("PC") != std::string::npos);
    EXPECT(reason({{"x/shader.fx", "x"}}).find("ReShade") != std::string::npos);
    EXPECT(reason({{"inner.rar", "x"}}).find("other archives") != std::string::npos);
    EXPECT(installable_name("a/tex1_x.DDS") && installable_name("M.dusk") && !installable_name("a/x.dds"));
    EXPECT(!installable_name("__MACOSX/a/._tex1_x.dds") && !installable_name("tex1_x.txt") && !installable_name("a/"));
    EXPECT(reason({{"Get it.url", "x"}}).find("link") != std::string::npos);
    EXPECT(!reason({{"readme.txt", "x"}}).empty());
    for (const std::string bad : {"../../evil.dusk", "/abs/evil1.dusk", "C:/abs/evl.dusk", "a/../..//b.dusk"}) {
        const auto zip = rename_in_zip(make_zip({{"ok.dusk", "x"}, {std::string(bad.size() - 5, 'q') + ".dusk", "x"}}),
                                       std::string(bad.size() - 5, 'q') + ".dusk", bad);
        const auto u = classify_zip(zip);
        EXPECT(u.kind == Kind::Unsupported && u.packages.empty() && u.reason.find("unsafe") != std::string::npos);
    }
}

// --- Download and install -----------------------------------------------------------------------------------
static void test_dusk_install() {
    Rig rig("dusk");
    const auto zip = make_zip({{"Mod.dusk", dusk_zip("com.x", "1.2", {"linux-aarch64/mod.so", "windows-amd64/mod.dll"})}});
    const File f = make_file(1, "mod.zip", zip);
    rig.net.serve(f, zip);
    auto p = rig.prepare(f);
    EXPECT(p.ok && p.packages.size() == 1);
    if (p.packages.size() == 1) {
        EXPECT(p.packages[0].id == "com.x" && p.packages[0].version == "1.2" && p.packages[0].fileName == "Mod.dusk");
        EXPECT(p.packages[0].code == Package::Code::Linux && fs::exists(p.packages[0].path));
        EXPECT(p.packages[0].path.filename() == "0.dusk");
    }
    discard_download(rig.config, f);
    EXPECT(rig.count(rig.root) == 0);

    // Only for PC: said as such, nothing left behind.
    const auto pc = make_zip({{"Mod.dusk", dusk_zip("com.y", "1", {"windows-amd64/mod.dll"})}});
    const File g = make_file(2, "pc.zip", pc);
    rig.net.serve(g, pc);
    p = rig.prepare(g);
    EXPECT(!p.ok && p.unsupported && p.error.find("No Switch-compatible version") != std::string::npos &&
           p.error.find("windows-amd64") != std::string::npos);
    EXPECT(rig.count(rig.root) == 0);

    // The zip is the .dusk; several packages; the Switch build wins over the Linux one of the same version.
    const auto whole = dusk_zip("com.whole", "3");
    const File h = make_file(3, "whole.zip", whole);
    rig.net.serve(h, whole);
    p = rig.prepare(h);
    EXPECT(p.ok && p.packages.size() == 1 && p.packages[0].path == part_path(rig.config, h));
    const auto many = make_zip({{"pc.dusk", dusk_zip("m", "1", {"windows-amd64/mod.dll"})}, {"lin.dusk", dusk_zip("m", "1", {"linux-aarch64/mod.so"})},
                                {"nx.dusk", dusk_zip("m", "1", {"switch-arm64/mod.so"})}, {"other.dusk", dusk_zip("n", "1")}, {"broken.dusk", "zzz"}});
    const File i = make_file(4, "many.zip", many);
    rig.net.serve(i, many);
    p = rig.prepare(i);
    EXPECT(p.ok && p.packages.size() == 2 && p.packages[0].fileName == "nx.dusk" && p.packages[1].fileName == "other.dusk");

    const auto broken = make_zip({{"broken.dusk", "zzz"}});
    const File j = make_file(5, "broken.zip", broken);
    rig.net.serve(j, broken);
    p = rig.prepare(j);
    EXPECT(!p.ok && p.unsupported && !p.error.empty());
    const File k = make_file(6, "nota.zip", "this is not a zip at all, but long enough to look");
    rig.net.serve(k, "this is not a zip at all, but long enough to look");
    p = rig.prepare(k);
    EXPECT(!p.ok && p.unsupported && !fs::exists(part_path(rig.config, k)));
}

static void test_download() {
    Rig rig("download");
    const auto big = noise(1, 3 << 20);
    const auto zip = make_zip({{"a/tex1_1.dds", big}});
    File f = make_file(10, "big.zip", zip);
    rig.net.serve(f, zip);
    // Cut: what arrived stays, and the next run asks only for the rest.
    rig.net.failAfter = 12;
    auto p = rig.prepare(f);
    EXPECT(!p.ok && !p.unsupported && p.error == "network error");
    const auto have = fs::file_size(part_path(rig.config, f));
    EXPECT(have > 0 && have < zip.size() && have % (64 << 10) == 0);
    rig.net.failAfter = -1;
    rig.net.log.clear();
    rig.net.served = 0;
    p = rig.prepare(f);
    EXPECT(p.ok && rig.net.served == zip.size() - have);
    EXPECT(!rig.net.log.empty() && rig.net.log.front() == direct_url(f) + "@" + std::to_string(have));
    EXPECT(slurp(part_path(rig.config, f)) == zip);
    // Complete already: nothing is asked again.
    rig.net.log.clear();
    EXPECT(rig.prepare(f).ok && rig.net.log.empty());
    // One counted download through the page's link per install.
    discard_download(rig.config, f);
    rig.net.log.clear();
    EXPECT(rig.prepare(f).ok);
    EXPECT(std::count_if(rig.net.log.begin(), rig.net.log.end(), [&](const auto& u) { return u.rfind(download_url(f), 0) == 0; }) == 1);
    // The direct address changes: the page's link still works.
    discard_download(rig.config, f);
    rig.net.files.erase(direct_url(f));
    EXPECT(rig.prepare(f).ok);
    // Damaged: refused, removed, and a second try works.
    discard_download(rig.config, f);
    auto bad = zip;
    bad[1000] ^= 1;
    rig.net.serve(f, bad);
    p = rig.prepare(f);
    EXPECT(!p.ok && !p.unsupported && p.error.find("checksum") != std::string::npos && !fs::exists(part_path(rig.config, f)));
    rig.net.serve(f, zip);
    EXPECT(rig.prepare(f).ok);
    // A leftover longer than the file starts again.
    std::ofstream(part_path(rig.config, f), std::ios::binary | std::ios::app) << "extra";
    EXPECT(rig.prepare(f).ok);
    // Told to slow down: one request, no hammering.
    discard_download(rig.config, f);
    File small = make_file(11, "small.zip", make_zip({{"a.dusk", dusk_zip("s", "1")}}));
    rig.net.log.clear();
    rig.net.failAfter = 0;
    rig.net.failWith = "HTTP 429";
    p = rig.prepare(small);
    EXPECT(!p.ok && !p.unsupported && rig.net.log.size() == 1);
    rig.net.failAfter = -1;
    // Canceled before it starts.
    Progress canceled;
    canceled.cancel = true;
    p = prepare(rig.config, rig.net, f, canceled);
    EXPECT(!p.ok && p.error == "canceled");
    // No room.
    rig.config.freeSpace = [](const fs::path&) { return std::uint64_t{1} << 20; };
    p = rig.prepare(f);
    EXPECT(!p.ok && p.error.find("free space") != std::string::npos);
    rig.config.freeSpace = {};
    // Not installable and big: refused from its directory, without downloading it.
    const auto game = make_zip({{"res/a.arc", big}});
    const File g = make_file(12, "game.zip", game);
    rig.net.serve(g, game);
    rig.net.served = 0;
    p = rig.prepare(g);
    EXPECT(!p.ok && p.unsupported && rig.net.served < 200000 && !fs::exists(part_path(rig.config, g)));
    // Flagged files never reach the network.
    rig.net.log.clear();
    File v = small;
    v.flagged = true;
    EXPECT(rig.prepare(v).unsupported && rig.net.log.empty());
}

static void test_textures_and_updates() {
    Rig rig("tex");
    const auto recordsPath = rig.root / "installed.json";
    Mod mod;
    mod.id = 77;
    mod.name = "Tunic \"é\"";
    mod.author = "Ana";
    const auto v1 = make_zip({{"Red/tex1_a.dds", "red"}, {"Blue/tex1_a.dds", "blue"}, {"Common/deep/tex1_b.png", "b"}, {"notes.txt", "n"}});
    const File f1 = make_file(20, "tunic_v1_0a1b2.zip", v1);
    rig.net.serve(f1, v1);
    auto p = rig.prepare(f1);
    EXPECT(p.ok && p.contents.kind == Kind::Textures && p.contents.variants);
    Progress progress;
    auto out = install_textures(rig.config, mod, f1, p, progress);
    const auto dir1 = texture_dir(rig.config, 77, 20);
    EXPECT(out.ok && out.written == 2 && slurp(dir1 / "Blue/tex1_a.dds") == "blue" && !fs::exists(dir1 / "Red"));
    EXPECT(!fs::exists(dir1 / "notes.txt"));
    Records records;
    records.put(out.record);
    EXPECT(save_records(recordsPath, records));
    Records loaded;
    EXPECT(load_records(recordsPath, loaded) && loaded.items.size() == 1);
    EXPECT(loaded.items[0].modName == mod.name && loaded.items[0].files.size() == 2 && loaded.items[0].textures());
    EXPECT(loaded.items[0].folders.size() == 2);

    // Another folder: the old one goes.
    for (std::size_t i = 0; i < p.contents.folders.size(); ++i) {
        if (p.contents.folders[i].path == "Red") toggle_folder(p.contents.folders, i);
    }
    out = install_textures(rig.config, mod, f1, p, progress);
    EXPECT(out.ok && slurp(dir1 / "Red/tex1_a.dds") == "red" && !fs::exists(dir1 / "Blue"));
    records.put(out.record);
    EXPECT(records.items.size() == 1);

    // Updates.
    File gone = f1;
    EXPECT(find_update(records.items[0], {gone}, records).state == UpdateHint::State::Current);
    gone.archived = true;
    EXPECT(find_update(records.items[0], {gone}, records).state == UpdateHint::State::Current);
    const auto v2 = make_zip({{"Red/tex1_a.dds", "red2"}});
    const File f2 = make_file(21, "tunic_v2_ffee1.zip", v2);
    const File other = make_file(22, "something_else.zip", v2);
    auto hint = find_update(records.items[0], {gone, f2, other}, records);
    EXPECT(hint.state == UpdateHint::State::Update && hint.file.has_value() && hint.file->id == 21);
    EXPECT(find_update(records.items[0], {gone, other}, records).state == UpdateHint::State::Update);
    File third = other;
    third.id = 23;
    third.name = "third.zip";
    EXPECT(find_update(records.items[0], {gone, other, third}, records).state == UpdateHint::State::Ambiguous);
    File rar = f2;
    rar.name = "tunic_v2.json";
    EXPECT(find_update(records.items[0], {gone, rar}, records).state == UpdateHint::State::Current);
    File part1 = f2, part2 = f2;
    part1.name = "tunic_v3.zip";
    part2.id = 24;
    part2.name = "tunic_v4.zip";
    EXPECT(find_update(records.items[0], {gone, part1, part2}, records).state == UpdateHint::State::Ambiguous);

    // An update cut while unpacking leaves the old version alone.
    rig.net.serve(f2, v2);
    auto p2 = rig.prepare(f2);
    EXPECT(p2.ok);
    Progress canceled;
    canceled.cancel = true;
    auto cut = install_textures(rig.config, mod, f2, p2, canceled);
    EXPECT(!cut.ok && !fs::exists(texture_dir(rig.config, 77, 21)) && slurp(dir1 / "Red/tex1_a.dds") == "red");
    auto updated = install_textures(rig.config, mod, f2, p2, progress);
    EXPECT(updated.ok);
    // Uninstall takes only what it wrote.
    std::ofstream(dir1 / "Red" / "mine.png") << "player";
    EXPECT(remove_textures(rig.config, records.items[0]));
    EXPECT(!fs::exists(dir1 / "Red/tex1_a.dds") && !fs::exists(dir1 / "Common") && fs::exists(dir1 / "Red/mine.png"));
    fs::remove(dir1 / "Red" / "mine.png");
    EXPECT(remove_textures(rig.config, updated.record) && !fs::exists(texture_dir(rig.config, 77, 21)));

    // A tampered or broken list cannot point outside the folder.
    std::ofstream(rig.root / "victim") << "keep";
    std::ofstream(recordsPath, std::ios::trunc)
        << R"({"installed":[{"mod":1,"file":2,"files":{"../../../../victim":[1,2],"ok.dds":[1,2],"bad":["x"]}}, 4, {"mod":0}]})";
    EXPECT(load_records(recordsPath, loaded) && loaded.items.size() == 1 && loaded.items[0].files.size() == 1);
    Record evil;
    evil.modId = 1;
    evil.fileId = 2;
    evil.files["../../../../victim"] = {};
    remove_textures(rig.config, evil);
    EXPECT(fs::exists(rig.root / "victim"));
    std::ofstream(recordsPath, std::ios::trunc) << "{";
    EXPECT(!load_records(recordsPath, loaded) && loaded.items.empty());

    // A .dusk record follows its mod id from one file to the next.
    Records dusks;
    Record a;
    a.modId = 5;
    a.fileId = 50;
    a.duskId = "com.a";
    dusks.put(a);
    a.fileId = 51;
    dusks.put(a);
    EXPECT(dusks.items.size() == 1 && dusks.find_file(51) != nullptr && dusks.of_mod(5).size() == 1);
}

// --- .rar and .7z -------------------------------------------------------------------------------------------
static fs::path s_archives;  // testdata/archives

static void test_archives() {
    const std::vector<std::string> good = {
        "tex_rar5.rar", "tex_rar5_solid.rar", "tex_rar5_store.rar", "tex_rar5_blake2.rar", "tex_LZMA.7z", "tex_LZMA2.7z",
        "tex_PPMd.7z",  "tex_Copy.7z",        "tex_nonsolid.7z"};
    Mod mod;
    mod.id = 5;
    std::map<std::string, std::string> first;
    for (const auto& name : good) {
        Rig rig("archives");
        const std::string bytes = slurp(s_archives / name);
        const File f = make_file(60, name, bytes);
        rig.net.serve(f, bytes);
        Prepared p = rig.prepare(f);
        std::cout << (p.ok ? "" : name + ": " + p.error + "\n");
        EXPECT(p.ok && p.contents.kind == Kind::Textures && p.contents.variants && p.contents.folders.size() == 5);
        EXPECT(p.archive == repacked_path(rig.config, f) && p.index.entries.size() == 5);  // Leeme.txt stayed out
        for (auto& folder : p.contents.folders) folder.selected = folder.path != "Azul";
        Progress progress;
        const auto out = install_textures(rig.config, mod, f, p, progress);
        const auto dir = texture_dir(rig.config, 5, 60);
        EXPECT(out.ok && out.written == 4);
        // Names with accents, whatever the locale.
        const std::map<std::string, std::string> got = {{"a", slurp(dir / "Rojo/tex1_a.dds")},
            {"b", slurp(dir / "sub/deep/tex1_b.png")}, {"n", slurp(dir / "Común/tex1_ñ.png")}, {"c", slurp(dir / "sub/tex1_copy.dds")}};
        EXPECT(got.at("a").size() == 12012 && got.at("b").size() == 700 && got.at("n").size() == 2008 && got.at("a") == got.at("c"));
        if (first.empty()) first = got;
        EXPECT(got == first);
        discard_download(rig.config, f);
        EXPECT(rig.count(rig.config.workDir) == 0 && dusk_la_in_use() == 0);
    }
    for (const std::string name : {"dusk_rar5.rar", "dusk.7z"}) {
        Rig rig("archives");
        const std::string bytes = slurp(s_archives / name);
        File f = make_file(61, name, bytes);
        rig.net.serve(f, bytes);
        const Prepared p = rig.prepare(f);
        EXPECT(p.ok && p.packages.size() == 1 && p.packages[0].id == "dev.test.rar" && p.packages[0].usable());
        // Its name does not matter, only what it is.
        f.name = "really.zip";
        rig.net.serve(f, bytes);
        discard_download(rig.config, f);
        EXPECT(rig.prepare(f).ok);
    }
    const auto refused = [](const std::string& name, const std::string& why) {
        Rig rig("archives");
        const std::string bytes = slurp(s_archives / name);
        const File f = make_file(62, name, bytes);
        rig.net.serve(f, bytes);
        const Prepared p = rig.prepare(f);
        std::cout << (p.error.find(why) == std::string::npos ? name + ": " + p.error + "\n" : "");
        EXPECT(!p.ok && p.unsupported && p.error.find(why) != std::string::npos);
        EXPECT(rig.count(rig.root) == 0 && dusk_la_in_use() == 0);  // nothing left behind
    };
    refused("dotdot.7z", "unsafe file paths");
    refused("refs_rar5.rar", "links to others");
    for (const auto* name : {"password_rar5.rar", "password_names_rar5.rar", "password.7z", "password_names.7z"}) refused(name, "password");
    refused("tex_BZip2.7z", "cannot open");
    refused("none_rar5.rar", "no .dusk mod or texture");

    // Limits, cancel and damage, straight on the unpacker.
    Rig rig("archives");
    fs::create_directories(rig.root);
    const fs::path zip = rig.root / "out.zip", cut = rig.root / "cut";
    RepackOptions options;
    options.wanted = installable_name;
    const auto run = [&](const fs::path& path) { return repack_archive(path, zip, options); };
    const fs::path rar = s_archives / "tex_rar5.rar", seven = s_archives / "tex_LZMA2.7z";
    EXPECT(run(rar).ok && run(seven).ok && run(seven).peakMemory > 0);
    options.memory = 4096;
    for (const auto& path : {rar, seven}) {
        const auto r = run(path);
        EXPECT(!r.ok && r.error.find("free memory") != std::string::npos && r.peakMemory <= 4096 && !fs::exists(zip) && dusk_la_in_use() == 0);
    }
    options.memory = 96u << 20;
    options.maxBytes = 20000;
    EXPECT(run(rar).error.find("too big") != std::string::npos && !fs::exists(zip));
    options.maxBytes = 0xf0000000ull;
    options.maxEntries = 3;
    EXPECT(run(rar).error.find("too big") != std::string::npos);
    options.maxEntries = 60000;
    options.canceled = [] { return true; };
    EXPECT(run(rar).error == "canceled" && !run(rar).unsupported && !fs::exists(zip));
    options.canceled = {};
    options.hasSpace = [](std::uint64_t, std::string& error) { error = "full"; return false; };
    EXPECT(run(rar).error == "full" && !run(rar).unsupported && !fs::exists(zip));
    options.hasSpace = {};
    // Any flipped byte or cut either stops it or changes nothing that comes out: every file has a checksum.
    int stopped = 0, same = 0;
    for (const auto& path : {rar, s_archives / "tex_rar5_solid.rar", seven, s_archives / "tex_PPMd.7z", s_archives / "tex_Copy.7z"}) {
        const std::string bytes = slurp(path);
        EXPECT(run(path).ok);
        const auto contents = [&] {
            std::map<std::string, std::string> files;
            auto source = memory_source(slurp(zip));
            ZipIndex index;
            std::string error;
            EXPECT(read_zip_index(*source, index, error));
            for (const auto& e : index.entries) files[e.name] = std::to_string(e.size) + ":" + std::to_string(e.crc);
            return files;
        };
        const auto clean = contents();
        for (std::size_t at = 0; at < bytes.size(); at += 1 + bytes.size() / 400) {
            std::string broken = bytes;
            const bool cutting = at % 2 != 0;
            if (cutting) broken.resize(at); else broken[at] = static_cast<char>(broken[at] ^ 0x41);
            std::ofstream(cut, std::ios::binary) << broken;
            const auto r = run(cut);
            if (dusk_la_in_use() != 0) std::cout << path.filename() << " @" << at << (cutting ? " cut" : " flip") << ": " << dusk_la_in_use() << " bytes left, " << r.error << "\n";
            EXPECT(dusk_la_in_use() == 0 && r.ok == fs::exists(zip));
            if (!r.ok) { ++stopped; continue; }
            ++same;
            // What did come out is byte for byte what went in; a damaged name or a lost tail shows as a missing file.
            for (const auto& [name, sum] : contents()) {
                const bool known = std::any_of(clean.begin(), clean.end(), [&](const auto& c) { return c.second == sum; });
                if (!known) std::cout << path.filename() << " @" << at << (cutting ? " cut " : " flip ") << name << "\n";
                EXPECT(known);
            }
            if (contents().size() != clean.size()) std::cout << path.filename() << " @" << at << (cutting ? " cut" : " flip") << ": " << contents().size() << " of " << clean.size() << " files, no error\n";
        }
    }
    std::cout << "damage: " << stopped << " stopped, " << same << " harmless\n";
    EXPECT(stopped > 1500);
}

// Real archives, one line each: "<file>\t<ok>\t<error>\t<peak>\t<ms>" and then "\t<crc>\t<size>\t<name>" for what came out.
static int sweep(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
        const fs::path path = argv[i], zip = fs::path("sweep-" + std::to_string(getpid()) + ".zip");
        RepackOptions options;
        options.wanted = installable_name;
        const auto start = std::chrono::steady_clock::now();
        const auto r = repack_archive(path, zip, options);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        const auto kind = classify(r.listing);
        std::cout << path.filename().string() << "\t" << r.ok << "\t" << (r.ok && kind.kind == Kind::Unsupported ? kind.reason : r.error) << "\t" << r.peakMemory << "\t" << ms << "\n";
        if (!r.ok) continue;
        std::FILE* f = std::fopen(zip.string().c_str(), "rb");
        struct S final : Source {
            std::FILE* f;
            std::uint64_t n;
            std::uint64_t size() const override { return n; }
            bool read(std::uint64_t at, std::size_t size, std::string& out, std::string&) override {
                out.resize(size);
                return fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0 && std::fread(out.data(), 1, size, f) == size;
            }
        } source;
        source.f = f;
        source.n = fs::file_size(zip);
        ZipIndex index;
        std::string error;
        if (!read_zip_index(source, index, error)) std::cout << "\tBAD ZIP " << error << "\n";
        for (const auto& e : index.entries) std::cout << "\t" << std::hex << e.crc << std::dec << "\t" << e.size << "\t" << e.name << "\n";
        std::fclose(f);
        fs::remove(zip);
    }
    return 0;
}

// --- Real ---------------------------------------------------------------------------------------------------
struct CurlNet final : Net {
    static bool run(const std::string& args, std::size_t max, std::string& body, std::string& error) {
        const std::string cmd = "curl -sSL --fail --max-time 60 " + args;
        std::FILE* p = popen(cmd.c_str(), "r");
        if (p == nullptr) return false;
        body.clear();
        char buf[65536];
        for (std::size_t n; (n = fread(buf, 1, sizeof buf, p)) > 0;) body.append(buf, n);
        const int rc = pclose(p);
        if (rc != 0 || body.size() > max) {
            error = "curl " + std::to_string(rc);
            return false;
        }
        return true;
    }
    bool get(const std::string& url, std::size_t max, std::string& body, std::string& error) override {
        return run("'" + url + "'", max, body, error);
    }
    bool post(const std::string&, const std::string&, std::size_t, std::string&, std::string&) override { return false; }
    bool get_range(const std::string& url, std::uint64_t b, std::uint64_t e, std::string& body, std::string& error) override {
        return run("-r " + std::to_string(b) + "-" + std::to_string(e) + " '" + url + "'", e - b + 1, body, error) &&
               body.size() == e - b + 1;
    }
};

static int real(std::uint64_t id, const fs::path& where) {
    CurlNet net;
    std::string body, error;
    EXPECT(net.get(index_url({}), 8 << 20, body, error));
    const auto page = parse_index(body, 1, error);
    EXPECT(page && page->mods.size() == kPageSize && page->total > 200);
    if (page) {
        std::vector<std::uint64_t> ids;
        for (const auto& m : page->mods) ids.push_back(m.id);
        EXPECT(net.get(mods_url(ids), 8 << 20, body, error));
        const auto mods = parse_mods(body, error);
        EXPECT(mods && mods->size() == ids.size());
        if (mods) {
            for (const auto& m : *mods) std::cout << m.id << " " << m.name << " / " << m.author << " / " << m.files.size() << " files " << support_text(mod_support(m.files)) << "\n";
        }
    }
    EXPECT(net.get(categories_url(), 1 << 20, body, error));
    const auto cats = parse_categories(body, error);
    EXPECT(cats && cats->size() == 7);
    EXPECT(net.get(detail_url(id), 8 << 20, body, error));
    const auto detail = parse_detail(body, error);
    EXPECT(detail.has_value());
    if (!detail) return 1;
    std::cout << "\n" << detail->mod.name << " by " << detail->mod.author << " " << detail->mod.pageUrl << " " << date_text(detail->mod.updated) << "\n";
    for (const auto& line : detail->description) std::cout << "  | " << line.substr(0, 110) << "\n";
    Config config;
    config.workDir = where / "gamebanana";
    config.texturesDir = where / "texture_replacements" / "GameBanana";
    int installed = 0;
    for (const auto& f : detail->mod.files) {
        if (f.archived) continue;
        Progress progress;
        const auto p = prepare(config, net, f, progress);
        std::cout << f.name << " " << f.size << " ok=" << p.ok << " " << p.error << "\n";
        for (const auto& k : p.packages) {
            std::cout << "  .dusk " << k.id << " " << k.version << " [" << k.platforms << "] " << k.path.string() << " " << fs::file_size(k.path) << "\n";
            ++installed;
        }
        if (p.ok && p.contents.kind == Kind::Textures) {
            const auto out = install_textures(config, detail->mod, f, p, progress);
            std::cout << "  textures " << out.written << " " << out.error << "\n";
            EXPECT(out.ok);
            ++installed;
        }
    }
    EXPECT(installed > 0);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2 && std::string(argv[1]) == "--sweep") return sweep(argc, argv);
    if (const char* dir = std::getenv("ARCHIVES")) s_archives = dir;
    if (argc == 4 && std::string(argv[1]) == "--real") {
        real(std::strtoull(argv[2], nullptr, 10), argv[3]);
    } else {
        test_urls();
        test_parse();
        test_support();
        test_compat();
        test_html();
        test_md5();
        test_classify();
        test_dusk_install();
        test_download();
        test_archives();
        test_textures_and_updates();
    }
    std::cout << g_checks << " checks, " << g_failures << " failure(s)\n";
    return g_failures ? 1 : 0;
}
