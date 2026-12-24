// aleks2 (replay phase 1): host test for the replay's measuring code (extern/aurora/lib/gx/replay_probe.cpp) on made-up
// frames whose right answer is known: what the game would interpolate, a wrong interpolation, blocks with no partner, a
// cut, two ticks in a frame, custom draws; read from the lines it logs. The note of each frame goes through the real
// FIFO writer and is decoded as command_processor.cpp does.
#include "gx/command_processor.hpp"
#include "gx/replay_probe.hpp"
#include "gx/fifo.hpp"
#include "gfx/recording.hpp"
#include "thread.hpp"

#include <aurora/tuning.h>
#include <dolphin/gx/GXAurora.h>
#include <dolphin/gx/GXCommandList.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace aurora::gx;
static int failures = 0;
static std::string g_log;
#undef CHECK
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            ++failures;                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                                 \
    } while (0)

namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* message, unsigned int len) noexcept {
    g_log.append(message, len);
    g_log += '\n';
}
namespace thread {
void set_current(const Options&) noexcept {}
void repin_if_changed(Affinity, uint32_t&) noexcept {}
}  // namespace thread
}  // namespace aurora
static uint32_t g_pass = 0;
namespace aurora::gfx {
uint32_t current_render_pass_index() noexcept { return g_pass; }
}  // namespace aurora::gfx
namespace aurora::gx::fifo {
ProcessResult process(const uint8_t* data, uint32_t size) noexcept {
    ByteReader reader{data, size};
    CHECK(reader.read<uint8_t>() == GX_AURORA);
    CHECK(reader.read<uint16_t>() == GX_AURORA_REPLAY_NOTE);
    const auto ticks = reader.read<uint8_t>();
    const auto flags = reader.read<uint8_t>();
    replay::probe_note_frame(ticks, flags, reader.read<float>());
    return {static_cast<uint32_t>(reader.offset()), false};
}
void clear_draw_cache() noexcept {}
}  // namespace aurora::gx::fifo

static const replay::SectionTable* g_table;
constexpr size_t kSize = 48 + 16;
static std::vector<uint8_t> block(float x, float colour) {
    std::vector<uint8_t> b(kSize);
    const float m[16] = {1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, -1000, colour, 0, 0, 1};
    std::memcpy(b.data(), m, kSize);
    return b;
}
constexpr int kBlocks = 40;
// `drawn`: the position the frame shows, for block i. A fifth of the blocks do not move.
template <typename F>
static void frame(int ticks, unsigned flags, float step, F&& drawn, int blocks = kBlocks) {
    replay::probe_frame_boundary();
    fifo::begin_frame();
    aurora_gx_replay_note_frame(ticks, flags, step);
    fifo::drain();
    for (int i = 0; i < blocks; ++i) {
        g_pass = i / 25;
        const float x = drawn(i);
        const auto b = block(x, x * 0.0001f);
        replay::probe_block(1, *g_table, b.data(), b.size());
    }
    fifo::end_frame();
}
static float world(int tick, int i) { return i % 5 == 0 ? 7.f : 100.f * i + 20.f * tick; }

static std::string run(AuroraReplayMode mode, auto&& frames) {
    g_log.clear();
    aurora_gx_set_replay_mode(mode);
    CHECK(aurora_gx_get_replay_mode() == mode);
    replay::probe_frame_boundary();  // starts it: the empty frame it opens counts as not noted
    frames();
    aurora_gx_set_replay_mode(AURORA_REPLAY_OFF);
    replay::probe_frame_boundary();  // closes the last frame and logs
    return g_log;
}
static bool has(const std::string& log, const char* text) {
    if (log.find(text) != std::string::npos) return true;
    std::fprintf(stderr, "not in the log: \"%s\"\n%s", text, log.c_str());
    return false;
}

int main() {
    fifo::init();
    replay::SectionTable t;
    t.size = kSize;
    t.count = 2;
    t.spans[0] = {0, 48, replay::Section::PosMtx};
    t.spans[1] = {48, 16, replay::Section::KColors};
    g_table = replay::add_table(1, t);
    CHECK(replay::find_table(1) == g_table && replay::find_table(2) == nullptr);

    const auto right = [](int n, float s) {
        return [=](int i) { return world(n - 1, i) + (world(n, i) - world(n - 1, i)) * s; };
    };
    const auto tick = [](int n) { return [=](int i) { return world(n, i); }; };

    // The game interpolates exactly as the blend does.
    auto log = run(AURORA_REPLAY_VERIFY, [&] {
        for (int n = 0; n < 11; ++n) {
            frame(1, 0, 1.f, tick(n));
            if (n > 0) frame(0, 0, 0.5f, right(n, 0.5f));
        }
    });
    CHECK(has(log, "replay verify: 21 frames (11 with a tick, 10 interpolated, 1 not noted); per tick 40 uniform blocks"));
    CHECK(has(log, "90.9 % of a tick's blocks have their partner"));  // all but the first tick's
    CHECK(has(log, "400 interpolated blocks checked, 0.0 % without a partner; position within ~1 px 100.00 %"));
    CHECK(has(log, "without blending: 20.00 / "));  // unmoved on screen: only the fifth that stands still
    CHECK(has(log, "sections off: none"));
    CHECK(has(log, "9.1 % of the ticks could not be replayed"));  // the first

    // The game shows something else (here: the tick, held): the check must say so ...
    log = run(AURORA_REPLAY_VERIFY, [&] {
        for (int n = 0; n < 5; ++n) {
            frame(1, 0, 1.f, tick(n));
            if (n > 0) frame(0, 0, 0.5f, tick(n));
        }
    });
    CHECK(has(log, "position within ~1 px 20.00 %"));
    CHECK(has(log, "without blending: 100.00 / 0.00 / 0.00 %"));
    // ... unless the game said it holds the tick.
    log = run(AURORA_REPLAY_VERIFY, [&] {
        for (int n = 0; n < 5; ++n) {
            frame(1, 0, 1.f, tick(n));
            if (n > 0) frame(0, AURORA_REPLAY_NOTE_HELD, 0.5f, tick(n));
        }
    });
    CHECK(has(log, "position within ~1 px 100.00 %"));

    // Ten blocks only the interpolated frame has; a cut; two ticks in a frame; a custom draw; nothing checked after a cut.
    log = run(AURORA_REPLAY_VERIFY, [&] {
        frame(1, 0, 1.f, tick(0));
        frame(1, 0, 1.f, tick(1));
        frame(0, 0, 0.25f, right(1, 0.25f), kBlocks + 10);
        frame(1, AURORA_REPLAY_NOTE_CUT, 1.f, tick(2));
        frame(0, 0, 0.25f, right(2, 0.25f));
        frame(2, 0, 1.f, tick(4));
        frame(0, 0, 0.25f, right(4, 0.25f));
        frame(1, 0, 1.f, tick(5));
        replay::probe_opaque_command();
    });
    CHECK(has(log, "40 interpolated blocks checked, 20.0 % without a partner"));
    CHECK(has(log, "80.0 % of the ticks could not be replayed (custom draws or encoder tasks 1, more than one tick in a "
                   "frame 1, a cut 1, shadow full 0, under 90 % paired 0)"));

    // PROBE compares nothing, but pairs and costs; frames without a note break the sequence of ticks.
    log = run(AURORA_REPLAY_PROBE, [&] {
        frame(1, 0, 0.3f, tick(0));
        frame(0, 0, 0.8f, tick(0));
        frame(1, 0, 0.3f, tick(1));
        replay::probe_frame_boundary();
        const auto b = block(1.f, 1.f);
        replay::probe_block(1, *g_table, b.data(), b.size());  // no note: ignored
        frame(1, 0, 0.3f, tick(2));
    });
    CHECK(has(log, "replay probe: 4 frames (3 with a tick, 1 interpolated, 2 not noted)"));
    CHECK(has(log, "33.3 % of a tick's blocks have their partner"));
    CHECK(log.find("replay verify") == std::string::npos);

    g_log.clear();  // off: nothing written to the stream, nothing logged
    aurora_gx_replay_note_frame(1, 0, 1.f);
    CHECK(fifo::get_buffer_size() == 0);
    replay::probe_frame_boundary();
    CHECK(g_log.empty());
    fifo::shutdown();
    if (failures != 0) return 1;
    std::puts("replay_probe_test: ok");
    return 0;
}
