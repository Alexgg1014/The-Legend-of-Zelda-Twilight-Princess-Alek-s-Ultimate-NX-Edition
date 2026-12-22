// aleks2 (1.2.2, issue 22): the DDS loader when a texture is huge or its memory can't be had. Aurora's real dds_io.cpp and
// texture_format.cpp; io over stdio. calloc is wrapped: it can refuse sizes, and the largest total held is measured.
#include "gfx/dds_io.hpp"
#include "io.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>

extern "C" void* __real_calloc(size_t, size_t);
extern "C" void* __real_malloc(size_t);
static size_t g_refuseAbove = SIZE_MAX, g_largest = 0, g_big = 0;
static void note(size_t n) {
  g_largest = std::max(g_largest, n);
  g_big += n >= (1u << 20);
}
extern "C" void* __wrap_calloc(size_t a, size_t b) {
  if (a * b > g_refuseAbove) return nullptr;
  note(a * b);
  return __real_calloc(a, b);
}
extern "C" void* __wrap_malloc(size_t n) {
  note(n);
  return __real_malloc(n);
}

namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char*, unsigned int) noexcept {}
} // namespace aurora
namespace aurora::io {

void StreamDeleter::operator()(SDL_IOStream* s) const noexcept { fclose(reinterpret_cast<FILE*>(s)); }
Stream open_file(const std::filesystem::path& p, const char* mode) {
  return Stream{reinterpret_cast<SDL_IOStream*>(fopen(p.c_str(), mode))};
}
bool read_at(SDL_IOStream* s, uint64_t off, void* dst, size_t n) noexcept {
  FILE* f = reinterpret_cast<FILE*>(s);
  return fseeko(f, off_t(off), SEEK_SET) == 0 && fread(dst, 1, n, f) == n;
}
bool write_file(const std::filesystem::path&, std::span<const uint8_t>) noexcept { return false; }
} // namespace aurora::io
extern "C" Sint64 SDL_GetIOSize(SDL_IOStream* s) {
  FILE* f = reinterpret_cast<FILE*>(s);
  fseeko(f, 0, SEEK_END);
  return ftello(f);
}

static int g_fail = 0, g_checks = 0;
#define EXPECT(x) do { ++g_checks; if (!(x)) { ++g_fail; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static void put(std::vector<uint8_t>& b, size_t at, uint32_t v) { memcpy(b.data() + at, &v, 4); }
static uint8_t texel(uint64_t i) { return uint8_t((i * 2654435761u) >> 24); }

// A DDS with every byte of data a function of its offset. fourCC 0: BGRA8.
static std::vector<uint8_t> make(uint32_t w, uint32_t h, uint32_t mips, uint32_t fourCC, uint64_t size) {
  std::vector<uint8_t> b(128 + size);
  put(b, 0, 0x20534444); put(b, 4, 124); put(b, 8, 0x1007 | (mips > 1 ? 0x20000 : 0));
  put(b, 12, h); put(b, 16, w); put(b, 28, mips); put(b, 76, 32);
  if (fourCC) { put(b, 80, 4); put(b, 84, fourCC); }
  else { put(b, 80, 0x41); put(b, 88, 32); put(b, 92, 0xFF0000); put(b, 96, 0xFF00); put(b, 100, 0xFF); put(b, 104, 0xFF000000); }
  put(b, 108, mips > 1 ? 0x401008 : 0x1000);
  for (uint64_t i = 0; i < size; ++i) b[128 + i] = texel(i);
  return b;
}
static bool holds(const aurora::gfx::ConvertedTexture& t, uint64_t skipped) {
  for (uint64_t i = 0; i < t.data.size(); ++i) if (t.data.data()[i] != texel(skipped + i)) return false;
  return true;
}

int main(int, char** argv) {
  using namespace aurora::gfx;
  const std::filesystem::path path = std::filesystem::path(argv[0]).parent_path() / "t.dds";
  const auto save = [&](const std::vector<uint8_t>& b) { FILE* f = fopen(path.c_str(), "wb"); fwrite(b.data(), 1, b.size(), f); fclose(f); };
  constexpr uint64_t kLimit = 96ull << 20;
  constexpr uint32_t DXT5 = 0x35545844;

  // The texture of the report: X[2] = 0x0aaaaaac bytes = 8192x4096, 32 bit, 14 levels.
  const uint64_t full = 178956972, level0 = 8192ull * 4096 * 4;
  const auto huge = make(8192, 4096, 14, 0, full);
  save(huge);
  dds::LoadReport r;
  {  // no limit: whole, and only one allocation of its size (it was two)
    g_largest = g_big = 0;
    const auto t = dds::load_dds_file(path, 0, &r);
    EXPECT(g_largest == full && g_big == 1);
    EXPECT(t && t->width == 8192 && t->height == 4096 && t->mips == 14 && t->data.size() == full && holds(*t, 0));
    EXPECT(r.fullBytes == full && r.droppedMips == 0 && !r.outOfMemory);
  }
  {  // the Switch's limit: starts at the second level
    g_largest = 0;
    const auto t = dds::load_dds_file(path, kLimit, &r);
    EXPECT(t && t->width == 4096 && t->height == 2048 && t->mips == 13 && t->data.size() == full - level0 && holds(*t, level0));
    EXPECT(r.droppedMips == 1 && !r.outOfMemory && g_largest < kLimit);
  }
  {  // the crash: the allocation fails. Fewer levels, then none: never a null write
    g_refuseAbove = 100ull << 20;
    const auto t = dds::load_dds_file(path, 0, &r);
    EXPECT(t && t->width == 4096 && holds(*t, level0) && r.outOfMemory && r.droppedMips == 1);
    const auto v = dds::parse_dds_bytes({huge.data(), huge.size()}, 0, &r);
    EXPECT(v && v->width == 4096 && holds(*v, level0) && r.outOfMemory);
    g_refuseAbove = 0;
    EXPECT(!dds::load_dds_file(path, kLimit, &r) && r.outOfMemory);
    EXPECT(!dds::parse_dds_bytes({huge.data(), huge.size()}, kLimit, &r) && r.outOfMemory);
    EXPECT(!dds::load_dds_mip_tail(path, 64));
    EXPECT(!dds::parse_dds_mip_tail({huge.data(), huge.size()}, 64));
    g_refuseAbove = SIZE_MAX;
  }
  {  // a mod's texture (bytes in memory) takes the same limit
    const auto v = dds::parse_dds_bytes({huge.data(), huge.size()}, kLimit, &r);
    EXPECT(v && v->width == 4096 && v->mips == 13 && holds(*v, level0) && r.droppedMips == 1);
  }
  {  // Dusklight HD's largest (6144x6144 DXT5, 50 MB) stays whole
    const auto b = make(6144, 6144, 13, DXT5, 50331824 - 128);
    save(b);
    const auto t = dds::load_dds_file(path, kLimit, &r);
    EXPECT(t && t->width == 6144 && t->mips == 13 && r.droppedMips == 0 && holds(*t, 0));
  }
  {  // no smaller level: kept whole above the limit, refused without memory
    const auto b = make(6144, 6144, 1, 0, 6144ull * 6144 * 4);
    save(b);
    const auto t = dds::load_dds_file(path, kLimit, &r);
    EXPECT(t && t->width == 6144 && r.droppedMips == 0);
    g_refuseAbove = kLimit;
    EXPECT(!dds::load_dds_file(path, kLimit, &r) && r.outOfMemory);
    g_refuseAbove = SIZE_MAX;
  }
  {  // small blocks at the end of a chain: a level that isn't whole blocks is never the first one
    const auto b = make(16, 16, 5, DXT5, 256 + 64 + 16 + 16 + 16);
    save(b);
    EXPECT(dds::load_dds_file(path, 1, &r)->width == 4);
    const auto cut = std::vector<uint8_t>(b.begin(), b.end() - 1);
    save(cut);
    EXPECT(!dds::load_dds_file(path, 0, &r));  // truncated file
    EXPECT(!dds::parse_dds_bytes({cut.data(), cut.size()}));
  }
  std::filesystem::remove(path);
  printf("dds_memory_test: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail != 0;
}
