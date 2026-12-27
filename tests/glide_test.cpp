#undef NDEBUG
#include "core/glide.h"
#include <cassert>
#include <cstdio>
#include <random>
using namespace coop;

// A partner who jogs, sprints, turns and stops, reported every 33-47 ms over a line with jitter and loss; her own legs
// manage 85 % of a jog and no sprint at all (two-PC logs of 2026-12-23), at 25 frames a second. How far off is she, and
// how far does she go in one frame at most?
struct Run { float mean, worst, step; int snaps; };
static Run Walk(bool smooth, float fps, bool blocked) {
    std::mt19937 rnd(7); std::uniform_real_distribution<float> u(0, 1);
    PartnerTrack track; GlideStep glide; SnapRule rule;
    struct Packet { uint64_t at; uint32_t clock; Vec3 pos; }; std::vector<Packet> net;
    Vec3 her{}; float hx = 0, hz = 0, sum = 0, worst = 0, step = 0; int n = 0, snaps = 0; uint64_t oldSnap = 0;
    auto partner = [](double t) {   // place at t seconds
        Vec3 p{}; double at = 0; const struct { double s; float v, a; } legs[] = {{3, 2.9f, 0}, {1, 0, 0}, {3, 4.5f, 1.2f}, {2, 2.9f, 2.8f}, {2, 0, 0}, {4, 4.5f, -1.f}, {3, 1.5f, 0.4f}, {2, 0, 0}};
        for (auto& l : legs) { const double d = std::min(l.s, t - at); if (d <= 0) break; p.x += float(l.v * d * std::sin(l.a)); p.z += float(l.v * d * std::cos(l.a)); at += l.s; }
        return p;
    };
    uint64_t nextSend = 0; const uint32_t dt = static_cast<uint32_t>(1000 / fps);
    Vec3 newest{};
    for (uint64_t t = 0; t < 20000; t += dt) {
        while (nextSend <= t) {
            if (u(rnd) > 0.03f) net.push_back({nextSend + 25 + uint64_t(u(rnd) * 40), uint32_t(nextSend + 777000), partner(nextSend / 1000.0)});
            nextSend += u(rnd) < 0.5f ? 31 : 47;
        }
        for (auto& p : net) if (p.at && p.at <= t) { track.Add(500000 + t, p.clock, p.pos); newest = p.pos; p.at = 0; }
        const auto want = track.At(500000 + t);
        if (!want) continue;
        const Vec3 real = partner(std::max(0.0, (double(t) - 150) / 1000)), before = partner(std::max(0.0, (double(t) - 190) / 1000));
        const float v = std::hypot(real.x - before.x, real.z - before.z) / 0.04f, legs = std::min(v, 2.95f) * 0.85f * dt / 1000;
        const Vec3 was = her;
        if (v > 0.1f && !(blocked && t > 1500 && t < 2500)) { hx = (real.x - before.x) / (v * 0.04f); hz = (real.z - before.z) / (v * 0.04f); her.x += hx * legs; her.z += hz * legs; }
        if (smooth) {
            const Vec3 d = glide.Next({want->pos.x - her.x, 0, want->pos.z - her.z}, want->speed, dt / 1000.f);
            her.x += d.x; her.z += d.z;
            if (rule.Check(t, {want->pos.x - her.x, 0, want->pos.z - her.z}, false) != Snap::None) { ++snaps; her = newest; }
        } else if (Distance(her, newest) > 4.f && t - oldSnap > 2000) { ++snaps; oldSnap = t; her = newest; }
        const float e = std::hypot(want->pos.x - her.x, want->pos.z - her.z);
        sum += e; ++n; worst = std::max(worst, e); step = std::max(step, std::hypot(her.x - was.x, her.z - was.z));
    }
    return {sum / n, worst, step, snaps};
}

int main() {
    for (float fps : {25.f, 60.f}) {
        const Run was = Walk(false, fps, false), now = Walk(true, fps, false), bump = Walk(true, fps, true);
        std::printf("glide %.0f fps: before %.2f m off (worst %.2f, one frame %.2f m, %d jumps); now %.2f m (worst %.2f, one frame %.2f m, %d jumps)\n",
                    fps, was.mean, was.worst, was.step, was.snaps, now.mean, now.worst, now.step, now.snaps);
        assert(was.snaps >= 1 && now.snaps == 0 && bump.snaps == 0);
        assert(now.mean < 0.25f && now.worst < 0.6f);
        assert(now.step < 8.f / fps);                      // never faster than 8 m/s
    }
    {   // rest: no trembling; and an error melts without overshoot
        GlideStep g; assert(g.Next({0.04f, 0, 0}, 0, 0.04f).x == 0);
        float x = 0; for (int i = 0; i < 40; ++i) { const float d = g.Next({1.f - x, 5, 0}, 0, 0.04f).x; assert(d >= 0 && d <= 0.15f); x += d; }
        assert(x > 0.95f && x <= 1.f);
        assert(g.Next({NAN, 0, 0}, 0, 0.04f).x == 0 && g.Next({1, 0, 0}, 0, 0).x == 0 && g.Next({5, 3, 0}, 0, 0.04f).y == 0);
    }
    {   // the teleport that is left
        SnapRule r; assert(r.Check(1, {30, 0, 0}, false) == Snap::None && r.Check(400, {30, 0, 0}, false) == Snap::Far && r.Check(900, {30, 0, 0}, false) == Snap::None && r.Check(3000, {30, 0, 0}, false) == Snap::Far);
        SnapRule s; for (uint64_t t = 10; t < 60000; t += 50) assert(s.Check(t, {5.f, 0, 0}, false) == Snap::None);   // v4 teleported here every 2.3 s
        assert(s.Check(60010, {5, 0, 0}, true) == Snap::None && s.Check(61100, {5, 0, 0}, true) == Snap::Unseen);
        SnapRule k; k.Check(10, {7, 0, 0}, false); assert(k.Check(3000, {7, 0, 0}, false) == Snap::None && k.Check(4100, {7, 0, 0}, false) == Snap::Stuck);
        SnapRule h; for (uint64_t t = 10; t < 2400; t += 50) assert(h.Check(t, {3.6f, 0, 0}, false, true) == Snap::None);   // at a wall, the partner stands
        assert(h.Check(2600, {3.6f, 0, 0}, false, true) == Snap::Stuck);
        SnapRule w; for (uint64_t t = 10; t < 20000; t += 50) assert(w.Check(t, {6.f - float(t) * .0003f, 0, 0}, false, true) == Snap::None);   // on her way, slowly
        SnapRule l; assert(l.Check(10, {0, 2, 0}, false) == Snap::None && l.Check(3100, {0, 2, 0}, false) == Snap::Level);
        SnapRule m; m.Check(10, {7, 0, 0}, false); m.Check(1000, {0.2f, 0, 0}, false); assert(m.Check(4500, {7, 0, 0}, false) == Snap::None);   // it came closer meanwhile
        // Looking along +Z from 2.5 m behind: behind us is unseen, ahead and at the edge of a wide picture is not.
        assert(OutOfView({0, 0, 0}, 0, {0, 0, -8}) && !OutOfView({0, 0, 0}, 0, {0, 0, 8}) && !OutOfView({0, 0, 0}, 0, {6, 0, 2}) && !OutOfView({0, 0, 0}, 0, {0.3f, 0, 0}));
        assert(OutOfView({0, 0, 0}, 1.5708f, {-8, 0, 0}) && !OutOfView({0, 0, 0}, 1.5708f, {8, 0, 0}));
    }
    for (int holds = 0; holds <= PlaceProbe::kWays; ++holds) {   // the way that holds is found; none: it stops trying
        PlaceProbe p; float err = 0.2f; int writes = 0;
        for (uint64_t t = 1; t < 200000; t += 17) { const auto w = p.Update(t, err, true); if (w != PlaceProbe::None) { ++writes; if (w == holds) err *= 0.87f; } }
        if (holds < PlaceProbe::kWays) assert(p.Chosen() == holds && err < 0.01f && p.News() && !p.News());
        else assert(p.Failed() && p.Chosen() == PlaceProbe::None && writes < 3 * 3 * 30);
    }
    { PlaceProbe p; for (uint64_t t = 1; t < 5000; t += 17) assert(p.Update(t, 0.3f, false) == PlaceProbe::None && p.Update(t, 0.03f, true) == PlaceProbe::None); assert(!p.Failed()); }
    {   // the track: repeated, overtaken, moved elsewhere, silence, a peer without a clock
        PartnerTrack t; assert(!t.At(5));
        t.Add(1000, 1, {0, 0, 0}); t.Add(1100, 101, {1, 0, 0}); t.Add(1110, 101, {9, 0, 0}); t.Add(1120, 51, {9, 0, 0});
        assert(std::fabs(t.At(1150)->pos.x - 0.5f) < 0.02f && std::fabs(t.At(1150)->speed - 10.f) < 0.1f);
        assert(std::fabs(t.At(9000)->pos.x - 2.2f) < 0.05f && t.At(9000)->speed == 0);   // holds 120 ms ahead
        t.Add(1200, 201, {60, 0, 0}); assert(t.At(1200)->pos.x == 60);                   // moved by a scene: straight there
        PartnerTrack o; o.Add(1000, 0, {}); o.Add(1050, 0, {1, 0, 0}); assert(o.At(1125)->pos.x > 0);
        PartnerTrack w; w.Add(10, 0xFFFFFFF0u, {}); w.Add(50, 24u, {0.1f, 0, 0}); assert(w.At(130)->pos.x > 0.03f);   // the counter wraps
    }
    {   // the game's own sum: on the level, and in the frame of something that has turned 90 degrees
        FramePlace f; f.local = {3, 1, 2}; assert(f.Sane() && f.OnWorld() && f.World().x == 3);
        f.parentPos = {10, 0, 0}; f.parentRot = {0, std::sqrt(.5f), 0, std::sqrt(.5f)};
        const Vec3 w = f.World(); assert(std::fabs(w.x - 12) < 1e-4f && std::fabs(w.z + 3) < 1e-4f && std::fabs(f.ParentYaw() - 1.5708f) < 1e-3f);
        const Vec3 s = f.LocalStep({0, 0, 1}); FramePlace g = f; g.local = {f.local.x + s.x, f.local.y + s.y, f.local.z + s.z};
        assert(std::fabs(g.World().z - w.z - 1) < 1e-4f && std::fabs(g.World().x - w.x) < 1e-4f);
        f.parentRot.w = 3; assert(!f.Sane());
    }
    std::puts("PASS: glide");
}
