// When is our own player using a medkit? Game-free.
// player-get-heal-progress runs from 0 up while the bandage goes on, and the health climbs with it. Either one moving
// counts; it stays on for holdMs after the last move so that a slow poll does not chop it up.
#pragma once
#include <cmath>
#include <cstdint>

namespace coop {
struct HealWatch {
    uint64_t holdMs = 500;
    // Either value may be NaN = not read. True while healing.
    bool Update(uint64_t now, float progress, float health) {
        const bool byProgress = std::isfinite(progress) && std::isfinite(progress_) && progress > 0.f && progress > progress_ + 0.001f;
        // A checkpoint gives all the health back in one step; a medkit does not.
        const bool byHealth = std::isfinite(health) && std::isfinite(health_) && health > health_ + 0.05f && health < health_ + 30.f && health_ > 0.f;
        progress_ = progress; health_ = health;
        if (byProgress || byHealth) at_ = now ? now : 1;
        return at_ && now - at_ < holdMs;
    }
private:
    float progress_ = NAN, health_ = NAN;
    uint64_t at_ = 0;
};
} // namespace coop
