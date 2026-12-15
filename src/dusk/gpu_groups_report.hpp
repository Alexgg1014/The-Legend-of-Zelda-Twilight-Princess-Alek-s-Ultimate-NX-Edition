#pragma once
// aleks2 (720p60 step 7): the GPU time of a measurement window by group (aurora_gfx_gpu_groups, deko3d's GPU
// timestamps; with perf-lab gpu_groups the groups are the painter's draw phases, GX_DEBUG_GROUP). Game-free:
// readings of Aurora's running totals at the start and the end of a window, the difference sorted by time, so it is
// tested on a PC (platforms/switch/tools/test-benchmark-report.sh).
#include "dusk/benchmark_report.hpp"

#include <aurora/tuning.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dusk::gpu_groups_report {

// Aurora keeps at most 512 groups.
constexpr std::size_t kMaxGroups = 512;

struct Snapshot {
    std::vector<AuroraGpuGroup> groups;  // by id (index), append-only in Aurora
    std::uint64_t frames = 0;            // frames whose timestamps were added
};

// Reads Aurora now. Inline so that the host tests, which never call it, need no Aurora.
inline Snapshot read_now() {
    Snapshot s;
    s.groups.resize(kMaxGroups);
    s.groups.resize(aurora_gfx_gpu_groups(s.groups.data(), s.groups.size(), &s.frames));
    return s;
}

struct Row {
    std::string name;
    double ms = 0.0;        // GPU time in the window
    std::uint64_t segments = 0;
    std::uint64_t draws = 0;
};

struct Window {
    std::uint64_t frames = 0;  // frames measured in the window
    double totalMs = 0.0;      // every group's time
    std::vector<Row> rows;     // groups with time in the window, most first
};

// end minus start; a group new since start counts from zero. Rows with no time are left out.
Window window(const Snapshot& start, const Snapshot& end);

// "gpu_groups": frames, total per frame, then the first `top` rows (ms, segments and draws per frame, share of the
// total); the rest summed as one "(other groups)" row.
void write_gpu_groups(benchmark::JsonWriter& j, const Window& w, std::size_t top = 24);

}  // namespace dusk::gpu_groups_report
