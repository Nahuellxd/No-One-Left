// The clone sprints when the partner does (2026-12-23). In the v4 two-PC logs the partner ran at 4-4.5 m/s and the clone
// jogged at 2.9: 3.4 m behind every 2.3 s, and a teleport each time. That was most of the jumping both players saw.
// Which of the game's ways makes HER sprint is not known from a log yet, so each is tried and judged by her real speed:
//   Native        player-set-is-sprinting, as her
//   NativeButton  that and the sprint button (LB) held
//   Button        the button alone
// Game-free, unit-tested (tests/follow_test.cpp).
#pragma once
#include <cmath>
#include <cstdint>
#include "protocol.h"

namespace coop {

class SprintFollow {
public:
    enum Way : uint8_t { Native, NativeButton, Button, kWays };
    struct Out { bool want = false, native = false, button = false; };
    float jogMax = 3.35f;            // m/s: more than this is no jog (both players' jog measured 2.9-3.0)
    // partnerSpeed m/s; behind: metres she is behind along their way (negative: ahead); stick: she is being walked.
    Out Update(uint64_t now, float partnerSpeed, float behind, bool stick, const Vec3& her) {
        Measure(now, her);
        const bool on = want_ ? stick && !(behind < -0.6f) && (partnerSpeed > 3.0f || (behind > 0.4f && partnerSpeed > 1.f))
                              : stick && behind > -0.2f && (partnerSpeed > jogMax || (behind > 1.2f && partnerSpeed > 1.5f));
        if (on != want_) { want_ = on; since_ = now; slowSince_ = 0; }
        if (!want_ || now < restUntil_) return {want_, false, false};
        Judge(now);
        if (now < restUntil_) return {want_, false, false};
        return {true, way_ != Button, way_ != Native};
    }
    // She was moved by a teleport: that is no speed of hers.
    void Moved() { at_ = 0; speed_ = 0; fastSince_ = slowSince_ = 0; since_ = 0; }
    Way Current() const { return way_; }
    bool Proven() const { return proven_; }
    bool Resting(uint64_t now) const { return now < restUntil_; }
    float Speed() const { return speed_; }
private:
    void Measure(uint64_t now, const Vec3& her) {
        if (!at_ || now < at_ || now - at_ > 1000) { at_ = now; from_ = her; return; }
        const uint64_t ms = now - at_;
        if (ms < 200) return;
        speed_ = std::hypot(her.x - from_.x, her.z - from_.z) * 1000.f / static_cast<float>(ms);
        at_ = now; from_ = her;
        if (speed_ > jogMax && want_) { if (!fastSince_) fastSince_ = now; else if (now - fastSince_ >= 200) { proven_ = true; misses_ = 0; } }
        else fastSince_ = 0;
        if (speed_ < 0.8f && want_) { if (!slowSince_) slowSince_ = now; } else slowSince_ = 0;
    }
    void Judge(uint64_t now) {
        if (!since_) since_ = now;
        const uint64_t on = now - since_;
        // Stopped dead while asked to sprint: the button once took her stick away. A wall does the same, hence twice.
        const bool stopped = slowSince_ && now - slowSince_ >= 600 && on >= 800;
        if (!stopped && (proven_ || fastSince_ || on < 1300)) return;
        since_ = now; slowSince_ = 0;
        if (proven_ && ++misses_ < 4) return;      // it worked before: a wall or a slope, not the way
        proven_ = false; misses_ = 0;
        if (stopped && stops_[way_] < 2) ++stops_[way_];
        do {
            way_ = static_cast<Way>((way_ + 1) % kWays);
            if (way_ == Native) { restUntil_ = now + 20000; break; }   // none worked: jog, try the round again later
        } while (stops_[way_] >= 2);                                 // it took her stick twice: not again
    }
    Way way_ = Native; bool want_ = false, proven_ = false; int misses_ = 0, stops_[kWays] = {};
    uint64_t since_ = 0, restUntil_ = 0, at_ = 0, fastSince_ = 0, slowSince_ = 0;
    Vec3 from_; float speed_ = 0;
};
inline const char* SprintWayName(SprintFollow::Way w) { return w == SprintFollow::Native ? "native" : w == SprintFollow::NativeButton ? "native + button" : "button"; }

} // namespace coop
