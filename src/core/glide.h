// Smooth partner (2026-12-23). The other player's clone walks on their stick, but her speed and path differ: in the
// two-PC logs she was 1-4 m behind while they moved and was then teleported onto them (34 times in 10 minutes), which is
// the jumping both players saw. Here her place follows theirs every frame instead:
//   PartnerTrack  their reported places on one clock, so the uneven arrival of packets does not show;
//   GlideStep     how far to move her this frame, so an error melts away and never jumps;
//   SnapRule      when only a teleport is left: far away, out of the picture, stuck, or on another level.
//   PlaceProbe    which way of writing her place the game keeps.
//   FramePlace    a player's place is stored relative to what they stand on (BoundFrame); this gives the world place.
// Game-free, unit-tested (tests/glide_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include "protocol.h"

namespace coop {

struct FrameQuat { float x = 0, y = 0, z = 0, w = 1; };
inline Vec3 RotateBy(const FrameQuat& q, const Vec3& v) {
    const Vec3 t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z, v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}
// The game's own sum (exe 687DF976 +0x133DB30): world = parent.pos + parent.rot * local.
struct FramePlace {
    Vec3 parentPos; FrameQuat parentRot; Vec3 local;
    bool Sane() const {
        const float n = parentRot.x * parentRot.x + parentRot.y * parentRot.y + parentRot.z * parentRot.z + parentRot.w * parentRot.w;
        auto ok = [](const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < 1e5f && std::fabs(v.y) < 1e5f && std::fabs(v.z) < 1e5f; };
        return ok(parentPos) && ok(local) && std::fabs(n - 1.f) < 0.01f;
    }
    bool OnWorld() const { return parentPos.x == 0 && parentPos.y == 0 && parentPos.z == 0 && std::fabs(parentRot.w) > 0.99999f; }
    Vec3 World() const { const Vec3 r = RotateBy(parentRot, local); return {r.x + parentPos.x, r.y + parentPos.y, r.z + parentPos.z}; }
    Vec3 LocalStep(const Vec3& worldStep) const { return RotateBy({-parentRot.x, -parentRot.y, -parentRot.z, parentRot.w}, worldStep); }
    float ParentYaw() const { return std::atan2(2.f * (parentRot.w * parentRot.y + parentRot.x * parentRot.z), 1.f - 2.f * (parentRot.x * parentRot.x + parentRot.y * parentRot.y)); }
};

struct TrackSpot { Vec3 pos; float speed = 0; };   // speed on the ground, m/s

class PartnerTrack {
public:
    unsigned delayMs = 100;         // shown this much late, so that there is (nearly) always a newer place to move towards
    unsigned aheadMs = 120;         // without a newer one, go on this long at the last speed
    void Reset() { spots_.clear(); haveOffset_ = false; }
    // clock: the sender's own ms counter when the place was read (0 = not sent: arrival time).
    void Add(uint64_t now, uint32_t clock, const Vec3& pos) {
        if (!clock) clock = static_cast<uint32_t>(now) | 1u;
        int64_t at = clock;
        if (!spots_.empty()) {
            const int32_t step = static_cast<int32_t>(clock - static_cast<uint32_t>(spots_.back().at));
            if (step <= 0 && step > -3000) return;                       // repeated or overtaken
            at = spots_.back().at + step;
            if (step < 0 || step > 1500) Reset();                        // the other game restarted, or a long gap
            else {
                const float d = Distance(spots_.back().pos, pos);
                if (d > std::max(2.5f, 14.f * step / 1000.f)) Reset();   // they were moved (teleport, scene): do not draw a line
            }
        }
        const double off = static_cast<double>(now) - static_cast<double>(at);
        // The fastest packet shows the true distance between both clocks; it creeps up 2 ms a second to follow drift.
        if (!haveOffset_ || off < offset_) offset_ = off;
        else offset_ = std::min(off, offset_ + 0.002 * static_cast<double>(now - offsetAt_));
        offsetAt_ = now; haveOffset_ = true;
        spots_.push_back({at, pos});
        while (spots_.size() > 32) spots_.pop_front();
    }
    std::optional<TrackSpot> At(uint64_t now) const {
        if (spots_.empty()) return std::nullopt;
        const double t = static_cast<double>(now) - offset_ - delayMs;
        const auto& last = spots_.back();
        if (spots_.size() == 1 || t <= static_cast<double>(spots_.front().at)) return TrackSpot{spots_.size() == 1 ? last.pos : spots_.front().pos, 0};
        size_t i = spots_.size() - 1;
        while (i > 1 && static_cast<double>(spots_[i - 1].at) > t) --i;
        const auto& a = spots_[i - 1]; const auto& b = spots_[i];
        const double span = static_cast<double>(b.at - a.at);
        const double end = static_cast<double>(last.at) + aheadMs;
        const float k = static_cast<float>((std::min(t, end) - static_cast<double>(a.at)) / span);
        const float speed = std::hypot(b.pos.x - a.pos.x, b.pos.z - a.pos.z) * 1000.f / static_cast<float>(span);
        const float ky = std::min(k, 1.f);                               // never guess a height
        return TrackSpot{{a.pos.x + (b.pos.x - a.pos.x) * k, a.pos.y + (b.pos.y - a.pos.y) * ky, a.pos.z + (b.pos.z - a.pos.z) * k}, t > end ? 0.f : speed};
    }
private:
    struct Spot { int64_t at; Vec3 pos; };
    std::deque<Spot> spots_;
    double offset_ = 0; uint64_t offsetAt_ = 0; bool haveOffset_ = false;
};

struct GlideStep {
    float settle = 0.12f;           // s: two thirds of an error are gone after this
    float inside = 0.02f, start = 0.05f;   // m: rest under the first, begin over the second (no trembling on the spot)
    bool on = false;
    // err = where she should be minus where she is; the height stays the game's own (her feet on her ground).
    Vec3 Next(const Vec3& err, float partnerSpeed, float dt) {
        const float e = std::hypot(err.x, err.z);
        if (!std::isfinite(e) || !(dt > 0)) return {};
        if (e < inside) on = false; else if (e > start) on = true;
        if (!on) return {};
        dt = std::min(dt, 0.1f);
        const float most = std::min(9.f, 1.f + partnerSpeed + 2.5f * e) * dt;   // m this frame: a walk's pace, not a jump
        const float d = std::min(e * (1.f - std::exp(-dt / settle)), most);
        return {err.x / e * d, 0, err.z / e * d};
    }
};

// Is a spot well outside the picture? Then a teleport there shows nobody anything.
inline bool OutOfView(const Vec3& me, float lookYaw, const Vec3& spot, float backMetres = 2.5f, float halfAngle = 1.25f) {
    const float fx = std::sin(lookYaw), fz = std::cos(lookYaw);
    const float dx = spot.x - (me.x - fx * backMetres), dz = spot.z - (me.z - fz * backMetres), d = std::hypot(dx, dz);
    return std::isfinite(d) && d > 1.f && (dx * fx + dz * fz) / d < std::cos(halfAngle);
}

// The teleport that is left (2026-12-23, after the v4 test: "que desaparezcan los tepeos"). 0.8 m for 2 s fired every
// 2.3 s of a sprint. Now: unseen when she is out of the picture, and in the picture only when walking cannot mend it.
enum class Snap : uint8_t { None, Far, Unseen, Stuck, Level };
struct SnapRule {
    float farMetres = 25.f, unseenMetres = 1.5f, stuckMetres = 6.f, levelMetres = 1.5f;
    unsigned farMs = 300, unseenMs = 1000, stuckMs = 4000, levelMs = 3000, spacingMs = 2500, heldMs = 2500;
    float heldMetres = 2.f;
    // err: her smoothed place minus her own, every tick. unseen: neither she nor the place is in our picture.
    // still: the partner stands. With them on the move a gap that stays is only being late.
    Snap Check(uint64_t now, const Vec3& err, bool unseen, bool still = false) {
        const float flat = std::hypot(err.x, err.z), up = std::fabs(err.y);
        Since(far_, now, std::hypot(flat, up) >= farMetres);
        Since(unseen_, now, unseen && std::max(flat, up) >= unseenMetres);
        Since(stuck_, now, flat >= stuckMetres);
        Since(level_, now, up >= levelMetres);
        // Pushing at a wall, nearer than stuckMetres: she stood like that for 14 s, 3.6 m off (2026-12-25 15:37:09).
        if (std::hypot(err.x - heldAt_.x, err.z - heldAt_.z) > 0.3f) { heldAt_ = err; held_ = 0; }
        Since(held_, now, still && flat >= heldMetres);
        if (last_ && now - last_ < spacingMs) return Snap::None;
        const Snap s = far_ && now - far_ >= farMs ? Snap::Far : unseen_ && now - unseen_ >= unseenMs ? Snap::Unseen :
                       (stuck_ && now - stuck_ >= stuckMs) || (held_ && now - held_ >= heldMs) ? Snap::Stuck : level_ && now - level_ >= levelMs ? Snap::Level : Snap::None;
        if (s != Snap::None) { last_ = now; Reset(); }
        return s;
    }
    void Reset() { far_ = unseen_ = stuck_ = level_ = held_ = 0; }
private:
    static void Since(uint64_t& at, uint64_t now, bool on) { if (!on) at = 0; else if (!at) at = now; }
    uint64_t far_ = 0, unseen_ = 0, stuck_ = 0, level_ = 0, held_ = 0, last_ = 0;
    Vec3 heldAt_{};
};

// Which way of writing her place does the game keep? In the v4 test the write after her own update was undone every frame
// ("0 % of it held" while she stood). Each way is tried for a moment while both stand still and the gap is what judges it.
class PlaceProbe {
public:
    enum Way : uint8_t { After, Before, Saved, kWays, None };
    unsigned tryMs = 450, againMs = 30000; int rounds = 3;
    // err: metres still to go; quiet: both stand and nothing else moves her. Says which way to write now (None: do not).
    Way Update(uint64_t now, float err, bool quiet) {
        if (chosen_ != None) return chosen_;
        if (!quiet || !(err < 1.f)) { trying_ = false; return None; }
        if (!trying_) {
            if (err < 0.06f || now < restUntil_ || round_ >= rounds) return None;
            trying_ = true; startAt_ = now; startErr_ = err;
            return way_;
        }
        if (now - startAt_ < tryMs) return way_;
        left_[way_] = err / startErr_;
        if (err < startErr_ * 0.45f) { chosen_ = way_; said_ = false; return chosen_; }
        trying_ = false;
        way_ = static_cast<Way>(way_ + 1);
        if (way_ == kWays) { way_ = After; ++round_; restUntil_ = now + againMs; said_ = false; }
        return None;
    }
    Way Chosen() const { return chosen_; }
    bool Failed() const { return chosen_ == None && round_ > 0; }
    bool News() { const bool n = !said_; said_ = true; return n; }   // once per verdict
    float Left(Way w) const { return w < kWays ? left_[w] : 0; }
private:
    Way chosen_ = None, way_ = After; bool trying_ = false, said_ = true; int round_ = 0;
    uint64_t startAt_ = 0, restUntil_ = 0; float startErr_ = 0, left_[kWays] = {1, 1, 1};
};
inline const char* PlaceWayName(PlaceProbe::Way w) { return w == PlaceProbe::After ? "after her update" : w == PlaceProbe::Before ? "before her update" : w == PlaceProbe::Saved ? "after it and in her saved frame" : "none"; }

inline const char* SnapName(Snap s) { return s == Snap::Far ? "far away" : s == Snap::Unseen ? "out of our view" : s == Snap::Stuck ? "stuck" : s == Snap::Level ? "on another level" : "none"; }

} // namespace coop
