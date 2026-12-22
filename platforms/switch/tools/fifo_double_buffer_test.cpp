// aleks2 (720p60 steps 1-2): host test for Aurora's FIFO stream with end_frame_mode = double and async
// (extern/aurora/lib/gx/fifo.cpp; docs/investigaciones/720p60-async-end-frame.md).
// The real fifo.cpp and its worker thread, with a stand-in command processor: every "command" is 8 bytes (a sequence
// number and its complement), and the stand-in checks that the worker sees each one exactly once, in order, whole,
// whichever buffer it was written to. Frames of random sizes, publishes inside a frame, GXDrawDone-style drains inside a
// frame, writes large enough to grow both buffers, and the mode switched between frames.
// Step 2 adds a stand-in for the gfx recorder (`g_recorder`, a plain struct like the real one): the frame's begin and
// end touch it on the game thread (sync) or in stream jobs on the worker (async), the command processor reads it for
// every command, and the game thread reads it after a mid-frame drain, as the aux passes and the mods' gfx service do.
// Under ThreadSanitizer (test-fifo-double-buffer.sh) any access without a happens-before is reported, so this checks the
// ordering contract as well as the stream: a job runs after every command written before it and before any written
// after it, a drain also waits for the jobs, and the game thread is never more than one frame ahead of the worker.
// 720p60 step 10: with aurora_gx_set_frame_slack(2) a hand-over waits only for the previous frame's begin, so the game
// thread may be two frames ahead (two retired buffers); the slack is set per frame (always, alternating as Dusklight
// does for interpolated frames, at random), never further ahead than that, and a drain still catches up on everything.
// 720p60 step 13: the worker translates the live buffer outside the buffer mutex; a write that grows (reallocs) the
// buffer while the worker reads it must wait for that read (test_grow_while_reading, with a slow command processor).
#include "gx/command_processor.hpp"
#include "thread.hpp"
#include "gx/fifo.hpp"

#include <aurora/tuning.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

// --- stand-ins for what fifo.cpp links against ------------------------------------------------------------------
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

namespace {
std::atomic<uint32_t> g_nextExpected{0};
std::atomic<uint32_t> g_errors{0};
constexpr uint32_t kCommandBytes = 8;

// The gfx recorder's stand-in: plain data, owned by whoever runs the frame's begin/end (see the top of the file).
struct Recorder {
    bool open = false;
    uint64_t frames = 0;    // frames begun
    uint64_t commands = 0;  // commands recorded in the open frame
};
Recorder g_recorder;
std::atomic<uint64_t> g_begun{0};  // frames begun (either thread), for the slack check
std::atomic<uint64_t> g_ended{0};
// Slows the worker down now and then (a staging wait in the begin job), so the game thread runs ahead and waits.
std::atomic<bool> g_slowWorker{false};
// 720p60 step 13: slows every process() call, so the worker is in the middle of reading when the game thread grows.
std::atomic<bool> g_slowProcess{false};

void error(const char* what, uint64_t a = 0, uint64_t b = 0) {
    if (g_errors.fetch_add(1) < 10) {
        std::fprintf(stderr, "error: %s (%llu, %llu)\n", what, static_cast<unsigned long long>(a),
                     static_cast<unsigned long long>(b));
    }
}
}  // namespace

namespace aurora::gx::fifo {
// Consumes whole commands only, at most 5 per call (so one publish takes several calls), and checks the sequence.
ProcessResult process(const uint8_t* data, uint32_t size) noexcept {
    if (size < kCommandBytes || size % kCommandBytes != 0) {
        error("process: not a whole number of commands", size);
        return {size, false};
    }
    if (!g_recorder.open) {
        error("process: a command outside a begun frame", g_nextExpected.load());
    }
    const uint32_t count = std::min<uint32_t>(size / kCommandBytes, 5);
    if (g_slowProcess.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t seq = 0;
        uint32_t check = 0;
        std::memcpy(&seq, data + i * kCommandBytes, 4);
        std::memcpy(&check, data + i * kCommandBytes + 4, 4);
        const uint32_t expected = g_nextExpected.load(std::memory_order_relaxed);
        if (seq != expected || check != ~seq) {
            error("process: command out of sequence", seq, expected);
        }
        g_nextExpected.store(seq + 1, std::memory_order_relaxed);
        ++g_recorder.commands;
    }
    return {count * kCommandBytes, false};
}
void clear_draw_cache() noexcept {}
}  // namespace aurora::gx::fifo

namespace fifo = aurora::gx::fifo;

static int failures = 0;
#undef CHECK
#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

// 720p60 step 10: the slack of each hand-over. 0 = always 1, 1 = always 2, 2 = every other frame (Dusklight: 2 after
// an interpolated frame), 3 = at random.
static uint32_t g_slackMode = 0;
static uint64_t g_aheadByTwo = 0;  // hand-overs that returned with the previous frame not begun... never; with this
                                   // frame not begun yet: counted, so the test sees the slack being used
static uint32_t g_nextSeq = 0;
static uint32_t g_frameEndSeq = 0;  // the sequence number after the last frame's last command
static uint64_t g_framesStarted = 0;  // frames the game thread began (either path), for the slack check
static void write_commands(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t seq = g_nextSeq++;
        const uint32_t check = ~seq;
        fifo::write_data(&seq, 4);
        fifo::write_data(&check, 4);
    }
}

// The gfx begin and end, as aurora::begin_frame / end_frame run them (on whichever thread).
static void gfx_begin() {
    if (g_recorder.open) {
        error("gfx_begin: the previous frame was not ended", g_recorder.frames);
    }
    g_recorder.open = true;
    ++g_recorder.frames;
    g_recorder.commands = 0;
    g_begun.fetch_add(1);
}
static void gfx_end() {
    if (!g_recorder.open) {
        error("gfx_end: no frame begun", g_recorder.frames);
    }
    g_recorder.open = false;
    g_ended.fetch_add(1);
}

// One frame, the way aurora::begin_frame / end_frame drive the FIFO: some batches, each published; sometimes a
// GXDrawDone drain in the middle, after which the game thread reads the recorder; then the end of frame. With
// end_frame_mode async, now and then the frame ends synchronously anyway (an RmlUi document showing).
static void run_frame(std::mt19937& rng, bool bigFrame) {
    // The game writes GX commands between aurora_end_frame and aurora_begin_frame too (720p60-4 crashed at boot on
    // them: the begin job was queued after them, so the worker translated them with no frame begun). They belong to
    // the next frame: process() checks a frame is begun for every command.
    if (rng() % 2 == 0) {
        write_commands(1 + rng() % 40);
    }
    const uint64_t frameNumber = ++g_framesStarted;  // counted here: the begin job may already have run below
    uint64_t beginJob = 0;
    if (fifo::async_frames_enabled()) {
        const uint32_t at = g_frameEndSeq;
        const bool slow = g_slowWorker.load() && rng() % 3 == 0;
        beginJob = fifo::queue_begin_job([at, slow] {
            if (g_nextExpected.load(std::memory_order_relaxed) != at) {
                error("begin job: not where the last frame ended", g_nextExpected.load(), at);
            }
            if (slow) {
                std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
            gfx_begin();
        });
    } else {
        fifo::wait_for_jobs();
        gfx_begin();
    }
    fifo::begin_frame();
    const int batches = 1 + static_cast<int>(rng() % 6);
    for (int b = 0; b < batches; ++b) {
        write_commands(bigFrame ? 20000 + rng() % 30000 : 1 + rng() % 300);
        if (rng() % 3 != 0) {
            fifo::publish();
        }
        if (rng() % 7 == 0) {
            fifo::drain(fifo::DrainSite::DrawDone);
            CHECK(fifo::get_buffer_size() == 0);
            CHECK(g_nextExpected.load() == g_nextSeq);
            CHECK(g_recorder.open);  // the game thread may touch the worker's state after a drain
        }
    }
    if (beginJob != 0 && rng() % 5 != 0) {
        const uint32_t slack = g_slackMode == 0   ? 1
                               : g_slackMode == 1 ? 2
                               : g_slackMode == 2 ? (frameNumber % 2 == 0 ? 2 : 1)
                                                  : 1 + rng() % 2;
        aurora_gx_set_frame_slack(slack);
        const uint32_t at = g_nextSeq;
        fifo::hand_over_frame(beginJob, [at] {
            if (g_nextExpected.load(std::memory_order_relaxed) != at) {
                error("end job: not at its stream position", g_nextExpected.load(), at);
            }
            fifo::end_frame_on_worker();
            gfx_end();
        });
        g_frameEndSeq = at;
        // One frame of slack: this frame was begun before hand_over_frame returned. Two: the previous one was.
        const uint64_t begun = g_begun.load();
        CHECK(begun + 1 >= frameNumber);
        if (slack == 1) {
            CHECK(begun >= frameNumber);
        } else if (begun < frameNumber) {
            ++g_aheadByTwo;
        }
        CHECK(fifo::get_buffer_size() == 0);
        aurora_gx_set_frame_slack(1);
        return;
    }
    fifo::drain(fifo::DrainSite::EndFrame);
    // After a synchronous end of frame the game thread starts the next frame on an empty buffer and the worker has
    // seen every command written so far, and run every job.
    CHECK(fifo::get_buffer_size() == 0);
    CHECK(g_nextExpected.load() == g_nextSeq);
    fifo::end_frame();
    gfx_end();
    g_frameEndSeq = g_nextSeq;
}

static void settle() {
    fifo::wait_for_jobs();
    CHECK(g_nextExpected.load() == g_nextSeq);
    CHECK(g_begun.load() == g_ended.load());
    CHECK(!g_recorder.open);
    g_frameEndSeq = g_nextSeq;  // (test_stats ends frames without tracking it)
}

static void test_mode_api() {
    // 720p60 step 6: async by default (only called before any test changes the mode).
    static bool first = true;
    if (first) CHECK(aurora_gx_get_end_frame_mode() == 2);
    first = false;
    aurora_gx_set_end_frame_mode(1);
    CHECK(aurora_gx_get_end_frame_mode() == 1);
    aurora_gx_set_end_frame_mode(2);
    CHECK(aurora_gx_get_end_frame_mode() == 2);
    CHECK(fifo::async_frames_enabled());
    aurora_gx_set_end_frame_mode(7);  // unknown -> sync
    CHECK(aurora_gx_get_end_frame_mode() == 0);
    CHECK(!fifo::async_frames_enabled());
}

static void test_frames(uint32_t mode, int frames, uint32_t seed) {
    aurora_gx_set_end_frame_mode(mode);
    std::mt19937 rng{seed};
    for (int f = 0; f < frames; ++f) {
        run_frame(rng, f % 50 == 7);  // now and then a frame of several hundred KiB: both buffers grow
    }
    aurora_gx_set_end_frame_mode(0);
    settle();
}

static void test_mode_switched_between_frames() {
    std::mt19937 rng{1234};
    for (int f = 0; f < 900; ++f) {
        aurora_gx_set_end_frame_mode(rng() % 3);
        run_frame(rng, f % 97 == 3);
    }
    aurora_gx_set_end_frame_mode(0);
    settle();
}

static void test_slow_worker() {
    // The worker's begin job waits now and then (staging): the game thread runs one frame ahead and then waits at the
    // hand-over, never further.
    g_slowWorker.store(true);
    test_frames(2, 300, 5);
    g_slowWorker.store(false);
}

// 720p60 step 10: two frames of slack -- always, every other frame, at random; with a slow worker so the game thread
// does get two frames ahead; and the mode switched between frames with a random slack.
static void test_two_frames_of_slack() {
    CHECK(aurora_gx_get_frame_slack() == 1);  // the default
    aurora_gx_set_frame_slack(0);
    CHECK(aurora_gx_get_frame_slack() == 1);
    aurora_gx_set_frame_slack(9);
    CHECK(aurora_gx_get_frame_slack() == 2);
    aurora_gx_set_frame_slack(1);
    for (uint32_t m = 1; m <= 3; ++m) {
        g_slackMode = m;
        test_frames(2, 400, 10 + m);
        g_slowWorker.store(true);
        test_frames(2, 300, 20 + m);
        g_slowWorker.store(false);
    }
    g_slackMode = 3;
    test_mode_switched_between_frames();
    g_slackMode = 0;
    CHECK(g_aheadByTwo > 0);  // the slack was used: some hand-overs returned before their frame began
}

static void test_stats(uint32_t mode, uint64_t expectedJobs) {
    AuroraFifoStats before{};
    aurora_gx_fifo_stats(&before);
    aurora_gx_set_end_frame_mode(mode);
    std::mt19937 rng{99};
    for (int f = 0; f < 10; ++f) {
        ++g_framesStarted;
        uint64_t beginJob = 0;
        if (fifo::async_frames_enabled()) {
            beginJob = fifo::queue_begin_job(gfx_begin);
        } else {
            fifo::wait_for_jobs();
            gfx_begin();
        }
        fifo::begin_frame();
        write_commands(100);
        if (beginJob != 0) {
            fifo::hand_over_frame(beginJob, gfx_end);
        } else {
            fifo::drain(fifo::DrainSite::EndFrame);
            fifo::end_frame();
            gfx_end();
        }
    }
    aurora_gx_set_end_frame_mode(0);
    settle();
    AuroraFifoStats after{};
    aurora_gx_fifo_stats(&after);
    // The hand-over counts as the end-of-frame drain, like the synchronous drain.
    CHECK(after.drain_sites[AURORA_FIFO_DRAIN_END_FRAME].calls - before.drain_sites[AURORA_FIFO_DRAIN_END_FRAME].calls == 10);
    CHECK(after.processed_bytes - before.processed_bytes == 10u * 100u * kCommandBytes);
    CHECK(after.jobs - before.jobs == expectedJobs);
}

// 720p60 step 13: the buffer starts at 64 KiB after init(); a frame publishes 32 KiB (the slow worker starts reading
// it) and then writes 80 KiB more, which reallocs the buffer while the worker is still in the published part. Without
// the grow's wait (fifo.cpp sLiveReading) the worker reads freed memory: ThreadSanitizer reports it, and the sequence
// check sees garbage.
static void test_grow_while_reading() {
    aurora_gx_set_end_frame_mode(0);
    g_slowProcess.store(true);
    for (int round = 0; round < 12; ++round) {
        settle();
        fifo::init();  // back to the initial capacity
        ++g_framesStarted;
        fifo::wait_for_jobs();
        gfx_begin();
        fifo::begin_frame();
        write_commands(4000);
        fifo::publish();
        std::this_thread::sleep_for(std::chrono::microseconds(200));  // the worker is reading
        write_commands(10000);  // grows past 64 KiB, then 128 KiB
        fifo::publish();
        fifo::drain(fifo::DrainSite::EndFrame);
        CHECK(g_nextExpected.load() == g_nextSeq);
        fifo::end_frame();
        gfx_end();
        g_frameEndSeq = g_nextSeq;
    }
    g_slowProcess.store(false);
    settle();
}

static void test_shutdown_ends_handed_over_frame() {
    // shutdown() with a frame still with the worker: it is ended first.
    aurora_gx_set_end_frame_mode(2);
    g_slowWorker.store(true);
    std::mt19937 rng{7};
    g_slackMode = 1;  // 720p60 step 10: two frames with the worker at shutdown
    for (int f = 0; f < 20; ++f) {
        run_frame(rng, false);
    }
    g_slackMode = 0;
    g_slowWorker.store(false);
    fifo::shutdown();
    CHECK(g_begun.load() == g_ended.load());
    CHECK(g_nextExpected.load() == g_nextSeq);
    aurora_gx_set_end_frame_mode(0);
}

int main() {
    fifo::init();
    CHECK(fifo::processing_mode() == fifo::ProcessingMode::Thread);
    test_mode_api();
    test_frames(0, 400, 1);  // sync: the path as before
    test_frames(1, 400, 2);  // double
    test_frames(2, 400, 4);  // async
    test_mode_switched_between_frames();
    test_slow_worker();
    test_two_frames_of_slack();
    test_stats(1, 0);
    test_stats(2, 20);  // a begin and an end job per frame
    test_grow_while_reading();
    test_shutdown_ends_handed_over_frame();
    // A second init (Aurora re-initialises the FIFO on a device reset) frees and starts over.
    fifo::init();
    test_frames(2, 50, 3);
    fifo::shutdown();
    if (g_errors.load() != 0) {
        std::fprintf(stderr, "%u error(s) seen by the worker\n", g_errors.load());
        ++failures;
    }
    if (failures == 0) {
        std::printf("fifo_double_buffer: all checks passed (%u commands, %llu frames)\n", g_nextSeq,
                    static_cast<unsigned long long>(g_ended.load()));
        return 0;
    }
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
}
