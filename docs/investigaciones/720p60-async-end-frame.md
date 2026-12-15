# 720p60: an asynchronous end of frame (design)

Branch `perf/720p60`, from v1.2.0-beta.1. Target: 720p at a stable 60 FPS in handheld (Switch OLED, 1785 / 460 / 1600 MHz),
deko3d, frame interpolation on (the game ticks at 30 Hz, every other presented frame is interpolated).

## What the measurements say

From the beta1 benchmarks and the main-thread profiles (aleks2-deps/measurements/beta1*, not in the repository):

- Every frame ends in `aurora::end_frame` -> `gx::fifo::drain(EndFrame)` (lib/aurora.cpp:289): the game thread waits until
  the FIFO worker has translated the whole frame. 2.9 ms per frame on average; 7-27 % of the game thread's samples.
- The drain inside `GXDrawDone` (JFWDisplay::endFrame, in DrawRec) waits almost nothing (0.016 ms per call). It runs only on
  frames that run a game tick (0.56 calls per frame). So on a tick frame the worker keeps up during the simulation, and
  **the end-of-frame wait falls mostly on the interpolated frames**: the game thread draws one in ~4.6 ms, the worker needs
  ~7.7 ms to translate it, and the game thread sits out the difference.
- After that wait the game thread starts the next frame, often a tick frame. The tick frame therefore starts 3-6 ms later
  than it could, and an interpolated frame is dropped when the tick frame does not end in time.
- The other wait, for a staging slot in `gfx::begin_frame` (12-27 % of samples), is back-pressure from the GPU and the
  display through the 4 deko3d staging slots. It was not counted by the telemetry on deko3d (fixed in this branch:
  lib/gfx/frame.cpp, `wait_for_staging_buffer(slot, gpuWaited)`).

### Step 0 result (build 720p60-2, 2026-12-06): the assumption above was wrong

The `frame_kinds` telemetry (src/dusk/frame_kind_waits.hpp) splits the game thread's frame by kind. Extended tour,
720p, shadows x4, 1785 / 460 / 1600 MHz:

- The end-of-frame drain is **the same on both kinds of frame**: 1.3-4.9 ms per frame on interpolated frames and on tick
  frames alike. It is not concentrated on the interpolated frames.
- Tick frames also wait 4-9.5 ms for a staging slot (the GPU still drawing the interpolated frame before), interpolated
  frames 0-2.5 ms.
- Own work on tick frames: 6.3-17.4 ms (Hyrule Field 13.3, Zora's Domain 14.1, Kakariko 17.4).
- Tick frame = own work + drain + GPU wait; 40-97 % of tick frames are over 16.7 ms.

So the asynchronous end of frame takes 1.3-4.9 ms off every frame the game thread runs, the tick frames included, and
moves the staging wait off the game thread. It is necessary but not enough: where the GPU needs 16.7 ms or more per frame
(Kakariko, South Faron Woods in some runs) the GPU is the ceiling, and in Hyrule Field, Zora's Domain and Kakariko the tick
frame's own work is near or over the budget by itself.

## The idea

Let the game thread hand the end of frame N to the FIFO worker and start frame N+1 at once. The worker, after translating
frame N's commands, runs what `aurora::end_frame` runs after the drain, then frame N+1's `gfx::begin_frame`, then goes on
with frame N+1's commands. The game thread is at most one frame ahead of the worker.

What it buys: the 3-6 ms the game thread spends waiting after an interpolated frame overlap with the next frame's
simulation. The staging-slot wait moves to the worker too (it is part of `gfx::begin_frame`).

## What has to change

1. **The FIFO stream, double-buffered.** Today one buffer is reset by `drain()` (`sStreamBase = target; sBufferSize = 0`).
   With two buffers, the game thread writes frame N+1 into the other one while the worker reads frame N. `sPublished` and
   `sProcessed` stay absolute stream positions; a frame boundary records where each frame ends. The game thread blocks only
   when it wants to start frame N+2 in a buffer the worker has not finished (one frame of slack, like today's slot pool).
   `patch_u32` and display lists work within the current buffer, as now.
2. **An end-of-frame job on the worker.** At the boundary the worker runs, in order: `fifo::end_frame`
   (`clear_draw_cache`, worker state already), `texture::end_frame` (takes its own mutex; to be checked for game-thread-only
   state), `gfx::finish`, `gfx::end_frame(callback)` with the ImGui draw data frozen on the game thread when it handed the
   frame over, then `gfx::begin_frame` + `fifo::begin_frame` for frame N+1.
3. **The recorder is the worker's.** `begin_recording` / `current_frame_packet` move with `gfx::begin_frame`. Anything on
   the game thread that records into the frame directly must either go through the stream or force the synchronous path:
   - RmlUi (`rmlui::record_frame` in `aurora::end_frame`, lib/rmlui/WebGPURenderInterface.cpp);
   - the mods' gfx service (src/dusk/mods/svc/gfx.cpp) and the dual-screen layout (src/dusk/dualscreen.cpp);
   - aux passes (lib/gfx/recording.cpp, which already drain first).
4. **A fallback, per frame.** A frame with an RmlUi overlay on screen, a mod drawing through the gfx service, dual screen
   or an aux pass ends synchronously, exactly as today. In plain gameplay none of these is active, which is the case the
   target is about.
5. **A switch.** `perf-lab.ini end_frame_mode = sync | double | async` (as built: one key for steps 1 and 2), off by
   default, readable at run time like `fifo_quiet`, so the tour can A/B it (`tour_matrix = end_frame_mode:sync,async`).

## Risks and how they are checked

- Ordering between three threads (game, FIFO worker, render worker): every hand-over is one release store and one acquire
  load, like the stream positions today; the end-of-frame job runs only on the worker, so `gfx::*` keeps a single caller.
- Game code that reads back GPU results in the same frame: `GXDrawDone` still drains (it waits for the whole stream,
  including a pending end of frame); `GXPeekZ` reads snapshots and never waits.
- A missed case of item 3 shows as a crash or a wrong picture, not as a slowdown. Checked with the 8-spot check tour
  (screenshots in the Album) with the switch at 0 and at 1, before any timing comparison.
- Hook targets: no game function changes; the change is inside Aurora.

## Steps

0. Measure first (telemetry only): the end-of-frame drain wait split by interpolated and tick frames, to confirm where it
   falls and size the gain.
1. Double-buffered stream behind the switch, end of frame still synchronous (no behaviour change; the tour must match).
2. The end-of-frame job on the worker, with the fallback.
3. Check tour at 0 and 1, then the extended Performance Tour with `tour_matrix = async_end_frame:0,1`.

## Step 1 result (build 720p60-3, 2026-12-06)

Extended tour, `tour_matrix = end_frame_mode:sync,double` (heavy zones), 1785 / 460 / 1600 MHz, shadows x4. No glitch,
no crash. Frame times equal (Outside Castle Town W 53.98 / 53.78 FPS, Hyrule Field 50.88 / 50.39, Castle Town 57.38 /
57.44; sync always ran first, on a cold cache). The counted end-of-frame drain fell by 1.0-2.3 ms per frame and the
game thread's "own" time rose by the same amount: `retire_buffer` takes `sBufferMutex` before the drain timer starts, and
the worker held that mutex for the whole of each `process()` call, so the wait moved into the swap, uncounted. Fixed in
step 2 (the retired buffer is translated outside the mutex).

The same run sizes the rest. GPU 12-14.5 ms per frame in every zone but Kakariko (17.2): the GPU fits the budget
almost everywhere. FIFO worker 5-10 ms per frame. The game thread is what misses it: a tick frame is 16-22 ms of which
2-4.5 are the end-of-frame drain and 3.6-5.9 the staging wait, while an interpolated frame is 9-13 ms. Two frames
together (tick + interpolated, 25-34 ms) fit in 33.3 ms in most zones; they do not fit one at a time because every frame
is synchronous. One frame of slack between the game thread and the rest of the pipeline is what lets the light frame pay
for the heavy one.

## Step 2: what changed (build 720p60-4)

`end_frame_mode = async` (perf-lab.ini; `aurora_gx_set_end_frame_mode(2)`). Off by default; sync and double unchanged.

- **Stream jobs** (extern/aurora/lib/gx/fifo.{hpp,cpp}). `queue_job(fn)` queues a function at the current end of the
  stream; the worker runs it after every command written before it and before any written after it. A ring of 8:
  the game thread fills a slot, publishes the stream up to the job, then `sJobsQueued` (release); the worker loads
  `sPublished` then `sJobsQueued`, translates up to the job, runs it, then publishes `sJobsDone` (release). Its sleep
  condition includes "no job pending"; the waits use the same Dekker rule as `fifo_quiet`.
- **`drain()` waits for the jobs too** (`wait_worker(target, jobs)`), and no longer returns at once on an empty buffer
  while a job or a retired buffer is ahead of the worker. Every caller that touches the gfx recorder from the game
  thread already drains first (aux passes, `push_custom_draw`, `push_encoder_task`, `create_pass`, `resolve_pass`,
  `drain_fifo`, the mods' gfx stages via `AuroraGXSync`), so that contract holds unchanged: after a drain the worker is
  idle and every queued job has run.
- **`hand_over_frame(beginJob, endJob)`**: waits until the frame's begin job has run (which puts the worker past the
  previous frame's commands), takes the previous retired buffer back, retires the current one, queues the end job.
  The wait is counted as the EndFrame drain, so `frame_kinds.end_frame_drain` now reads "waiting for the frame before".
- **The retired buffer is translated outside `sBufferMutex`** (the step 1 finding). The game thread never writes, grows
  or frees a retired buffer; it takes it back only when `sProcessed` is past its end.
- **aurora.cpp**: with async enabled and deko3d active, `begin_frame` queues `gfx::begin_frame(true)` as a job and
  returns true at once (deko3d's begin cannot fail: its staging buffers are always mapped). `end_frame` freezes ImGui,
  computes the viewport and takes the latency probe on the game thread as before, then hands the frame over with a job
  running, in the synchronous order, `fifo::end_frame_on_worker` (`clear_draw_cache`), `texture::end_frame`,
  `gfx::finish`, `gfx::end_frame(present)`. The present callback is the same code, moved to `make_present_callback`.
- **Fallback, per frame**: an RmlUi document showing (`rmlui::is_showing`, new; `record_frame` uses it) ends the frame
  synchronously; the drain waits for its begin job first. Dawn (not deko3d) and the other modes begin synchronously;
  `wait_for_jobs()` first, so a frame handed over before has ended. `fifo::shutdown` waits for the jobs too.
- **gfx/frame.cpp**: `g_frameIndex` atomic (relaxed; the worker advances it while the mods' gfx service reads
  `current_frame()` on the game thread). `begin_frame(onWorker)`: the frame-slot and staging waits are still counted in
  the totals and also apart (`AuroraFrameWaitStats.*_wait_ns_worker`, `async_frames`).
- **Telemetry**: `fifo.worker_job_ms_per_frame` (the worker's gfx begin/end, their waits included: worker_busy +
  job_ms is the FIFO thread's frame), `frame_waits.async_frames`, `*_wait_on_worker_ms_per_frame`; `frame_kinds`
  subtracts only the game thread's own staging and frame-slot waits.

What the review found safe without a fallback: dual screen and the mods' gfx service (they drain first; on deko3d the
present is single-screen anyway), `GXDrawDone` (a drain), `GXPeekZ` (snapshots), `texture::end_frame` (under its own
mutex; on the worker it also runs in stream order with the texture loads it ages), ImGui (frozen data is a shared_ptr
copy; the render worker already used it after `end_frame` returned), the render worker's queue (mutex, several
producers already).

Not changed and to watch: the FIFO worker's stack (it now runs `gfx::end_frame`/`texture::end_frame`, which ran on the
game thread; the worker already runs the heavier texture conversion), and input latency (the game thread may now be
one frame ahead of the present: the latency probe's 30 s summary in the log shows it).

Checked on the host: platforms/switch/tools/test-fifo-double-buffer.sh, the real fifo.cpp under ThreadSanitizer, with a
plain-struct stand-in for the gfx recorder touched exactly where the real one is (begin/end jobs or game thread, every
command, after mid-frame drains): sync, double, async, modes switched at random between frames, a slow worker, the
synchronous fallback, stats, shutdown with a frame handed over, re-init. 7.0 M commands, 2490 frames, no report. A
planted read of the recorder right after `hand_over_frame` (no drain) is reported, so the test can see the mistake it is
there for. One suppression: the pre-existing upstream race on `detail::sBufferSize` (write_data's unlocked fast path
against process_to's bounds assert), not part of this work.

## Step 2b: the boot crash of 720p60-4 (2026-12-06)

720p60-4 with `end_frame_mode = async` crashed at boot, right after the first deko3d present ("Starting the game", then
back to the HOME menu). Atmosphère's report: data abort at 0x48 on the FIFO worker, in
`gfx::get_render_target_size` <- `gx::set_logical_viewport` <- `fifo::handle_xf` <- `fifo::process`: the worker translated
a viewport command with no gfx frame begun. Log and report: aleks2-deps/measurements/720p60-4-crash.

Cause: the game writes GX commands between `aurora_end_frame` and `aurora_begin_frame` too. Synchronously they wait in the
buffer (publish needs a begun frame) and are translated after `gfx::begin_frame`. Step 2 queued the begin job at the end
of the stream, after them, so the worker reached them first. The host test never wrote between frames, so it could not
see it.

Fix (extern/aurora/lib/gx/fifo.{hpp,cpp}, aurora.cpp):
- `queue_begin_job` queues the begin job where the last frame ended (`sFrameEndPos`, set by `hand_over_frame` and by
  `end_frame` after the synchronous drain; 0 before the first frame), so before the commands written since. Jobs keep
  stream order (asserted: a job's position never goes back).
- `wait_for_jobs` waited up to the end of the buffer, unpublished commands written between frames included, which hangs.
  It waits up to what is published. (Found by the extended test before reaching the console: a switch from async back
  to sync would have frozen the game.)
- Host test: commands are written between frames now, and every command must find a frame begun. With the old placement
  the test reports "a command outside a begun frame" (checked by reverting it in a copy), with the fix it passes under
  ThreadSanitizer: 6.35 M commands, 2490 frames.

## Step 2 result (build 720p60-5, 2026-12-06)

Extended tour at 1785 / 460 / 1600, Quality preset capped at 60, `tour_matrix = end_frame_mode:sync,async` (heavy
zones), plus a few minutes of play in async (pause menu, map, cutscene, loading): no crash, no visual problem.

- Outside Castle Town W: 53.97 -> 57.00 FPS, 1% low 36.1 -> 41.4, p95 24.2 -> 20.4 ms.
- Hyrule Field: 49.65 -> 53.14 FPS, 1% low 20.0 -> 31.7, p95 29.2 -> 25.2 ms.
- Castle Town: 57.47 -> 59.16 FPS, 1% low 40.7 -> 47.1, p95 21.2 -> 18.2 ms.

The staging wait moved off the game thread as designed (0 there; 1.9-5.6 ms per frame on the worker). The tick frame
is 1.7-2 ms shorter. What the game thread still waits for: the hand-over (the worker beginning this frame: 4.5-7 ms on
interpolated frames, the worker being busy with the tick frame before), and GXDrawDone (~1 ms per frame, behind the
begin job's staging wait). The latency probe shows a few ms more at most. Details: aleks2-deps/measurements/720p60-5.

What limits next: the tick frame's own work (Hyrule Field 14.1 ms, Zora's Domain 14.2, Kakariko 20.7) and the FIFO
worker's translation of a tick frame (up to 9.8 ms), which the interpolated frame after it waits for; Kakariko's GPU
(17.3 ms), which tracks memory bandwidth (EMC 2133 vs 1600: 12-15 % less GPU time).

## Step 3: a profile of the frames with a tick (build 720p60-6)

The main-thread profiles so far (beta1, sync, wrong clocks) mixed every kind of frame. What is over budget is the frame
with a simulation tick, so the sampler now says which kind of frame each sample fell in. Measuring only.

- src/dusk/frame_kind_waits.{hpp,cpp}: `Phase` (b between frames, s frame start, n normal, i interpolated only,
  t with a sim tick), kept in one relaxed atomic by the main loop: Start in `frame_begin`, the frame's kind in
  `frame_kind_known` (m_Do_main.cpp, right after `game_clock::advance`), Between in `frame_end`.
- src/dusk/sampler.cpp: sampler v3, every line `<thread> <phase> pc lr f1 f2`; the phase is the main loop's when the
  sample was taken, for the FIFO worker's samples too (what the worker translates during a tick frame).
- platforms/switch/tools/profile_report.py: reads v1-v3; per thread, the share of each phase, then `--phase t` (or
  `it`, ...) keeps only those samples. Host tests: test-profile-report.sh (v3 sample, phase shares, the filter, v1
  still read), benchmark_report_test.cpp (the tag letters).

Run: aleks2-deps/measurements/perf-lab-step3-profile (perf-lab.ini: extended tour, async, profile_main = 1,
profile_fifo = 1, no free-run window; the ELF and its nm listing kept for the symbols).

### Step 3 result (build 720p60-6, 2026-12-06)

Profiled extended tour at 1785 / 460 / 1600 (and two more at 1020 / 307 / 1331 and 1224 / 460 / 2933), async on.
Main thread on tick frames, ms per frame: waiting for the FIFO worker 4.0-6.4 (hand-over + GXDrawDone), GX immediate
calls 1.5-2.9, interpolation layer 1.3-2.3, matrix math 0.7-1.2, collision 0.4-1.2, J3D draw 0.7-0.9, actor framework
0.5-1.0, skeletons 0.5-0.8, memmove 0.4-0.7, HUD ~0.5, other game code 2.4-3.4. The wait is worker-bound in Hyrule Field
and Zora's Domain (worker_busy 9.5-9.8 ms per frame, little staging) and GPU-bound in Kakariko and South Faron Woods
(staging waits 6-7 ms per frame on the worker). GXDrawDone stays blocking: it is the game's own sync point before it
reuses buffers. The FIFO worker has no single hot spot: per-draw uniform dedupe (hash, compare, copy), pipeline hash,
uniform fill, XF copies, and lock waits on the render queue and the gfx caches. At 1224 / 460 / 2933 the game thread's
own work is the same as at 1785 / 460 / 1600: it is memory-bound. Details: aleks2-deps/measurements/720p60-6-profile.

## Step 4: the FIFO worker's per-draw cost -- measure what exists first (2026-12-06)

The 720p60-6 profile of the worker (Hyrule Field, Zora's Domain) is the original per-draw path everywhere: every
uniform block hashed with XXH3 and copied (push_full), the pipeline config hashed in full (refresh_pipeline), uniforms
filled into a scratch block. Aurora already has fast paths for exactly these (`fifo_fast`, AURORA_FIFO_FAST_*: bind
memo, direct indices, uniforms in place, active-stage pipeline hash and compare; tuning.h), and CPU-cached staging slots
(`dk_cached_upload`, COS_DK_CACHED_UPLOAD; the CPU writes every vertex, index, uniform and storage byte there, into
uncached memory by default). Both are off by default, with the note "the console A/B tour decides"; no console verdict
is recorded. The worker's lock waits are not the lever: BoundedQueue::push waits because the render queue is full
(the render worker busy), not on a contended mutex.

So no new code before measuring them. Host check on this tree: tests/fifo_opt/run-uniform-in-place-equivalence.sh,
200 000 randomized draws, UNIFORM_IN_PLACE byte for byte the original path. (tests/h35/run-uniform-off-equivalence.sh
compares against a historical commit absent from this checkout; not run.)

Console runs, build 720p60-6, async on, profiler off (aleks2-deps/measurements/perf-lab-step4-fifo-fast):
- tour A: dk_cached_upload = 0, `tour_matrix = fifo_fast:off,all`;
- tour B: dk_cached_upload = 1 (read at start-up: relaunch), same matrix.
Four configurations on the heavy zones (Outside Castle Town W, Hyrule Field, Castle Town). What the worker gains shows
in fifo.worker_busy_ms_per_frame; what the game thread gains, in frame_kinds (the hand-over and GXDrawDone waits).

### Step 4 result (2026-12-06)

Tours A and B at 1785 / 460 / 1600 (aleks2-deps/measurements/720p60-6-fifo-fast). The two options only pay together:
`fifo_fast = all` over uncached staging is worse (worker +0.6 to +1.1 ms per frame; UNIFORM_IN_PLACE reads the
previous block back from uncached memory to compare); cached staging alone gains 0.1-0.3 ms; cached + all takes
0.3-1.0 ms per frame off the worker and 0.3-1.6 ms off the game thread's wait on tick frames: Hyrule Field 53.35 ->
55.59 FPS, p95 24.8 -> 22.6 ms; Outside Castle Town W 57.16 -> 58.38 FPS, 1% low 40.0 -> 45.3. GPU unchanged.
Candidate defaults: dk_cached_upload = 1 with fifo_fast = all, never all without cached staging.

## Step 5: cached staging and `fifo_fast = all` by default (build 720p60-7, 2026-12-06)

After the step 4 tours (no visual defect seen on the console), the winning pair becomes the default for everyone.
perf-lab.ini is read in developer mode only, so the defaults live in Aurora; perf_core only mirrors them.
- extern/aurora/lib/deko/dk_encode.cpp: COS_DK_CACHED_UPLOAD defaults to 1 (cached_upload()). `dk_cached_upload = 0`
  in perf-lab.ini still sets the variable to 0 and goes back to uncached slots. staging_create, once its slots are
  cached, allows every fast path (gx::set_fifo_fast_allowed(AURORA_FIFO_FAST_ALL)).
- extern/aurora/lib/gx/command_processor.cpp: g_fifoFast is now always requested & allowed (under a mutex; the FIFO
  thread still reads the atomic once per use). requested: AURORA_FIFO_FAST_ALL by default, set by
  aurora_gx_set_fifo_fast. allowed: everything but UNIFORM_IN_PLACE until the deko3d staging says it is cached.
  So in-place uniforms never run over uncached staging (step 4: worse there) nor on Dawn (never measured).
  aurora_gx_get_fifo_fast returns the mask in effect. shader_info.hpp declares set_fifo_fast_allowed. The host
  equivalence driver defines its own g_fifoFast and does not link command_processor.cpp: unchanged.
- src/dusk/perf_core.hpp: LabOptions::fifoFast defaults to 31 (all), as Aurora; a refused value keeps it.
- Reports: the tour report and the benchmark settings gain `fifo_fast_in_effect` (aurora_gx_get_fifo_fast at the
  start: 31 with cached staging, 27 without), because the requested mask no longer says what ran.
- Comments updated: tuning.h (AuroraFifoFastPath), perf_core.cpp (dk_* switches), frame_telemetry.cpp unchanged
  (it still applies g_lab.fifoFast, now 31 when the file has no key).
- Tests: perf_core_test (default 31, refused values keep 31), perf_tour_test (`fifo_fast_in_effect` written).
  Host tests test-perf-core, test-benchmark-report, test-perf-tour, test-diagnostic-run, test-perf-profile,
  test-profiler-ladder, test-profile-report pass; uniform in-place equivalence still byte for byte (200 000 draws).
- Consequence for perf-lab A/B: `dk_cached_upload = 0` with `fifo_fast = all` now runs 27, not 31 (step 4 tour A's
  "all" can no longer be reproduced; it is the measured bad case).

Build note: the repository moved under aleks2-deps, and one Dawn/abseil object path became 261 characters, over
MAX_PATH for the devkitA64 `ar` (CMAKE_OBJECT_PATH_MAX does not shorten it with Ninja). The old CMakeCache.txt and
CMakeFiles were kept as *.old-path, the tree reconfigured with FETCHCONTENT_FULLY_DISCONNECTED=ON (existing _deps),
and ninja run from a short junction (aleks2-deps\sb -> build\switch-beta) so relative paths stay under the limit.

Build 720p60-7 was not run on the console: step 6 followed at once, and 720p60-8 checks both.

## Step 6: the asynchronous end of frame by default (build 720p60-8, 2026-12-06)

Steps 2-4 ran every tour with `end_frame_mode = async` from perf-lab.ini, i.e. in developer mode only; a normal
player still had the synchronous end of frame. Async becomes the default (step 2 result: +1.7-3.5 FPS, 1% low +5-12;
no defect seen on the console since 720p60-5).
- extern/aurora/lib/gx/fifo.cpp: sEndFrameMode defaults to 2. aurora.cpp takes the async path only with deko3d
  (begin_frame queues the begin job only when gfx::dk::active(); end_frame needs that job), so other renderers stay
  sync; a frame with an RmlUi document showing still ends synchronously. An unknown value set later still means 0.
- extern/aurora/include/aurora/tuning.h: the end_frame_mode comment says so.
- src/dusk/perf_core.hpp: LabOptions::endFrameMode defaults to 2 (apply_fast_paths applies g_lab after a lab file or
  a tour matrix; a refused value keeps it). `end_frame_mode = sync` in perf-lab.ini still goes back.
- Tests: perf_core_test (default 2, refused value keeps 2), fifo_double_buffer_test (default 2 before any change;
  all checks pass under ThreadSanitizer), and every host test of step 5 again.

Console check (aleks2-deps/measurements/perf-lab-step6-defaults, build 720p60-8): extended tour at 1785 / 460 / 1600,
perf-lab.ini with no end_frame_mode, dk_* or fifo_fast key. Expected: log "staging slots CPU-cached", report
`fifo_fast_in_effect: 31`, fifo.async_frames > 0, and the heavy zones as in step 4 tour B's `all` rows (Hyrule
Field ~55.6 FPS).

### Steps 5-6 result (build 720p60-8, 2026-12-06)

Extended tour at 1785 / 460 / 1600 with nothing forced (aleks2-deps/measurements/perf-lab-step6-defaults, SUMMARY.md).
The defaults took effect (log: staging CPU-cached, end_frame_mode=async; report: fifo_fast_in_effect = 31, async
frames counted). The heavy zones match step 4's best rows (Hyrule Field 55.72 FPS, Outside Castle Town W 58.47); the
light zones gain worker time now that they run fifo_fast too (Ordon 57.03 -> 58.61 FPS, 1% low 44.6 -> 49.2).
South Faron Woods (53.63) is a scene state, not a regression: its GPU time is ~12.5 or ~16.4 ms per frame across all
tours whatever the build. Left: the GPU in Kakariko (17.5 ms) and in South Faron's heavy state (16.4 ms), and Hyrule
Field's CPU side.

## Step 7: where the GPU time goes, by draw phase (build 720p60-9, 2026-12-06)

Kakariko Village (17.5 ms of GPU per frame) and South Faron Woods in its heavy state (16.4 ms) are GPU-bound at
460 MHz, and raising the GPU clock is not an option. Before changing any rendering, measure which phases cost.

What already existed: deko3d writes a GPU timestamp at every pass end, copy, conversion, the present and ImGui, and
at every change of "group" (dk_encode.cpp, gpu_mark), only while something reads GPU times (tours). A group is the
last GX debug marker, else the render pass's label; the running totals were readable only through dk_aurora.h, which
nothing in the game called. The painter's phases are already wrapped in GX_DEBUG_GROUP (m_Do_graphic.cpp, ~57
sites), but compiled out in Release, and turning on DUSK_GFX_DEBUG_GROUPS / AURORA_GFX_DEBUG_GROUPS would give every
recorded command its own std::vector<std::string> of debug groups (a permanent CPU cost).

What changed:
- extern/aurora/lib/gfx/frame_packet.hpp, recording.cpp: with deko3d, debug markers are recorded without
  AURORA_GFX_DEBUG_GROUPS (FramePacket::debugMarkers; Command keeps no group stack). dk_encode.cpp reads them
  without the #ifdef. Markers cost a FIFO command and a string only when the game inserts one.
- extern/aurora/include/aurora/tuning.h: aurora_gfx_gpu_groups(out, max, &frames), the per-group totals (name, ns,
  segments, draws) and the frames added (g_groupFrames, under the group mutex). Non-deko3d builds: gfx/frame.cpp
  returns 0.
- include/helpers/gx_helper.h: on TARGET_PC Release, GX_DEBUG_GROUP(name, ...) inserts a marker `name` before the
  phase and "(between groups)" after it, when g_duskGpuGroups is set (one branch per phase otherwise). A nested phase
  sends the rest of its parent to "(between groups)".
- src/m_Do/m_Do_graphic.cpp: g_duskGpuGroups. src/dusk/perf_core: perf-lab `gpu_groups = 0|1` (off by default),
  applied by frame_telemetry.cpp at start-up and after a tour.
- src/dusk/gpu_groups_report.{hpp,cpp} (new, game-free): end minus start of the totals, sorted by time; the tour
  writes "gpu_groups" per zone (frames, total ms per frame, the 24 largest groups with ms, share, segments and
  draws per frame, the rest folded). benchmark.cpp takes the readings with the FIFO ones.
- Tests: benchmark_report_test (window by id, new groups from zero, sort, fold, JSON), perf_core_test (option);
  test scripts and CMakeLists list the new file.

Limits: the timestamps are not separated by barriers inside a pass, so a segment's time is when the GPU reached the
next timestamp, i.e. overlapping work is charged to the later segment; the per-phase split is indicative, the total
exact. The markers cost a little CPU: this tour gives the split, not the FPS.

Console run (aleks2-deps/measurements/perf-lab-step7-gpu-groups): extended tour at 1785 / 460 / 1600, gpu_groups = 1.

### Step 7 console result: 15 FPS, the predictive interpolation's lock (build 720p60-9)

720p60-9 ran at 15.0 FPS from the title screen on, with or without `gpu_groups`, while 720p60-8 on the same console
right after ran at ~58 (logs dusklight-20261206-190936/191919, tour-20261206-181023 in perf-lab-step7-gpu-groups).
Settings, lab options, clocks (1785 / 460 / 1600) and the boot were identical. The report: every frame 4 vblanks,
GPU 14.3 ms a frame (21 % busy), game thread busy ~15 ms of its 66.7 ms with none of the counted waits, two sim
ticks a frame, and `frames_interpolated_rejected` = 450 of 450 (720p60-8: 0, 854 interpolated-only frames drawn).

Cause (src/dusk/game_clock.cpp, 1.2.0-beta.1's interp_predict = p90): with no tick due, the loop draws an
interpolated frame only if the 90th percentile of the last 32 interpolated-only frames fits before the tick;
otherwise it sleeps to the tick. Its estimate learns only from the interpolated frames it lets through, and the ring
is dropped only on a game_clock reset (unpause, rate change). An estimate that starts high (a load, a hitch, the
first frames of a scene) therefore rejects every frame for good, and the sleep-then-two-ticks rhythm settled on 4
vblanks a frame. The lock predates step 7; why 720p60-9 met it at boot twice and 720p60-8 not is not known (start-up
timing), but nothing in step 7 can produce a wait.

Fix (step 7b, build 720p60-10):
- src/dusk/interp_probe.hpp (new, pure): after 60 predictive rejects in a row with no interpolated-only frame drawn,
  the next 8 interpolated-only frames are drawn whatever the prediction says, and game_clock drops the p90 ring so the
  prediction is made again from them. Where interpolation really does not fit, that costs 8 frames every ~2 s; where
  the estimate was stale, 60 comes back. Logged ("interp: 60 predictive rejects in a row ...") the first three times,
  then at powers of two.
- game_clock.cpp: Probe::may_reject gates the prediction, on_reject after each predictive sleep, on_interp_only_frame
  in advance(), reset() with the game_clock reset.
- Tests: platforms/switch/tools/test-interp-probe.sh (counts; a model of the p90 decision in which the lock holds
  without the probe and costs one run of 60 rejects with it; where nothing fits, one probe a run).

### Step 7b console result and step 7c: a crash in the GPU groups (build 720p60-10 -> 720p60-11)

720p60-10 ran at ~58 FPS (title 59.6, Outside Castle Town 58.4 in the tour; log dusklight-20261206-193403 in
perf-lab-step7b-interp-probe). The lock did not occur in that session, so no probe ran ("interp: ... predictive
rejects in a row" absent): the probe is in place, not yet seen working on the console.

It then stopped at the second zone's arrival (F_SP103): "OUT OF MEMORY ... stopping with a crash report"
(atmosphere crash report 01796582146_0559df3f980b8000). Stack: render worker, encode_op -> encode_pass ->
intern_group -> std::string from a string_view of a garbage length -> operator new. The cause is step 7's: the
render worker encodes sealed passes while the frame is still being recorded, and a DebugMarker command held an index
into FramePacket::debugMarkers, a std::vector<std::string> that the FIFO thread was still appending to; a
reallocation left the worker reading a freed string. gpu_groups = 1 only (no markers otherwise).

Fix (step 7c, extern/aurora):
- frame_packet.hpp: Command::Data gains `const char* debugMarkerLabel`; FramePacket::debugMarkers is back under
  AURORA_GFX_DEBUG_GROUPS only (as upstream).
- recording.cpp: with deko3d and without AURORA_GFX_DEBUG_GROUPS, insert_debug_marker interns the label in a
  process-wide std::unordered_set (elements never move; mutex; at most 1024 names) and records its pointer.
- dk_encode.cpp: reads the label from the command (the index path stays for AURORA_GFX_DEBUG_GROUPS builds).

### Steps 7-7c result: the GPU split by draw phase (build 720p60-11, 2026-12-06)

Extended tour at 1785 / 460 / 1600, gpu_groups = 1 (tour-20261206-184319-720p60-11, log dusklight-20261206-194240,
in perf-lab-step7c-marker-labels). Completed, no crash; FPS equal to 720p60-8 zone by zone (within 1 FPS: the
markers cost nothing measurable), 0 predictive rejects in every zone, no probe ran.

GPU ms per frame, total and the indirect-screen phase (dComIfGd_drawIndScreen):

| Zone | FPS | GPU total | drawIndScreen |
|---|---|---|---|
| Outside Castle Town - West | 58.39 | 14.71 | 0 |
| Ordon Village | 57.63 | 12.98 | 0 |
| Link's House | 58.17 | 14.05 | 0 |
| Hyrule Field | 55.03 | 14.45 | 0 |
| Castle Town | 59.03 | 13.14 | 0 |
| South Faron Woods | 53.37 | 16.46 | 3.79 (41 draws) |
| Kakariko Village | 50.48 | 17.45 | 5.28 (42 draws) |
| Zora's Domain | 56.87 | 13.19 | 0 |
| Lake Hylia | 58.78 | 12.93 | 0 |
| Forest Temple | 59.71 | 11.65 | 0 |

The two GPU-bound zones are the only ones that draw the indirect-screen list, and without it both would be at
~12-13 ms like the others. South Faron's bimodal GPU time (~12.5 / ~16.4 ms, step 5-6) is the same ~3.8 ms. The list
holds the sun's lens flare when it is not drawn in the sky (dKyw_drawSunlenz), the low cloud packet (dKyw_drawCloud),
the senses' odour (dKyw_Odour_Draw) and the water pillar (d_k_wpillar). Other recurring costs everywhere: a dark-BG or
BG opaque phase ~3 ms, conversions ~1.7 ms (9 a frame), the offscreen pass ~1.1-1.6 ms, present ~1.2 ms, the sky's
translucent list 0.7-1.1 ms. Next: which of the indirect-screen packets runs in Kakariko and South Faron, and why
~40 draws cost 4-5 ms.

## Step 8: the indirect-screen phase is the mist; first A/B, colour compression (2026-12-06)

What the phase draws in Kakariko and South Faron: the indirect-screen list (drawlist OpaListP0) holds only weather
packets -- the sun's lens flare when not in the sky, the cloud packet, the senses' odour -- and the water pillar.
The odour has its own GX_DEBUG_GROUP and did not show; the ~41 draws a frame match the cloud packet's loop:
drawCloudShadow (d_kankyo_rain.cpp), the "moya" mist, one camera-facing quad per CLOUD_EFF (mCount), alpha-blended
(SRCALPHA/INVSRCALPHA, or additive for some moya modes), Z test and write off, alpha compare > 0, fogged. With no
depth test every texel of every quad is shaded and blended: 40 large, often near-screen-sized quads at 1280x720 are
tens of megapixels a frame of read-modify-write, consistent with 4-5 ms at 460 MHz (fill and bandwidth bound).

Levers, cheapest first:
1. Hardware colour compression of render targets: Aurora already has it (dk_objects.cpp, DkImageFlags_HwCompression,
   COS_DK_COMPRESSION, perf-lab `dk_compression = 1`), off by default and never measured. It cuts the bandwidth of
   blending everywhere, without changing the image. A/B with build 720p60-11 unchanged:
   measurements/perf-lab-step8-compression/perf-lab.ini (the step 7c ini plus dk_compression = 1).
2. If not enough: draw the mist into a half-resolution target and composite it once. The quads have no depth test, so
   they are a pure 2D overlay: premultiplied colour plus transmittance in one buffer composes them exactly, up to the
   resolution of the soft mist texture.

### Step 8 result: colour compression A/B (build 720p60-11, 2026-12-06)

Tours in measurements/perf-lab-step8-compression (logs dusklight-20261206-203906, -210552):
- 194905: no compression, the user's cap set to 90 (vsync on). 195821: cancelled (menu). Also a Quality preset,
  interpolation off tour at 30 FPS (log 203906).
- 201315: compression on, but the console was at 1020 / 307 / 1331 MHz (the Horizon OC profile was not applied;
  the session started at 1581 / 460 / 2133): not comparable, discarded.
- 202140: compression on, 1785 / 460 / 1600, cap 60 -- the A/B against tour 184319 (step 7c, same build and ini).

Compression on vs off (cap 60, 1785 / 460 / 1600):

| Zone | FPS off -> on | 1% low | GPU ms off -> on |
|---|---|---|---|
| Outside Castle Town - West | 58.39 -> 58.93 | 43.6 -> 44.8 | 14.71 -> 11.46 |
| Ordon Village | 57.63 -> 58.36 | 45.8 -> 48.2 | 12.98 -> 10.86 |
| Link's House | 58.17 -> 59.72 | 49.5 -> 53.8 | 14.05 -> 11.95 |
| Hyrule Field | 55.03 -> 56.86 | 32.9 -> 35.5 | 14.45 -> 11.19 |
| Castle Town | 59.03 -> 59.94 | 47.8 -> 55.0 | 13.14 -> 10.90 |
| South Faron Woods | 53.37 -> 57.87 | 37.6 -> 46.1 | 16.46 -> 14.55 |
| Kakariko Village | 50.48 -> 55.89 | 32.9 -> 40.6 | 17.45 -> 15.44 |
| Zora's Domain | 56.87 -> 58.76 | 39.5 -> 45.8 | 13.19 -> 10.96 |
| Lake Hylia | 58.78 -> 59.85 | 49.1 -> 53.0 | 12.93 -> 10.82 |
| Forest Temple | 59.71 -> 60.00 | 53.6 -> 59.9 | 11.65 -> 9.68 |

Every zone gains; the GPU loses 2-3.3 ms a frame. By phase: conversions 1.7 -> 0.8 ms, the BG / dark-BG opaque
phase -0.3 to -0.4 ms, the rest spread. The mist (drawIndScreen) does not move (Kakariko 5.28 -> 5.38, South Faron
3.79 -> 3.98): it is not bandwidth-bound, so its cost is shading or texture fill; the half-resolution plan stays the
lever for it. Image glitches: to be confirmed by the user before compression becomes the default.

Aside, the user's cap-90 tour (no compression, vsync on): 60.0 FPS in 7 zones, Hyrule Field 59.9, South Faron 59.0,
Kakariko 55.7 (vs 50.5 at cap 60), paced by staging back-pressure (10 ms a frame of staging wait) instead of the
frame limiter, with more judder in Hyrule Field (14.5 % vs 6.9 %) and Zora's Domain. The cap-60 limiter loses frames
the vsync could have shown; worth its own step on the pacing front.

Decision (build 720p60-12): no image glitch seen by the user over the compressed tour, so colour compression is the
default: extern/aurora/lib/deko/dk_objects.cpp g_compression = true and env_flag("COS_DK_COMPRESSION", true);
perf-lab `dk_compression = 0` turns it off. perf_core.{hpp,cpp} comments and platforms/switch/perf-lab.example.ini
updated (the example also still called cached staging off; it is on since step 5).

The discarded tour 201315 is the console's stock clocks, 1020 / 307 / 1331 MHz (every Switch model; players who do
not overclock), with compression on, Custom preset, cap 60 -- a first reference for them (not a target of this
work, which stays 1785 / 460 / 1600):

| Zone | FPS | 1% low | GPU ms |
|---|---|---|---|
| Outside Castle Town - West | 48.07 | 24.9 | 16.55 |
| Ordon Village | 46.82 | 31.7 | 14.86 |
| Link's House | 48.84 | 31.9 | 17.06 |
| Hyrule Field | 42.15 | 22.4 | 15.82 |
| Castle Town | 53.00 | 34.8 | 15.30 |
| South Faron Woods | 42.84 | 19.1 | 21.16 |
| Kakariko Village | 45.19 | 28.7 | 21.76 |
| Zora's Domain | 44.58 | 26.2 | 15.34 |
| Lake Hylia | 53.08 | 35.5 | 15.19 |
| Forest Temple | 54.69 | 38.7 | 13.70 |

## Step 8 confirmation: build 720p60-12 on the console (2026-12-06)

Measurements in measurements/perf-lab-step8-compression-default (no dk_compression key in perf-lab.ini; the log
says "colour render targets with hardware compression (COS_DK_COMPRESSION=1)", so the new default is in effect).

Tour 214543 at 1785 / 460 / 1600, Custom, cap 60, handheld, against the compressed tour 202140 of 720p60-11:

| Zone | FPS 11 -> 12 | 1% low | GPU ms |
|---|---|---|---|
| Outside Castle Town - West | 58.93 -> 58.42 | 44.8 -> 43.2 | 11.46 -> 11.47 |
| Ordon Village | 58.36 -> 58.58 | 48.2 -> 47.8 | 10.86 -> 10.23 |
| Link's House | 59.72 -> 59.72 | 53.8 -> 53.7 | 11.95 -> 11.96 |
| Hyrule Field | 56.86 -> 56.69 | 35.5 -> 36.0 | 11.19 -> 11.21 |
| Castle Town | 59.94 -> 59.93 | 55.0 -> 54.3 | 10.90 -> 10.77 |
| South Faron Woods | 57.87 -> 58.19 | 46.1 -> 47.1 | 14.55 -> 14.44 |
| Kakariko Village | 55.89 -> 56.11 | 40.6 -> 41.1 | 15.44 -> 15.34 |
| Zora's Domain | 58.76 -> 58.47 | 45.8 -> 45.2 | 10.96 -> 10.98 |
| Lake Hylia | 59.85 -> 59.82 | 53.0 -> 53.6 | 10.82 -> 10.80 |
| Forest Temple | 60.00 -> 60.00 | 59.9 -> 59.9 | 9.68 -> 9.57 |

Same within noise: the default reproduces the A/B. The 60 s bench (Outside Castle Town - West) gives 58.48 FPS,
1% low 44.0. The mist is still the largest phase where it draws: Kakariko 5.28 ms, South Faron 3.84 ms.

Tour 213554 at stock clocks 1020 / 307 / 1331 (second reference for players without overclock). It matches 201315
in every zone except South Faron (42.84 -> 53.49) and Kakariko (45.19 -> 58.26), and the reason is not the build:
in 213554 those two zones have no drawIndScreen group at all, the mist did not draw. GPU there 21.16 -> 15.18 and
21.76 -> 14.19 ms; Execute 6.8 -> 3.7 and 8.0 -> 3.4 ms (its drain waits on the GPU). The mist depends on the game's
weather and time of day (dKyw_wether_proc: Faron, the fishing pond and Hyrule Field by daytime and dice weather),
which the tour does not pin, so a zone with the mist and the same zone without it are not comparable; read the
gpu_groups list before comparing mist zones. At stock the mist costs ~7 ms of GPU and ~13 FPS in Kakariko, which
confirms it as the next target. Without it, the stock limit is the CPU: tick frames of 12-14 ms of own time at
1020 MHz (South Faron, Kakariko), and Hyrule Field 41.9, Zora's Domain 43.7, Ordon 45.6 with the GPU at 15 ms.

| Zone (stock, 213554) | FPS | 1% low | GPU ms | mist drawn |
|---|---|---|---|---|
| Outside Castle Town - West | 47.99 | 25.5 | 17.92 | - |
| Ordon Village | 45.61 | 30.7 | 15.20 | - |
| Link's House | 48.77 | 31.9 | 17.07 | - |
| Hyrule Field | 41.87 | 21.3 | 15.84 | - |
| Castle Town | 52.91 | 34.4 | 15.25 | - |
| South Faron Woods | 53.49 | 36.8 | 15.18 | no |
| Kakariko Village | 58.26 | 41.2 | 14.19 | no |
| Zora's Domain | 43.65 | 25.4 | 15.39 | - |
| Lake Hylia | 51.97 | 32.8 | 15.24 | - |
| Forest Temple | 54.35 | 38.0 | 13.70 | - |

The session log dusklight-20261206-213641.log does not match the tours (its heartbeats stay on stage D_MN10 at
1581/460/2133 then 1224 MHz, docked from t=1000 s); the tour JSONs carry their own per-zone clocks and are the
reference here.

## Step 9: the mist at reduced resolution (build 720p60-13, 2026-12-06)

The mist is the largest GPU phase where it draws (Kakariko 5.3 ms, South Faron 3.8 ms at 1785 / 460 / 1600; ~7 ms at
stock clocks): `drawCloudShadow` (d_kankyo_rain.cpp), up to 50 camera-facing quads, one texture, one TEV stage, fog,
alpha blend, Z off, large on screen. Compression did not move it, so its cost is most likely fill (fragments and
blending), which scales with the pixel count.

What changed (perf-lab `mist_scale = 1 | 2 | 4`, default 1, runtime key):
- src/d/d_kankyo_rain.cpp: on PC the quads are gathered first (`s_cloud.read` once per quad), then drawn. At 1 they are
  drawn as before, same commands in the same order. Above 1, for mMoyaMode < 50 (the mode >= 50 branch reads the frame
  buffer and is left as it is):
  - GXCreateFrameBuffer(render size / scale), cleared to (0,0,0,0); EFB format RGBA6 so alpha is written and kept by
    the copy (Aurora: gx.hpp efb_has_alpha);
  - pass A, colour only: the quads with the game's own TEV, fog and blend: C' = c*a + C*(1-a) (additive modes 3, 4, 6,
    10, 11: C' = c*a + C);
  - pass B, alpha only, blend (ONE, INVSRCALPHA): O' = a + O*(1-a) (skipped for the additive modes);
  - GXCopyTex, GXRestoreFrameBuffer, then one quad over the game's viewport, blend (ONE, INVSRCALPHA), bilinear:
    scene' = C + scene*(1-O), which is what the quads give drawn one by one over the scene;
  - the viewport inside the offscreen pass is the target's own size with the game's depth range (fog depth), and the
    fog range adjustment's centre is moved into it: Aurora's range table is indexed by pixel column and built from the
    viewport width (command_processor.cpp fog_range_lut_key);
  - afterwards the game's projection, viewport, position matrix and fog are set back, EFB format RGB8.
  GX blending has one set of factors for colour and alpha, hence the two passes; at half resolution they fill half the
  pixels of the original single pass (a quarter each), at quarter resolution an eighth.
- src/dusk/perf_core.{hpp,cpp}, frame_telemetry.cpp: `mist_scale` (also in tour_matrix) and `tour_matrix_zones =
  heavy | all` (src/dusk/perf_tour.cpp build_plan: every zone once per value; the mist zones are medium ones).
- Host tests: perf_core_test (mist_scale default 1, 2 and 4 taken, 3 refused; tour_matrix_zones), perf_tour_test (the
  all-zones plan: every zone x values, grouped by zone).

Console run (aleks2-deps/measurements/perf-lab-step9-mist-half): extended tour, `tour_matrix = mist_scale:1,2,4`,
`tour_matrix_zones = all`: each zone measured three times in a row, so the three see the same weather and time of
day. To read: drawIndScreen per zone and value, FPS, and the mist's look at 2 and 4 (edges of buildings through the
mist, the mist's softness, any seam or shift).

### Step 9 result (build 720p60-13, 2026-12-07)

Tour 102254 at 1785 / 460 / 1600, Custom, cap 60, `tour_matrix = mist_scale:1,2,4`, every zone: completed, 30
measurements, no crash (session log dusklight-20261207-112200.log). The mist drew in Kakariko only this time (South
Faron Woods had none, so it ran at 60.0 in all three), so Kakariko is the only zone that measures it:

| Kakariko Village | FPS | 1% low | GPU ms | mist ms (est.) | interpolated frames over 16.7 ms |
|---|---|---|---|---|---|
| mist_scale = 1 | 56.27 | 41.6 | 15.33 | 5.30 | 268 / 789 |
| mist_scale = 2 | 58.45 | 46.7 | 12.95 | ~2.9 | 97 / 854 |
| mist_scale = 4 | 59.76 | 52.7 | 10.88 | ~1.0 | 26 / 893 |

GPU -2.38 ms at half resolution, -4.45 ms at quarter, as the pixel count predicts (two passes: 1/2 and 1/8 of the
original fill). The mist's time no longer shows under drawIndScreen once it is drawn in an offscreen pass: deko3d's
group is reset by the pass change, so it lands in "(between groups)" (0.77 -> 3.35 -> 1.48 ms); the estimate above
adds that increase back. Cost on the CPU side: +51 draws a frame (pass B and the composite), FIFO worker 5.17 -> 5.33
-> 5.11 ms a frame (within noise). The other nine zones: same FPS and GPU at 1, 2 and 4 within noise (no mist there).
The look at 2 and 4 is the user's call before any default changes.

Decision (build 720p60-14): the user saw no difference and no defect in Kakariko's mist at 2 or at 4, so the quarter
resolution is the default: g_duskMistScale = 4 (d_kankyo_rain.cpp; normal players never read perf-lab.ini) and
LabOptions::mistScale = 4 (perf_core.hpp); `mist_scale = 1` in perf-lab.ini draws it as before. What the visual check
did not cover: South Faron's mist (absent during the tour) and the additive mist modes (3, 4, 6, 10, 11); to watch
when they show up in play.

## Step 10: two frames of slack after an interpolated frame (build 720p60-15, 2026-12-07)

The CPU-bound zones (tour 102254, 720p60-13, mist_scale 1 rows): Hyrule Field 56.6 FPS, Zora's Domain 58.8. On
average every stage fits the budget: per frame the FIFO worker translates 8.3 / 7.7 ms and runs 3.5 / 3.7 ms of jobs,
the game thread's own work is 12.4 / 13.0 ms on a tick frame and 6.9 / 7.7 ms on an interpolated one (two frames:
19.3 / 20.7 ms of 33.3), the GPU 11.2 / 10.8 ms. What is lost is coupling: the interpolated frame waits 7.3 / 6.0 ms
at its end (hand_over_frame: the worker must have begun it, so finished the tick frame before), and 286 / 293 of the
interpolated frames go over 16.7 ms. As in step 1, slack lets a light frame pay for a heavy one: one frame of it
(step 2) is not enough when the heavy frame's translation runs past the light frame's own work.

What changed:
- extern/aurora/lib/gx/fifo.cpp: up to two retired stream buffers (oldest first) and up to two spares;
  process_to reads the oldest one the worker is not past; reclaim_retired frees the ones it is past;
  hand_over_frame with a slack of 2 waits only for the previous frame's begin job and for the worker to be past the
  frame before it (the previous frame's commands may still be in their retired buffer). drain() still waits for
  everything. `aurora_gx_set_frame_slack(1 | 2)` (tuning.h), read once per hand-over; 1 by default.
- src/m_Do/m_Do_main.cpp: once the frame's kind is known, slack 2 for an interpolated-only frame, 1 otherwise
  (perf-lab `end_frame_slack = 1 | 2 | interp`, interp by default, runtime key; perf_core.{hpp,cpp},
  frame_telemetry.cpp). Why only there: the next frame runs a simulation tick, and its GXDrawDone (JFWDisplay::endFrame)
  waits for the worker to translate everything, so the game thread is two frames ahead only during that tick frame's
  simulation and drawing. What the worker may then still read from game memory lazily (GXSetArray vertex arrays,
  texture data, by pointer; display lists are copied into the stream) is the interpolated frame's and the tick frame
  before it's; data the game double-buffers per simulation tick is written into the other buffer during the new tick.
  Data rewritten in place every tick could show the next tick's state in the frames still being translated: the risk
  existed with one frame of slack (step 2, no defect seen since) and now covers one more frame. The visual check is
  the console run.
- Latency: when the worker is behind, the present of an interpolated frame can come one frame later than before;
  the latency probe (30 s summary in the log) shows it.
- Host test (test-fifo-double-buffer.sh, ThreadSanitizer, the real fifo.cpp): slack 2 always, every other frame (as
  Dusklight sets it), at random, with a slow worker, with the end-frame mode switched between frames, and at shutdown:
  14.0 M commands, 5490 frames, every command once and in order, every one inside a begun frame, no race reported,
  and the slack used (hand-overs returning before their frame began). perf_core_test: end_frame_slack.

Console run, one tour instead of an A/B matrix (the user asked for fewer runs): build 720p60-15 with the defaults
(end_frame_slack interp, mist_scale 4), compared with the 720p60-13 tour's mist_scale=4 rows (same code otherwise).
`end_frame_slack = 1` in perf-lab.ini goes back to one frame of slack.

Note (2026-12-07): the first run meant for step 10 ran build 720p60-13 with the step 9 perf-lab.ini (the console's
files had not been replaced; log dusklight-20261207-123421.log, tour 113457, kept in perf-lab-step9-mist-half). It
replicates step 9: Kakariko 56.80 -> 58.43 -> 59.74 FPS at mist_scale 1 / 2 / 4 (GPU 15.14 -> 13.11 -> 10.90 ms),
the other zones within 0.3 FPS of tour 102254 (Hyrule Field 56.63 / 56.36 / 56.41, Zora's Domain 58.75 / 58.80 /
58.72): the run-to-run noise for the step 10 comparison. South Faron's mist did not draw this time either.

### Step 10 result (build 720p60-15, 2026-12-07): no gain, and why

Tour 121357 (log dusklight-20261207-130425.log, perf-lab-step10-frame-slack) against tour 102254's mist_scale=4 rows:
no zone gained (Hyrule Field 56.47, Zora's Domain 58.77, within the noise measured by tour 113457), and the 1 % lows
were worse in some zones (Outside Castle Town 44 -> 38, Castle Town 56 -> 48, Link's House 54 -> 44.6; Ordon's
interpolated frames over 16.7 ms 43 -> 379). The interpolated frames' end-of-frame wait stayed near 7 ms.

The cause: the report's `worker_jobs_total` is 1.00 per frame in every tour from 720p60-5 to 720p60-15, i.e. only the
begin-of-frame job ever ran on the worker. The end of frame runs asynchronously only when `can_end_frame_async()`,
which is `!rmlui::is_showing()`, and the RmlUi Overlay document (FPS counter, toasts, pipeline progress, benchmark
status) is pushed visible at start-up (m_Do_main.cpp) and never hidden. So every frame ended synchronously, on every
build, for every player: the frame slack of step 10 could not act, and the gains of steps 2b and 6 came only from
moving the begin-of-frame job onto the worker (correction to the step 2 and step 6 sections: the asynchronous end of
frame itself was never exercised on the console).

## Step 10b: hide the overlay document when it shows nothing (build 720p60-16, 2026-12-07)

- src/dusk/ui/overlay.cpp: at the end of `update()`, the overlay checks whether anything in it is open (FPS counter,
  pipeline progress, benchmark status, speedrun timer, mods display, controller warning, menu notification, current
  or queued toasts). If so, the document is shown; once nothing has been open for 1 s, `mDocument->Hide()`, so
  `rmlui::is_showing()` turns false and the asynchronous end of frame runs. The benchmark status line is hidden while
  a benchmark or tour is measuring (`dusk::benchmark::measuring()`), otherwise it would keep the overlay up for the
  whole tour.
- Consequence: with the FPS counter (or any other overlay element) on, frames still end synchronously; the tour must
  be run with it off. Removing that limit (drawing the overlay without forcing a synchronous end) is a later step.
- Host tests: perf-core, perf-tour, benchmark-report, interp-probe, fifo-double-buffer (TSan, 14.0 M commands,
  5490 frames) pass.

Console run: one extended tour, FPS counter off, defaults (end_frame_slack interp, mist_scale 4), compared with tour
121357. The sign that it works: `worker_jobs_total` about 2 per frame. This is also the first console check of the
asynchronous end and of two frames of slack: watch for visual defects (objects one tick ahead, flicker).

### Step 10b result (build 720p60-16, 2026-12-07)

Tour 123802 (log dusklight-20261207-133619.log, perf-lab-step10b-overlay-hide), FPS counter off, defaults, against
tour 121357 (720p60-15). `worker_jobs_total` is 1.97 per frame in every zone (1.00 before) and
`frames_with_ui_visible` is 0: the asynchronous end of frame runs on the console for the first time, with step 10's
slack.

| Zone | FPS | 1 % low | p99 ms | GPU ms |
|---|---|---|---|---|
| Outside Castle Town - West | 57.86 -> 59.46 | 38.4 -> 46.1 | 23.6 -> 20.8 | 11.6 -> 12.1 |
| Ordon Village | 59.34 -> 59.45 | 50.9 -> 51.4 | 18.9 -> 18.5 | 10.7 -> 10.1 |
| Link's House | 59.60 -> 59.88 | 44.6 -> 55.0 | 18.2 -> 17.6 | 12.0 -> 11.6 |
| Hyrule Field | 56.47 -> 58.64 | 34.7 -> 40.4 | 28.0 -> 23.3 | 11.4 -> 10.9 |
| Castle Town | 59.54 -> 60.00 | 48.0 -> 59.9 | 20.1 -> 16.7 | 10.9 -> 10.5 |
| South Faron Woods | 59.99 -> 59.97 | 58.8 -> 57.6 | 16.7 -> 17.0 | 10.5 -> 10.7 |
| Kakariko Village | 59.67 -> 60.00 | 51.4 -> 59.9 | 18.3 -> 16.7 | 10.9 -> 9.6 |
| Zora's Domain | 58.77 -> 59.25 | 45.0 -> 44.7 | 21.4 -> 20.3 | 10.8 -> 10.7 |
| Lake Hylia | 59.80 -> 59.97 | 52.2 -> 57.3 | 18.2 -> 16.7 | 10.9 -> 10.4 |
| Forest Temple | 59.99 -> 60.00 | 59.5 -> 59.9 | 16.7 -> 16.7 | 9.6 -> 9.3 |

Every zone but South Faron (noise) gains; Hyrule Field +2.2 FPS, the 1 % lows up to +12. Hyrule Field (58.6) and
Zora's Domain (59.3) remain under 60.

Cost: input latency (first controller read -> present, 30 s summaries in the log) goes from about 8.5 ms mean
(p95 9-15) to 9-17 ms mean (p95 10-25), the expected extra frame in flight. Visual check: the user's report.

## Step 11: the cap-60 limiter on a fixed grid (build 720p60-17, 2026-12-07)

Why not the FIFO worker's per-draw cost (the next item on the list): tour 123802 shows the worker is no longer what
limits. Hyrule Field: worker busy 8.2 ms + jobs 3.5 ms per frame; the game thread waits for it 1.1 ms on a tick frame
and 0.2 ms on an interpolated frame. The game thread's own work is 15.3 ms on a tick frame (frame 16.5 ms, 272 of 900
over 16.7 ms) and 8.9 ms on an interpolated one: 25.4 ms of work for two periods of 33.3 ms. The spare time is lost to
the limiter: Limiter::Sleep (src/dusk/time.h) makes each frame last 1/cap from the end of the previous sleep, so a
tick frame that ends late is never made up by the short interpolated frame after it, and costs an image. The worker's
per-draw cost stays a "fewer resources" item (CPU time, battery).

- src/dusk/frame_pacing.hpp (new): `grid_step(mark, now, period)`: the next frame is due one period after the
  previous due time; a late frame sleeps 0 and keeps the grid, so the next one sleeps less; more than one period
  behind (a load, a hitch) or the first frame, the grid restarts at now (no burst of frames to catch up). One frame
  per period on average, never faster than the cap.
- src/dusk/time.h: Limiter::SleepOnGrid / ResetGrid beside Sleep (JFWDisplay's use of Sleep unchanged).
- src/m_Do/m_Do_main.cpp (Switch): the capped main loop calls SleepOnGrid by default; uncapped resets the grid.
  perf-lab `frame_limiter = grid | relative` (grid by default, runtime key; perf_core.{hpp,cpp}, frame_telemetry.cpp,
  perf-lab.example.ini). Other platforms unchanged.
- Presents stay on vsync (swap interval 1 while interpolating): when the game thread finishes two frames inside one
  period, the second waits in the frame-slot / present queue, which is the back-pressure.
- What to watch: the interpolation computes its blend from the time a frame starts; a frame started early (catching
  up) is displayed at its vsync, so a small judder is possible (the report's judder_pct and the eye); input latency.
- Host test: perf_core_test (frame_limiter key; grid_step: on time, late then made up, 18 + 9 ms frames for 1000
  frames at one per period, restart when more than one period behind, never faster than the cap, no cap).

Console run: one extended tour, FPS counter off, defaults, compared with tour 123802 (720p60-16).

### Step 11 result (build 720p60-17, 2026-12-07): 60 FPS in every zone

Tour 132053 (log dusklight-20261207-142026.log, perf-lab-step11-frame-limiter; log: frame_limiter=grid), FPS counter
off, against tour 123802 (720p60-16).

| Zone | FPS | 1 % low | judder % | vblank 2v |
|---|---|---|---|---|
| Outside Castle Town - West | 59.46 -> 60.00 | 46.1 -> 49.2 | 0.11 -> 0.39 | 1 -> 0 |
| Ordon Village | 59.45 -> 60.00 | 51.4 -> 53.0 | 0 -> 0 | 0 -> 0 |
| Link's House | 59.88 -> 60.00 | 55.0 -> 56.3 | 0 -> 0 | 0 -> 0 |
| Hyrule Field | 58.64 -> 60.01 | 40.4 -> 40.4 | 0.68 -> 1.67 | 5 -> 7 |
| Castle Town | 60.00 -> 60.00 | 59.9 -> 59.7 | 0 -> 0 | 0 -> 0 |
| South Faron Woods | 59.97 -> 60.00 | 57.6 -> 59.9 | 0 -> 0 | 0 -> 0 |
| Kakariko Village | 60.00 -> 60.00 | 59.9 -> 59.9 | 0 -> 0 | 0 -> 0 |
| Zora's Domain | 59.25 -> 60.00 | 44.7 -> 47.8 | 0.11 -> 0.39 | 0 -> 0 |
| Lake Hylia | 59.97 -> 60.00 | 57.3 -> 56.9 | 0 -> 0 | 0 -> 0 |
| Forest Temple | 60.00 -> 60.00 | 59.9 -> 59.9 | 0 -> 0 | 0 -> 0 |

The goal of the investigation is met at 1785 / 460 / 1600: 60.0 FPS in all ten zones. The game thread's work did not
change (Hyrule Field tick frame 16.5 ms, own 15.3; interpolated 9.1): the limiter no longer throws the spare time away.
The 1 % low and judder_pct are computed on the main loop's intervals, which the grid makes uneven on purpose (a late
tick frame followed by a short interpolated one): Hyrule Field's 1 % low stays 40 and its judder_pct rises to 1.67 %,
while the presents stay on vsync (1792 frames of one vblank, 7 of two, of 1799). Input latency (30 s summaries)
mean 9.5-16.4 ms, as with 720p60-16. Visual check: the user's report.

## Step 12: a comparable tour scene, and the FPS counter without a synchronous end (build 720p60-18, 2026-12-07)

### The tour pins the scene and says what it looked like

Two tours of the same build differed by the scene: South Faron's mist drew in some tours and not in others, and the
time of day and the field's random weather were whatever the save had. Now:
- d_kankyo.cpp (setDaytime): `g_duskPinDaytime` (degrees, < 0 = off) replaces the day time where time passes in the
  room and outside twilight (stages with a fixed time keep it).
- d_a_kytag06.cpp (dKy_event_proc): `g_duskPinWeatherClear` holds the field's random weather sunny and waiting
  (state RESET, change time always 30 degrees ahead), so rain fades out (dice_rain_minus) and none starts.
- d_kankyo_rain.cpp (drawCloudShadow): `g_duskMistFrames` / `g_duskMistQuads`, frames that drew the mist and its quads.
- dusk/benchmark.cpp: a tour pins both when it starts (perf-lab `tour_daytime = keep | 0..23`, 12 by default;
  `tour_weather = keep | clear`, clear by default; perf_core.{hpp,cpp}) and begin_restore unpins on every way out
  (the run's save-state restore puts the player's own time back). Each zone's report gains `environment.scene`:
  daytime (degrees and hour), twilight, raincnt at the window's start and end, the dice weather mode, mist frames and
  quads per frame, and the pins in effect.

### The FPS counter keeps the asynchronous end

With any RmlUi document showing, a frame ends synchronously (RmlUi records on the game thread once the FIFO worker
is done), so a player with the FPS counter on lost what step 10b gained. The counter's label changes at most twice a
second; between two changes the RmlUi layer is the same picture.
- extern/aurora: `aurora_rmlui_set_layer_reusable(bool)` (tuning.h), for the next end_frame, reset there. rmlui.cpp
  keeps the last recorded layer and its size; `reusable_layer` gives it when exactly one document is visible, the
  layer is an overlay (no backdrop) and the size is the same. aurora.cpp's can_end_frame_async then lets the frame end
  on the worker, presenting that layer (make_present_callback with it); `aurora_rmlui_reused_frames()` counts them.
  The render target is written by the next recording after the frame that read it, as it was every frame before 10b.
- src/dusk/ui/overlay.cpp: reusable when only passive elements are open (FPS counter, mods list), their shape (open
  elements, corner, offset) has held 0.6 s (a fade is 0.5 s at most), and the label did not change this frame (the
  label is only set when its text changes). Toasts, pipeline progress, the speedrun timer, the controller warning and
  menus still end synchronously.
- Report: `ui_layer_reused_frames` per zone.
- Host tests: perf_core_test (tour_daytime, tour_weather), perf_tour_test (the scene block, ui_layer_reused_frames),
  benchmark-report, fifo-double-buffer (TSan) pass.

Console run: one extended tour with the FPS counter ON, defaults, compared with tour 132053 (720p60-17, counter off).
Expected: worker_jobs about 1.97 per frame, ui_layer_reused_frames close to the zone's frames (a recording about twice
a second), 60 FPS as before; each zone's scene at 12:00, dry, with the mist frames counted. The pinned time also
changes the scene from tour 132053, so a zone that differs is read with its scene block.

### Step 12 result (build 720p60-18, 2026-12-07)

Tour 142815 (log dusklight-20261207-152529.log, perf-lab-step12-tour-scene-fps), FPS counter on, 1785 / 460 / 1600;
tour 142658 before it was cancelled by a menu (the counter being turned on). Log: "time of day pinned at 12:00,
weather held clear". (The Lab options log line stops at frame_limiter=grid: the log cuts lines near 800 characters;
the tour_daytime / tour_weather values show in the line above and in each zone's scene block.)

| Zone | FPS | 1 % low (132053 -> 142815) | jobs/frame | layer reused / frames | mist frames |
|---|---|---|---|---|---|
| Outside Castle Town - West | 60.00 | 49.2 -> 46.5 | 1.99 | 1787 / 1799 | 0 |
| Ordon Village | 60.00 | 53.0 -> 49.2 | 2.00 | 1795 / 1800 | 0 |
| Link's House | 60.00 | 56.3 -> 55.8 | 2.00 | 1793 / 1800 | 0 |
| Hyrule Field | 60.00 | 40.4 -> 39.8 | 1.99 | 1781 / 1800 | 0 |
| Castle Town | 60.00 | 59.7 -> 53.4 | 2.00 | 1800 / 1799 | 0 |
| South Faron Woods | 60.00 | 59.9 -> 59.9 | 2.00 | 1801 / 1800 | 0 |
| Kakariko Village | 60.00 | 59.9 -> 56.6 | 2.00 | 1797 / 1800 | 1801 (50 quads) |
| Zora's Domain | 59.99 | 47.8 -> 45.7 | 1.99 | 1790 / 1800 | 0 |
| Lake Hylia | 60.00 | 56.9 -> 56.1 | 2.00 | 1801 / 1800 | 0 |
| Forest Temple | 60.00 | 59.9 -> 59.9 | 2.00 | 1800 / 1799 | 0 |

- FPS counter: the asynchronous end holds with it showing (1.99-2.00 worker jobs per frame; 1.00 is what a
  synchronous end gives). Almost every frame reused the layer: the label is set only when its text changes, and at a
  steady 60 it rarely does (0-19 recordings per 30 s window). The window counts can exceed the frames by one or two
  (different counters, opened a frame apart).
- Scene: every zone at 12:00, dry (raincnt 0 at both ends). Hyrule Field's dice mode reads 6 (the game's own override,
  field_0x130b, applied after the pin), still dry. At 12:00 the mist draws only in Kakariko (every frame, 50 quads);
  South Faron Woods has none, which explains the earlier tours where its mist "did not draw" (another time of day).
- Cost to read with care: the 1 % lows are lower in several zones and the GPU frame is 0.3-0.5 ms longer in most
  (Castle Town 10.4 -> 10.9, Kakariko 9.5 -> 10.8 with the mist on every frame). Two causes are mixed in this one
  tour: the counter's layer composited at every present, and the pinned scene (noon instead of whatever 132053 had).
  Input latency means 12-18 ms (9.5-16 in 132053). The average stays 60.0 everywhere.

## Step 13: a profile of the FIFO worker as it runs now, and the game thread's wait on the stream mutex (2026-12-07)

The last worker profile (720p60-6) predates fifo_fast = all, cached staging and the asynchronous end. A standard tour
on build 720p60-18 with the sampler (perf-lab-step13-fifo-profile; profile_main = 1 and profile_fifo = 1: the sampler
starts only with profile_main, a first run with profile_main = 0 wrote no profile, kept in run1-sans-profil as the
baseline tour 150842; the Ordon profile has 2 samples). About 1 sample per ms per thread, 30 s per zone.

FIFO worker, Hyrule Field (29 594 samples): idle 30 % (waiting for work), staging wait 20 % (wait_for_gpu_progress in
acquire_mapped_staging_buffer: the GPU still reads the slot; a sleep, no CPU), translation about 50 %, spread out:
push_gx_draw 16.7 % inclusive (refresh_pipeline 5.3, build_uniform 4.3, render queue push 2.7 -- its mutex with the
render worker --, memmove 2.1, memcmp 1.1), handle_xf 5.7 (copy_xf_data 2.7), handle_aurora 4.3, draw_prim 4.5,
handle_bp 3.4, process's own loop 6.3. No single hot spot, as in 720p60-6.

The game thread, though, was blocked on the stream's mutex at every end of frame:

| Zone | reclaim_retired | retire_buffer | ms per frame |
|---|---|---|---|
| Outside Castle Town - West | 3.5 % | 6.0 % | ~1.6 |
| Link's House | 4.4 % | 6.0 % | ~1.7 |
| Hyrule Field | 9.4 % | 7.4 % | ~2.8 |

(svcArbitrateLock under pthread_mutex_lock; percent of the main thread's samples.) The worker translated the game
thread's live buffer with sBufferMutex held (process_to; only retired buffers were translated outside it, since step 2),
and hand_over_frame takes that mutex twice (reclaim_retired, then retire_buffer): each time the game thread waited for
the chunk the worker was in, up to everything published. That time is in frame_kinds' own time, not in any drain.

Change (build 720p60-19), extern/aurora/lib/gx/fifo.cpp: the live buffer is translated outside the mutex too. What the
worker reads is published: the game thread only appends past it (patch_u32 asserts so), a swap keeps it as a retired
buffer freed only once sProcessed is past it, and a drain resets it only after the worker is past everything. The one
thing that moves it is write_data_grow's realloc: the worker sets sLiveReading under the mutex and clears it before
storing sProcessed; a grow holds the mutex (no new read starts) and waits for the current read to end (Dekker on
sGrowWaiting, so the worker notifies only when a grow waits; grows are rare, buffers keep their size).

Host test: fifo_double_buffer_test gains test_grow_while_reading (after init the buffer is 64 KiB; a slow command
processor is still reading 32 KiB published when 80 KiB more are written, which reallocs twice). With the grow's wait
removed, ThreadSanitizer reports a heap-use-after-free in it (the other tests did not catch it: checked); with it,
all checks pass (14.2 M commands, 5502 frames), and perf-core, perf-tour, benchmark-report pass.

Console run: one standard tour (no profiler, FPS counter off), compared with tour 150842 (720p60-18, same scene).
Expected: the tick frames' own time down by about the wait (Hyrule Field 15.3 ms on 720p60-16), the 1 % lows up.

### Step 13 result (build 720p60-19, 2026-12-07)

Tour 153236 (log dusklight-20261207-163205.log, perf-lab-step13-fifo-unlock), standard, FPS counter off, scene pinned
(12:00), against tour 150842 (720p60-18, same scene and ini). Main thread, ms:

| Zone | 1 % low | p99 | tick frame (own) | interpolated (own) | tick frames > 16.7 ms | main work p50 |
|---|---|---|---|---|---|---|
| Outside Castle Town - West | 44.1 -> 51.2 | 20.9 -> 18.2 | 14.7 (12.2) -> 12.3 (9.7) | 7.4 (7.2) -> 5.9 (5.7) | 270 -> 39 | 7.9 -> 5.6 |
| Ordon Village | 49.5 -> 55.0 | 19.6 -> 16.9 | 16.1 (14.5) -> 13.3 (11.9) | 8.3 (8.1) -> 6.5 (6.3) | 373 -> 17 | 9.5 -> 6.3 |
| Link's House | 56.4 -> 59.2 | 17.4 -> 16.7 | 12.6 (7.9) -> 10.3 (5.6) | 4.6 (4.4) -> 4.0 (3.7) | 67 -> 4 | -- |
| Hyrule Field | 39.5 -> 47.8 | 23.5 -> 19.6 | 16.8 (15.6) -> 13.5 (12.2) | 9.2 (9.0) -> 6.7 (6.4) | 285 -> 97 | 10.3 -> 6.6 |

60.0 FPS in both. The game thread's own time drops by 2.3-3.4 ms on a tick frame and 0.7-2.6 ms on an interpolated
one: the mutex wait the profile showed, on every frame (not only the tick frames). Hyrule Field: judder_pct
4.95 -> 0.61, frames shown for two vblanks 8 -> 1. The worker's busy time rises 0.2-0.4 ms per frame (likely the two threads now running at the same time
and sharing the memory bandwidth; not measured apart); the GPU is unchanged; input latency as before
(means 10-17 ms). This also gives the game thread 2-3 ms of headroom per frame for the "same performance with fewer
resources" phase (a lower CPU clock).

## Step 14: lower clocks, measured in frame rate and in power (build 720p60-20, 2026-12-07)

Headroom on 720p60-19 at 1785 / 460 / 1600 (tour 153236, standard): the game thread's own time is 12.2 ms on Hyrule
Field's tick frames and 6.4 ms on its interpolated ones (two frames: 18.6 ms of 33.3); the FIFO worker is busy
8.5 ms + 3.4 ms of jobs (of which 3.2 ms staging, a sleep) per frame; the GPU frame means 10.1-12.2 ms (utilisation
60-73 %; Outside Castle Town W p90 18.1 ms). If the CPU-side work scales with the CPU clock, 1428 MHz (-20 %) gives
about 15.3 + 8.0 ms on Hyrule's two frames and the worker about 10.6 ms + jobs: inside the budget. 384 MHz on the GPU
(-17 %) gives about 12-14.6 ms means: inside, with the Outside Castle Town tail to watch.

The game does not set the clocks (gpu_boost asks only for the official configurations, and steps aside when an
overclock tool owns them): each setting is set by hand in Horizon OC, and the tour records the clocks per zone.

To compare settings in battery as well as in frame rate, each tour zone now reports the power draw:
- src/dusk/power_probe.{hpp,cpp} (new, Switch): a background thread reads the battery fuel gauge (MAX17050 over I2C,
  libnx i2c: AvgCurrent 0x0B, 312.5 uA per LSB with the 5 mOhm sense resistor; AvgVCell 0x19, 78.125 uV per LSB) every
  250 ms and keeps running sums (discharge power, current, voltage, samples, samples while charging). Started by the
  first tour (benchmark.cpp); without the i2c service it logs once and the zones say available = false.
- perf_tour: `power` per zone (available, samples, discharge_mw, current_ma, voltage_v, charging_samples); the window's
  difference of the sums. perf_tour_test checks the block.

Runs, one standard tour each, on battery: A 1785 / 460 / 1600 (reference), B 1428 / 460 / 1600, C 1428 / 384 / 1600.

### Build 720p60-20 crashed on Run Performance Tour; 720p60-21 fixes it (2026-12-07)

The first tour start crashed (Atmosphère report 01796669486, User Break, session log 20261207-195012:
"std::terminate ... no active exception"). The stack is `power_probe::start` → `std::thread::~thread` →
`std::terminate`: the probe's `std::thread(...).detach()` left the thread joinable when it was destroyed. The probe now
uses a libnx thread (`threadCreate`, 32 KiB stack, priority 0x3B, any core), like the log flusher and the sampler, and
logs a warning instead of stopping if the thread cannot be created or started. Host tests test-perf-tour and
test-perf-core pass. The crash reports, the session logs and the 720p60-20 ELF are kept in
`measurements/perf-lab-step14-clocks/crash/`.

### Step 14 result (build 720p60-21, 2026-12-07): five tours in one session

One game session (log 20261207-195738), five standard tours, on battery. Clocks set by hand in Horizon OC between tours;
every zone of every tour reports the clocks it ran at. Files in `measurements/perf-lab-step14-clocks/`.

| Tour | CPU/GPU/EMC | FPS (lowest zone) | 1 % low OCT-W / Ordon / Link's House / Hyrule | judder max | GPU mean (ms) | power, mean of zones |
|---|---|---|---|---|---|---|
| 185842 A | 1785/460/1600 | 60.0 | 51.8 / 56.1 / 59.4 / 46.7 | 0.6 % | 10.3–12.2 | 6835 mW |
| 190216 B | 1428/460/1600 | 60.0 | 46.3 / 54.7 / 57.7 / 46.0 | 0.6 % | 10.1–11.7 | 6509 mW (−326, −4.8 %) |
| 190550 C | 1428/384/1600 | 60.0 | 41.1 / 55.7 / 53.9 / 45.1 | 4.1 % (OCT-W) | 12.1–13.4 | 6589 mW (−246) |
| 190955 stock | 1020/307/1331 | 51.8 (Hyrule) | 29.1 / 40.7 / 29.5 / 22.9 | 62.6 % | 14.6–16.8 | 6170 mW (−665, −9.7 %) |
| 191412 A again | 1785/460/1600 | 60.0 | 31.7 / 25.8 / 32.9 / 26.0 | 96.4 % | 16.0–16.4 | 6957 mW — not valid, see below |

Findings:

- **CPU 1785 → 1428 MHz (B)** keeps 60 FPS in every zone with judder ≤ 0.6 %. It costs 1 % low on Outside Castle Town W
  (51.8 → 46.3) and little elsewhere. Game thread tick own time rises about 1.2–1.8 ms, the FIFO worker 0.9–1.8 ms,
  close to the projection. It saves 0.33 W, about 5 % of the battery draw.
- **GPU 460 → 384 MHz (C)** raises the GPU frame by 1.5–2 ms as projected, and Outside Castle Town W starts to show
  it (1 % low 41.1, judder 4.1 %, p99 23 ms). It saves nothing measurable: C drew 80 mW more than B, inside the noise
  between tours (C ran later, warmer, on a lower battery voltage). 460 MHz stays.
- **Whole-console draw is about 6.2–7 W in every setting.** Going all the way down to stock clocks saves 0.67 W
  (−9.7 %); the screen and the rest of the console dominate. Clock reductions buy battery life in single-digit
  percentages.
- **Stock clocks (1020/307/1331)** do not hold 60: Hyrule Field 51.8 FPS, judder 50–63 % in three zones; game thread
  tick own 18.8 ms, FIFO worker 14.3 ms per frame, GPU 14.6–16.8 ms. Both the CPU side and the GPU side need to
  shrink for players who do not overclock.
- `charging_samples` is 0–3 of about 117 per zone: isolated positive readings of the average current, not charging.

**The fifth tour (A again) is not a clock result.** Same clocks as the first tour, but the GPU frame reads 16.0–16.4 ms
in every zone, judder 71–96 % and 1 % low 26–33. The deko log shows why: from the window in which the clocks were
raised back from stock (t = 960 s), `acquire` per present went from 0.2–0.5 ms to 6–14 ms and stayed there for the
whole tour, while `record` shrank. The frame waits for a swapchain image, and the GPU time, measured from the start
to the end of the frame's commands, includes that wait. The presentation fell into a state where each frame waits on
the display, after the EMC went 1600 → 1331 → 1600 and the frame rate had dropped below 60 at stock clocks. Which of
the two caused it is not established. A game restart is enough to clear it; the tour does not detect it yet.

**Decision (2026-12-07):** 1428/460/1600 becomes the reference clock setting, with the same goal (720p, 60 FPS in
every zone of the tour, handheld). Later steps compare against tour 190216 (B) and are measured at these clocks.

## Step 15: the FIFO worker no longer waits for the render worker to be scheduled when it pushes a pass (build 720p60-22, 2026-12-07)

### What the profile says about the worker's cost per draw

Step 13's FIFO worker profile (Hyrule Field, 1785 MHz) is flat. About half the worker's samples are waits: 30 % idle
(waiting for the stream), 20 % in `acquire_mapped_staging_buffer` sleeping until the GPU frees a staging slot. That
sleep is the frame's back-pressure (the CPU is ahead of the display), not a cost to remove. The other half is spread:
stream decoding (`process`, `handle_bp`, `handle_xf`, `copy_xf_data` and the register handlers) about 15 %;
`push_gx_draw` about 17 % inclusive, of which uniforms 4.3 %, pipeline refresh 5.3 %, bind groups 1.7 %;
`memmove` 6 % (vertex and index data copied from the stream into staging, GX arrays into storage). No single function
is above 6.3 %.

One item is a wait that should not be there: 2.43 % of the worker's samples are `svcArbitrateLock` under
`pthread_mutex_lock` in `render_worker::BoundedQueue::push`, about 0.4 ms per frame, about 14 µs per pushed pass. The
render worker sleeps in `pop_for` on a condition variable tied to the queue's mutex. On Horizon a woken condvar
waiter is given its mutex by the kernel before it runs, so the FIFO worker's next push found the mutex owned by a
thread that had not been scheduled yet, and waited until it was.

### The change (Aurora `lib/gfx/render_worker.cpp/.hpp`)

- The consumer sleeps on its own mutex and condition variable (`m_wakeMutex`, `m_wake`), never on the queue's mutex.
  A push counts itself in `m_seq` and wakes the consumer only if it is asleep (`m_sleeping`, exchanged to false, so
  only the first push after it fell asleep takes `m_wakeMutex`). The consumer stores `m_sleeping` then reads
  `m_seq`, the producer adds to `m_seq` then exchanges `m_sleeping`, all sequentially consistent: either the
  consumer sees the push and does not sleep, or the producer sees it asleep and wakes it.
- A push no longer makes a `notify_one` system call when the consumer is busy; a pop notifies `m_notFull` only when
  a producer waits on a full queue (`m_fullWaiters`), instead of on every pop.
- `close` moves `m_seq` and wakes the consumer; `pop_for` keeps its timeout (the 1 ms idle pump) as a deadline.

Test: `platforms/switch/tools/test-render-worker-queue.sh` builds `render_worker_queue_test.cpp` against the real
`render_worker.cpp`, under ThreadSanitizer: three producers through a 16-item queue (every item once, in order per
producer), the timeout, a sleeping consumer woken by a push and by `close`, a producer blocked on a full queue
released by `close`, `reset`. It passes. It caught a hang in a first version that notified `m_notFull` only on the
pop that left a full queue: with two producers waiting, the second could wait forever. A mutation that removes the
wake-up makes two checks fail.

### Measurement

One standard tour at 1428/460/1600, compared with step 14's tour B (190216): FIFO worker busy time and drawdone
wait per zone, 1 % low, judder, power. Expected: worker busy down by up to about 0.4 ms per frame where many passes
are pushed; nothing else changes.

### Step 15 and 15b runs (2026-12-08): build 720p60-22 not run; game thread profiled at 1428/384/1600

Both tours ran build 720p60-21 (the 720p60-22 NRO was not copied) and both used the step 15b ini (profiling on).
Tour 101815 ran at 1020/307/1331 (stock), tour 102422 at 1428/384/1600 (GPU 384, not the reference 460). The
profile files are named per session from 0, so the second session overwrote the stock profiles. What is left
(`measurements/perf-lab-step15b-stock-profile/profils-1428-384-1600/`): the game thread and FIFO worker at
1428/384/1600, Outside Castle Town W (profile 0) and Link's House (profile 2). Step 15 is still to be measured.

**Game thread, share of its active samples** (waits removed: 68 % of the samples at Link's House, 45 % at Outside
Castle Town W):

| Category | OCT-W | Link's House | Main items |
|---|---|---|---|
| GX API called by the game (Aurora's `GX*`, J3D's `J3DGD*`) | 27.7 % | 25.0 % | GXPosition3f32, GXCmd1u32, GXTexCoord1x8, GXColor4u8, GXNormal1x8, GXLoadTexObj, GXSetArray |
| Game logic and the rest | 14.3 % | 11.3 % | dGrass_packet_c::draw (self), actor search, animation keys |
| Interpolation (`dusk::interp`) | 13.3 % | 6.4 % | interpolate_replacements, lookup_concat_replacement, particle::present, ModelBindings apply/capture |
| J3D models | 10.1 % | 12.5 % | J3DMatPacket::draw, calcWeightEnvelopeMtx, J3DMaterial::diff |
| Matrix maths | 6.4 % | 4.9 % | C_MTXConcat, C_MTXMultVec, C_MTXCopy |
| mem* | 5.1 % | 8.8 % | memmove from J3DShape::drawFast (display lists copied into the stream) |
| 2D interface | 4.3 % | 8.1 % | J2DPane::draw, J2DTevBlock2::setGX |
| Aurora FIFO (publish, wake) | 2.6 % | 3.5 % | wake_worker, publish |
| Collision, particles, allocation | 4.2 % | 5.5 % | |

Two corrections to what step 15's plan assumed. Aurora's GX API is a quarter of the game thread's work, not a few
percent: step 13's profile hid it under the stream-mutex waits fixed since. And one game function stands out:
`dGrass_packet_c::draw` is 7.5 % of all samples at Outside Castle Town W inclusive (about 14 % of the game thread's
work), drawing grass one vertex attribute per GX call (GXPosition3f32, GXColor4u8, GXTexCoord1x8, GXNormal1x8,
each an out-of-line call into the FIFO writer); flowers (`dFlower_packet_c::draw`) another 1.2 %.

Candidates, by expected gain and risk: (1) grass and flowers written as whole vertex blocks instead of one call per
attribute; (2) the GX immediate-mode writers made inline; (3) interpolation (13 % at OCT-W, our code); (4) the
display list copy in J3DShape::drawFast.

## Step 16: grass and flowers sent as one block of vertex bytes per blade (build 720p60-23, 2026-12-08)

The batched grass path (`d_grass.inc`, `blade_emit`) already draws a room's blades in one `GXBegin`/`GXEnd`, but
still sends every vertex with four GX calls (GXPosition3f32, GXNormal1x8, GXColor4u8, GXTexCoord1x8), each an
out-of-line call into Aurora's FIFO writer with its own capacity check; flowers (`d_flower.inc`, `flower_emit`) with
five. At Outside Castle Town W (720p60-21, 1428 MHz) `dGrass_packet_c::draw` was 7.5 % of the game thread's samples.

Change:

- Aurora: `GXVertexBlock(const void*, u32)` (`include/dolphin/gx/GXVert.h`, `lib/dolphin/gx/GXVert.cpp`) appends
  vertex bytes already in the stream's encoding in one `fifo::write_data`.
- Game: `include/helpers/batch.hpp` gains the encoders (`put_pos3f32`: three big-endian f32, as GXPosition3f32
  writes them; `put_u8`, `put_rgba8`). `blade_emit` and `flower_emit` encode a whole blade (at most 192 vertices,
  18 or 19 bytes each) on the stack and send it with one `GXVertexBlock`: the same bytes in the same order.
  The actor units are built with `-fno-inline-small-functions -fno-inline-functions`; the encoders are still inlined
  (no out-of-line `batch::put_*` in the ELF).
- perf-lab `grass_block = 1 | 0` (default 1, `g_duskGrassBlock`, can change while the game runs): 0 goes back to
  the per-attribute calls, so a visual difference can be checked without a rebuild. perf_core_test covers the key.

Also in this build: profiles are named `profile-<session start>-<zone>-<n>.txt` (`src/dusk/sampler.cpp`), so a
later session no longer overwrites an earlier one's (what lost the step 15b stock profiles).

Measurement: one standard tour at 1428/460/1600 with build 720p60-23, which also carries step 15, compared with
step 14's tour B (190216). Expected: game thread own time down at Outside Castle Town W and Hyrule Field (grass);
FIFO worker unchanged or slightly down (step 15); the grass and flowers look as before.

### Steps 15 + 16 result (build 720p60-23, 2026-12-08): tour 110718 against step 14's tour B (190216)

Same clocks (1428/460/1600 in every zone), same scene (12:00, clear), grass_block = 1, on battery.

| Zone | 1 % low | judder | tick own (ms) | interpolated own (ms) | FIFO worker busy (ms) | GPU (ms) | power (mW) |
|---|---|---|---|---|---|---|---|
| Outside Castle Town W | 46.3 → 51.7 | 0.61 → 0.06 % | 11.75 → 10.82 | 7.27 → 5.90 | 8.56 → 8.63 | 11.2 → 12.2 | 6492 → 6498 |
| Ordon Village | 54.7 → 55.8 | 0 → 0 | 13.78 → 12.44 | 7.92 → 6.40 | 9.19 → 9.29 | 10.1 → 10.3 | 6324 → 6307 |
| Link's House | 57.7 → 58.9 | 0 → 0 | 6.38 → 6.46 | 4.19 → 4.14 | 6.27 → 6.27 | 11.7 → 11.7 | 6589 → 6470 |
| Hyrule Field | 46.0 → 46.3 | 0.61 → 0.78 % | 14.22 → 14.14 | 7.43 → 7.58 | 10.32 → 10.12 | 11.1 → 11.1 | 6630 → 6754 |

- **Step 16 (grass):** the game thread's own time drops where the tour's camera sees grass: Outside Castle Town W
  −0.93 ms per tick frame and −1.37 ms per interpolated frame, Ordon −1.34 and −1.52 ms. Outside Castle Town W's
  1 % low goes from 46.3 to 51.7 and its judder from 0.61 % to 0.06 %. Link's House (no grass) does not move: the
  control. Hyrule Field does not move either: its tour point sees little or no dGrass grass.
- **Step 15 (queue):** the FIFO worker's busy time does not move beyond the noise (+0.07, +0.10, 0, −0.20 ms). The
  0.4 ms per frame of lock wait the step 13 profile showed at 1785 MHz is not visible in this measure.
- GPU and power are within the spread between tours (Outside Castle Town W's GPU mean was 12.2 ms at 1785/460 in
  step 14's tour A and 11.2 ms in tour B).
- An Atmosphère report (01796727951, User Break in hbl, result 0) is dated 11:05:51 UTC, one minute before this
  session's log starts (11:06:56 UTC): a launch that stopped in the homebrew loader before the game wrote a log.

Visual check (2026-12-08): the grass and flowers look the same as before with grass_block = 1.

## Step 17 (correction, 2026-12-08): the power probe reported twice the real current and power

Compared with Tears of the Kingdom read with Status Monitor (4.8–5.2 W in Ultracam's heaviest benchmark zones at
1224/537/2133, 50 % brightness, the same for both games), our tours' 6.2–7 W looked too high. Status Monitor's
`include/max17050.h` (and Hekate's) scales the current by 1.5625 / (5 mOhm x CGain 2), 156.25 µA per LSB: the
board's current gain of 2 that `power_probe.cpp` left out. Voltage scales agree (78.125 µV per LSB). Every
`current_ma` and `discharge_mw` in the tours of builds 720p60-20 to -23 is twice the real value; divide by 2.

| Tour | Clocks | Reported mean | Real mean |
|---|---|---|---|
| 185842 A | 1785/460/1600 | 6835 mW | **3.42 W** |
| 190216 B | 1428/460/1600 | 6509 mW | **3.25 W** |
| 190550 C | 1428/384/1600 | 6589 mW | **3.29 W** |
| 190955 stock | 1020/307/1331 | 6170 mW | **3.08 W** |
| 110718 (steps 15+16) | 1428/460/1600 | 6507 mW | **3.25 W** |

So Twilight Princess at the reference clocks draws about 3.25 W in handheld at 50 % brightness (about 1.6 W less
than Tears of the Kingdom's heaviest zones), and the clock savings are half what step 14 said: 1785 → 1428 MHz
saves about 0.16 W (−4.8 %, the percentage is unchanged), everything down to stock about 0.34 W. The probe is
fixed (`* 15625 / 100`); tours from build 720p60-24 on report real values.

Confirmed on the console (2026-12-08): Status Monitor reads about 3.2–3.5 W at the tour's Hyrule Field point (1428/460/1600, 50 % brightness, build 720p60-23), the probe's figures divided by 2.

## Step 18: every tour zone profiled, at stock clocks (build 720p60-24, 2026-12-08)

Every profiled tour so far had real profiles for zones 0 and 2 only (Outside Castle Town W, Link's House); zones 1
and 3 (Ordon, Hyrule Field) came out with 2 samples. The sampler thread wrote a zone's window to the card as soon as
the zone ended, about 59 000 lines with small writes, which took longer than the next zone's 30 s window, and it
does not sample while it writes. `src/dusk/sampler.cpp` now keeps each zone's samples in memory (about 2.4 MB per
zone) and writes them all when the run ends (`sampler::flush_windows`, called by `begin_restore` in
`benchmark.cpp`), through a 1 MiB stdio buffer. The free-run window is still written at once.

Measurement: one profiled standard tour at 1020/307/1331 with build 720p60-24 (which also has the probe fix):
the game thread and the FIFO worker per zone, Hyrule Field included, to rank what to change for stock clocks.

### Step 18 result (build 720p60-24, 2026-12-08): the four zones profiled at stock clocks

Tour 125004 at 1020/307/1331 (every zone), profiling on (its FPS are not to be compared), power with the fixed probe
2.93–3.04 W. All four profiles are complete (58 570–58 840 samples each): the deferred write works. Files in
`measurements/perf-lab-step18-stock-profile/` (profiles, `reports/`, `nm-720p60-24.txt`).

| Zone | tick own (ms) | interpolated own (ms) | FIFO worker busy (ms) | GPU (ms) |
|---|---|---|---|---|
| Outside Castle Town W | 14.59 | 7.78 | 11.89 | 17.6 |
| Ordon Village | 17.18 | 8.95 | 12.94 | 14.6 |
| Link's House | 8.74 | 5.52 | 9.02 | 16.8 |
| Hyrule Field | 18.52 | 9.63 | 14.60 | 15.6 |

**Game thread, share of its active samples** (`tools/cat_main.py`):

| Category | OCT-W | Ordon | Link's House | Hyrule Field |
|---|---|---|---|---|
| GX API called by the game | 19.7 % | 17.4 % | 25.8 % | 20.3 % |
| Interpolation (`dusk::interp`) | 14.7 % | 12.2 % | 7.1 % | 15.4 % |
| Game logic and the rest | 14.1 % | 17.8 % | 10.5 % | 13.5 % |
| J3D models | 11.6 % | 13.1 % | 13.1 % | 11.9 % |
| Matrix maths | 7.0 % | 7.2 % | 4.9 % | 6.7 % |
| mem* (display lists copied into the stream) | 6.5 % | 6.9 % | 8.3 % | 5.8 % |
| 2D interface | 3.9 % | 2.9 % | 7.0 % | 4.2 % |
| Aurora FIFO (publish, wake) | 2.5 % | 2.8 % | 3.5 % | 2.7 % |

Hyrule Field, inclusive (share of all the thread's samples, 75 % of which are active): interpolation
`begin_presentation` 4.9 % (of which `interpolate_replacements` 4.2 %), `lookup_concat_replacement` 3.6 % (called
from J3D's `loadMtxConcatView_PNGP` for every shape), `material::record_model` 2.1 %, `ModelBindings` apply 1.4 %
and capture 1.0 %, `particle::present` 1.1 %, `record_final_mtx` 0.7 %: about 14 % of all samples, a fifth of
the thread's work. Display lists copied into the stream by `GXCallDisplayList` (memmove under
`J3DShape::drawFast`): 3.5 %.

**FIFO worker at Hyrule Field:** the render worker queue no longer shows (`BoundedQueue::push` 0.23 % inclusive,
2.4 % in step 13: step 15 works), but other lock waits do: `svcArbitrateLock` 8.4 % of the worker's samples, under
malloc/free's lock (2.9 %), the deko3d sampler/view lookups' rwlock (2.0 %, plus 1.1 % in sampler
AddRef/Release) and `bind_group_ref`'s mutex (1.2 %). memmove 9.2 % (vertex data from the stream into staging,
3.3 % under handle_aurora and 3.3 % under push_gx_draw).

Next candidates for stock clocks, by size and risk: (1) interpolation, our code, about a fifth of the game thread at
Hyrule Field; (2) the worker's lock waits at Hyrule (allocation in the per-draw path, the deko3d lookups' rwlock);
(3) the GX API on the game thread.

## Final tours before the pull request (build 720p60-24, 2026-12-11)

Three extended tours (10 zones), no profiling, every other option at its default; handheld on battery, 50 % brightness,
720p, the Custom preset (shadows x4, interpolation Capped/Fancy, cap 60), scene pinned (noon, clear). A (tour 081856) at
1785 / 460 / 1600 MHz, B (083504) at 1428 / 460 / 1600, C (085019) at stock 1020 / 307 / 1331; the memory clock never
changed during a session. The first column is v1.2.0-beta.1 at A's clocks (tour 20261205-211113: the zone's first
measurement, interp_predict ema; its scene was not pinned). Average FPS / 1 % low, interpolated frames included (the
game ticks at 30 Hz):

| Zone | beta.1 at A's clocks | A | B | C (stock) |
|---|---|---|---|---|
| Outside Castle Town - West | 53.9 / 35.9 | 60.0 / 57.7 | 60.0 / 51.8 | 58.5 / 29.0 |
| Ordon Village | 53.0 / 37.4 | 60.0 / 55.6 | 60.0 / 56.6 | 59.6 / 37.0 |
| Link's House | 58.0 / 45.3 | 60.0 / 58.8 | 60.0 / 58.1 | 58.7 / 29.5 |
| Hyrule Field | 50.8 / 27.6 | 60.0 / 47.5 | 60.0 / 49.3 | 54.1 / 23.4 |
| Castle Town | 57.4 / 42.0 | 60.0 / 59.9 | 60.0 / 55.6 | 60.0 / 41.4 |
| South Faron Woods | 58.5 / 47.6 | 60.0 / 59.9 | 60.0 / 59.9 | 60.0 / 35.9 |
| Kakariko Village | 47.5 / 26.8 | 60.0 / 59.7 | 60.0 / 59.3 | 60.0 / 49.8 |
| Zora's Domain | 57.5 / 37.1 | 60.0 / 56.3 | 60.0 / 55.6 | 58.9 / 31.0 |
| Lake Hylia | 55.9 / 40.8 | 60.0 / 59.9 | 60.0 / 58.6 | 60.0 / 51.0 |
| Forest Temple | 58.4 / 48.3 | 60.0 / 59.9 | 60.0 / 60.0 | 60.0 / 40.0 |

- **A and B hold 60 FPS in all ten zones**, no frame over 33.3 ms, judder at most 0.44 %. Average battery discharge over
  the ten zones: 3.31 W (A), 3.19 W (B), 2.99 W (C).
- **Stock clocks do not hold it**: 54.1 (Hyrule Field) to 60 FPS, but 1 % lows of 23-51 and judder up to 65 % (Link's
  House), so it does not look like a steady 60. There is no beta.1 tour at stock clocks to compare with.
- Input latency (log, 30 s windows) is in the same range as beta.1 at A's clocks.
- Two other runs were cancelled (a menu was opened) and are not used.

## The official releases on the same console (2026-12-12)

The official v1.1.6 and v1.2.0-beta.1 releases, extended tour, same settings and conditions as the final tours (time
and weather not pinned: those builds cannot). Files in `measurements/perf-lab-compare-releases/`.

- **1785 / 460 / 1600:** v1.1.6 averages 47.4 (Kakariko) to 59.3 FPS, beta.1 45.4 to 59.3; this branch 60.0 in every
  zone. Kakariko and South Faron Woods were the worst in both releases (judder 46-64 %).
- **Stock clocks:** v1.1.6 averages 39.3 to 55.2 FPS; beta.1 falls to 15 FPS in Outside Castle Town W, Ordon,
  Kakariko and Zora's Domain, where its predictive interpolation rejected every interpolated frame for the whole window
  (the lock fixed in step 7b); this branch 54.1 to 60.0, with 1 % lows of 23-51.
