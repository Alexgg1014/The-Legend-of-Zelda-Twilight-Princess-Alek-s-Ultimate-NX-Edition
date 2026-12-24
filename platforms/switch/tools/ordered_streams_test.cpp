// aleks2 (1.2.2): host test for mod graphics in stream order (extern/aurora/lib/gfx/ordered.cpp / ordered.hpp).
// The real ordered.cpp and fifo.cpp with its worker thread; the command processor and the recorder are stand-ins that
// read the three subcommands exactly as command_processor.cpp does (big-endian fields, ByteReader). Checked:
//   * the tail allocator: alignment (powers of two or not), no overlap, inside the buffer, at most a quarter of it;
//   * every byte a mod streamed is at the offset it was given before the draw that follows it in the stream is decoded,
//     and is still there at the end of the frame, while the worker appends from the other end of the same buffer;
//   * custom draws and encoder tasks arrive once, in order with the game's own commands, with their payload whole, and
//     after the state GX holds back (GXFlush);
//   * the ordered calls refuse (so the caller drains) when the option is off, with Dawn, between frames, inside a display
//     list, when the tail is full, and for a payload too large or an encoder task in an offscreen pass.
// Under ThreadSanitizer, with end_frame_mode sync and async.
#include "gfx/ordered.hpp"
#include "gfx/resources.hpp"
#include "gx/command_processor.hpp"
#include "gx/fifo.hpp"
#include "thread.hpp"

#include <aurora/gfx.hpp>
#include <aurora/tuning.h>
#include <dolphin/gx/GXAurora.h>
#include <dolphin/gx/GXCommandList.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace gfx = aurora::gfx;
namespace fifo = aurora::gx::fifo;
namespace ordered = aurora::gfx::ordered;

static std::atomic<int> failures{0};
#undef CHECK
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond) && failures.fetch_add(1) < 20) {                                      \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                                 \
    } while (0)

// --- stand-ins --------------------------------------------------------------------------------------------------
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel level, const char* module, const char* message, unsigned int len) noexcept {
    std::fprintf(stderr, "[%d %s] %.*s\n", static_cast<int>(level), module, static_cast<int>(len), message);
}
namespace thread {
void set_current(const Options&) noexcept {}
void repin_if_changed(Affinity, uint32_t&) noexcept {}
}  // namespace thread
}  // namespace aurora

static bool g_deko = true;
namespace aurora::gfx::dk {
bool active() noexcept { return g_deko; }
}  // namespace aurora::gfx::dk
namespace aurora::gfx::detail {
Resources& resources() noexcept {
    static Resources& r = *new Resources;  // never destroyed: that would need Dawn itself
    return r;
}
}  // namespace aurora::gfx::detail

// The test's own command, for what the game writes: opcode, then a sequence number. Also written by GXFlush.
constexpr uint8_t kGameCommand = 0x01;
static uint32_t g_nextSeq = 0;      // game thread
static uint32_t g_expectedSeq = 0;  // worker
static int g_flushes = 0;
static void game_command() {
    fifo::write_u8(kGameCommand);
    fifo::write_u32(g_nextSeq++);
}
extern "C" void GXFlush() {
    ++g_flushes;
    game_command();
}

// What a draw reads back: ranges streamed before it.
struct Payload {
    uint32_t seq;  // the game commands written before it
    uint32_t count;
    struct {
        uint32_t buffer, offset, size, seed;
    } ranges[4];
};
static_assert(sizeof(Payload) <= gfx::InlineDrawPayloadSize);

static const size_t kCapacity[] = {gfx::VertexBufferSize, gfx::IndexBufferSize, gfx::UniformBufferSize,
                                   gfx::StorageBufferSize};
// The recorder's stand-in, touched only by the worker (or after a drain).
struct Recorder {
    std::vector<uint8_t> bytes[ordered::BufferCount];
    size_t appended[ordered::BufferCount]{};
    std::vector<Payload> drawsThisFrame;
    uint64_t draws = 0, tasks = 0, streams = 0, lists = 0;
};
static Recorder g_recorder;

static uint8_t pattern(uint32_t seed, size_t i) { return static_cast<uint8_t>(seed * 131u + i * 7u + (i >> 8)); }
static bool range_ok(uint32_t buffer, uint32_t offset, uint32_t size, uint32_t seed) {
    const auto& b = g_recorder.bytes[buffer];
    for (uint32_t i = 0; i < size; ++i) {
        if (b[offset + i] != pattern(seed, i)) return false;
    }
    return true;
}
static void check_payload(const Payload& p) {
    CHECK(p.count <= 4);
    for (uint32_t i = 0; i < p.count && i < 4; ++i) {
        CHECK(range_ok(p.ranges[i].buffer, p.ranges[i].offset, p.ranges[i].size, p.ranges[i].seed));
    }
}

namespace aurora::gx::fifo {
ProcessResult process(const uint8_t* data, uint32_t size) noexcept {
    ByteReader reader{data, size};
    const auto op = reader.read<uint8_t>();
    if (op == kGameCommand) {
        const auto seq = reader.read<uint32_t>();
        CHECK(seq == g_expectedSeq);
        g_expectedSeq = seq + 1;
        // The game's own geometry: the worker appends from the start of each buffer.
        const size_t b = seq % ordered::BufferCount;
        auto& cursor = g_recorder.appended[b];
        const size_t n = 4 + (seq % 61) * 4;
        if (cursor + n < kCapacity[b] / 2) {
            std::memset(g_recorder.bytes[b].data() + cursor, 0xEE, n);
            cursor += n;
        }
    } else if (op == GX_AURORA) {
        const auto sub = reader.read<uint16_t>();
        if (sub == GX_AURORA_STREAM_DATA) {
            const auto buffer = reader.read<uint8_t>();
            const auto offset = reader.read<uint32_t>();
            const auto bytes = reader.take(reader.read<uint32_t>());
            CHECK(buffer < ordered::BufferCount);
            CHECK(ordered::tail_fits(g_recorder.appended[buffer], kCapacity[buffer], offset, bytes.size()));
            std::memcpy(g_recorder.bytes[buffer].data() + offset, bytes.data(), bytes.size());
            ++g_recorder.streams;
        } else if (sub == GX_AURORA_CUSTOM_DRAW || sub == GX_AURORA_ENCODER_TASK) {
            const auto type = reader.read<uint64_t>();
            const auto bytes = reader.take(reader.read<uint32_t>());
            CHECK(type == (sub == GX_AURORA_CUSTOM_DRAW ? 0x1122334455667788ull : 0x99aabbccddeeff01ull));
            CHECK(bytes.size() == sizeof(Payload));
            Payload p{};
            std::memcpy(&p, bytes.data(), sizeof(p));
            CHECK(p.seq == g_expectedSeq);  // in order with the game's commands, the GXFlush included
            check_payload(p);
            g_recorder.drawsThisFrame.push_back(p);
            ++(sub == GX_AURORA_CUSTOM_DRAW ? g_recorder.draws : g_recorder.tasks);
        } else if (sub == GX_AURORA_CALL_DL_REF) {
            // As command_processor.cpp: the list's commands, read where they are.
            const auto* list = reinterpret_cast<const uint8_t*>(reader.read<uint64_t>());
            const auto length = reader.read<uint32_t>();
            for (uint32_t at = 0; at < length;) at += process(list + at, length - at).bytesProcessed;
            ++g_recorder.lists;
        } else {
            CHECK(!"unknown subcommand");
        }
    } else {
        CHECK(!"unknown opcode");
        return {size, false};
    }
    return {static_cast<uint32_t>(reader.offset()), false};
}
void clear_draw_cache() noexcept {}
}  // namespace aurora::gx::fifo

// --- the allocator ----------------------------------------------------------------------------------------------
static void test_allocator() {
    std::mt19937 rng{7};
    for (int round = 0; round < 200; ++round) {
        const uint32_t capacity = 4096u << (rng() % 8);
        ordered::TailAllocator a;
        a.reset(capacity);
        uint32_t lowest = capacity;
        for (int i = 0; i < 400; ++i) {
            static constexpr size_t kAlign[] = {0, 1, 2, 4, 8, 16, 256, 12, 20, 36, 52};
            const size_t alignment = kAlign[rng() % std::size(kAlign)];
            const size_t size = rng() % 700;
            const auto offset = a.allocate(size, alignment);
            if (!offset) {
                CHECK(size == 0 || lowest < capacity - capacity / 4 + size + 256);
                continue;
            }
            CHECK(size != 0);
            CHECK(*offset + size <= lowest);  // below everything handed out before: no overlap
            CHECK(*offset >= capacity - capacity / 4);
            CHECK(alignment == 0 || *offset % alignment == 0);
            if (alignment == 0 || 16 % alignment == 0) CHECK(*offset % 16 == 0);
            lowest = *offset;
        }
        CHECK(a.used() == capacity - lowest);
        a.reset(capacity);
        CHECK(a.used() == 0);
    }
    ordered::TailAllocator empty;
    CHECK(!empty.allocate(1, 1));
    ordered::TailAllocator a;
    a.reset(1024);
    CHECK(!a.allocate(SIZE_MAX, 4));
    CHECK(!a.allocate(1025, 4));
    CHECK(a.allocate(256, 4) == 768u);
    CHECK(!a.allocate(1, 4));
    CHECK(ordered::tail_fits(768, 1024, 768, 256));
    CHECK(!ordered::tail_fits(769, 1024, 768, 256));
    CHECK(!ordered::tail_fits(0, 1024, 768, 257));
    CHECK(!ordered::tail_fits(0, 1024, 0xFFFFFFF0u, 256));
}

// --- the stream -------------------------------------------------------------------------------------------------
static void frame_begin() {
    for (auto& n : g_recorder.appended) n = 0;
    g_recorder.drawsThisFrame.clear();
}
static void frame_end() {
    for (const auto& p : g_recorder.drawsThisFrame) check_payload(p);  // nothing overwrote them since
}

static uint64_t g_refused = 0;
static bool stream(std::mt19937& rng, uint32_t buffer, uint32_t size, uint32_t seed, gfx::Range& out) {
    std::vector<uint8_t> bytes(size);
    for (uint32_t i = 0; i < size; ++i) bytes[i] = pattern(seed, i);
    const size_t alignment = rng() % 2 ? 4 : 20;
    switch (static_cast<ordered::Buffer>(buffer)) {
    case ordered::Buffer::Verts: return gfx::push_verts_ordered(bytes.data(), size, alignment, out);
    case ordered::Buffer::Indices: return gfx::push_indices_ordered(bytes.data(), size, 4, out);
    case ordered::Buffer::Uniform: return gfx::push_uniform_ordered(bytes.data(), size, out);
    default: return gfx::push_storage_ordered(bytes.data(), size, out);
    }
}

// dl_ref: lists of game commands put in the stream by address. Freed (overwritten, then deleted) a few calls later,
// often while the worker has them ahead: aurora_gx_release_memory must wait, or the sequence breaks and TSan reports it.
static std::vector<std::vector<uint8_t>> g_lists;
static void call_list(std::mt19937& rng) {
    std::vector<uint8_t> list((20 + rng() % 200) * 5);
    for (size_t at = 0; at < list.size(); at += 5) {
        list[at] = kGameCommand;
        const uint32_t seq = g_nextSeq++;
        // Big-endian, as write_u32.
        for (int i = 0; i < 4; ++i) list[at + 1 + i] = static_cast<uint8_t>(seq >> (24 - i * 8));
    }
    CHECK(fifo::write_dl_ref(list.data(), static_cast<uint32_t>(list.size())));
    fifo::publish();
    g_lists.push_back(std::move(list));
}
static void free_list(std::mt19937& rng) {
    if (g_lists.empty()) return;
    const size_t i = rng() % 2 ? g_lists.size() - 1 : rng() % g_lists.size();
    auto& list = g_lists[i];
    aurora_gx_release_memory(list.data(), list.size());
    std::memset(list.data(), 0xCD, list.size());
    g_lists.erase(g_lists.begin() + static_cast<std::ptrdiff_t>(i));
}

static void run_frame(std::mt19937& rng, bool big) {
    uint64_t beginJob = 0;
    if (fifo::async_frames_enabled()) {
        beginJob = fifo::queue_begin_job(frame_begin);
    } else {
        fifo::wait_for_jobs();
        frame_begin();
    }
    ordered::begin_frame();
    fifo::begin_frame();
    CHECK(gfx::ordered_available());
    const int batches = 1 + static_cast<int>(rng() % 12);
    for (int b = 0; b < batches; ++b) {
        for (uint32_t n = rng() % 60; n > 0; --n) game_command();
        for (uint32_t n = rng() % 4; n > 0; --n) call_list(rng);
        if (rng() % 2 == 0) free_list(rng);
        Payload p{};
        p.count = 1 + rng() % 4;
        bool all = true;
        for (uint32_t i = 0; i < p.count; ++i) {
            const uint32_t size = 1 + rng() % (big ? 300000 : 3000);
            const uint32_t buffer = rng() % ordered::BufferCount, seed = rng();
            gfx::Range range{};
            if (!stream(rng, buffer, size, seed, range)) {
                all = false;
                ++g_refused;
                break;
            }
            CHECK(range.size == size);
            p.ranges[i] = {buffer, range.offset, range.size, seed};
        }
        if (!all) continue;
        p.seq = g_nextSeq + 1;  // GXFlush writes one command before the draw
        const int flushes = g_flushes;
        if (rng() % 3 == 0) {
            CHECK(gfx::push_encoder_task_ordered(0x99aabbccddeeff01ull, &p, sizeof(p)));
        } else {
            CHECK(gfx::push_custom_draw_ordered(0x1122334455667788ull, &p, sizeof(p)));
        }
        CHECK(g_flushes == flushes + 1);
        if (rng() % 4 == 0) fifo::publish();
        if (rng() % 9 == 0) fifo::drain(fifo::DrainSite::DrawDone);
    }
    if (beginJob != 0) {
        fifo::hand_over_frame(beginJob, [] {
            fifo::end_frame_on_worker();
            frame_end();
        });
    } else {
        fifo::drain(fifo::DrainSite::EndFrame);
        fifo::end_frame();
        frame_end();
    }
}

static void test_stream(uint32_t mode, int frames, uint32_t seed) {
    aurora_gx_set_end_frame_mode(mode);
    std::mt19937 rng{seed};
    for (int f = 0; f < frames; ++f) run_frame(rng, f % 10 == 3);
    aurora_gx_set_end_frame_mode(0);
    fifo::wait_for_jobs();
    CHECK(g_expectedSeq == g_nextSeq);
}

static void test_refusals() {
    uint8_t bytes[gfx::InlineDrawPayloadSize + 16]{};
    gfx::Range range{};
    const auto refused = [&] {
        return !gfx::ordered_available() && !gfx::push_verts_ordered(bytes, 16, 4, range) &&
               !gfx::push_custom_draw_ordered(1, bytes, 16) && !gfx::push_encoder_task_ordered(1, bytes, 16);
    };
    CHECK(refused());  // between frames
    CHECK(!fifo::write_dl_ref(bytes, sizeof(bytes)));
    fifo::wait_for_jobs();
    frame_begin();
    ordered::begin_frame();
    fifo::begin_frame();
    CHECK(gfx::ordered_available());
    aurora_gfx_set_ordered(false);
    CHECK(refused());
    aurora_gfx_set_ordered(true);
    CHECK(!fifo::write_dl_ref(bytes, 16));  // too short to be worth it
    aurora_gx_set_dl_ref(false);
    CHECK(!fifo::write_dl_ref(bytes, sizeof(bytes)));
    aurora_gx_set_dl_ref(true);
    g_deko = false;
    CHECK(refused());
    g_deko = true;
    alignas(32) static uint8_t list[256];
    fifo::begin_display_list(list, sizeof(list));
    CHECK(refused());
    CHECK(!fifo::write_dl_ref(bytes, sizeof(bytes)));
    CHECK(fifo::end_display_list() == 0);  // and nothing went into the list
    CHECK(!gfx::push_custom_draw_ordered(gfx::InvalidDrawType, bytes, 16));
    CHECK(!gfx::push_custom_draw_ordered(1, bytes, gfx::InlineDrawPayloadSize + 1));
    CHECK(!gfx::push_custom_draw_ordered(1, nullptr, 16));
    CHECK(!gfx::push_verts_ordered(bytes, 0, 4, range));
    ordered::g_offscreenAtWritePoint = true;
    CHECK(!gfx::push_encoder_task_ordered(1, bytes, 16));
    ordered::g_offscreenAtWritePoint = false;
    CHECK(fifo::get_buffer_size() == 0);  // a refused call writes nothing
    std::vector<uint8_t> large(gfx::IndexBufferSize / 4 + 1);
    CHECK(!gfx::push_indices_ordered(large.data(), large.size(), 4, range));
    CHECK(fifo::get_buffer_size() == 0);
    fifo::drain(fifo::DrainSite::EndFrame);
    fifo::end_frame();
    frame_end();
    CHECK(refused());
    ordered::g_normalBufferPending = true;
    CHECK(!gfx::scene_layout_settled());
    ordered::g_normalBufferPending = false;
    CHECK(gfx::scene_layout_settled());
}

int main() {
    for (size_t i = 0; i < ordered::BufferCount; ++i) g_recorder.bytes[i].resize(kCapacity[i]);
    gfx::detail::resources().limits.minUniformBufferOffsetAlignment = 256;
    gfx::detail::resources().limits.minStorageBufferOffsetAlignment = 16;
    test_allocator();
    fifo::init();
    CHECK(fifo::processing_mode() == fifo::ProcessingMode::Thread);
    aurora_gfx_set_ordered(true);
    test_refusals();
    test_stream(0, 150, 1);
    test_stream(2, 300, 2);
    test_refusals();
    CHECK(g_recorder.draws > 100 && g_recorder.tasks > 50 && g_recorder.streams > 500);
    AuroraDlRefStats refs{};
    aurora_gx_dl_ref_stats(&refs);
    CHECK(refs.calls == g_recorder.lists && refs.calls > 1000 && refs.waits > 0);
    std::printf("dl_ref: %llu lists, %llu bytes not copied, %llu releases waited\n", (unsigned long long)refs.calls,
                (unsigned long long)refs.bytes, (unsigned long long)refs.waits);
    CHECK(g_refused > 0);  // the tail filled up at least once, and the caller was told
    std::printf("ordered streams: %llu streams, %llu draws, %llu tasks, %llu refused\n",
                (unsigned long long)g_recorder.streams, (unsigned long long)g_recorder.draws,
                (unsigned long long)g_recorder.tasks, (unsigned long long)g_refused);
    fifo::shutdown();
    if (failures.load() != 0) {
        std::fprintf(stderr, "ordered_streams_test: %d checks failed\n", failures.load());
        return 1;
    }
    std::puts("ordered_streams_test: ok");
    return 0;
}
