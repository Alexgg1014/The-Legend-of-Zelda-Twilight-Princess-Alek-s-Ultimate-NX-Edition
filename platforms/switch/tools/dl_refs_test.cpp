// aleks2 (1.2.2): host test for extern/aurora/lib/gx/dl_refs.hpp against a plain list: which stream position memory
// about to be reused must wait for. The FIFO around it is in ordered_streams_test.cpp.
#include "gx/dl_refs.hpp"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>

using aurora::gx::fifo::DlRefs;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

struct Ref {
    uintptr_t begin, end;
    uint64_t pos;
};

int main() {
    std::mt19937 rng{5};
    DlRefs refs;
    std::deque<Ref> all;
    uint64_t pos = 0, processed = 0, hits = 0, full = 0;
    const uintptr_t base = 0x7000000000;
    for (int step = 0; step < 400000; ++step) {
        const bool stalled = step % 50000 < 16000;  // the worker is stuck: the ring fills up
        const uintptr_t data = base + (rng() % (1u << 23)) * 32;
        if (rng() % 3 != 0) {
            const uint32_t size = 96 + rng() % (rng() % 50 == 0 ? 200000 : 4000);
            const bool room = refs.make_room(processed);
            while (!all.empty() && all.front().pos <= processed) all.pop_front();
            CHECK(room == (all.size() < DlRefs::kCapacity));
            full += !room;
            if (room) {
                pos += 15 + rng() % 40;
                refs.add(data, size, pos);
                all.push_back({data, data + size, pos});
            }
            CHECK(refs.pending() == all.size());
        }
        if (!stalled && pos > processed) processed += rng() % (std::min<uint64_t>(pos - processed, 200) + 1);
        const size_t size = rng() % 20 == 0 ? size_t{1} << (rng() % 30) : rng() % 5000;
        uint64_t want = 0;
        for (const Ref& r : all) {
            if (r.pos > processed && size != 0 && r.begin < data + size && data < r.end) want = r.pos;
        }
        CHECK(refs.overlap(data, size, processed) == want);
        hits += want != 0;
    }
    CHECK(hits > 1000 && full > 0);
    std::printf("dl_refs_test: ok (%llu overlaps, full %llu times)\n", (unsigned long long)hits, (unsigned long long)full);
}
