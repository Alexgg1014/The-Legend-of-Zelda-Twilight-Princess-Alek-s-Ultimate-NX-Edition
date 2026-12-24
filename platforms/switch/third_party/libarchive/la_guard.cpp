// aleks2: see la_guard.h.
#define DUSK_LA_GUARD_IMPL
#include "la_guard.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

namespace {

// In front of every block: its size. 16 bytes keep the alignment malloc gives.
struct alignas(16) Header {
    std::size_t size;
};
static_assert(sizeof(Header) == 16);

std::atomic<std::size_t> s_budget{96u << 20}, s_used{0}, s_peak{0};

bool take(std::size_t size) {
    std::size_t used = s_used.load();
    do {
        const std::size_t budget = s_budget.load();
        if (size > budget || used > budget - size) return false;
    } while (!s_used.compare_exchange_weak(used, used + size));
    const std::size_t now = used + size;
    std::size_t peak = s_peak.load();
    while (peak < now && !s_peak.compare_exchange_weak(peak, now)) {}
    return true;
}

Header* header(void* p) { return static_cast<Header*>(p) - 1; }

void* allocate(std::size_t size, bool zero) {
    if (size > SIZE_MAX - sizeof(Header) || !take(size)) return nullptr;
    auto* h = static_cast<Header*>(zero ? std::calloc(1, size + sizeof(Header)) : std::malloc(size + sizeof(Header)));
    if (h == nullptr) {
        s_used -= size;
        return nullptr;
    }
    h->size = size;
    return h + 1;
}

void* lzma_allocate(void*, std::size_t count, std::size_t size) { return dusk_la_calloc(count, size); }
void lzma_release(void*, void* p) { dusk_la_free(p); }
constexpr lzma_allocator kAllocator{lzma_allocate, lzma_release, nullptr};

}  // namespace

extern "C" {

void* dusk_la_malloc(std::size_t size) { return allocate(size, false); }

void* dusk_la_calloc(std::size_t count, std::size_t size) {
    if (size != 0 && count > SIZE_MAX / size) return nullptr;
    return allocate(count * size, true);
}

void dusk_la_free(void* p) {
    if (p == nullptr) return;
    Header* h = header(p);
    s_used -= h->size;
    std::free(h);
}

void* dusk_la_realloc(void* p, std::size_t size) {
    if (p == nullptr) return dusk_la_malloc(size);
    Header* h = header(p);
    const std::size_t old = h->size;
    if (size > SIZE_MAX - sizeof(Header) || (size > old && !take(size - old))) return nullptr;
    auto* moved = static_cast<Header*>(std::realloc(h, size + sizeof(Header)));
    if (moved == nullptr) {
        if (size > old) s_used -= size - old;
        return nullptr;
    }
    if (size < old) s_used -= old - size;
    moved->size = size;
    return moved + 1;
}

char* dusk_la_strdup(const char* s) {
    const std::size_t size = std::strlen(s) + 1;
    void* p = dusk_la_malloc(size);
    return p == nullptr ? nullptr : static_cast<char*>(std::memcpy(p, s, size));
}

wchar_t* dusk_la_wcsdup(const wchar_t* s) {
    const std::size_t size = (std::wcslen(s) + 1) * sizeof(wchar_t);
    void* p = dusk_la_malloc(size);
    return p == nullptr ? nullptr : static_cast<wchar_t*>(std::memcpy(p, s, size));
}

lzma_ret dusk_la_lzma_raw_decoder(lzma_stream* stream, const lzma_filter* filters) {
    stream->allocator = &kAllocator;
    return lzma_raw_decoder(stream, filters);
}

lzma_ret dusk_la_lzma_properties_decode(lzma_filter* filter, const lzma_allocator*, const std::uint8_t* props,
                                        std::size_t size) {
    return lzma_properties_decode(filter, &kAllocator, props, size);
}

void dusk_la_set_budget(std::size_t bytes, std::size_t* peak) {
    if (peak != nullptr) *peak = s_peak.load();
    s_peak = s_used.load();
    s_budget = bytes;
}

std::size_t dusk_la_in_use(void) { return s_used.load(); }

}  // extern "C"

// Only libarchive's temporary files ask for this, and nothing here makes any: no need for its random generator.
extern "C" int archive_random(void*, std::size_t) { return -30; }  // ARCHIVE_FATAL
