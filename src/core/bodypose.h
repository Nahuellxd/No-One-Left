// Animations of our own: knocked down, up again, and picking the partner up. None of them comes from the game or from another
// mod: they are written here as places of the hips, the chest, the head, the hands and the feet over time, and worked out for
// whatever body the game has, from the names, parents and rest pose of its joints. So the same movement fits Ellie and Dina.
// Game-free (tests/bodypose_test.cpp).
//
// Body space: x to its left, y up, z forward, 0 on the floor under it. Metres for a body whose hips are at 0.92.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace coop::bodypose {

struct V { float x = 0, y = 0, z = 0; };
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V Cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Len(V a) { return std::sqrt(Dot(a, a)); }
inline V Norm(V a, V other = {0, 1, 0}) { const float l = Len(a); return l > 1e-5f ? a * (1 / l) : other; }
inline V Mix(V a, V b, float t) { return a + (b - a) * t; }
inline float Ease(float t) { t = std::clamp(t, 0.f, 1.f); return t * t * (3 - 2 * t); }

struct Q { float x = 0, y = 0, z = 0, w = 1; };
inline Q operator*(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Q Back(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Q Norm(Q q) { const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); return l > 1e-6f ? Q{q.x / l, q.y / l, q.z / l, q.w / l} : Q{}; }
inline V Turn(Q q, V v) { const V u{q.x, q.y, q.z}, t = Cross(u, v) * 2; return v + t * q.w + Cross(u, t); }
inline Q About(V axis, float deg) { const float h = deg * 0.00872664626f, s = std::sin(h); return {axis.x * s, axis.y * s, axis.z * s, std::cos(h)}; }
inline Q Mix(Q a, Q b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}; d = -d; }
    float u = 1 - t, v = t; if (d < 0.9995f) { const float th = std::acos(d), s = std::sin(th); u = std::sin(u * th) / s; v = std::sin(v * th) / s; }
    return Norm(Q{a.x * u + b.x * v, a.y * u + b.y * v, a.z * u + b.z * v, a.w * u + b.w * v});
}
// The turn whose z looks along `main` and whose y is as near `side` as can be.
inline Q Frame(V main, V side) {
    const V z = Norm(main, {0, 0, 1}); V y = side - z * Dot(side, z); if (Len(y) < 1e-3f) y = Cross(z, std::fabs(z.x) < 0.8f ? V{1, 0, 0} : V{0, 0, 1}); y = Norm(y);
    const V x = Cross(y, z); const float m[3][3] = {{x.x, y.x, z.x}, {x.y, y.y, z.y}, {x.z, y.z, z.z}}, t = m[0][0] + m[1][1] + m[2][2]; Q q;
    if (t > 0) { const float s = std::sqrt(t + 1) * 2; q = {(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4}; }
    else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) { const float s = std::sqrt(1 + m[0][0] - m[1][1] - m[2][2]) * 2; q = {s / 4, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s}; }
    else if (m[1][1] > m[2][2]) { const float s = std::sqrt(1 + m[1][1] - m[0][0] - m[2][2]) * 2; q = {(m[0][1] + m[1][0]) / s, s / 4, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s}; }
    else { const float s = std::sqrt(1 + m[2][2] - m[0][0] - m[1][1]) * 2; q = {(m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, s / 4, (m[1][0] - m[0][1]) / s}; }
    return Norm(q);
}

// ---- the body
struct Row { float scale[4], q[4], p[4]; };   // one joint against its parent, as the game keeps it
static_assert(sizeof(Row) == 48);
constexpr int kMaxRows = 1024;
enum Joint : uint8_t { Pelvis, SpineA, SpineB, SpineC, SpineD, Neck, HeadA, HeadB,
                       ClavL, ShoulderL, ElbowL, WristL, FingerL, ThumbL, HipL, KneeL, AnkleL, BallL,
                       ClavR, ShoulderR, ElbowR, WristR, FingerR, ThumbR, HipR, KneeR, AnkleR, BallR, kJoints };
constexpr const char* kNames[kJoints] = {"pelvis", "spinea", "spineb", "spinec", "spined", "neck", "heada", "headb",
    "l_clavicle", "l_shoulder", "l_elbow", "l_wrist", "l_middlea", "l_thumba", "l_upper_leg", "l_knee", "l_ankle", "l_ball",
    "r_clavicle", "r_shoulder", "r_elbow", "r_wrist", "r_middlea", "r_thumba", "r_upper_leg", "r_knee", "r_ankle", "r_ball"};
constexpr bool Needed(int j) { return j != SpineB && j != SpineC && j != Pelvis && j != HeadA && j != ClavL && j != ClavR; }

struct Rig {
    uint32_t id = 0; int n = 0;
    int16_t parent[kMaxRows]; Row rest[kMaxRows]; bool ours[kMaxRows];   // ours: on the way from the hips to a joint we place
    int16_t finger[2][5][3]; bool fingers[2] = {};                       // index, middle, ring, little, thumb: three joints each, -1 = has none
    Q fingerQ[2][5][3]; V across[2];                                     // how they rest; the way they curl about
    Rig() { std::memset(finger, -1, sizeof finger); }
    int16_t at[kJoints]; int16_t hips = -1;                              // hips: the joint that carries legs and back
    Q restQ[kJoints]; V restP[kJoints]; Q hipsQ; V hipsOff; float size = 1; bool turned = false;
    const char* wrong = "empty";                                         // nullptr: usable

    void WorldOf(const Row* r, int i, Q& q, V& p) const {
        q = {}; p = {};
        for (int guard = 0; i >= 0 && guard < 64; i = parent[i], ++guard) { const Q l{r[i].q[0], r[i].q[1], r[i].q[2], r[i].q[3]}; p = Turn(l, p) + V{r[i].p[0], r[i].p[1], r[i].p[2]}; q = l * q; }
    }
    bool Above(int up, int i) const { for (int g = 0; i >= 0 && g < 64; i = parent[i], ++g) if (i == up) return true; return false; }
    // rows, parent[], rest[] and at[] are filled in; works out the rest and says what does not fit.
    const char* Finish() {
        for (int i = 0; i < n; ++i) {
            if (parent[i] < -1 || parent[i] >= n || parent[i] == i) return wrong = "parents out of range";
            float l = 0; for (float v : rest[i].q) l += v * v;
            if (!(std::fabs(l - 1) < 0.02f)) return wrong = "rest pose is not made of turns";
            for (int k = 0; k < 3; ++k) if (!(std::fabs(rest[i].p[k]) < 20)) return wrong = "rest pose out of range";
        }
        for (int j = 0; j < kJoints; ++j) { if (at[j] < 0 && Needed(j)) return wrong = kNames[j]; if (at[j] >= n) return wrong = kNames[j]; if (at[j] >= 0) WorldOf(rest, at[j], restQ[j], restP[j]); }
        hips = at[SpineA]; while (hips >= 0 && !(Above(hips, at[HipL]) && Above(hips, at[HipR]))) hips = parent[hips];
        if (hips < 0) return wrong = "legs and back have no joint in common";
        const int chain[][2] = {{ShoulderL, ElbowL}, {ElbowL, WristL}, {WristL, FingerL}, {WristL, ThumbL}, {HipL, KneeL}, {KneeL, AnkleL}, {AnkleL, BallL}, {ShoulderR, ElbowR}, {ElbowR, WristR}, {WristR, FingerR},
                                {WristR, ThumbR}, {HipR, KneeR}, {KneeR, AnkleR}, {AnkleR, BallR}, {SpineA, SpineD}, {SpineD, ShoulderL}, {SpineD, ShoulderR}, {SpineD, Neck}, {Neck, HeadB}};
        for (const auto& c : chain) if (!Above(at[c[0]], at[c[1]]) || at[c[0]] == at[c[1]]) return wrong = kNames[c[1]];
        const V mid = Mix(restP[HipL], restP[HipR], 0.5f), toes = Mix(restP[BallL] - restP[AnkleL], restP[BallR] - restP[AnkleR], 0.5f);
        if (mid.y < 0.6f || mid.y > 1.3f || restP[HeadB].y < mid.y + 0.35f) return wrong = "the rest pose does not stand";
        const bool left = restP[ShoulderL].x > restP[ShoulderR].x, front = toes.z > 0;
        if (left != front || std::fabs(toes.z) < 0.03f) return wrong = "left and forward do not fit";
        turned = !front; size = mid.y / 0.92f;
        V p; WorldOf(rest, hips, hipsQ, p); hipsOff = p - mid;
        std::memset(ours, 0, sizeof ours);
        for (int j = 0; j < kJoints; ++j) if (at[j] >= 0 && j != FingerL && j != FingerR && j != ThumbL && j != ThumbR) for (int i = at[j], g = 0; i >= 0 && i != hips && g < 64; i = parent[i], ++g) if (Above(hips, i)) ours[i] = true;
        for (int k = 0; k < 2; ++k) {   // optional: a hand without them keeps the game's
            const int o = k ? ClavR - ClavL : 0, wrist = at[WristL + o]; fingers[k] = true;
            const V main = Norm(restP[FingerL + o] - restP[WristL + o]), thumb = restP[ThumbL + o] - restP[WristL + o]; across[k] = Norm(thumb - main * Dot(thumb, main)) * (k ? 1.f : -1.f);
            for (int f = 0; f < 5; ++f) for (int i = 0; i < 3; ++i) { const int j = finger[k][f][i]; if (j < 0 || j >= n || !Above(wrist, j) || j == wrist) fingers[k] = false; else { V where; WorldOf(rest, j, fingerQ[k][f][i], where); } }
            if (fingers[k]) for (auto& f : finger[k]) for (int i = f[2], g = 0; i != wrist && g < 64; i = parent[i], ++g) ours[i] = true;
        }
        return wrong = nullptr;
    }
};

struct Limb { V to; Q end; V bend; };             // where the wrist or ankle goes, how the hand or foot lies, which way the elbow or knee points
struct Pose {
    V hips; Q low, chest, head; Limb hand[2], foot[2];
    float wound = 0, press = 0;        // how much of the right hand is held to the wound (it then goes along with the belly); how hard
    float rests = 0;                   // how much its weight is on the hands that touch the ground
    float shrug[2] = {}, curl[2] = {18, 18};   // shoulders pushed up, fingers bent: degrees
};   // 0 left, 1 right. low, chest, head: turned from standing straight
inline Limb Mix(const Limb& a, const Limb& b, float t) { return {Mix(a.to, b.to, t), Mix(a.end, b.end, t), Norm(Mix(a.bend, b.bend, t), a.bend)}; }
inline Pose Mix(const Pose& a, const Pose& b, float t) {
    Pose o; o.hips = Mix(a.hips, b.hips, t); o.low = Mix(a.low, b.low, t); o.chest = Mix(a.chest, b.chest, t); o.head = Mix(a.head, b.head, t);
    for (int s = 0; s < 2; ++s) { o.hand[s] = Mix(a.hand[s], b.hand[s], t); o.foot[s] = Mix(a.foot[s], b.foot[s], t); o.shrug[s] = a.shrug[s] + (b.shrug[s] - a.shrug[s]) * t; o.curl[s] = a.curl[s] + (b.curl[s] - a.curl[s]) * t; }
    o.wound = a.wound + (b.wound - a.wound) * t; o.press = a.press + (b.press - a.press) * t; o.rests = a.rests + (b.rests - a.rests) * t;
    return o;
}
// The pose turned about the upright through the body's origin, and moved.
inline Pose Moved(Pose p, float turnDeg, V by) {
    const Q t = About({0, 1, 0}, turnDeg); const auto at = [&](V& v) { v = Turn(t, v) + by; };
    at(p.hips); p.low = t * p.low; p.chest = t * p.chest; p.head = t * p.head;
    for (int s = 0; s < 2; ++s) for (Limb* l : {&p.hand[s], &p.foot[s]}) { at(l->to); l->end = t * l->end; l->bend = Turn(t, l->bend); }
    return p;
}

// `rows` holds the pose the game made; the joints we place are replaced, the rest (face, fingers, what she carries) stay.
inline void Solve(const Rig& g, Pose p, Row* rows) {
    if (g.turned) { p = Moved(p, 180, {}); const Q t = About({0, 1, 0}, -180); p.low = p.low * t; p.chest = p.chest * t; p.head = p.head * t; }   // these are against the rest pose, which is turned too
    for (int i = 0; i < g.n; ++i) if (g.ours[i]) rows[i] = g.rest[i];
    const float s = g.size;
    const auto put = [&](int i, Q q) { Q pq; V pp; g.WorldOf(rows, g.parent[i], pq, pp); const Q l = Norm(Back(pq) * q); rows[i].q[0] = l.x; rows[i].q[1] = l.y; rows[i].q[2] = l.z; rows[i].q[3] = l.w; };
    const auto turn = [&](int j, Q delta) { if (g.at[j] >= 0) put(g.at[j], delta * g.restQ[j]); };
    {   // hips
        Q pq; V pp; g.WorldOf(rows, g.parent[g.hips], pq, pp); const V l = Turn(Back(pq), p.hips * s + Turn(p.low, g.hipsOff) - pp);
        rows[g.hips].p[0] = l.x; rows[g.hips].p[1] = l.y; rows[g.hips].p[2] = l.z; put(g.hips, p.low * g.hipsQ);
    }
    if (g.at[Pelvis] >= 0 && g.at[Pelvis] != g.hips) turn(Pelvis, p.low);
    constexpr int back[] = {SpineA, SpineB, SpineC, SpineD}; const float f = g.turned ? -1.f : 1.f;
    const auto clav = [&](int k) { return p.chest * About({0, 0, 1}, p.shrug[k] * (k ? -1.f : 1.f)); };
    for (int pass = 0; ; ++pass) {   // a hand that leans on the ground must reach it: the chest comes down as far as it takes
        for (int k = 0; k < 4; ++k) turn(back[k], Mix(p.low, p.chest, 0.4f + 0.2f * k));
        float more = 0;
        for (int k = 0; k < 2; ++k) {
            const int o = k ? ClavR - ClavL : 0; const float on = p.rests * Ease((0.17f - p.hand[k].to.y) / 0.10f); if (on <= 0) continue;
            turn(ClavL + o, clav(k)); Q q; V from; g.WorldOf(rows, g.at[ShoulderL + o], q, from);
            const float arm = Len(g.restP[ElbowL + o] - g.restP[ShoulderL + o]) + Len(g.restP[WristL + o] - g.restP[ElbowL + o]);
            more = std::max(more, on * (Len(p.hand[k].to * s - from) - arm * 0.975f));
        }
        if (more < 0.001f || pass >= 5) break;
        p.chest = About(Turn(p.chest, {f, 0, 0}), std::min(more * 150, 9.f)) * p.chest;
    }
    turn(Neck, Mix(p.chest, p.head, 0.45f)); turn(HeadA, Mix(p.chest, p.head, 0.8f)); turn(HeadB, p.head);
    // Toes that would go through the ground lift the ankle.
    const auto clear = [&](Limb l, int k) { const int o = k ? ClavR - ClavL : 0; const float toe = l.to.y + Turn(l.end, {0, 0, 1}).y * Len(g.restP[BallL + o] - g.restP[AnkleL + o]) / s; if (toe < 0.015f) l.to.y += 0.015f - toe; return l; };
    const auto limb = [&](int a, int b, int c, V restBend, const Limb& l, Q restEnd) {
        Q q; V from; g.WorldOf(rows, g.at[a], q, from);
        const float l1 = Len(g.restP[b] - g.restP[a]), l2 = Len(g.restP[c] - g.restP[b]);
        const V way = l.to * s - from, dir = Norm(way, {0, -1, 0}); const float d = std::clamp(Len(way), std::fabs(l1 - l2) + 0.02f, (l1 + l2) * 0.995f);
        const V side = Norm(l.bend - dir * Dot(l.bend, dir), {0, 0, 1}); const float x = (l1 * l1 - l2 * l2 + d * d) / (2 * d), y = std::sqrt(std::max(0.f, l1 * l1 - x * x));
        const V mid = from + dir * x + side * y, end = from + dir * d;
        turn(a, Frame(mid - from, l.bend) * Back(Frame(g.restP[b] - g.restP[a], restBend)));
        turn(b, Frame(end - mid, l.bend) * Back(Frame(g.restP[c] - g.restP[b], restBend)));
        turn(c, l.end * Back(restEnd));
    };
    for (int k = 0; k < 2; ++k) {
        const int o = k ? ClavR - ClavL : 0;
        turn(ClavL + o, clav(k));
        limb(ShoulderL + o, ElbowL + o, WristL + o, {0, 0, -f}, p.hand[k], Frame(g.restP[FingerL + o] - g.restP[WristL + o], g.restP[ThumbL + o] - g.restP[WristL + o]));
        if (g.fingers[k]) {   // each joint bends a little more than the one before, the little finger more than the first
            const int w = WristL + o; const Q hand = p.hand[k].end * Back(Frame(g.restP[FingerL + o] - g.restP[w], g.restP[ThumbL + o] - g.restP[w]));
            constexpr float more[3] = {0.8f, 2.0f, 2.8f}, each[5] = {0.85f, 1.f, 1.12f, 1.25f, 0.25f};
            for (int f = 0; f < 5; ++f) for (int i = 0; i < 3; ++i) put(g.finger[k][f][i], hand * About(g.across[k], p.curl[k] * more[i] * each[f]) * g.fingerQ[k][f][i]);
        }
        limb(HipL + o, KneeL + o, AnkleL + o, {0, 0, f}, clear(p.foot[k], k), Frame(g.restP[BallL + o] - g.restP[AnkleL + o], {0, 1, 0}));
    }
}

// ---- the movements. Hands: Frame(fingers, thumb). Feet: Frame(toes, top of the foot).
inline Q Lean(float fwd, float turn = 0, float tilt = 0) { return About({0, 1, 0}, turn) * About({1, 0, 0}, fwd) * About({0, 0, 1}, tilt); }
constexpr float kSide[2] = {1, -1};
inline V OnBody(const Pose& p, V at) { return p.hips + Turn(p.chest, at); }     // a place on the belly or chest
inline Limb Wound(const Pose& p, float press = 0) {                                 // the right hand held to the belly
    return {OnBody(p, {-0.06f, 0.17f, 0.135f - press}), Mix(p.low, p.chest, 0.5f) * Frame({0.92f, -0.1f, 0.25f}, {0.1f, 1, 0.1f}), Turn(p.chest, {-0.8f, -0.45f, -0.35f})};
}
inline Limb OnFloor(int s, V at) { return {at, Frame({-0.2f * kSide[s], -0.12f, 1}, {-kSide[s], -0.05f, -0.2f}), {0.55f * kSide[s], 0.1f, -0.8f}}; }   // a palm on the ground
inline Limb Knelt(int s, float x, float z) { return {{x, 0.085f, z - 0.41f}, Frame({0.05f * kSide[s], -0.35f, -1}, {0, -1, 0.35f}), {0.08f * kSide[s], -1, 0.75f}}; }      // that knee on the ground under z
inline Limb Planted(int s, V at, float out = 8) { return {at, About({0, 1, 0}, out * kSide[s]) * Frame({0, -0.25f, 1}, {0, 1, 0.25f}), {0.15f * kSide[s], 0.35f, 1}}; }

struct Beat { float t; Pose p; };
// Through all the beats without stopping at any and without going past one (a curve with the slopes of Fritsch and Carlson).
// v8.33 came to rest at every beat, which made it look stiff.
template <size_t N> Pose Play(Beat (&b)[N], float t) {
    static_assert(sizeof(Pose) % 4 == 0); constexpr int M = sizeof(Pose) / 4; constexpr int turns[] = {3, 7, 11, 18, 28, 38, 48};   // where the turns stand
    static_assert(offsetof(Pose, low) == 12 && offsetof(Pose, hand) == 60 && offsetof(Limb, end) == 12 && sizeof(Limb) == 40);
    if (t <= b[0].t) return b[0].p;
    if (t >= b[N - 1].t) return b[N - 1].p;
    size_t k = 1; while (t >= b[k].t) ++k;
    float v[4][M]; float at[4]; const int from = int(k) - 2;
    for (int i = 0; i < 4; ++i) { const int w = std::clamp(from + i, 0, int(N) - 1); at[i] = b[w].t; std::memcpy(v[i], &b[w].p, sizeof(Pose)); }
    for (int i = 1; i < 4; ++i) for (int q : turns) { float d = 0; for (int c = 0; c < 4; ++c) d += v[i][q + c] * v[i - 1][q + c]; if (d < 0) for (int c = 0; c < 4; ++c) v[i][q + c] = -v[i][q + c]; }
    const float h = at[2] - at[1], u = (t - at[1]) / h; float o[M];
    const auto slope = [](float d0, float d1, float h0, float h1) { return h0 <= 0 || h1 <= 0 || d0 * d1 <= 0 ? 0.f : 3 * (h0 + h1) / ((2 * h1 + h0) / d0 + (h1 + 2 * h0) / d1); };
    for (int c = 0; c < M; ++c) {
        const float d = (v[2][c] - v[1][c]) / h, d0 = at[1] > at[0] ? (v[1][c] - v[0][c]) / (at[1] - at[0]) : 0, d2 = at[3] > at[2] ? (v[3][c] - v[2][c]) / (at[3] - at[2]) : 0;
        const float m1 = slope(d0, d, at[1] - at[0], h), m2 = slope(d, d2, h, at[3] - at[2]);
        o[c] = v[1][c] * (1 + 2 * u) * (1 - u) * (1 - u) + m1 * h * u * (1 - u) * (1 - u) + v[2][c] * u * u * (3 - 2 * u) + m2 * h * u * u * (u - 1);
    }
    Pose p; std::memcpy(&p, o, sizeof p); p.low = Norm(p.low); p.chest = Norm(p.chest); p.head = Norm(p.head);
    for (int i = 0; i < 2; ++i) { p.hand[i].end = Norm(p.hand[i].end); p.foot[i].end = Norm(p.foot[i].end); }
    return p;
}
inline float Drift(float t, float seed) { return 0.5f * std::sin(t + seed) + 0.3f * std::sin(t * 2.17f + seed * 2.1f) + 0.2f * std::sin(t * 3.71f + seed * 0.7f); }   // never the same twice
inline float Breath(float t) {   // -1 .. 1: in fast, out slowly, not quite even
    float f = t * 0.52f + 0.10f * std::sin(t * 0.6f); f -= std::floor(f); return 2 * (f < 0.36f ? Ease(f / 0.36f) : 1 - Ease((f - 0.36f) / 0.64f)) - 1;
}
inline float Bump(float t, float from, float to) { return t <= from || t >= to ? 0.f : 0.5f - 0.5f * std::cos((t - from) / (to - from) * 6.2831853f); }

// Hurt, on both knees and one hand, the other on the wound. t: seconds; way: metres crawled so far; go: 0 still .. 1 crawling.
// care: the partner is at it; look: where the partner is, degrees to the left.
constexpr float kStride = 0.60f;
inline Pose Hurt(float t, float way = 0, float go = 0, float care = 0, float look = 0) {
    const float breath = Breath(t), still = 1 - go, sway = Drift(t * 0.7f, 1), slow = Drift(t * 0.45f, 4);
    const float pain = std::pow(std::max(0.f, std::sin(t * 0.74f + 0.6f)), 8.f) * (0.75f + 0.25f * std::sin(t * 0.31f)), shake = std::sin(t * 47) * (0.25f + pain) + std::sin(t * 31 + 1) * 0.3f;   // cramps, and an arm that will not carry much longer
    const float cycle = way / kStride;
    // One limb of the crawl: on the ground for `on` of the time, then quickly forward. x: how far along its reach, y: how high, z: 0..1 in the air
    const auto step = [&](float at, float on) {
        float f = cycle + at; f -= std::floor(f); if (f < on) return V{0.5f - f / on, 0, 0};
        const float a = (f - on) / (1 - on); return V{-0.5f + Ease(a), std::sin(a * 3.14159f), std::sin(a * 3.14159f)};
    };
    const V hl = step(0, 0.64f), hr = step(0.46f, 0.52f), kl = step(0.60f, 0.66f), kr = step(0.12f, 0.66f);   // the hand on the hurt side comes down late and leaves early
    const float w = cycle * 6.2831853f, heave = std::sin(2 * w + 0.6f) * go, roll = std::sin(w + 0.4f) * go;
    Pose p;
    p.hips = {0.022f + 0.010f * sway + 0.025f * roll, 0.462f - 0.030f * pain + 0.004f * breath + 0.010f * heave, -0.235f + 0.012f * Drift(t * 0.6f, 9) * still - 0.02f * pain + 0.014f * std::sin(2 * w) * go};
    p.low = Lean(66 + 4 * pain + 1.2f * breath + 2 * heave, 5 * roll + 2 * sway * still, 5 * roll + 1.5f * slow);
    p.chest = Lean(85 - 2.6f * breath + 7 * pain + 3 * go + 2 * heave, -5 + 7 * roll + 2.5f * slow * still, (-8 + 2.5f * sway) * still - 5 * roll + 0.25f * shake * still);
    const float up = std::max(0.f, Drift(t * 0.55f, 2.5f) - 0.25f) * 1.6f * still * (1 - pain);          // now and then the head comes up to see
    p.head = Lean(103 - 4 * breath + 10 * pain - 40 * go - 30 * up - 22 * care + 3 * heave, 14 * slow * still + look * care * 0.75f - 4 * roll, -5 + 4 * sway + 5 * pain);
    p.hand[0] = OnFloor(0, V{0.175f, 0.058f + 0.075f * hl.y * go, 0.25f - 0.03f * go + 0.27f * hl.x * go});
    p.hand[0].end = p.hand[0].end * About({1, 0, 0}, 26 * hl.z * go); p.hand[0].bend = {0.60f + 0.03f * shake * still, 0.1f, -0.8f};
    p.hand[1] = OnFloor(1, V{-0.18f + 0.03f * hr.y, 0.058f + 0.095f * hr.y, 0.20f + 0.22f * hr.x}); p.hand[1].end = p.hand[1].end * About({1, 0, 0}, 30 * hr.z);
    p.rests = 1; p.wound = Ease(1 - go); p.press = 0.012f * pain + 0.004f * breath;
    p.shrug[0] = 9 + 5 * pain - 5 * hl.y * go; p.shrug[1] = 2 + 5 * go * (1 - hr.y);
    p.curl[0] = 5 + 22 * pain + 10 * hl.y * go; p.curl[1] = (17 + 12 * pain) * still + (6 + 14 * hr.y) * go;
    p.foot[0] = Knelt(0, 0.125f, -0.215f + 0.28f * kl.x * go); p.foot[1] = Knelt(1, -0.125f, -0.27f + 0.26f * kr.x * go - 0.03f * pain);
    p.foot[0].to.y += 0.045f * kl.y * go; p.foot[1].to.y += 0.030f * kr.y * go;                          // that leg is dragged more than lifted
    return p;
}
inline Pose Knees(V hips, Q low, Q chest, Q head) { Pose p; p.hips = hips; p.low = low; p.chest = chest; p.head = head; p.wound = 1; p.foot[0] = Knelt(0, 0.125f, hips.z + 0.02f); p.foot[1] = Knelt(1, -0.125f, hips.z - 0.03f); p.hand[1] = Wound(p); return p; }
// Hit: folds over the wound, a step to catch itself that does not hold, the knees give way, a moment upright on them, forward onto one hand.
constexpr float kFallS = 2.0f;
inline Pose Fall(float t) {
    Pose a; a.hips = {0, 0.85f, -0.09f}; a.low = Lean(16, 4); a.chest = Lean(40, -8, -3); a.head = Lean(30, -4); a.wound = 1; a.press = 0.015f; a.shrug[0] = 8; a.shrug[1] = 10; a.curl[0] = 26; a.curl[1] = 22;
    a.hand[1] = Wound(a); a.hand[0] = {OnBody(a, {0.12f, 0.16f, 0.19f}), a.chest * Frame({-0.9f, -0.2f, 0.3f}, {-0.1f, 1, 0.1f}), Turn(a.chest, {0.9f, -0.3f, -0.3f})};
    a.foot[0] = Planted(0, {0.12f, 0.085f, 0.04f}); a.foot[1] = Planted(1, {-0.13f, 0.085f, -0.12f}, 14);
    Pose b = a; b.hips = {0.035f, 0.79f, 0.00f}; b.low = Lean(20, -6, 3); b.chest = Lean(33, 6, 4); b.head = Lean(14, 12, 3); b.hand[0] = {{0.40f, 0.86f, 0.24f}, Frame({0.45f, -0.25f, 0.8f}, {-0.3f, 0.9f, 0.3f}), {0.6f, -0.5f, -0.5f}}; b.curl[0] = 12;
    b.foot[0] = Planted(0, {0.14f, 0.12f, 0.08f}); b.foot[1] = {{-0.13f, 0.12f, -0.16f}, Frame({0, -0.6f, 0.8f}, {0, 0.8f, 0.6f}), {-0.1f, 0, 1}};
    Pose c = b; c.hips = {0.05f, 0.665f, -0.04f}; c.low = Lean(18, 2, 5); c.chest = Lean(26, 10, 7); c.head = Lean(16, 8, 6); c.hand[0] = {{0.42f, 0.66f, 0.18f}, Frame({0.4f, -0.5f, 0.75f}, {-0.5f, 0.7f, 0.4f}), {0.7f, -0.2f, -0.6f}};
    c.foot[0] = Planted(0, {0.14f, 0.10f, 0.06f}); c.foot[1] = {{-0.13f, 0.15f, -0.42f}, Frame({0, -0.9f, 0.45f}, {0, 0.3f, 1}), {0, -0.3f, 1}};
    Pose d = Knees({0.03f, 0.462f, -0.19f}, Lean(-2, 2, 2), Lean(14, 4, 4), Lean(26, 2, 3)); d.press = 0.015f; d.shrug[0] = 6; d.hand[0] = {{0.33f, 0.50f, 0.05f}, Frame({0.15f, -0.8f, 0.55f}, {-0.6f, 0.1f, 0.7f}), {0.7f, -0.1f, -0.7f}}; d.curl[0] = 20;
    d.foot[0] = {{0.13f, 0.16f, -0.38f}, Frame({0.03f, -0.75f, -0.45f}, {0, -0.5f, 0.8f}), {0.06f, -0.6f, 1}};
    Pose e = Knees({0.015f, 0.485f, -0.215f}, Lean(3, -1), Lean(23, -2, -2), Lean(44, -4, -2)); e.shrug[0] = 3; e.hand[0] = {{0.29f, 0.47f, 0.04f}, Frame({0.05f, -0.85f, 0.5f}, {-0.6f, 0.1f, 0.7f}), {0.7f, -0.1f, -0.7f}}; e.curl[0] = 24;
    Pose f = Knees({0.02f, 0.475f, -0.215f}, Lean(34), Lean(58, -4, -4), Lean(50, 0, -3)); f.shrug[0] = 10; f.hand[0] = {{0.22f, 0.22f, 0.31f}, Frame({-0.1f, -0.05f, 1}, {-1, 0, 0}), {0.7f, 0.1f, -0.7f}}; f.curl[0] = 4;
    Pose g = Hurt(kFallS); g.hips = {0.03f, 0.435f, -0.205f}; g.low = Lean(70); g.chest = Lean(94, -4, -9); g.head = Lean(84, -4, -6); g.press = 0.018f; g.shrug[0] = 18; g.curl[0] = 2; g.hand[0].bend = {0.95f, 0.2f, -0.5f};
    Beat k[] = {{0, a}, {0.24f, b}, {0.46f, c}, {0.74f, d}, {1.02f, e}, {1.24f, f}, {1.46f, g}, {kFallS, Hurt(kFallS)}};
    return Play(k, t);
}
// Up again: pushes off the hand, sits back on the heels, one foot forward, a hand on that knee, up, and a step to find its balance.
constexpr float kRiseS = 1.9f, kRiseShown = 1.42f;
inline Pose Rise(float t) {
    Pose a = Hurt(0);
    Pose b = a; b.hips = {0.03f, 0.435f, -0.25f}; b.low = Lean(48, 2, 2); b.chest = Lean(66, 3, -4); b.head = Lean(58, 6); b.hand[0] = {{0.19f, 0.075f, 0.20f}, Frame({-0.2f, -0.5f, 0.85f}, {-1, 0, -0.2f}), {0.8f, 0.1f, -0.6f}}; b.shrug[0] = 14; b.curl[0] = 3; b.press = 0.01f; b.rests = 0.4f;
    Pose c = Knees({-0.02f, 0.455f, -0.25f}, Lean(10, 3, -3), Lean(32, 6, -5), Lean(24, 8)); c.hand[0] = {{0.24f, 0.33f, 0.13f}, Frame({-0.1f, -0.5f, 0.8f}, {-1, 0, 0}), {0.7f, 0.1f, -0.7f}}; c.foot[0] = {{0.15f, 0.17f, -0.16f}, Frame({0, -0.35f, 1}, {0, 1, 0.35f}), {0.5f, 0.6f, 1}}; c.foot[1] = {{-0.125f, 0.10f, -0.68f}, Knelt(1, 0, 0).end, {0, -1, 0.8f}};
    Pose d = c; d.hips = {0.01f, 0.50f, -0.17f}; d.low = Lean(20, 3); d.chest = Lean(45, 6, 2); d.head = Lean(20, 4); d.foot[0] = Planted(0, {0.14f, 0.085f, 0.16f}); d.hand[0] = {{0.15f, 0.56f, 0.21f}, Frame({-0.25f, -0.55f, 0.8f}, {-0.9f, 0.2f, -0.2f}), {0.8f, 0.3f, -0.6f}}; d.shrug[0] = 12; d.curl[0] = 20;
    d.foot[1] = {{-0.13f, 0.17f, -0.55f}, Frame({0, -0.9f, 0.45f}, {0, 0.3f, 1}), {0, -0.6f, 1}};
    Pose e = d; e.hips = {0.03f, 0.67f, -0.05f}; e.low = Lean(26, 2, 2); e.chest = Lean(47, 2, 2); e.head = Lean(12); e.shrug[0] = 15; e.foot[1] = {{-0.13f, 0.17f, -0.40f}, Frame({0, -0.8f, 0.6f}, {0, 0.6f, 0.8f}), {0, -0.1f, 1}}; e.hand[0].to = {0.16f, 0.60f, 0.20f};
    Pose f = e; f.hips = {0.02f, 0.83f, -0.02f}; f.low = Lean(12, 0, 1); f.chest = Lean(24, -3, -1); f.head = Lean(4); f.shrug[0] = 3; f.press = 0; f.foot[1] = Planted(1, {-0.13f, 0.10f, -0.02f}); f.hand[0] = {{0.29f, 0.76f, 0.08f}, Frame({0, -0.9f, 0.4f}, {-0.5f, 0.2f, 0.8f}), {0.4f, 0, -0.9f}};
    Beat k[] = {{0, a}, {0.24f, b}, {0.60f, c}, {0.88f, d}, {1.18f, e}, {kRiseS - 0.25f, f}};
    return Play(k, t);
}
// Down on one knee beside the partner. A hand on the back, a look at the face, then work on the wound with the weight behind it,
// a glance around for danger, on with it; at the end under the arm and up together. done: 0 .. 1 of the time it takes.
constexpr float kKneelS = 0.75f;
// Where to kneel by who is down, and where its shoulder and flank are from there. It lies as Hurt has it.
struct Beside { V at; float turn = 0; V hold{0.165f, 0.605f, 0.46f}, press{-0.10f, 0.465f, 0.40f}; };
// turn, away: where it is from us (degrees to the left, metres); face: how far to the left of our way it looks; side: 1 we are on its left, -1 right, 0 not said yet.
inline Beside FindPlace(float turn, float away, float face, int& side) {
    constexpr float reach = 0.57f; constexpr V middle{0.03f, 0, 0.08f};
    const auto rad = [](float d) { return d * 0.0174533f; };
    const auto spin = [&](V v, float d) { const float c = std::cos(rad(d)), s = std::sin(rad(d)); return V{v.x * c + v.z * s, v.y, v.z * c - v.x * s}; };
    const V other{std::sin(rad(turn)) * away, 0, std::cos(rad(turn)) * away}, centre = other + spin(middle, face), from = spin(centre * -1.f, -face);
    if (!side) side = from.x >= 0 ? 1 : -1;
    float where = std::atan2(from.x * side, from.z) * 57.29578f; if (where < -90) where += 360;   // 0 before its head, 90 beside it, 180 behind it
    where = std::clamp(where, 65.f, 115.f) * side;                                              // from its front or its feet: round to its side
    Beside b; b.at = centre + spin({std::sin(rad(where)) * reach, 0, std::cos(rad(where)) * reach}, face);
    if (const float l = Len(b.at); l > 1.75f) b.at = b.at * (1.75f / l);
    const V to = centre - b.at; b.turn = std::atan2(to.x, to.z) * 57.29578f;
    const auto seen = [&](V v) { return spin(other + spin(v, face) - b.at, -b.turn); };
    b.hold = seen(side > 0 ? V{0.19f, 0.645f, 0.20f} : V{-0.08f, 0.605f, -0.07f}); b.press = seen({0.03f + 0.205f * side, 0.46f, side > 0 ? 0.0f : 0.11f});
    return b;
}
inline Pose Help(float t, float done, float after = 0, const Beside& by = {}) {
    const auto work = [&by](float t) {
        const float c = t < 0.9f ? 0 : std::fmod(t - 0.9f, 4.2f);   // one round: press 0 .. 1.6, look around 1.7 .. 2.6, press again
        const float glance = Bump(c, 1.65f, 2.75f), face = Bump(c, 3.3f, 4.2f) + (t < 1.3f ? Bump(t, 0.35f, 1.3f) : 0), on = Ease((t - 0.9f) / 0.4f) * (1 - glance);
        const float push = on * (Bump(c, 0, 0.52f) + 0.8f * Bump(c, 0.50f, 1.02f) + Bump(c, 1.0f, 1.62f) + 0.9f * Bump(c, 2.7f, 3.2f) + Bump(c, 3.2f, 3.8f)), rub = Bump(c, 3.1f, 4.1f) * std::sin(c * 9), br = Breath(t * 0.8f);
        Pose p; p.hips = {0.012f * Drift(t, 3), 0.478f - 0.008f * push, -0.085f + 0.022f * push - 0.02f * glance};
        p.low = Lean(15 + 4 * push, -4 + 5 * glance); p.chest = Lean(41 + 8 * push - 8 * glance - 1.5f * br, -10 - 5 * push + 14 * glance, -2 - 2 * push); p.head = Lean(60 + 4 * push - 48 * glance - 20 * face, 5 * Drift(t * 0.8f, 6) + 52 * glance + 12 * face, 3 * Drift(t, 2) - 5 * face);
        p.hand[0] = {by.hold + V{0.03f * rub, -0.006f * push, 0.015f * rub}, Frame({-0.35f, -0.35f, 1}, {-0.9f, 0.1f, -0.25f}), {0.75f, -0.2f, -0.5f}};
        p.hand[1] = {by.press + V{0.008f * Drift(t * 3, 5), -0.045f * push + 0.015f * glance, 0.025f * push - 0.01f * glance}, Frame({0.35f, -0.35f - 0.15f * push, 1}, {0.75f, 0.55f, 0.1f}), {-0.75f, -0.25f, -0.5f}};
        p.shrug[0] = 3; p.shrug[1] = 2 + 8 * push; p.curl[0] = 14; p.curl[1] = 12 + 14 * push;
        p.foot[0] = Knelt(0, 0.12f, -0.095f); p.foot[1] = Planted(1, {-0.15f, 0.085f, 0.24f});
        return p;
    };
    Pose a; a.hips = {-0.02f, 0.74f, -0.08f}; a.low = Lean(20, -3); a.chest = Lean(42, -4); a.head = Lean(24); a.curl[0] = 12; a.curl[1] = 14;
    a.hand[0] = {{0.27f, 0.70f, 0.32f}, Frame({-0.1f, -0.4f, 0.9f}, {-0.9f, 0.2f, 0}), {0.6f, -0.1f, -0.7f}}; a.hand[1] = {{-0.26f, 0.62f, 0.25f}, Frame({0.1f, -0.5f, 0.9f}, {0.9f, 0.2f, 0}), {-0.6f, -0.1f, -0.7f}};
    a.foot[0] = {{0.12f, 0.15f, -0.30f}, Frame({0, -0.7f, 0.7f}, {0, 0.6f, 0.75f}), {0.1f, 0, 1}}; a.foot[1] = Planted(1, {-0.15f, 0.12f, 0.20f});
    Pose b = work(kKneelS); b.hips.y -= 0.022f; b.chest = Lean(47, -8); b.hand[0].to.y += 0.05f; b.hand[1].to = b.hand[1].to + V{-0.05f, 0.10f, -0.08f};   // the knee lands
    Pose p; const float in = kKneelS * 0.62f;
    if (t < kKneelS + 0.25f) { Beat k[] = {{0, a}, {in, b}, {kKneelS + 0.25f, work(kKneelS + 0.25f)}}; p = Play(k, t); } else p = work(t);
    const float lift = Ease((done - 0.84f) / 0.16f);
    if (lift > 0 || after > 0) {   // takes hold under the arm, leans back, and up
        Pose h = work(0.9f); h.hips = {0, 0.50f, -0.12f}; h.low = Lean(10, -3); h.chest = Lean(30, -4, 2); h.head = Lean(30, 6); h.hand[0].to = {0.17f, 0.64f, 0.50f}; h.hand[1] = {{-0.13f, 0.56f, 0.47f}, Frame({0.35f, 0.35f, 1}, {0.4f, 0.9f, -0.2f}), {-0.7f, -0.5f, -0.4f}}; h.shrug[0] = h.shrug[1] = 8; h.curl[0] = h.curl[1] = 26;
        Pose m = h; m.hips = {0, 0.66f, -0.10f}; m.low = Lean(20); m.chest = Lean(36, -2); m.head = Lean(26, 5); m.hand[0].to = {0.18f, 0.84f, 0.48f}; m.hand[1].to = {-0.15f, 0.76f, 0.46f}; m.foot[0] = {{0.12f, 0.16f, -0.36f}, Frame({0, -0.8f, 0.6f}, {0, 0.6f, 0.8f}), {0, -0.2f, 1}};
        Pose e = m; e.hips = {0, 0.85f, -0.04f}; e.low = Lean(8); e.chest = Lean(16, 0); e.head = Lean(14, 4); e.hand[0].to = {0.20f, 1.06f, 0.44f}; e.hand[1].to = {-0.20f, 0.92f, 0.38f}; e.shrug[0] = e.shrug[1] = 2; e.curl[0] = e.curl[1] = 14; e.foot[0] = Planted(0, {0.12f, 0.085f, -0.08f});
        Beat k[] = {{0, h}, {0.45f, m}, {0.95f, e}};
        p = Mix(p, Play(k, after), lift > 0 ? lift : 1);
    }
    return p;
}

// ---- a hand that takes something, or both that go through a drawer: laid over whatever the body does at that moment, so the legs
// go on walking and it may stand or crouch. The back, the head and the arms are moved from where they are; if it stands, the hips come down a little over feet that stay.
struct Grab {
    enum Kind : uint8_t { None, Take, Search };
    Kind kind = None; float height = 0.45f;     // of the thing over the floor, metres
    float Length() const { return kind == Grab::Search ? 2.1f : kind == Grab::Take ? 1.0f : 0.f; }
};
inline Q Between(V a, V b) {   // the shortest turn from one way to the other
    a = Norm(a); b = Norm(b); const float d = Dot(a, b); if (d < -0.9999f) return About(Norm(Cross(a, std::fabs(a.x) < 0.8f ? V{1, 0, 0} : V{0, 1, 0})), 180);
    const V c = Cross(a, b); return Norm(Q{c.x, c.y, c.z, 1 + d});
}
// How far out the hands are, 0 .. 1, and how much of it all shows.
inline float GrabOut(const Grab& g, float t) {
    const float n = g.Length(); if (t <= 0 || t >= n) return 0;
    return g.kind == Grab::Take ? Ease(t / 0.36f) * (1 - Ease((t - 0.52f) / 0.46f)) : Ease(t / 0.45f) * (1 - Ease((t - n + 0.5f) / 0.48f));
}
inline float GrabShown(const Grab& g, float t) { return t <= 0 || t >= g.Length() ? 0.f : Ease(std::min(t, g.Length() - t) / 0.12f); }
inline void SolveGrab(const Rig& g, const Grab& what, float t, Row* rows) {
    const float out = GrabOut(what, t), s = g.size, f = g.turned ? -1.f : 1.f; if (out <= 0) return;
    const auto world = [&](int j, Q& q, V& p) { g.WorldOf(rows, g.at[j], q, p); };
    const auto put = [&](int j, Q q) { const int i = g.at[j]; Q pq; V pp; g.WorldOf(rows, g.parent[i], pq, pp); const Q l = Norm(Back(pq) * q); rows[i].q[0] = l.x; rows[i].q[1] = l.y; rows[i].q[2] = l.z; rows[i].q[3] = l.w; };
    // One limb: its end goes to `aim`, bending towards `pole`, each bone by the shortest turn from where it is.
    const auto limb = [&](int a, int b, int c, V aim, V pole, bool keep) {
        Q qa, qb, qc; V from, mid0, end0; world(a, qa, from); world(b, qb, mid0); world(c, qc, end0); const float l1 = Len(mid0 - from), l2 = Len(end0 - mid0); if (l1 < 0.05f || l2 < 0.05f) return;
        const V way = aim - from, dir = Norm(way, {0, -1, 0}); const float d = std::clamp(Len(way), std::fabs(l1 - l2) + 0.02f, (l1 + l2) * (keep ? 0.9999f : 0.985f));
        const V across = Norm(pole - dir * Dot(pole, dir), {0, 0, f}); const float x = (l1 * l1 - l2 * l2 + d * d) / (2 * d), y = std::sqrt(std::max(0.f, l1 * l1 - x * x));
        const V mid = from + dir * x + across * y, end = from + dir * d; const Q upper = Between(mid0 - from, mid - from), lower = Between(end0 - mid0, end - mid);
        put(a, upper * qa); put(b, lower * qb); put(c, keep ? qc : lower * qc);
    };
    V p; Q q;
    {   // the hips
        g.WorldOf(rows, g.hips, q, p); V foot[2], knee[2], thigh[2]; Q fq[2], k; for (int i = 0; i < 2; ++i) { const int o = i ? ClavR - ClavL : 0; world(AnkleL + o, fq[i], foot[i]); world(KneeL + o, k, knee[i]); world(HipL + o, k, thigh[i]); }
        const float tall = std::min(thigh[0].y, thigh[1].y) / s, down = std::min(std::max(0.f, 0.95f - what.height) * 0.62f, std::max(0.f, tall - 0.55f)) * out * s;
        if (down > 0.001f) {
            Q pq; V pp; g.WorldOf(rows, g.parent[g.hips], pq, pp); const V l = Turn(Back(pq), p + V{0, -down, -0.35f * f * down} - pp); for (int i = 0; i < 3; ++i) rows[g.hips].p[i] = (&l.x)[i];
            for (int i = 0; i < 2; ++i) { const int o = i ? ClavR - ClavL : 0; const V line = Norm(foot[i] - thigh[i]), bent = knee[i] - thigh[i]; limb(HipL + o, KneeL + o, AnkleL + o, foot[i], (bent - line * Dot(bent, line)) + V{0, 0, 0.05f * f * s}, true); }
        }
    }
    world(SpineD, q, p);
    const float high = std::clamp(what.height, 0.05f, 1.5f) * s, lean = std::clamp((p.y - high) * 78 / s, 4.f, 58.f) * out, aside = what.kind == Grab::Take ? 9 * out : 5 * out * std::sin(t * 5);
    constexpr int back[] = {SpineA, SpineB, SpineC, SpineD, Neck, HeadB}; Q was[6]; for (int k = 0; k < 6; ++k) if (g.at[back[k]] >= 0) world(back[k], was[k], p);
    for (int k = 0; k < 6; ++k) if (g.at[back[k]] >= 0) {
        const float part = k < 4 ? 0.25f * (k + 1) : k == 4 ? 0.9f : 0.8f;   // the eyes stay on the thing
        put(back[k], About({0, 1, 0}, aside * part) * About({f, 0, 0}, lean * part) * was[k]);
    }
    for (int k = what.kind == Grab::Take ? 1 : 0; k < 2; ++k) {   // the right one takes; both search
        const int o = k ? ClavR - ClavL : 0; const float side = k ? -1.f : 1.f; Q qs, qe, qw; V from, elbow, wrist;
        world(ShoulderL + o, qs, from); world(ElbowL + o, qe, elbow); world(WristL + o, qw, wrist);
        const float stir = what.kind == Grab::Search ? out * std::sin(t * 6.5f + k * 1.9f) : 0.f;
        V to{(what.kind == Grab::Take ? 0.07f : 0.13f) * side + 0.05f * stir, high / s + 0.05f + 0.025f * stir, (what.kind == Grab::Take ? 0.40f : 0.47f) + 0.045f * stir}; to = {to.x * f * s, to.y * s, to.z * f * s};
        const V bent = elbow - from, pole = Norm(Mix(Norm(bent - Norm(wrist - from) * Dot(bent, Norm(wrist - from)), {side * f, 0, 0}), V{0.55f * side * f, -0.35f, -0.75f * f}, out));   // from where it bends now to outward and back
        limb(ShoulderL + o, ElbowL + o, WristL + o, Mix(wrist, to, out), pole, false);
    }
}

// ---- which one is on, and how much of it shows over the game's own pose
struct Order {
    enum What : uint8_t { None, Down, Up, Helping };
    What what = None; float speed = 0;      // crawling, m/s along the way it looks (< 0: backwards)
    bool lay = false;                       // it was on the ground already: no fall
    float done = 0;                         // of the picking up
    float turn = 0, away = 0, face = 0;     // where the partner is, degrees to our left and metres; how far to the left of our way it looks
    bool cared = false;                     // down: the partner is helping
};
// Follows a turn as something with weight does: a little late, and a little past it.
struct Follow {
    Q q; V w; bool on = false;
    void Go(Q to, float hz, float damp, float dt) {
        if (!on) { q = to; w = {}; on = true; return; }
        const float k = hz * 6.2831853f; const int n = std::max(1, int(std::ceil(dt * 240))); const float h = dt / n;
        for (int i = 0; i < n; ++i) {
            Q e = to * Back(q); if (e.w < 0) e = {-e.x, -e.y, -e.z, -e.w};
            const V v{e.x, e.y, e.z}; const float l = Len(v); const V err = l > 1e-6f ? v * (2 * std::atan2(l, e.w) / l) : V{};
            w = w + (err * (k * k) - w * (2 * damp * k)) * h; const float a = Len(w) * h; if (a > 1e-7f) q = Norm(About(Norm(w), a * 57.29578f) * q);
        }
    }
};
class Actor {
public:
    // Each frame. False: nothing of ours to show. weight: how much of it.
    bool Go(double now, const Order& o, Pose& pose, float& weight) {
        const float dt = last_ && now > last_ ? float(std::min(now - last_, 100.0)) / 1000.f : 0.f; const bool gap = last_ && now - last_ > 700; last_ = now;
        if (gap) { share_ = 0; what_ = Order::None; }
        if (o.what != asked_ || gap) {
            asked_ = o.what;
            if (o.what != Order::None && !(o.what == Order::Up && share_ <= 0)) {   // from what shows now into the new one
                if (share_ > 0) { from_ = shown_; join_ = 0; } else { join_ = 1; low_.on = chest_.on = head_.on = false; }
                what_ = o.what; t_ = 0; way_ = go_ = care_ = 0; lay_ = o.lay; side_ = 0; after_ = 0; done_ = 0; turn_ = o.turn; away_ = o.away; face_ = o.face; beside_ = 0; speed_ = o.speed;
            }
        }
        if (what_ == Order::None) return false;
        t_ += dt; join_ = std::min(1.f, join_ + dt / 0.3f);
        const auto toward = [&](float& v, float to, float s) { v += (to - v) * std::min(1.f, dt / s); };
        bool stay = asked_ == what_;
        if (stay) { toward(turn_, turn_ + std::remainder(o.turn - turn_, 360.f), 0.22f); toward(away_, o.away, 0.22f); toward(face_, face_ + std::remainder(o.face - face_, 360.f), 0.22f); }   // it may crawl meanwhile
        if (what_ == Order::Down) {
            toward(speed_, o.speed, 0.12f); way_ += speed_ * dt; go_ += std::clamp((std::fabs(speed_) > 0.12f ? 1.f : 0.f) - go_, -dt / 0.45f, dt / 0.35f);
            care_ += std::clamp((o.cared ? 1.f : 0.f) - care_, -dt / 0.6f, dt / 0.6f);
            const float t = t_ + (lay_ ? kFallS : 0); pose = t < kFallS ? Fall(t) : Hurt(t, way_, Ease(go_), Ease(care_), std::clamp(turn_, -70.f, 70.f));
            if (t < kFallS && go_ > 0) pose = Mix(pose, Hurt(kFallS, way_, Ease(go_)), Ease((t - 1.3f) / 0.7f) * Ease(go_));   // it may begin to crawl before it has quite landed
        } else if (what_ == Order::Up) { pose = Rise(t_); if (t_ > kRiseShown || (t_ > 0.75f && std::fabs(o.speed) > 0.9f)) stay = false; }   // who runs off is not held up
        else {
            if (stay) done_ = o.done; else if (done_ > 0.9f) { after_ += dt; stay = after_ < 0.75f; }   // up together, and only then let go
            side_ = std::min(1.f, side_ + dt / 0.6f); const float k = Ease(side_); if (stay) place_ = FindPlace(turn_, away_, face_, beside_);
            pose = Moved(Help(t_, done_, after_, place_), place_.turn * k, place_.at * k);
        }
        if (join_ < 1) pose = Mix(from_, pose, Ease(join_));
        shown_ = pose;
        // The hips lead, the chest follows, the head last. What rests on the belly goes along with it.
        low_.Go(pose.low, 7, 0.9f, dt); chest_.Go(pose.chest, 4.6f, 0.72f, dt); head_.Go(pose.head, 3.1f, 0.62f, dt);
        pose.low = low_.q; pose.chest = chest_.q; pose.head = head_.q;
        if (pose.wound > 0) pose.hand[1] = Mix(pose.hand[1], Wound(pose, pose.press), pose.wound);
        share_ = std::clamp(share_ + (stay ? dt / (what_ == Order::Down && !lay_ ? 0.22f : 0.45f) : -dt / (what_ == Order::Up || after_ > 0 ? 0.55f : 0.45f)), 0.f, 1.f);
        weight = Ease(share_);
        if (!stay && share_ <= 0) { what_ = Order::None; return false; }
        return weight > 0;
    }
    bool On() const { return what_ != Order::None; }
private:
    double last_ = 0; Order::What asked_ = Order::None, what_ = Order::None; Pose from_, shown_; Follow low_, chest_, head_;
    float t_ = 0, share_ = 0, join_ = 1, way_ = 0, go_ = 0, care_ = 0, side_ = 0, done_ = 0, after_ = 0, turn_ = 0, away_ = 0, face_ = 0, speed_ = 0; bool lay_ = false; int beside_ = 0; Beside place_;
};

} // namespace coop::bodypose
