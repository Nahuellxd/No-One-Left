#pragma once
#include "core/clonedrive.h"

namespace coop {
struct HostMirror {
    bool enabled = false;
    uint64_t deadline = 0;
    void Request(uint64_t now) { if (!enabled) deadline = now + 120000; }
    bool Waiting(uint64_t now) const { return deadline && now < deadline; }
    void Stop() { deadline = 0; enabled = false; }
    float dx = 0, dz = 0;
    static bool Allowed(bool host, unsigned peers, bool strict, bool isolation, bool clones) {
        return host && !peers && strict && !isolation && clones;
    }
    bool Start(const PlayerState& host) {
        if (!Valid(host)) return false;
        // Fixed world offset so rotating in place does not move the clone.
        dx = 2.f * std::cos(host.yaw);
        dz = -2.f * std::sin(host.yaw);
        deadline = 0;
        enabled = true;
        return true;
    }
    static bool Valid(const PlayerState& s) {
        return !(s.flags & 8) && WorldSpotUsable(s.pos) && std::isfinite(s.yaw) &&
            std::isfinite(s.moveX) && std::isfinite(s.moveZ) &&
            std::isfinite(s.aimYaw) && std::isfinite(s.aimPitch);
    }
    PlayerState Frame(const PlayerState& host) const {
        auto result = host;
        result.padHeld &= ~uint64_t{0x20}; // No synthetic jump in solo mode.
        result.flags &= static_cast<uint8_t>(~kJumped);
        result.pos.x += dx;
        result.pos.z += dz;
        return result;
    }
};
}
