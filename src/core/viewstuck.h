// Our own view left behind (2026-12-26, log 4a35a9d7: after reading a note the camera stayed at the note while the player walked
// off, and the pause menu did not open). Said once each time: the view has not moved at all while the player went some way.
// Scenes have cameras of their own and are left out. Game-free (tests/viewstuck_test.cpp).
#pragma once
#include <cmath>
#include <cstdint>
#include "protocol.h"

namespace coop {

class ViewStuck {
public:
    float still = 0.03f, went = 4.f; unsigned forMs = 2500;
    // True on the moment it is found stuck.
    bool Update(uint64_t now, const Vec3& view, const Vec3& player, bool scene) {
        if (scene || !on_ || Distance(view, view_) > still) { on_ = !scene; said_ = false; view_ = view; from_ = player; at_ = now; return false; }
        if (said_ || now - at_ < forMs || Distance(player, from_) < went) return false;
        return said_ = true;
    }
    bool Stuck() const { return said_; }
private:
    bool on_ = false, said_ = false; Vec3 view_{}, from_{}; uint64_t at_ = 0;
};

} // namespace coop
