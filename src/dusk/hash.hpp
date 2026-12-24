#pragma once

#include <picosha2.h>

#include <cstdint>
#include <span>
#include <string>

#ifdef __SWITCH__
#include <array>
// platforms/switch/source/switch_sha256.cpp; the context is 128 bytes, aligned to 16.
extern "C" {
void aleks2_sha256_begin(void* context);
void aleks2_sha256_update(void* context, const void* data, size_t size);
void aleks2_sha256_finish(void* context, uint8_t* digest);
}
#endif

namespace dusk::hash {

#ifdef __SWITCH__
// aleks2 (1.2.2, sha256_hw): the CPU's SHA-256 instructions (libnx). picosha2 did about 26 MB/s on the console, and every
// boot hashes every mod package (81 MB for Twilit Essentials 3.3.9: 5.4 s, most of it this). Same digest; checked
// against picosha2 once, and not used if they ever differed.
inline bool g_sha256Hw = true;

inline bool sha256_hw_agrees() {
    static const bool s_agrees = [] {
        std::array<uint8_t, 1000> bytes;
        for (size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<uint8_t>(i * 7 + (i >> 8));
        }
        std::array<uint8_t, 32> hw{}, sw{};
        alignas(16) uint8_t context[128];
        aleks2_sha256_begin(context);
        aleks2_sha256_update(context, bytes.data(), 131);
        aleks2_sha256_update(context, bytes.data() + 131, bytes.size() - 131);
        aleks2_sha256_finish(context, hw.data());
        picosha2::hash256(bytes.begin(), bytes.end(), sw.begin(), sw.end());
        return hw == sw;
    }();
    return s_agrees;
}
#endif

class Sha256 {
public:
#ifdef __SWITCH__
    Sha256() : mHw(g_sha256Hw && sha256_hw_agrees()) {
        if (mHw) {
            aleks2_sha256_begin(mContext);
        }
    }
#endif

    void update(std::span<const uint8_t> bytes) {
#ifdef __SWITCH__
        if (mHw) {
            aleks2_sha256_update(mContext, bytes.data(), bytes.size());
            return;
        }
#endif
        mHasher.process(bytes.begin(), bytes.end());
    }

    std::string finish() {
#ifdef __SWITCH__
        if (mHw) {
            std::array<uint8_t, 32> digest{};
            aleks2_sha256_finish(mContext, digest.data());
            return picosha2::bytes_to_hex_string(digest.begin(), digest.end());
        }
#endif
        mHasher.finish();
        return picosha2::get_hash_hex_string(mHasher);
    }

private:
#ifdef __SWITCH__
    bool mHw;
    alignas(16) uint8_t mContext[128];
#endif
    picosha2::hash256_one_by_one mHasher;
};

}  // namespace dusk::hash
