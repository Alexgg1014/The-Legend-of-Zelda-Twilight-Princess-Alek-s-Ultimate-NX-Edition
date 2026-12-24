// aleks2 (1.2.2): host test for the matrix code written a row at a time -- extern/aurora/lib/dolphin/mtx/mtx_simd.h (MTXCopy,
// MTXConcat) and include/helpers/mtx_skin.hpp (skinning) -- against the scalar sums they replaced, any aliasing included.
#include "mtx_simd.h"
#include "helpers/mtx_skin.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

#ifndef AURORA_MTX_SIMD
#error "the row code is not compiled here"
#endif

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

static void concat_reference(const Mtx a, const Mtx b, Mtx out) {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[r][c] = (a[r][0] * b[0][c] + a[r][1] * b[1][c]) + a[r][2] * b[2][c] + (c == 3 ? a[r][3] : 0.0f);
        }
    }
}

// Rounding only: relative to the terms' size, since a sum can cancel.
static bool near(float got, float want, float size) { return std::fabs(got - want) <= 1e-6f * size + 1e-30f; }

int main() {
    std::mt19937 rng{3};
    std::uniform_real_distribution<float> rotation{-2.0f, 2.0f}, position{-50000.0f, 50000.0f}, unit{0.0f, 1.0f};
    const auto random = [&](Mtx m) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) m[r][c] = c == 3 ? position(rng) : rotation(rng);
        }
    };
    for (int round = 0; round < 200000; ++round) {
        Mtx a, b, want, got;
        random(a), random(b);
        concat_reference(a, b, want);
        const auto same = [&](const Mtx m) {
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) CHECK(near(m[r][c], want[r][c], c == 3 ? 400000.0f : 12.0f));
            }
        };
        mtx_concat(a, b, got);
        same(got);
        Mtx left, right;
        mtx_copy(a, left), mtx_copy(b, right);
        CHECK(std::memcmp(left, a, sizeof(Mtx)) == 0);
        mtx_concat(left, b, left);
        same(left);
        mtx_concat(a, right, right);
        same(right);
        concat_reference(a, a, want);
        mtx_copy(a, left);
        mtx_concat(left, left, left);
        same(left);
        mtx_copy(left, left);
        same(left);

        // Skinning: joints * inverse bind matrices as in the file, weighted.
        Mtx sum{}, reference{};
        const int joints = 1 + static_cast<int>(rng() % 4);
        for (int j = 0; j < joints; ++j) {
            Mtx world, inverse, product;
            random(world), random(inverse);
            const float weight = unit(rng);
            alignas(4) unsigned char file[sizeof(Mtx) + 4];
            std::memcpy(file + 4, inverse, sizeof(Mtx));  // only 4-aligned in a model file
            for (size_t i = 4; i < sizeof(file); i += 4) std::reverse(file + i, file + i + 4);
            dusk::mtx_skin_accumulate(sum, world, file + 4, weight);
            concat_reference(world, inverse, product);
            for (int i = 0; i < 12; ++i) reference[i / 4][i % 4] += product[i / 4][i % 4] * weight;
        }
        for (int i = 0; i < 12; ++i) {
            CHECK(near(sum[i / 4][i % 4], reference[i / 4][i % 4], (i % 4 == 3 ? 400000.0f : 12.0f) * joints));
        }
    }
    std::puts("mtx_simd_test: ok");
}
