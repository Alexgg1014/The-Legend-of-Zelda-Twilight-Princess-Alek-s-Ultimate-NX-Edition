// aleks2 (1.2.2): host test for platforms/switch/source/small_block_cache.hpp on glibc's malloc, whose chunk header is
// newlib's: blocks are large enough, aligned, never handed out twice, and the cache stays within its limit.
#include "../source/small_block_cache.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <random>
#include <set>
#include <vector>

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

static SmallBlockCache g_cache;

int main() {
    std::mt19937 rng{9};
    struct Block {
        unsigned char* p;
        size_t size;
        unsigned char fill;
    };
    std::vector<Block> live;
    std::set<void*> addresses;
    uint64_t hits = 0, kept = 0;
    for (int step = 0; step < 2000000; ++step) {
        if (live.size() < 200 || (live.size() < 3000 && rng() % 2 == 0)) {
            const size_t size = rng() % 10 == 0 ? rng() % 3000 : rng() % 300;
            auto* p = static_cast<unsigned char*>(g_cache.take(size));
            hits += p != nullptr;
            if (p == nullptr) {
                // Over-aligned blocks are freed the same way.
                p = static_cast<unsigned char*>(rng() % 20 == 0 ? memalign(64, size) : malloc(size));
            }
            CHECK(p != nullptr && reinterpret_cast<uintptr_t>(p) % 16 == 0 && malloc_usable_size(p) >= size);
            CHECK(addresses.insert(p).second);
            const auto fill = static_cast<unsigned char>(rng());
            std::memset(p, fill, size);
            live.push_back({p, size, fill});
        } else {
            const size_t i = rng() % live.size();
            Block b = live[i];
            live[i] = live.back();
            live.pop_back();
            for (size_t at = 0; at < b.size; ++at) CHECK(b.p[at] == b.fill);
            if (rng() % 30 == 0) {  // realloc, as newlib's, works on a block the cache handed out
                b.p = static_cast<unsigned char*>([&] { addresses.erase(b.p); return realloc(b.p, b.size + 100); }());
                CHECK(addresses.insert(b.p).second);
            }
            addresses.erase(b.p);
            if (g_cache.keep(b.p)) {
                ++kept;
            } else {
                free(b.p);
            }
        }
    }
    CHECK(hits > 100000);
    size_t left = 0;
    for (size_t size = 0; size <= SmallBlockCache::kMaxChunk; size += 16) {
        while (void* p = g_cache.take(size)) {
            ++left;
            free(p);
        }
    }
    CHECK(kept == hits + left);
    CHECK(left <= (SmallBlockCache::kMaxChunk / 16 + 1) * SmallBlockCache::kPerSize);
    for (const Block& b : live) free(b.p);
    std::printf("small_block_cache_test: ok (%llu handed out again, %zu left)\n", (unsigned long long)hits, left);
}
