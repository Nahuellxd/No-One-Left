// First contact of a thrown object, measured from its own positions in flight (throwtrack.h, flightwire.h).
// In the air it follows a smooth curve. Leaving that curve is a contact; where the curve and the path after it
// meet is the point. No nearest object, no aim ray, no level geometry. The object
// ceasing to exist is not a contact (it may have been removed): it gives no point.
#pragma once
#include "flightwire.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace coop {

struct ThrowImpact {
    FlightXYZ p{};
    float error = 0;        // how far apart the two paths pass, metres
    uint32_t atMs = 0;      // since the launch
};

class ThrowImpactFinder {
public:
    static constexpr float kOff = 0.25f;        // farther than this from the flight curve = no longer on it, m
    static constexpr float kClock = 0.08f;      // how wrong an age can be: our tick, the game's frame, a slow poll, s
    static constexpr float kGravity = 9.8f;     // only bends the short prediction; simulated 6..14 is fine, 20 is not
    static constexpr float kFlying = 3.f;       // slower than this is no flight to judge, m/s
    static constexpr uint32_t kMaxGapMs = 200, kFitMs = 260, kRestMs = 250;
    void Start(uint32_t launch) { *this = {}; launch_ = launch; }
    uint32_t Launch() const { return launch_; }
    // Samples of one launch in order; ageMs since the launch. Returns the contact once.
    //
    // The ages are blurred by up to a frame and a tick, so velocities between samples are not usable; the positions
    // are exact points of the path. So the test is the distance to the curve fitted to the last samples, and two
    // samples in a row must be off it.
    std::optional<ThrowImpact> Add(uint32_t ageMs, FlightXYZ p) {
        if (done_ || !Good(p)) return {};
        const S c{ageMs / 1000.f, p};
        if (n_ || off_) {
            const S& last = off_ ? out_ : q_[n_ - 1];
            if (c.t <= seen_) return {};
            const float hole = c.t - seen_;
            seen_ = c.t;
            if (hole > kMaxGapMs / 1000.f) { done_ = true; return {}; }   // the first contact could hide in the hole
            else if (Len(Sub(p, last.p)) < 0.02f) {
                // The same place again: no new frame yet, or it stays where it landed (long enough not to be a hitch).
                Curve k;
                if (c.t - last.t < kRestMs / 1000.f || n_ < 5 || !Fit(k, n_ > 6 ? n_ - kHeld : 4)) return {};
                if (Dist(k, last, last.t - kClock, last.t + kClock) > kOff) return {};   // it rests elsewhere: not the first contact
                done_ = true;
                return ThrowImpact{p, 0, static_cast<uint32_t>(last.t * 1000.f)};
            }
        }
        seen_ = c.t;
        Curve k;
        if (n_ >= 4 && Fit(k, n_ > 6 ? n_ - kHeld : 4)) {
            // The first samples must be one flight themselves, or the first contact came before them.
            if (n_ == 4) for (const S& e : {q_[0], q_[1], q_[2], q_[3]})
                if (Dist(k, e, e.t - kClock, e.t + kClock) > kOff / 2) { done_ = true; return {}; }
            const float ahead = c.t - k.t0;
            if (Dist(k, c, c.t - kClock, c.t + kClock) > kOff + kGravity / 4 * ahead * ahead) {
                if (!off_) { off_ = true; out_ = c; return {}; }
                done_ = true;
                return Meet(k, c);
            }
            if (off_) off_ = false;   // one stray sample
        } else if (off_) off_ = false;
        if (n_ == kKeep) { for (int i = 1; i < n_; ++i) q_[i - 1] = q_[i]; --n_; }
        q_[n_++] = c;
        return {};
    }

private:
    struct S { float t = 0; FlightXYZ p{}; };
    struct Curve { float t0 = 0; FlightXYZ p{}, v{}; FlightXYZ At(float t) const { const float d = t - t0; return {p.x + v.x * d, p.y + v.y * d - kGravity / 2 * d * d, p.z + v.z * d}; } };
    static bool Good(FlightXYZ p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
    static FlightXYZ Sub(FlightXYZ a, FlightXYZ b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    static float Dot(FlightXYZ a, FlightXYZ b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    static float Len(FlightXYZ a) { return std::sqrt(Dot(a, a)); }
    bool Fit(Curve& k, int n) const {   // over the first n samples kept
        int from = 0;
        while (n - from > 4 && q_[n - 1].t - q_[from].t > kFitMs / 1000.f) ++from;
        const float m = static_cast<float>(n - from);
        k.t0 = q_[n - 1].t;
        float st = 0, stt = 0; FlightXYZ sp{}, stp{};
        for (int i = from; i < n; ++i) {
            const float d = q_[i].t - k.t0; FlightXYZ p = q_[i].p; p.y += kGravity / 2 * d * d;
            st += d; stt += d * d;
            sp.x += p.x; sp.y += p.y; sp.z += p.z; stp.x += d * p.x; stp.y += d * p.y; stp.z += d * p.z;
        }
        const float det = m * stt - st * st;
        if (det < 1e-6f) return false;
        const auto line = [&](float a, float b, float& p0, float& v0) { v0 = (m * b - st * a) / det; p0 = (a - v0 * st) / m; };
        line(sp.x, stp.x, k.p.x, k.v.x); line(sp.y, stp.y, k.p.y, k.v.y); line(sp.z, stp.z, k.p.z, k.v.z);
        return Len(k.v) >= kFlying;
    }
    static float Dist(const Curve& k, const S& c, float a, float b) {
        float best = 1e9f;
        for (int i = 0; i <= 24; ++i) best = std::min(best, Len(Sub(c.p, k.At(a + (b - a) * i / 24))));
        return best;
    }
    // Where the flight curve meets the path of the two samples off it, traced backwards.
    std::optional<ThrowImpact> Meet(const Curve& k, const S& c) const {
        const FlightXYZ d = Sub(c.p, out_.p);
        const float dt = c.t - out_.t, len = Len(d), speed = len / dt;
        const bool rest = speed < 1.f;
        const FlightXYZ w = rest ? FlightXYZ{} : FlightXYZ{d.x / len, d.y / len, d.z / len};
        float best = 1e9f, at = 0, gap = 0; FlightXYZ p{};
        const float a = k.t0 - kClock, b = out_.t + kClock;
        for (int i = 0; i <= 80; ++i) {
            const float t = a + (b - a) * i / 80;
            const FlightXYZ x = k.At(t), r = Sub(x, out_.p);
            const float back = rest ? 0.f : std::min(0.f, Dot(r, w));
            const FlightXYZ y{out_.p.x + w.x * back, out_.p.y + w.y * back, out_.p.z + w.z * back};
            const float g = Len(Sub(x, y));
            // The times only settle what the shapes leave open (a path straight back along itself).
            const float late = rest ? 0.f : std::fabs(t - back / speed - out_.t);
            const float cost = g + 0.5f * std::max(0.f, late - 0.03f);
            if (cost < best) { best = cost; at = t; gap = g; p = {(x.x + y.x) / 2, (x.y + y.y) / 2, (x.z + y.z) / 2}; }
        }
        // Two paths that do not meet: something else happened in between (a second bounce). No point is better.
        if (gap > kMeet) return {};
        return ThrowImpact{p, gap, static_cast<uint32_t>(std::max(0.f, at) * 1000.f)};
    }
    static constexpr float kMeet = 0.3f;
    // The curve is fitted without the newest samples: one just after a soft contact is still near it and would bend it.
    static constexpr int kKeep = 10, kHeld = 2;
    uint32_t launch_ = 0;
    S q_[kKeep] = {}, out_{};
    int n_ = 0;
    float seen_ = 0;
    bool off_ = false, done_ = false;
};

// The partner's throw and the clone's copy of it: how far apart they really landed.
class ThrowImpactPair {
public:
    static constexpr uint64_t kPairMs = 4000;
    std::optional<float> Partner(uint64_t now, const ThrowImpact& i) { return Put(0, now, i); }
    std::optional<float> Clone(uint64_t now, const ThrowImpact& i) { return Put(1, now, i); }
    void Reset() { has_[0] = has_[1] = false; }
private:
    std::optional<float> Put(int k, uint64_t now, const ThrowImpact& i) {
        has_[k] = true; at_[k] = now; p_[k] = i.p;
        if (!has_[1 - k] || now - at_[1 - k] > kPairMs) { has_[1 - k] = false; return {}; }
        Reset();
        const float x = p_[0].x - p_[1].x, y = p_[0].y - p_[1].y, z = p_[0].z - p_[1].z;
        return std::sqrt(x * x + y * y + z * z);
    }
    bool has_[2] = {};
    uint64_t at_[2] = {};
    FlightXYZ p_[2] = {};
};

} // namespace coop
