// aleks2 (renut-lab): what each kind of actor costs the game thread (execute and draw), for the 30 s heartbeat.
// Measured inside fopAc_Execute / fopAc_Draw, so a mod's hook around those (Twilit has 23 callbacks on execute) is
// not counted; hooks inside the actor's own code are.
#pragma once

#include <cstdint>
#include <string>

namespace dusk::actor_cost {

std::uint64_t now();  // raw ticks (cheap)
void add(int procName, std::uint64_t ticks, bool draw);
int enter(int procName);  // makes procName the actor being measured; returns the previous one
void leave(int previous);

// renut-lab: where an actor's time goes. Background collision (CrrPos, ground/line/roof/water/sphere checks),
// skeleton animation (McaMorf model calc, model update) and searches over every process/actor. Only the outermost
// part counts (CrrPos calls GroundCross), and only inside an actor's execute or draw.
enum class Part { Bg = 0, Anim = 1, Search = 2, Count = 3 };
bool part_begin();
void part_end(Part part, std::uint64_t ticks);
// The top kinds since the last call, per frame, one line; empty when nothing was measured. Resets.
std::string take(std::uint64_t frames);

struct Scope {
    int procName;
    bool draw;
    std::uint64_t start;
    int previous;
    Scope(int name, bool isDraw) : procName{name}, draw{isDraw}, start{now()}, previous{enter(name)} {}
    ~Scope() {
        add(procName, now() - start, draw);
        leave(previous);
    }
};

struct PartScope {
    Part part;
    bool active;
    std::uint64_t start;
    explicit PartScope(Part p) : part{p}, active{part_begin()}, start{active ? now() : 0} {}
    ~PartScope() {
        if (active) part_end(part, now() - start);
    }
};

}  // namespace dusk::actor_cost
