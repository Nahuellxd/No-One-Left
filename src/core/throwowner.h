#pragma once
#include <cmath>
#include <cstdint>
#include <initializer_list>

// Whose throw a launch is. The game launches from a job where "the player being updated" is not known (log of
// 2026-12-22 21:32: four launches, all of an unknown player), so it is told by what the launch itself carries.
namespace coop {
struct ThrowOwnerEvidence {
    // Bit i: player i is named in the launching object, in its argument, in the object being thrown.
    uint8_t self = 0, arg = 0, held = 0;
    float distance[2] = {-1, -1};   // object in the hand to each player, over the ground, metres; -1 = not known
};
inline int ThrowOwner(const ThrowOwnerEvidence& e) {
    const auto known = [](float d) { return std::isfinite(d) && d >= 0; };
    // In somebody's hand, and clearly not in the other's.
    const int nearer = known(e.distance[0]) && (!known(e.distance[1]) || e.distance[0] < e.distance[1]) ? 0 : 1;
    const float a = e.distance[nearer], b = e.distance[1 - nearer];
    // Both must be known: with one missing, the near one could be the wrong one.
    if (known(a) && known(b) && a < 1.2f && b - a > 0.5f) return nearer;
    for (uint8_t m : {e.self, e.arg, e.held}) if (m == 1 || m == 2) return m - 1;
    return -1;   // better no throw than a throw of the other one: that would echo back and forth
}
} // namespace coop
