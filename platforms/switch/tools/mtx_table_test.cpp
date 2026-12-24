// aleks2 (1.2.2): host test for the interpolation's matrix table (src/dusk/interp/mtx_table.hpp) against the three maps it
// replaced, over random ticks: keys that come back, go away and are forgotten, several blends a tick, resets.
#include "dusk/interp/mtx_table.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <array>
#include <random>

using dusk::interp::MtxTable;
using Value = std::array<float, 12>;
using Map = std::map<uintptr_t, Value>;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                 \
        }                                                                                 \
    } while (0)

int main() {
    std::mt19937 rng{11};
    MtxTable table;
    Map last, now, blends;
    uint64_t compared = 0, found = 0;
    size_t most = 0;
    uintptr_t base = 0x5000000000;
    const auto compare = [&](uintptr_t key) {
        const auto* got = table.blended(key);
        const auto want = blends.find(key);
        CHECK((got != nullptr) == (want != blends.end()));
        CHECK(got == nullptr || std::memcmp(got, want->second.data(), sizeof(Value)) == 0);
        ++compared;
        found += got != nullptr;
    };
    CHECK(!table.has_recording() && table.blended(base) == nullptr);
    for (int tick = 0; tick < 1500; ++tick) {
        if (tick % 200 == 150) {
            table.clear();
            last.clear(), now.clear(), blends.clear();
        }
        if (tick % 100 == 50) {
            base += 0x100000;  // a new room: every key changes
        }
        const uintptr_t keys = tick % 300 > 250 ? 20 : 1500;
        table.begin_tick();
        last = std::move(now);
        now.clear(), blends.clear();
        CHECK(!table.has_recording());
        for (uint32_t n = tick % 37 == 0 ? 0 : rng() % (keys * 2); n > 0; --n) {
            const uintptr_t key = base + (rng() % keys) * 48;
            if (rng() % 40 == 0) {
                table.forget(key);
                last.erase(key), now.erase(key), blends.erase(key);
                continue;
            }
            Value v;
            for (float& f : v) f = static_cast<float>(rng() % 100000) * 0.01f;
            float m[3][4];
            std::memcpy(m, v.data(), sizeof(m));
            table.record(key, m);
            now[key] = v;
        }
        CHECK(table.has_recording() == !now.empty());
        for (int present = rng() % 4; present > 0; --present) {
            const float step = static_cast<float>(rng() % 1000) * 0.001f;
            table.blend([step](MtxTable::Matrix& out, const MtxTable::Matrix& a, const MtxTable::Matrix& b) {
                for (int i = 0; i < 12; ++i) out[i / 4][i % 4] = a[i / 4][i % 4] + (b[i / 4][i % 4] - a[i / 4][i % 4]) * step;
            });
            blends.clear();
            for (const auto& [key, a] : last) {
                if (const auto it = now.find(key); it != now.end()) {
                    for (int i = 0; i < 12; ++i) blends[key][i] = a[i] + (it->second[i] - a[i]) * step;
                }
            }
            const uintptr_t gone = base + (rng() % keys) * 48;
            table.forget(gone);
            last.erase(gone), now.erase(gone), blends.erase(gone);
            for (uintptr_t k = 0; k < keys; k += 1 + rng() % 3) compare(base + k * 48);
            compare(base - 48), compare(0x10);
        }
        if (rng() % 10 == 0) {
            table.drop_blends();
            blends.clear();
            compare(base + (rng() % keys) * 48);
        }
        most = std::max(most, table.slots());
    }
    CHECK(most < 6000);  // what goes away does not pile up
    CHECK(found > 100000);
    std::printf("mtx_table_test: ok (%llu lookups, %llu found, at most %zu slots)\n", (unsigned long long)compared,
                (unsigned long long)found, most);
}
