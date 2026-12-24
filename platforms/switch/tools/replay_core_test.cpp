// aleks2 (replay phase 1): host test for the core of the FramePacket replay (extern/aurora/lib/gx/replay_core.hpp):
// the blend of two ticks' uniform blocks, the rules that keep part of a block at the newer tick, the pairing by
// (layout, pass, ordinal) and the ticks' shadows; and, for a moving camera, that the blend of the two finished matrices
// is close to the matrix the game would have computed at that step (the design's one approximation).
#include "gx/replay_core.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <random>
#include <unordered_map>

using namespace aurora::gx::replay;

static int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond) && ++failures <= 20) {                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                                 \
    } while (0)

using Block = std::vector<uint8_t>;
static void put(Block& b, size_t offset, float v) { std::memcpy(b.data() + offset, &v, 4); }
static float get(const Block& b, size_t offset) {
    float v;
    std::memcpy(&v, b.data() + offset, 4);
    return v;
}
static const Span& span_of(const SectionTable& t, Section s) {
    for (uint8_t i = 0; i < t.count; ++i)
        if (t.spans[i].section == s) return t.spans[i];
    std::abort();
}

// The sizes fill_uniform writes (shader_info.cpp), with every optional section present.
static SectionTable full_table() {
    static constexpr std::pair<Section, uint16_t> kSizes[] = {
        {Section::Viewport, 16},       {Section::LinePoint, 16},      {Section::Projection, 64},
        {Section::PosMtx, 480},        {Section::TexMtx, 480},        {Section::NrmMtx, 480},
        {Section::TevRegs, 64},        {Section::Lights, 656},        {Section::ChannelColors, 128},
        {Section::KColors, 64},        {Section::PtTexMtx, 960},      {Section::Fog, 64},
        {Section::TexCoordScales, 128}, {Section::IndTexMtx, 96},      {Section::TextureSizes, 128},
    };
    SectionTable t;
    for (const auto& [section, size] : kSizes) {
        t.spans[t.count++] = {static_cast<uint16_t>(t.size), size, section};
        t.size += size;
    }
    return t;
}
static const SectionTable kTable = full_table();
static size_t at(Section s, size_t offset = 0) { return span_of(kTable, s).offset + offset; }

static Block identity_block(std::mt19937& rng) {
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    Block b(kTable.size);
    for (size_t i = 0; i < b.size(); i += 4) put(b, i, unit(rng));
    for (const Section s : {Section::PosMtx, Section::NrmMtx, Section::TexMtx, Section::PtTexMtx}) {
        const Span& sp = span_of(kTable, s);
        for (size_t m = 0; m < sp.size; m += Mtx34Size)
            for (size_t r = 0; r < 3; ++r)
                for (size_t c = 0; c < 4; ++c)
                    put(b, sp.offset + m + r * 16 + c * 4, c == 3 ? (s == Section::PosMtx ? 1000.f : 0.f) : r == c);
    }
    put(b, at(Section::Projection, 60), 0.f);  // perspective
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t mask = 0xFFu >> i;
        std::memcpy(b.data() + at(Section::Lights, 640 + i * 4), &mask, 4);
    }
    return b;
}

static void test_ends_and_middle() {
    std::mt19937 rng{1};
    for (int i = 0; i < 200; ++i) {
        const Block a = identity_block(rng);
        Block b = identity_block(rng);
        put(b, at(Section::PosMtx, 12), 1100.f);
        const uint32_t mask = 0x55;
        std::memcpy(b.data() + at(Section::Lights, 640), &mask, 4);
        Block out(kTable.size + 16, 0xAB);
        CHECK(blend_block(kTable, a.data(), b.data(), 1.f, out.data()) == 0);
        CHECK(std::memcmp(out.data(), b.data(), kTable.size) == 0);
        CHECK(blend_block(kTable, a.data(), b.data(), std::numeric_limits<float>::quiet_NaN(), out.data()) == 0);
        CHECK(std::memcmp(out.data(), b.data(), kTable.size) == 0);  // a bad step shows the newest tick
        CHECK(blend_block(kTable, a.data(), b.data(), 0.f, out.data()) == 0);
        for (uint8_t s = 0; s < kTable.count; ++s) {
            const Span& sp = kTable.spans[s];
            const bool raw = sp.section == Section::Viewport || sp.section == Section::LinePoint ||
                             sp.section == Section::TexCoordScales || sp.section == Section::TextureSizes;
            const size_t n = sp.section == Section::Lights ? 640 : sp.size;
            CHECK(std::memcmp(out.data() + sp.offset, (raw ? b : a).data() + sp.offset, n) == 0);
        }
        CHECK(std::memcmp(out.data() + at(Section::Lights, 640), b.data() + at(Section::Lights, 640), 16) == 0);
        CHECK(blend_block(kTable, a.data(), b.data(), 0.25f, out.data()) == 0);
        CHECK(std::fabs(get(out, at(Section::PosMtx, 12)) - 1025.f) < 1e-2f);
        const size_t k = at(Section::KColors, 8);
        CHECK(std::fabs(get(out, k) - (get(a, k) + (get(b, k) - get(a, k)) * 0.25f)) < 1e-6f);
        for (size_t p = kTable.size; p < out.size(); ++p) CHECK(out[p] == 0xAB);  // not a byte past the block
    }
}

static void test_equal_and_infinite() {
    std::mt19937 rng{2};
    Block a = identity_block(rng);
    put(a, at(Section::Fog), std::numeric_limits<float>::infinity());
    Block b = a;
    put(b, at(Section::Fog, 4), 5.f);
    Block out(kTable.size);
    blend_block(kTable, a.data(), b.data(), 0.5f, out.data());
    CHECK(std::isinf(get(out, at(Section::Fog))));  // the same infinity, not a NaN
    CHECK(blend_block(kTable, a.data(), a.data(), 0.5f, out.data()) == 0);
    CHECK(out == a);
}

static void test_gaps_between_sections() {
    // Bytes no section covers (padding in the layout) come from the newer tick, never from what `out` held.
    SectionTable t;
    t.size = 160;
    t.count = 2;
    t.spans[0] = {16, 48, Section::PosMtx};
    t.spans[1] = {96, 16, Section::KColors};
    Block a(160, 1), b(160, 2), out(160, 0xCC);
    blend_block(t, a.data(), b.data(), 0.f, out.data());
    for (size_t i = 0; i < 160; ++i) {
        const bool covered = (i >= 16 && i < 64) || (i >= 96 && i < 112);
        CHECK(covered || out[i] == 2);
    }
}

static void test_snaps() {
    std::mt19937 rng{3};
    const Block a = identity_block(rng);
    Block out(kTable.size);

    Block b = a;  // orthographic now
    put(b, at(Section::Projection, 60), 1.f);
    put(b, at(Section::PosMtx, 12), 1100.f);
    CHECK(blend_block(kTable, a.data(), b.data(), 0.5f, out.data()) == SnapProjection);
    CHECK(out == b);

    b = a;  // matrix 2 turned around, its normal matrix with it; matrix 1 moves a little
    put(b, at(Section::PosMtx, 2 * 48), -1.f);
    put(b, at(Section::NrmMtx, 2 * 48), -1.f);
    put(b, at(Section::PosMtx, 1 * 48 + 12), 1010.f);
    CHECK(blend_block(kTable, a.data(), b.data(), 0.5f, out.data()) == SnapBasis);
    CHECK(get(out, at(Section::PosMtx, 2 * 48)) == -1.f);
    CHECK(get(out, at(Section::NrmMtx, 2 * 48)) == -1.f);
    CHECK(get(out, at(Section::PosMtx, 1 * 48 + 12)) == 1005.f);

    b = a;  // teleported
    put(b, at(Section::PosMtx, 12), 5000.f);
    CHECK(blend_block(kTable, a.data(), b.data(), 0.5f, out.data()) == SnapJump);
    CHECK(get(out, at(Section::PosMtx, 12)) == 5000.f);

    Block c = a;  // a texture that scrolled past its edge: 0.95 -> 0.03 is +0.08, not -0.92
    b = a;
    put(c, at(Section::TexMtx, 12), 0.95f);
    put(b, at(Section::TexMtx, 12), 0.03f);
    CHECK(blend_block(kTable, c.data(), b.data(), 0.5f, out.data()) == 0);
    CHECK(std::fabs(get(out, at(Section::TexMtx, 12)) - (-0.01f)) < 1e-5f);
    CHECK(blend_block(kTable, b.data(), c.data(), 0.5f, out.data()) == 0);  // and backwards
    CHECK(std::fabs(get(out, at(Section::TexMtx, 12)) - 0.99f) < 1e-5f);

    b = a;  // a flip book: a quarter of the texture at once
    put(b, at(Section::PtTexMtx, 48 + 28), 0.25f);
    CHECK(blend_block(kTable, a.data(), b.data(), 0.5f, out.data()) == SnapTexStep);
    CHECK(get(out, at(Section::PtTexMtx, 48 + 28)) == 0.25f);

    b = a;  // garbage in a texture matrix is not blended
    put(b, at(Section::TexMtx, 12), std::numeric_limits<float>::quiet_NaN());
    CHECK((blend_block(kTable, a.data(), b.data(), 0.5f, out.data()) & SnapTexStep) != 0);
}

// The blend works on finished matrices (view x model at each tick); the game blends view and model and multiplies. For
// what the camera and an actor do in a thirtieth of a second the two must agree to about a pixel at 720p.
struct M34 {
    float m[3][4];
};
static M34 concat(const M34& a, const M34& b) {
    M34 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 4; ++j)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + (j == 3 ? a.m[i][3] : 0);
    return r;
}
static M34 blend(const M34& a, const M34& b, float t) {
    M34 r{};
    for (int i = 0; i < 12; ++i) (&r.m[0][0])[i] = (&a.m[0][0])[i] + ((&b.m[0][0])[i] - (&a.m[0][0])[i]) * t;
    return r;
}
static M34 yaw(float angle, float x, float y, float z) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{{c, 0, s, x}, {0, 1, 0, y}, {-s, 0, c, z}}};
}
static void test_product_of_blends() {
    float worst = 0.f, held = 0.f;
    for (int i = 0; i < 200; ++i) {
        const float angle = 0.03f * i;
        const float turn = 0.05f;  // ~86 degrees a second, a fast camera
        const M34 view0 = yaw(angle, 0, -100, -600), view1 = yaw(angle + turn, 5, -100, -590);
        const M34 model0 = yaw(-angle, 300, 0, 200), model1 = yaw(-angle + 0.1f, 312, 0, 205);
        const M34 tick0 = concat(view0, model0), tick1 = concat(view1, model1);
        const M34 right = concat(blend(view0, view1, 0.5f), blend(model0, model1, 0.5f));
        const M34 got = blend(tick0, tick1, 0.5f);
        const auto* r = reinterpret_cast<const uint8_t*>(&right);
        worst = std::max(worst, position_error(reinterpret_cast<const uint8_t*>(&got), r));
        held = std::max(held, position_error(reinterpret_cast<const uint8_t*>(&tick1), r));
    }
    std::printf("product of blends vs blend of products: worst %.5f of the distance (holding the tick: %.5f)\n", worst,
                held);
    CHECK(worst < 0.004f);
    CHECK(worst * 4 < held);
}

static void test_key_map() {
    std::mt19937_64 rng{4};
    KeyMap map;
    CHECK(map.find(1) == nullptr);
    for (int round = 0; round < 20; ++round) {
        map.clear();
        std::unordered_map<uint64_t, uint32_t> model;
        for (int i = 0; i < 3000; ++i) {
            const uint64_t key = rng() % 2500 * (rng() % 2 ? 1 : 1024);  // many share their low bits
            const auto value = static_cast<uint32_t>(rng());
            map[key] = value;
            model[key] = value;
        }
        CHECK(map.size() == model.size());
        for (const auto& [key, value] : model) {
            const uint32_t* found = map.find(key);
            CHECK(found != nullptr && *found == value);
        }
        CHECK(map.find(~0ull) == nullptr);
    }
}

static void test_pairing() {
    static const SectionTable other = full_table();  // same bytes, another layout
    FrameKeys keys;
    TickShadow prev, cur;
    std::mt19937 rng{5};
    std::vector<uint64_t> first;
    for (uint32_t i = 0; i < 50; ++i) {  // 50 draws of one layout in two passes
        Block b(kTable.size, static_cast<uint8_t>(i));
        first.push_back(keys.next(77, i % 2));
        CHECK(prev.add(first.back(), kTable, b.data()));
    }
    keys.clear();
    for (uint32_t i = 0; i < 60; ++i) {  // the next tick has ten more
        const uint64_t key = keys.next(77, i % 2);
        const uint8_t* partner = prev.find(key, kTable);
        if (i < 50) {
            CHECK(key == first[i]);
            CHECK(partner != nullptr && partner[0] == i);
        } else {
            CHECK(partner == nullptr);
        }
    }
    CHECK(prev.find(first[0], other) == nullptr);
    keys.clear();
    CHECK(keys.next(78, 0) != first[0]);
    CHECK(prev.blocks() == 50 && prev.bytes() == 50 * kTable.size);
    prev.clear();
    CHECK(prev.find(first[0], kTable) == nullptr);

    const Block b(kTable.size);
    uint64_t n = 0;
    while (cur.add(++n, kTable, b.data())) {}
    CHECK(cur.overflow() && cur.bytes() <= ShadowCap && cur.bytes() + kTable.size > ShadowCap);
    CHECK(cur.find(n, kTable) == nullptr && cur.find(n - 1, kTable) != nullptr);
    cur.clear();
    CHECK(!cur.overflow());
}

int main() {
    test_ends_and_middle();
    test_equal_and_infinite();
    test_gaps_between_sections();
    test_snaps();
    test_product_of_blends();
    test_key_map();
    test_pairing();
    if (failures != 0) {
        std::fprintf(stderr, "replay_core_test: %d checks failed\n", failures);
        return 1;
    }
    std::puts("replay_core_test: ok");
    return 0;
}
