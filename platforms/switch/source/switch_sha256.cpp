// aleks2 (1.2.2, sha256_hw): SHA-256 with the CPU's own instructions, for src/dusk/hash.hpp. Its own file, since libnx's
// types.h and the game's dolphin/types.h define the same names.
#include <switch/types.h>
extern "C" {
#include <switch/crypto/sha256.h>
}

#include <cstddef>
#include <cstdint>

static_assert(sizeof(Sha256Context) <= 128 && alignof(Sha256Context) <= 16);

extern "C" {
void aleks2_sha256_begin(void* context) {
    sha256ContextCreate(static_cast<Sha256Context*>(context));
}

void aleks2_sha256_update(void* context, const void* data, size_t size) {
    sha256ContextUpdate(static_cast<Sha256Context*>(context), data, size);
}

void aleks2_sha256_finish(void* context, uint8_t* digest) {
    sha256ContextGetHash(static_cast<Sha256Context*>(context), digest);
}
}
