#pragma once
// aleks2 (1.2.2): one joint's part of a skinned matrix (J3DMtxBuffer::calcWeightEnvelopeMtx): out += (world * inverse) *
// weight, with the inverse bind matrix as the model file has it (big-endian). The scalar code swapped twelve floats, made
// the product in a separate call and added twelve more: this does the three steps a row at a time, with the same sums.
#include <bit>
#include <cstdint>
#include <cstring>

#if defined(__GNUC__)
#define DUSK_MTX_SKIN_SIMD 1

namespace dusk {

inline void mtx_skin_accumulate(float (*out)[4], const float (*world)[4], const void* inverseBigEndian, float weight) {
    typedef float Row __attribute__((vector_size(16)));
    typedef uint8_t Bytes __attribute__((vector_size(16)));
    Row inverse[3];
    std::memcpy(inverse, inverseBigEndian, sizeof(inverse));
    if constexpr (std::endian::native == std::endian::little) {
        for (Row& row : inverse) {
            const auto b = reinterpret_cast<Bytes>(row);
            row = reinterpret_cast<Row>(
                __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
        }
    }
    for (int r = 0; r < 3; ++r) {
        const float* w = world[r];
        const Row translation = {0.0f, 0.0f, 0.0f, w[3]};
        const Row product = translation + (inverse[2] * w[2] + (inverse[0] * w[0] + inverse[1] * w[1]));
        Row sum;
        std::memcpy(&sum, out[r], sizeof(sum));
        sum += product * weight;
        std::memcpy(out[r], &sum, sizeof(sum));
    }
}

}  // namespace dusk
#else
#define DUSK_MTX_SKIN_SIMD 0
#endif
