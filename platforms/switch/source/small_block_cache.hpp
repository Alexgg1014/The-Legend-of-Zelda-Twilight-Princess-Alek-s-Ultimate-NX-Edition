#pragma once
// aleks2 (1.2.2, malloc_cache): small heap blocks one thread freed, kept to be handed out again without the allocator:
// newlib takes a recursive lock and searches its bins for each call (malloc, free and their lock were 2.9 % of the game
// thread in the 720p60-21 profile without mods; a mod's std::vector and std::string work adds more). One thread only,
// so no lock. The blocks stay ordinary allocated blocks for newlib, whose chunk header (dlmalloc's: the chunk size with
// flags in the low bits, 8 bytes before the block) says how large each one is. glibc's header is the same, so the host
// test runs on real blocks (platforms/switch/tools/small_block_cache_test.cpp).
#include <cstddef>
#include <cstdint>

class SmallBlockCache {
public:
    static constexpr size_t kMaxChunk = 512;
    static constexpr uint8_t kPerSize = 32;  // at most 270 KB over all sizes

    // A block for `size` bytes, or null: ask the allocator.
    void* take(size_t size) {
        if (size > kMaxChunk - sizeof(size_t)) {
            return nullptr;
        }
        size_t chunk = (size + sizeof(size_t) + 15) & ~size_t{15};
        chunk = chunk < 32 ? 32 : chunk;
        const size_t i = chunk / 16;
        Block* block = m_head[i];
        if (block == nullptr) {
            return nullptr;
        }
        m_head[i] = block->next;
        --m_count[i];
        return block;
    }

    // Keeps the block; false: give it back to the allocator.
    bool keep(void* ptr) {
        const size_t chunk = static_cast<const size_t*>(ptr)[-1] & ~size_t{15};
        if (chunk < 32 || chunk > kMaxChunk) {
            return false;
        }
        const size_t i = chunk / 16;
        if (m_count[i] == kPerSize) {
            return false;
        }
        auto* block = static_cast<Block*>(ptr);
        block->next = m_head[i];
        m_head[i] = block;
        ++m_count[i];
        return true;
    }

private:
    struct Block {
        Block* next;
    };

    Block* m_head[kMaxChunk / 16 + 1] = {};
    uint8_t m_count[kMaxChunk / 16 + 1] = {};
};
