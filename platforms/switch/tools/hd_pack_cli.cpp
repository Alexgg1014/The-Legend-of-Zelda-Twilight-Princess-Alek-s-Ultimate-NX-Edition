// aleks2 (hd-pack-lab): the Dusklight HD installer on a PC (curl), for filling an SD card by hand:
//   hd_pack_cli <dusklight data folder>   -> <folder>/texture_replacements/Dusklight HD + <folder>/hd_pack/manifest.json
// The same core and manifest as the console, so the console sees it installed and only fetches later changes.
#include "dusk/hd_pack/hd_pack_core.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>

namespace fs = std::filesystem;
using namespace dusk::hd_pack;

struct CurlNet final : Net {
    static bool run(const std::string& args, std::string& body, std::string& error) {
        const fs::path out = fs::temp_directory_path() / "dusk-hd-pack-cli.bin";
        const std::string cmd = "curl -sSfL --retry 5 --retry-all-errors --max-time 900 -A 'Mozilla/5.0' -o '" +
                                out.string() + "' " + args;
        if (std::system(cmd.c_str()) != 0) {
            error = "curl failed";
            return false;
        }
        std::ifstream in(out, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        body = ss.str();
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

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: hd_pack_cli <dusklight data folder>\n";
        return 2;
    }
    const fs::path root = argv[1];
    Config config;
    config.installDir = root / "texture_replacements" / "Dusklight HD";
    config.manifestPath = root / "hd_pack" / "manifest.json";
    config.chunkBytes = 16u << 20;
    CurlNet net;
    Progress progress;
    for (int attempt = 1; attempt <= 5; ++attempt) {
        const Outcome o = install(config, net, progress);
        std::cout << "attempt " << attempt << ": ok=" << o.ok << " version=" << o.version << " written=" << o.written
                  << " kept=" << o.kept << " removed=" << o.removed << " downloaded="
                  << (o.downloadedBytes >> 20) << " MB " << o.error << std::endl;
        if (o.ok) return 0;
    }
    return 1;
}
