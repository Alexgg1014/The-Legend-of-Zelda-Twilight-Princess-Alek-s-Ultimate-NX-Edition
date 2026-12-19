#define PROCS_DUMP_NAMES 1
#include "f_pc/f_pc_name.h"

#include "dusk/actor_cost.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace dusk::actor_cost {
namespace {

constexpr int kSlots = 1024;
struct Slot {
    std::uint64_t exec = 0, draw = 0;
    std::uint32_t execCalls = 0, drawCalls = 0;
    std::array<std::uint64_t, static_cast<int>(Part::Count)> parts{};
};
std::array<Slot, kSlots> s_slots{};
int s_current = -1;    // the actor kind whose execute/draw is running (game thread only)
int s_partDepth = 0;

double to_ms(std::uint64_t ticks) {
#ifdef __SWITCH__
    return static_cast<double>(armTicksToNs(ticks)) / 1e6;
#else
    return static_cast<double>(ticks) / 1e6;
#endif
}

}  // namespace

std::uint64_t now() {
#ifdef __SWITCH__
    return armGetSystemTick();
#else
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

void add(int procName, std::uint64_t ticks, bool draw) {
    if (procName < 0 || procName >= kSlots) return;
    Slot& s = s_slots[procName];
    if (draw) {
        s.draw += ticks;
        ++s.drawCalls;
    } else {
        s.exec += ticks;
        ++s.execCalls;
    }
}

int enter(int procName) {
    const int previous = s_current;
    s_current = procName;
    return previous;
}

void leave(int previous) { s_current = previous; }

bool part_begin() {
    // Only the outermost part counts and only it moves the depth: an inner part (GroundCross inside CrrPos)
    // is inactive and its PartScope never calls part_end.
    if (s_current < 0 || s_current >= kSlots || s_partDepth != 0) return false;
    s_partDepth = 1;
    return true;
}

void part_end(Part part, std::uint64_t ticks) {
    s_partDepth = 0;
    if (s_current >= 0 && s_current < kSlots) s_slots[s_current].parts[static_cast<int>(part)] += ticks;
}

std::string take(std::uint64_t frames) {
    if (frames == 0) frames = 1;
    struct Row {
        int id;
        std::uint64_t total;
    };
    std::vector<Row> rows;
    std::uint64_t exec = 0, draw = 0, count = 0;
    for (int i = 0; i < kSlots; ++i) {
        const Slot& s = s_slots[i];
        exec += s.exec;
        draw += s.draw;
        count += s.execCalls;
        if (s.exec + s.draw != 0) rows.push_back({i, s.exec + s.draw});
    }
    std::string out;
    if (!rows.empty()) {
        std::ranges::sort(rows, std::greater{}, &Row::total);
        const double f = static_cast<double>(frames);
        out = fmt::format("execute {:.2f} ms + draw {:.2f} ms per frame, {:.0f} actors | top:", to_ms(exec) / f,
                          to_ms(draw) / f, static_cast<double>(count) / f);
        for (std::size_t i = 0; i < rows.size() && i < 10; ++i) {
            const Slot& s = s_slots[rows[i].id];
            const char* name = GetProcName(static_cast<unsigned>(rows[i].id));
            std::string_view n = name != nullptr ? std::string_view{name} : std::string_view{"?"};
            if (n.starts_with("fpcNm_")) n.remove_prefix(6);
            if (n.ends_with("_e")) n.remove_suffix(2);
            out += fmt::format("{} {} x{:.0f} {:.2f}+{:.2f} (bg {:.2f} anim {:.2f} search {:.2f})", i == 0 ? "" : ",",
                               n, static_cast<double>(s.execCalls) / f, to_ms(s.exec) / f, to_ms(s.draw) / f,
                               to_ms(s.parts[0]) / f, to_ms(s.parts[1]) / f, to_ms(s.parts[2]) / f);
        }
    }
    s_slots.fill(Slot{});
    return out;
}

}  // namespace dusk::actor_cost
