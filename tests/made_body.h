// A made-up body for the tests: joints in the right places whose own axes lie any way.
#pragma once
#include "core/bodypose.h"
#include <memory>
#include <random>
#include <vector>
using namespace coop::bodypose;
struct Made { const char* name; int parent; V at; int joint; };
static std::unique_ptr<Rig> Body(unsigned seed, bool turned, float size, bool pelvisApart) {
    int digits[2][5][3] = {};
    std::vector<Made> m = {{"root", -1, {0, pelvisApart ? 0.95f : 0.f, 0}, -1}, {"main", 0, {0, 0.95f, 0}, -1}};   // pelvisApart: as in the game, legs and back hang from the first joint (log e95e8cfc)
    const auto add = [&](const char* n, int p, V v, int j) { m.push_back({n, p, v, j}); return int(m.size()) - 1; };
    const int pelvis = add("pelvis", pelvisApart ? 0 : 1, {0, 0.94f, 0}, Pelvis), hip = pelvisApart ? 0 : pelvis;
    const int a = add("spinea", hip, {0, 1.02f, 0}, SpineA), b = add("spineb", a, {0, 1.12f, 0.01f}, SpineB), c = add("spinec", b, {0, 1.22f, 0}, SpineC), d = add("spined", c, {0, 1.32f, -0.01f}, SpineD);
    const int k = add("neck", d, {0, 1.45f, 0}, Neck), h = add("heada", k, {0, 1.52f, 0.02f}, HeadA); const int hb = add("headb", h, {0, 1.58f, 0.03f}, HeadB); add("jaw", hb, {0, 1.55f, 0.08f}, -1);
    for (int s = 0; s < 2; ++s) {
        const float x = s ? -1.f : 1.f; const int o = s ? ClavR - ClavL : 0;
        const int cl = add("clav", d, {0.03f * x, 1.40f, 0}, ClavL + o), sh = add("sh", cl, {0.165f * x, 1.38f, -0.01f}, ShoulderL + o), tw = add("twist", sh, {0.25f * x, 1.27f, -0.01f}, -1);
        const int el = add("el", tw, {0.345f * x, 1.18f, -0.02f}, ElbowL + o), wr = add("wr", el, {0.51f * x, 1.00f, 0.02f}, WristL + o);
        for (int f = 0; f < 5; ++f) {   // three joints each: index, middle, ring, little, thumb
            const float z = f == 4 ? 0.06f : 0.06f - 0.022f * f; int up = wr;
            for (int i = 0; i < 3; ++i) { const float l = f == 4 ? 0.02f + 0.02f * i : 0.085f + 0.028f * i; up = add("finger", up, {(0.51f + 0.62f * l) * x, 1.f - 0.78f * l, z}, i ? -1 : f == 1 ? FingerL + o : f == 4 ? ThumbL + o : -1); digits[s][f][i] = up; }
        }
        const int ul = add("ul", hip, {0.09f * x, 0.92f, 0}, HipL + o), kn = add("kn", ul, {0.10f * x, 0.50f, 0.01f}, KneeL + o), an = add("an", kn, {0.10f * x, 0.085f, -0.02f}, AnkleL + o); add("ball", an, {0.11f * x, 0.02f, 0.11f}, BallL + o);
    }
    auto g = std::make_unique<Rig>(); g->n = int(m.size()); for (auto& i : g->at) i = -1;
    std::mt19937 r(seed); std::uniform_real_distribution<float> u(-1, 1); std::vector<Q> w;
    for (int i = 0; i < g->n; ++i) {   // each joint's own axes: anything
        V at = m[i].at * size; if (turned) at = {-at.x, at.y, -at.z};
        w.push_back(i ? Norm(Q{u(r), u(r), u(r), u(r)}) : Q{}); const int p = m[i].parent; const Q pq = p < 0 ? Q{} : w[p]; V pp = p < 0 ? V{} : m[p].at * size; if (turned) pp = {-pp.x, pp.y, -pp.z};
        const Q l = Norm(Back(pq) * w[i]); const V lp = Turn(Back(pq), at - pp); g->rest[i] = {{1, 1, 1, 0}, {l.x, l.y, l.z, l.w}, {lp.x, lp.y, lp.z, 0}}; g->parent[i] = int16_t(p); if (m[i].joint >= 0) g->at[m[i].joint] = int16_t(i);
    }
    for (int s = 0; s < 2; ++s) for (int f = 0; f < 5; ++f) for (int i = 0; i < 3; ++i) g->finger[s][f][i] = int16_t(digits[s][f][i]);
    g->Finish(); return g;
}
