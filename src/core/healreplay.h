// The bandage on the clone (2026-12-24). The medkit is an item in the hand ("health-kit"), and the clone already draws it
// when the partner does; nobody pressed its button for her. So it is held for her while the partner heals: the body
// plays the bandage by itself (layer BandagePartial, "heal-long--part" in the v7.2 log), as with throwables.
// Which button: the trigger, like any item in the hand; if her progress does not move, the other one is tried.
// Game-free, unit-tested (tests/meleepair_test.cpp).
#pragma once
#include "core/combatsync.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace coop {
constexpr uint64_t kHealthKit = CombatFnv("health-kit");
static_assert(kHealthKit == 0xa4311670996f650aull);   // the id in both logs

struct HealReplay {
    unsigned judgeMs = 800, mostMs = 6000, lagMs = 1500;
    struct Out { bool hold = false, byX = false, began = false, ended = false, switched = false; };
    // ready: she has the kit in her hand and is not switching. progress: hers, NaN = not read.
    Out Update(uint64_t now, bool partner, bool ready, float progress) {
        Out o;
        if (partner && !partner_) { askedAt_ = now; done_ = false; }
        if (!partner && partner_) offAt_ = now;
        partner_ = partner;
        if (!on_) {
            if (!partner || done_ || !ready) return o;
            on_ = o.began = true; at_ = tryAt_ = now; from_ = progress; moved_ = false; tries_ = 0;
            lag_ = std::min<uint64_t>(now - askedAt_, lagMs);
        }
        if (std::isfinite(progress)) {
            if (std::isfinite(from_) && progress > from_ + 0.01f && progress > 0.f) moved_ = true;
            if (!std::isfinite(from_) || progress < from_) from_ = progress;
        }
        // She began later than the partner, so she goes on for as long after them.
        if ((!partner && now - offAt_ >= lag_) || now - at_ > mostMs || now - at_ > 300 && !ready && !partner) {
            on_ = false; done_ = o.ended = true;
            return o;
        }
        if (!moved_ && std::isfinite(progress) && now - tryAt_ > judgeMs && tries_ < 1) { ++tries_; tryAt_ = now; byX_ = !byX_; o.switched = true; return o; }
        o.hold = true; o.byX = byX_;
        return o;
    }
    bool On() const { return on_; }
    bool Moved() const { return moved_; }
    void Reset() { const bool x = byX_; *this = {}; byX_ = x; }
private:
    bool partner_ = false, on_ = false, done_ = false, moved_ = false, byX_ = false;
    int tries_ = 0; float from_ = NAN;
    uint64_t askedAt_ = 0, offAt_ = 0, at_ = 0, tryAt_ = 0, lag_ = 0;
};
} // namespace coop
