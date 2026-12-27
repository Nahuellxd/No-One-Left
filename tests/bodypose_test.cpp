// Our own animations on a made-up body whose joints lie in arbitrary ways: feet and hands get where they should, nothing jumps,
// nothing goes through the floor. With a file name: writes the joints of every frame there (tools/bodypose_video.py draws them).
#include "made_body.h"
#include <cstdio>
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
static V At(const Rig& g, const Row* r, int j) { Q q; V p; g.WorldOf(r, g.at[j], q, p); if (g.turned) p = {-p.x, p.y, -p.z}; return p * (1 / g.size); }
int main(int argc, char** argv) {
    for (int form = 0; form < 4; ++form) {
        const auto g = Body(7 + form, form & 1, form & 2 ? 0.93f : 1.f, form & 2); CHECK(!g->wrong); if (g->wrong) { std::printf("%s\n", g->wrong); continue; }
        CHECK(g->turned == bool(form & 1));
        std::vector<Row> base(g->rest, g->rest + g->n), rows, last;
        Actor me, her; double now = 1000; float worst = 0, floor = 1, reach = 0; int shown = 0;
        FILE* out = argc > 1 && form == 0 ? std::fopen(argv[1], "w") : nullptr; std::vector<V> before[2];
        for (int f = 0; f < 60 * 22; ++f, now += 1000 / 60.0) {
            const float t = f / 60.f; Order a, b;
            if (t > 0.5f && t < 14.5f) a.what = Order::Down; else if (t >= 14.5f && t < 16.1f) a.what = Order::Up;
            a.speed = t > 4.5f && t < 8 ? 0.55f : 0;
            if (t > 9.5f && t < 14.5f) { b.what = Order::Helping; b.done = (t - 9.5f) / 5; b.away = 1.6f; b.turn = 25; b.face = 135.8f; a.cared = true; a.turn = 69; }
            const Order* o[2] = {&a, &b}; Actor* act[2] = {&me, &her};
            for (int who = 0; who < 2; ++who) {
                Pose p; float w = 0; rows = base; const bool on = act[who]->Go(now, *o[who], p, w);
                if (on) {
                    Solve(*g, p, rows.data()); ++shown;
                    for (int i = 0; i < g->n; ++i) { float l = 0; for (float v : rows[i].q) l += v * v; CHECK(std::fabs(l - 1) < 0.01f); }
                    for (int s = 0; s < 2; ++s) { const int k = s * (ClavR - ClavL); reach = std::max({reach, Len(At(*g, rows.data(), WristL + k) - p.hand[s].to), Len(At(*g, rows.data(), AnkleL + k) - p.foot[s].to)}); }
                }
                std::vector<V> now3; for (int j = 0; j < kJoints; ++j) { const V v = At(*g, rows.data(), j); now3.push_back(v); if (on) floor = std::min(floor, v.y); }
                if (on && w > 0.99f && !before[who].empty()) for (int j = 0; j < kJoints; ++j) worst = std::max(worst, Len(now3[j] - before[who][j]));
                before[who] = on && w > 0.99f ? now3 : std::vector<V>{};
                if (out) {   // as the game mixes it: joint by joint
                    for (int i = 0; i < g->n && on; ++i) { const Row& s = base[i]; Row& d = rows[i]; const Q q = Mix(Q{s.q[0], s.q[1], s.q[2], s.q[3]}, Q{d.q[0], d.q[1], d.q[2], d.q[3]}, w); d.q[0] = q.x; d.q[1] = q.y; d.q[2] = q.z; d.q[3] = q.w; for (int k = 0; k < 3; ++k) d.p[k] = s.p[k] + (d.p[k] - s.p[k]) * w; }
                    for (int j = 0; j < kJoints; ++j) { const V v = At(*g, rows.data(), j); std::fprintf(out, "%.4f %.4f %.4f ", v.x, v.y, v.z); } std::fprintf(out, "\n");
                }
            }
        }
        if (out) std::fclose(out);
        std::printf("form %d: %d poses, most a joint moves in a frame %.3f m, lowest joint %.3f m, hands and feet off by %.3f m at most\n", form, shown, worst, floor, reach);
        CHECK(shown > 1200); CHECK(worst < 0.10f); CHECK(floor > -0.03f); CHECK(reach < 0.15f);
        CHECK(!me.On() && !her.On()); CHECK(g->fingers[0] && g->fingers[1]);
    }
    {   // a body that is not one is refused
        auto g = Body(3, false, 1, false); g->at[KneeL] = -1; CHECK(g->Finish()); auto h = Body(3, false, 1, false); std::swap(h->at[ShoulderL], h->at[ShoulderR]); CHECK(h->Finish());
    }
    for (int form = 0; form < 4; ++form) {   // a hand that takes, two that search: over a body that stands or crouches, the feet where they were
        const auto g = Body(7 + form, form & 1, form & 2 ? 0.93f : 1.f, form & 2);
        for (bool low : {false, true}) for (auto kind : {Grab::Take, Grab::Search}) {
            std::vector<Row> base(g->rest, g->rest + g->n);
            if (low) Solve(*g, Help(3, 0.4f), base.data());
            Grab w; w.kind = kind; w.height = kind == Grab::Search ? 0.75f : low ? 0.2f : 0.55f; std::vector<V> before; float worst = 0, near = 9, legs = 0;
            for (float t = 0; t <= w.Length() + 0.05f; t += 1 / 60.f) {
                auto rows = base; SolveGrab(*g, w, t, rows.data()); std::vector<V> now; for (int j = 0; j < kJoints; ++j) now.push_back(At(*g, rows.data(), j));
                for (const auto& r : rows) { float l = 0; for (float v : r.q) l += v * v; CHECK(std::fabs(l - 1) < 0.01f); }
                if (!before.empty()) for (int j = 0; j < kJoints; ++j) worst = std::max(worst, Len(now[j] - before[j]));
                for (int j : {AnkleL, BallL, AnkleR, BallR}) legs = std::max(legs, Len(now[j] - At(*g, base.data(), j)));
                near = std::min(near, std::fabs(now[WristR].y - w.height)); if (GrabOut(w, t) > 0.99f) CHECK(now[WristR].z > now[SpineA].z + 0.25f);
                before = now;
            }
            float back = 0; for (int j = 0; j < kJoints; ++j) back = std::max(back, Len(before[j] - At(*g, base.data(), j)));
            std::printf("form %d %s %s: most in a frame %.3f m, hand %.2f m from the height of the thing, feet off by %.3f m, back to within %.3f m\n", form, low ? "low" : "standing", kind == Grab::Take ? "takes" : "searches", worst, near, legs, back);
            CHECK(worst < 0.12f); CHECK(near < 0.15f); CHECK(legs < 0.01f); CHECK(back < 0.001f);
        }
    }
    {   // from wherever one comes to help: the hands get to the shoulder and the flank, and the knees are not in the one who lies
        const auto g = Body(7, false, 1, false); std::vector<Row> lies(g->rest, g->rest + g->n), rows; Solve(*g, Hurt(10, 0, 0, 1, 0), lies.data());
        const auto off = [](V p, V a, V b) { const V d = b - a; return Len(p - (a + d * std::clamp(Dot(p - a, d) / Dot(d, d), 0.f, 1.f))); };
        const auto of = [&](int j) { return At(*g, lies.data(), j); }; float hold = 0, press = 0, near = 9, moved = 0;
        for (int from = 0; from < 360; from += 15) for (float away : {0.45f, 0.6f, 1.f, 1.6f, 2.f}) for (float aside : {-30.f, 0.f, 30.f}) {
            const float r = from * 0.0174533f; const V at{std::sin(r) * away, 0, std::cos(r) * away}; const float yaw = std::atan2(-at.x, -at.z) * 57.29578f - aside;
            Actor who; Order o; o.what = Order::Helping; o.away = away; o.turn = aside; o.face = -yaw; Pose p; float w = 0; double now = 1000;
            for (int i = 0; i < 120; ++i) who.Go(now += 1000 / 60.0, o, p, w);
            rows.assign(g->rest, g->rest + g->n); Solve(*g, p, rows.data());
            const auto world = [&](int j) { return Turn(About({0, 1, 0}, yaw), At(*g, rows.data(), j)) + at; };
            const float h = std::min({off(world(WristL), of(SpineD), of(ShoulderL)), off(world(WristL), of(SpineD), of(ShoulderR)), off(world(WristL), of(SpineA), of(SpineD))}), q = off(world(WristR), of(SpineA), of(SpineD));
            hold = std::max(hold, h); press = std::max(press, q);
            for (int j : {Pelvis, KneeL, KneeR, AnkleL, AnkleR}) for (auto [a, b] : {std::pair{Pelvis, SpineD}, {HipL, KneeL}, {HipR, KneeR}, {KneeL, AnkleL}, {KneeR, AnkleR}}) near = std::min(near, off(world(j), of(a), of(b)));
            moved = std::max(moved, Len(V{p.hips.x, 0, p.hips.z}));
            if (h > 0.21f || q > 0.27f) std::printf("from %d, %.2f m, aside %.0f: %.2f %.2f\n", from, away, aside, h, q);
        }
        std::printf("helping from all around: hand on the back %.2f m from its bones at most, on the flank %.2f m, legs of the two %.2f m apart at least, %.2f m aside at most\n", hold, press, near, moved);
        CHECK(hold < 0.21f); CHECK(press < 0.27f); CHECK(near > 0.10f); CHECK(moved < 1.85f);
    }
    std::printf(bad ? "bodypose: FAILED %d\n" : "bodypose: PASS\n", bad); return bad != 0;
}
