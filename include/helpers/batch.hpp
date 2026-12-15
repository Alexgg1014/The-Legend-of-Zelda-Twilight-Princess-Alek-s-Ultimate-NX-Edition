#pragma once

#include <dolphin/types.h>

#include <cstring>

namespace batch {

// aleks2 (720p60 step 16): encoders for GXVertexBlock -- the bytes GXPosition3f32 writes (big-endian f32) and the
// single bytes of GXNormal1x8, GXColor1x8, GXColor4u8 and GXTexCoord1x8, appended at `o`; each returns the next byte.
inline u8* put_f32_be(u8* o, f32 v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    bits = __builtin_bswap32(bits);
    std::memcpy(o, &bits, sizeof bits);
    return o + sizeof bits;
}
inline u8* put_pos3f32(u8* o, f32 x, f32 y, f32 z) { return put_f32_be(put_f32_be(put_f32_be(o, x), y), z); }
inline u8* put_u8(u8* o, u8 v) {
    *o = v;
    return o + 1;
}
inline u8* put_rgba8(u8* o, u8 r, u8 g, u8 b, u8 a) {
    o[0] = r;
    o[1] = g;
    o[2] = b;
    o[3] = a;
    return o + 4;
}

struct LeafTemplate {
    static constexpr u32 kMaxVtx = 192;
    static constexpr u32 kMaxPosRefs = 64;

    struct Vtx {
        u8 pos;
        u8 nrm;
        u8 clr;
        u8 tex;
    };
    Vtx vtx[kMaxVtx];
    u16 vtxCount = 0;
    u8 posRefs[kMaxPosRefs];
    u8 posRefCount = 0;
};

void decode_leaf_template(const u8* dl, u32 size, LeafTemplate& out);

}  // namespace batch
