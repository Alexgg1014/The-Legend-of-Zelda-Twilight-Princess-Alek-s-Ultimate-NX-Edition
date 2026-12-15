#include "dusk/gpu_groups_report.hpp"

#include <algorithm>
#include <cstring>

namespace dusk::gpu_groups_report {

namespace {
std::string group_name(const AuroraGpuGroup& g) {
    return std::string(g.name, strnlen(g.name, sizeof(g.name)));
}

double per_frame(double v, std::uint64_t frames) {
    return frames > 0 ? v / static_cast<double>(frames) : 0.0;
}
}  // namespace

Window window(const Snapshot& start, const Snapshot& end) {
    Window w;
    w.frames = end.frames >= start.frames ? end.frames - start.frames : 0;
    for (std::size_t i = 0; i < end.groups.size(); ++i) {
        const AuroraGpuGroup& e = end.groups[i];
        const AuroraGpuGroup* s = i < start.groups.size() ? &start.groups[i] : nullptr;
        const std::uint64_t ns = s != nullptr && e.ns >= s->ns ? e.ns - s->ns : (s == nullptr ? e.ns : 0);
        if (ns == 0) continue;
        Row r;
        r.name = group_name(e);
        r.ms = static_cast<double>(ns) / 1e6;
        r.segments = s != nullptr && e.segments >= s->segments ? e.segments - s->segments : e.segments;
        r.draws = s != nullptr && e.draws >= s->draws ? e.draws - s->draws : e.draws;
        w.totalMs += r.ms;
        w.rows.push_back(std::move(r));
    }
    std::stable_sort(w.rows.begin(), w.rows.end(), [](const Row& a, const Row& b) { return a.ms > b.ms; });
    return w;
}

void write_gpu_groups(benchmark::JsonWriter& j, const Window& w, std::size_t top) {
    j.begin_object("gpu_groups");
    j.str("note", "GPU time by group over the window (deko3d timestamps): the painter's draw phases with perf-lab "
                  "gpu_groups, else render passes; copies, conversions, present and imgui apart. Per frame divides "
                  "by the frames measured; share is of the groups' total");
    j.integer("frames", static_cast<std::int64_t>(w.frames));
    j.num("total_ms_per_frame", per_frame(w.totalMs, w.frames), 3);
    j.begin_array("groups");
    Row rest{"(other groups)"};
    for (std::size_t i = 0; i < w.rows.size(); ++i) {
        const Row& r = w.rows[i];
        if (i >= top) {
            rest.ms += r.ms;
            rest.segments += r.segments;
            rest.draws += r.draws;
            continue;
        }
        j.begin_object();
        j.str("name", r.name);
        j.num("ms_per_frame", per_frame(r.ms, w.frames), 3);
        j.num("share", w.totalMs > 0.0 ? r.ms / w.totalMs : 0.0, 3);
        j.num("segments_per_frame", per_frame(static_cast<double>(r.segments), w.frames), 2);
        j.num("draws_per_frame", per_frame(static_cast<double>(r.draws), w.frames), 1);
        j.end_object();
    }
    if (rest.ms > 0.0) {
        j.begin_object();
        j.str("name", rest.name);
        j.num("ms_per_frame", per_frame(rest.ms, w.frames), 3);
        j.num("share", w.totalMs > 0.0 ? rest.ms / w.totalMs : 0.0, 3);
        j.num("segments_per_frame", per_frame(static_cast<double>(rest.segments), w.frames), 2);
        j.num("draws_per_frame", per_frame(static_cast<double>(rest.draws), w.frames), 1);
        j.end_object();
    }
    j.end_array();
    j.end_object();
}

}  // namespace dusk::gpu_groups_report
