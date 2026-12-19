// aleks2 (renut.9): see four_cores.hpp.
#include "dusk/four_cores.hpp"

#ifdef __SWITCH__
#include <switch.h>

#include "dusk/config.hpp"
#include "dusk/config_var.hpp"
#include "dusk/logging.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

extern "C" int __system_argc;
extern "C" char** __system_argv;

namespace dusk::four_cores {
namespace {

#include "dusk/forwarder_npdm.inc"

std::string s_status = "not checked";

config::ConfigVar<bool>& var() {
    static config::ConfigVar<bool> s_var{"aleks2.fourCores", true};
    static const bool s_registered = [] {
        config::Register(s_var);
        return true;
    }();
    (void)s_registered;
    return s_var;
}

// Sphaira's "Install Forwarder" names the forwarder after the NRO's path: the first 8 bytes of the SHA-256 of the path
// written twice, as 05xxxxxxxxxxx000, or as 01xxxxxxxxxxx000 (bit 12 clear) in its native-game mode; older Sphaira
// hashed the path without "sdmc:". (The rule as Chansey's base documents it.)
bool sphaira_forwarder_of_this_nro(u64 program) {
    if (__system_argc <= 0 || __system_argv == nullptr || __system_argv[0] == nullptr || __system_argv[0][0] == 0) {
        return false;
    }
    const std::string path = __system_argv[0];
    const std::string rooted = path.rfind("sdmc:", 0) == 0 ? path.substr(5) : path;
    for (const std::string& p : {std::string("sdmc:") + rooted, rooted}) {
        const std::string twice = p + p;
        u64 digest[4] = {};
        sha256CalculateHash(digest, twice.data(), twice.size());
        const u64 h = digest[0];
        if (program == (0x0500000000000000ull | (h & 0x00FFFFFFFFFFF000ull)) ||
            program == (0x0100000000000000ull | (h & 0x00FFFFFFFFFFE000ull))) {
            return true;
        }
    }
    return false;
}

// A forwarder's id: any id outside the 01... range of system modules and retail titles, or Sphaira's native-game id
// for this NRO. A retail id (title takeover) never qualifies, so a game's own exefs is never touched.
bool is_forwarder(u64 program) {
    if (program == 0) return false;
    if ((program >> 56) != 0x01) return true;
    return sphaira_forwarder_of_this_nro(program);
}

void patch_ids(unsigned char* npdm, u64 program) {
    u32 aci0 = 0, acid = 0;
    std::memcpy(&aci0, npdm + 0x70, 4);
    std::memcpy(&acid, npdm + 0x78, 4);
    std::memcpy(npdm + aci0 + 0x10, &program, 8);   // ACI0: program id
    std::memcpy(npdm + acid + 0x210, &program, 8);  // ACID: program id range, min
    std::memcpy(npdm + acid + 0x218, &program, 8);  //                         max
}

}  // namespace

bool enabled() {
    return var().getValue();
}

void set_enabled(bool on) {
    var().setValue(on);
    config::save();
    ensure();
}

unsigned process_mask() {
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || mask == 0) mask = 0x7;
    return static_cast<unsigned>(mask & 0xF);
}

void ensure() {
    u64 program = 0;
    if (R_FAILED(svcGetInfo(&program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0))) program = 0;
    char path[128];
    std::snprintf(path, sizeof path, "sdmc:/atmosphere/contents/%016llX/exefs/main.npdm",
                  static_cast<unsigned long long>(program));
    if (!is_forwarder(program)) {
        char text[160];
        std::snprintf(text, sizeof text, "not a forwarder (program %016llX): cores 0x%X",
                      static_cast<unsigned long long>(program), process_mask());
        s_status = text;
        DuskLog.info("four cores: {}", s_status);
        return;
    }
    unsigned char npdm[sizeof kForwarderNpdm];
    std::memcpy(npdm, kForwarderNpdm, sizeof npdm);
    patch_ids(npdm, program);

    bool ours = false;
    if (std::FILE* f = std::fopen(path, "rb")) {
        unsigned char have[sizeof npdm + 1];
        const size_t n = std::fread(have, 1, sizeof have, f);
        std::fclose(f);
        ours = n == sizeof npdm && std::memcmp(have, npdm, sizeof npdm) == 0;
    }
    const unsigned mask = process_mask();
    if (!enabled()) {
        if (!ours) {
            s_status = "off";
        } else if (std::remove(path) == 0) {
            s_status = "off: forwarder NPDM removed, three cores from the next launch";
        } else {
            s_status = std::string("off, but could not remove ") + path;
        }
    } else if (ours) {
        s_status = (mask & 0x8) != 0 ? "on: four cores" : "NPDM in place, but this launch has three cores (start the forwarder again)";
    } else {
        for (const char* dir : {"sdmc:/atmosphere", "sdmc:/atmosphere/contents"}) mkdir(dir, 0777);
        char dir[96];
        std::snprintf(dir, sizeof dir, "sdmc:/atmosphere/contents/%016llX", static_cast<unsigned long long>(program));
        mkdir(dir, 0777);
        std::strncat(dir, "/exefs", sizeof dir - std::strlen(dir) - 1);
        mkdir(dir, 0777);
        std::FILE* f = std::fopen(path, "wb");
        const bool ok = f != nullptr && std::fwrite(npdm, 1, sizeof npdm, f) == sizeof npdm;
        if (f != nullptr) std::fclose(f);
        s_status = ok ? "NPDM written: close the game and start the forwarder again for four cores"
                      : std::string("could not write ") + path;
    }
    DuskLog.info("four cores: {} (program {:016X}, cores 0x{:X})", s_status, program, mask);
}

std::string status() {
    return s_status;
}

}  // namespace dusk::four_cores

#else

namespace dusk::four_cores {
bool enabled() { return false; }
void set_enabled(bool) {}
void ensure() {}
unsigned process_mask() { return 0; }
std::string status() { return "not a Switch build"; }
}  // namespace dusk::four_cores

#endif
