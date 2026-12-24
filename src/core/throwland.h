#pragma once
#include "core/protocol.h"
#include <cmath>
#include <optional>

// Where a throw goes, told by the game's own launch and not by the view: the speed the object leaves with, and the
// point the game itself computed for it. The other PC's copy leaves from another hand; its speed is solved again so
// that it passes through the same point after the same time.
// (Log of 2026-12-23: the copy's launcher has no aim, so it always leaves with the default speed, 13 m/s along +z.)
namespace coop {
inline constexpr float kThrowGravity = 9.8f;   // read in the launcher itself (argument +0xB4)

inline bool ThrowFinite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline bool ThrowLandingValid(const ThrowLanding& l) {
    return ThrowFinite(l.at) && std::fabs(l.at.x) < 1e5f && std::fabs(l.at.y) < 1e5f && std::fabs(l.at.z) < 1e5f &&
           l.time >= 0.05f && l.time <= 5.f;
}
inline Vec3 ThrowAt(const Vec3& from, const Vec3& v, float t) {
    return {from.x + v.x * t, from.y + v.y * t - kThrowGravity / 2 * t * t, from.z + v.z * t};
}
// target: the point the game computed, if known. Without a usable one: where the flight is back at floorY.
inline std::optional<ThrowLanding> LandingOf(const Vec3& from, const Vec3& v, const std::optional<Vec3>& target, float floorY) {
    if (!ThrowFinite(from) || !ThrowFinite(v) || std::hypot(v.x, v.y, v.z) < 1.f || std::hypot(v.x, v.y, v.z) > 60.f) return {};
    ThrowLanding l;
    const float vh = std::hypot(v.x, v.z);
    if (target && ThrowFinite(*target) && vh > 1.f) {
        const float t = std::hypot(target->x - from.x, target->z - from.z) / vh;
        l.time = t; l.at = ThrowAt(from, v, t);
        // The flight must really pass there (a homing throw or another meaning of the field would not).
        if (ThrowLandingValid(l) && Distance(l.at, *target) < 1.f) return l;
    }
    if (!std::isfinite(floorY)) return {};
    const float d = v.y * v.y + 2 * kThrowGravity * (from.y - floorY);
    if (d < 0) return {};
    l.time = (v.y + std::sqrt(d)) / kThrowGravity; l.at = ThrowAt(from, v, l.time);
    return ThrowLandingValid(l) ? std::optional(l) : std::nullopt;
}
// The speed that takes an object from `from` to the landing in the landing's time.
inline std::optional<Vec3> SpeedTo(const Vec3& from, const ThrowLanding& l) {
    if (!ThrowFinite(from) || !ThrowLandingValid(l)) return {};
    const Vec3 v{(l.at.x - from.x) / l.time, (l.at.y - from.y) / l.time + kThrowGravity / 2 * l.time, (l.at.z - from.z) / l.time};
    return std::hypot(v.x, v.y, v.z) <= 60.f ? std::optional(v) : std::nullopt;
}
// Nothing known of the partner's launch: the game's own default speed, turned to where the partner looks.
inline std::optional<Vec3> SpeedAlong(const Vec3& v, float dx, float dz) {
    const float h = std::hypot(v.x, v.z), d = std::hypot(dx, dz);
    if (!ThrowFinite(v) || !std::isfinite(d) || d < 0.01f || h < 1.f) return {};
    return Vec3{h * dx / d, v.y, h * dz / d};
}
} // namespace coop
