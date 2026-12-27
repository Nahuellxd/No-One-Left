// A pose packed for the other PC, read there, and shown evenly.
#undef NDEBUG
#include "core/animwire.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <memory>
using namespace coop; using namespace coop::animlist;
static uint32_t Bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
static float Num(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
static void Add(List& l, uint32_t kind, std::initializer_list<uint32_t> rest) { l.d[l.n++] = uint32_t(rest.size() + 1) << 16 | kind; for (uint32_t r : rest) l.d[l.n++] = r; }
static List Make(int clips, float phase, float w = 0.5f) {
    List l; Add(l, Kind::Header, {uint32_t(clips)});
    for (int i = 0; i < clips; ++i) Add(l, Clip, {i % 3 ? 7u : 9u, uint32_t(0x1000 + i), 0xAB, uint32_t(i), Bits(phase + i)});
    for (int i = clips - 1; i > 0; --i) if (i % 4) Add(l, Blend, {uint32_t(i - 1), uint32_t(i), uint32_t(i - 1), 1, Bits(w)}); else Add(l, Mask, {uint32_t(i - 1), uint32_t(i), uint32_t(i - 1), 7, Bits(w), 0, 0, 0, 0, 0x55, 0x66});
    Add(l, Plugin, {0, uint32_t(kLegFix), uint32_t(kLegFix >> 32), 0, 0, 0, 0, 0, 0}); Add(l, Kind0F, {0, 0, 5}); Add(l, End, {3});
    return l;
}
static bool Same(const List& a, const List& b) { return a.n == b.n && !std::memcmp(a.d, b.d, a.n * 4ull); }
int main() {
    std::vector<uint8_t> p; auto out = std::make_unique<List>(); PoseHead h;
    for (int n : {1, 5, 20, 30}) {
        const List l = Make(n, 12.25f); assert(Valid(l.d, l.n) && Pack(l, {777, 0xAA644C88}, p));
        assert(Unpack(p.data(), p.size(), h, *out) && Same(l, *out) && h.clock == 777 && h.rig == 0xAA644C88);
        std::printf("%d clips: %u bytes as made, %zu packed\n", n, l.n * 4, p.size());
        for (size_t k = 0; k < p.size(); ++k) { const std::vector<uint8_t> cut(p.begin(), p.begin() + long(k)); if (Unpack(cut.data(), cut.size(), h, *out)) assert(Valid(out->d, out->n)); }
    }
    {   // In parts: in any order, one lost, one twice, the next begun before.
        const List l = Make(64, 1.5f); assert(Pack(l, {5, 6}, p) && p.size() > kPosePart); const auto v = Split(p, 9), w = Split(p, 10); assert(v.size() == 2);
        for (const auto& q : v) assert(q.size() + 16 <= kMaxPacket);
        PoseJoin j; assert(!j.Add(v[1]) && !j.Add(v[1]) && j.Add(v[0]) && j.Whole() == p && Unpack(j.Whole().data(), j.Whole().size(), h, *out) && Same(l, *out));
        assert(!j.Add(v[0]) && !j.Add(w[1]) && j.Add(w[0]) && j.Whole() == p); assert(!j.Add({}) && !j.Add({kPoseWire, 1, 0x51, 0}) && !j.Add({1, 1, 1, 1}));
        Pack(Make(3, 1), {1, 1}, p); const auto one = Split(p, 1); assert(one.size() == 1 && j.Add(one[0]) && j.Whole() == p);
    }
    { List l = Make(4, 300.5f, 1.5f); l.d[2 + 6 * 4 + 4] = 6; assert(Valid(l.d, l.n) && Pack(l, {1, 1}, p) && Unpack(p.data(), p.size(), h, *out) && Same(l, *out)); }   // what does not fit the short way
    { List l = Make(3, 1); assert(Pack(l, {1, 1}, p)); List bad = l; bad.d[7] = 0x7FC00000; std::vector<uint8_t> q; assert(Pack(bad, {1, 1}, q) && !Unpack(q.data(), q.size(), h, *out)); }
    uint32_t seed = 9; const auto rnd = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    assert(Pack(Make(12, 3), {1, 1}, p));
    for (int k = 0; k < 200000; ++k) { auto q = p; for (int j = 0; j < 3; ++j) q[rnd() % q.size()] = uint8_t(rnd()); if (Unpack(q.data(), q.size(), h, *out)) assert(Valid(out->d, out->n)); }

    Between(Make(4, 10, 0.25f), Make(4, 12, 0.75f), 0.5f, *out); assert(Same(*out, Make(4, 11, 0.5f)));
    Between(Make(4, 10), Make(5, 12), 0.9f, *out); assert(Same(*out, Make(4, 10)));      // other steps
    Between(Make(4, 40), Make(4, 1), 0.4f, *out); assert(Same(*out, Make(4, 40)));       // it began again

    // 33 a second, late by 20-70 ms, one in ten lost, the other PC's clock anywhere: the clip goes on evenly at 30 frames a second.
    auto t = std::make_unique<PoseTrack>(); struct Pk { double in; uint32_t clock; }; std::vector<Pk> v; const uint32_t base = 0xFFFFFF00u;
    for (int i = 0; i < 300; ++i) if (rnd() % 10) v.push_back({i * 30.0 + 20 + rnd() % 50, base + uint32_t(i * 30)});
    std::sort(v.begin(), v.end(), [](const Pk& a, const Pk& b) { return a.in < b.in; });
    size_t next = 0; float last = -1; int shown = 0, still = 0;
    for (double now = 0; now < 8800; now += 1000.0 / 90) {
        while (next < v.size() && v[next].in <= now) { t->Add(now, {v[next].clock, 5}, Make(6, float(uint32_t(v[next].clock - base)) * 0.03f)); ++next; }
        if (!t->At(now, *out)) continue;
        const float f = Num(out->d[7]); if (now > 400) { assert(f >= last - 0.02f && f - last < 1.6f); ++shown; still += f - last < 0.05f; } last = f;
    }
    std::printf("shown %d, stood still %d\n", shown, still); assert(shown > 700 && still < shown / 20 && t->Rig() == 5);
    assert(!t->At(20000, *out));                                        // nothing new for long: her own again
    t->Add(20000, {base + 20000, 6}, Make(2, 1)); assert(t->Rig() == 6);
    std::puts("PASS: animwire");
}
