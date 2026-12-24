#pragma once
#include "core/clonedrive.h"

namespace coop {
// Only reconcile persistent, moderate drift on one floor. A missing sample
// breaks continuity. Never disable AI or use the story actor as player 1.
struct StoryDrift {
    uint64_t since = 0, last = 0, cooldown = 0;
    Vec3 previous{};
    bool Correct(uint64_t now, Vec3 local, Vec3 target, Vec3 player) {
        const float d = Distance(local, target);
        if (now < cooldown || !WorldSpotUsable(local, &player) || !WorldSpotUsable(target, &player) ||
            !SpotSane(player) || !(d > 3 && d <= 15) || std::fabs(local.y - target.y) > 1 ||
            Distance(player, target) > 25 || Distance(player, target) < 1.5f) {
            since = last = 0;
            return false;
        }
        if (!last || now - last > 900 || Distance(target, previous) > 0.75f) since = now;
        last = now;
        previous = target;
        if (now - since < 2000) return false;
        cooldown = now + 10000;
        since = last = 0;
        return true;
    }
};
}
