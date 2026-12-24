#pragma once
// aleks2 (1.2.2): the matrices the interpolation records each sim tick, and their blend. It was three hash maps -- last
// tick's, this tick's and the blended ones --, refilled every tick, and every presented frame looked each key up in two
// of them (interpolate_replacements, record_final_mtx and lookup_concat_replacement: 8-10 % of the game thread in the
// 720p60-21 profile). Most keys come back every tick, so a key keeps one slot with its last two recordings and the blend:
// recording is one lookup, blending a pass over the slots with none, and reading a blend one lookup without a copy.
// No game dependencies: tested on the host against the maps (platforms/switch/tools/mtx_table_test.cpp).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dusk::interp {

class MtxTable {
public:
    using Matrix = float[3][4];

    // A tick's recording begins: this one becomes the last one. Drops the blends.
    void begin_tick() {
        const size_t live = m_recorded;
        ++m_tick;
        ++m_blend;
        m_recorded = 0;
        // Slots nobody records any more (actors that went away) are dropped once they are the larger part.
        if (m_slots.size() > live * 2 + 256) {
            compact();
        }
    }

    // Everything forgotten.
    void clear() {
        m_slots.clear();
        m_index.assign(m_index.size(), Entry{});
        m_recorded = 0;
        ++m_blend;
        m_tick += 2;
    }

    // Matrices recorded since begin_tick().
    bool has_recording() const { return m_recorded != 0; }

    void record(uintptr_t key, const Matrix& value) {
        Slot& slot = m_slots[find_or_add(key)];
        const size_t bank = m_tick & 1;
        if (slot.tick[bank] != m_tick) {
            slot.tick[bank] = m_tick;
            ++m_recorded;
        }
        std::memcpy(slot.value[bank], value, sizeof(Matrix));
    }

    void forget(uintptr_t key) {
        if (const uint32_t i = find(key); i != kNone) {
            Slot& slot = m_slots[i];
            m_recorded -= slot.tick[m_tick & 1] == m_tick ? 1 : 0;
            slot.tick[0] = slot.tick[1] = 0;
            slot.blend = 0;
        }
    }

    // Blends every matrix recorded in both ticks: lerp(out, last, current).
    template <typename Lerp>
    void blend(Lerp&& lerp) {
        const size_t now = m_tick & 1;
        for (Slot& slot : m_slots) {
            if (slot.tick[now] == m_tick && slot.tick[now ^ 1] == m_tick - 1) {
                lerp(slot.out, slot.value[now ^ 1], slot.value[now]);
                slot.blend = m_blend;
            }
        }
    }

    void drop_blends() { ++m_blend; }

    // The blend of `key`, or null. Valid until the next call that changes the table.
    const Matrix* blended(uintptr_t key) const {
        const uint32_t i = find(key);
        return i != kNone && m_slots[i].blend == m_blend ? &m_slots[i].out : nullptr;
    }

    size_t slots() const { return m_slots.size(); }

private:
    static constexpr uint32_t kNone = UINT32_MAX;

    struct Slot {
        uintptr_t key = 0;
        uint64_t tick[2] = {0, 0};  // the tick each value was recorded in; 0 = never
        uint64_t blend = 0;
        Matrix out;
        Matrix value[2];
    };

    struct Entry {
        uintptr_t key = 0;
        uint32_t slot = kNone;
    };

    size_t home(uintptr_t key) const {
        return static_cast<size_t>((static_cast<uint64_t>(key) * 0x9E3779B97F4A7C15ull) >> m_shift);
    }

    uint32_t find(uintptr_t key) const {
        if (m_index.empty()) {
            return kNone;
        }
        for (size_t i = home(key);; i = (i + 1) & (m_index.size() - 1)) {
            const Entry& entry = m_index[i];
            if (entry.slot == kNone || entry.key == key) {
                return entry.slot;
            }
        }
    }

    uint32_t find_or_add(uintptr_t key) {
        if (const uint32_t i = find(key); i != kNone) {
            return i;
        }
        if ((m_slots.size() + 1) * 2 > m_index.size()) {
            rebuild_index(m_index.empty() ? 1024 : m_index.size() * 2);
        }
        const auto slot = static_cast<uint32_t>(m_slots.size());
        m_slots.emplace_back().key = key;
        insert(key, slot);
        return slot;
    }

    void insert(uintptr_t key, uint32_t slot) {
        size_t i = home(key);
        while (m_index[i].slot != kNone) {
            i = (i + 1) & (m_index.size() - 1);
        }
        m_index[i] = {key, slot};
    }

    void rebuild_index(size_t size) {
        m_index.assign(size, Entry{});
        m_shift = 64;
        for (size_t n = size; n > 1; n >>= 1) {
            --m_shift;
        }
        for (uint32_t i = 0; i < m_slots.size(); ++i) {
            insert(m_slots[i].key, i);
        }
    }

    // At the start of a tick: only what the last one recorded can still be blended.
    void compact() {
        size_t kept = 0;
        for (size_t i = 0; i < m_slots.size(); ++i) {
            if (m_slots[i].tick[(m_tick - 1) & 1] == m_tick - 1) {
                if (kept != i) {
                    m_slots[kept] = m_slots[i];
                }
                ++kept;
            }
        }
        m_slots.resize(kept);
        rebuild_index(m_index.size());
    }

    std::vector<Slot> m_slots;
    std::vector<Entry> m_index;  // open addressing, a power of two, at most half full
    unsigned m_shift = 64;
    uint64_t m_tick = 2;
    uint64_t m_blend = 1;
    size_t m_recorded = 0;
};

}  // namespace dusk::interp
