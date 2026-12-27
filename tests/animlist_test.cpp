// A frame's pose steps carried to another character, and the start of a function.
#undef NDEBUG
#include "core/animlist.h"
#include "core/prologue.h"
#include <cassert>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <vector>
using namespace coop; using namespace coop::animlist;
using V = std::vector<uint32_t>;
static void Add(V& v, uint32_t kind, std::initializer_list<uint32_t> rest) { v.push_back(uint32_t(rest.size() + 1) << 16 | kind); v.insert(v.end(), rest); }
static V Frame() {
    V v; Add(v, Header, {2});
    Add(v, NoteLayer, {1, 2, 3});
    Add(v, Clip, {99, 0x1000, 0, 0, 0x3F000000});
    Add(v, Clip, {99, 0x2000, 0, 1, 0x3E000000});
    Add(v, Mask, {0, 1, 0, 7, 0x3F800000, 0xAA, 0, 0xBB, 0, 5, 123});
    Add(v, Plugin, {9, uint32_t(kLegFix), uint32_t(kLegFix >> 32), 8, 8, 0, 0, 0xCC, 0});
    Add(v, Plugin, {9, 1, 2, 0, 0, 0x5000, 0, 0, 0});   // another plug-in: left out
    Add(v, Capture, {0, 0x7000, 0});
    Add(v, End, {0});
    return v;
}
int main() {
    const auto name = [](uint64_t a, uint32_t& rig) -> uint64_t { rig = a == 0x1000 ? 11 : 22; return a == 0x1000 ? 0xAAAA00000001ull : a == 0x2000 ? 0xAAAA00000002ull : 0; };
    const auto mask = [](uint32_t i) -> uint64_t { return i == 5 ? 0xFEA700000005ull : 0; };
    const auto clip = [](uint64_t n, uint32_t rig) -> uint64_t { return n == 0xAAAA00000001ull && rig == 11 ? 0x910000001000ull : n == 0xAAAA00000002ull && rig == 22 ? 0x910000002000ull : 0; };
    const auto parts = [](uint64_t n, MaskParts& m) { m = {0x810000000010ull, 0x810000000020ull, 77}; return n == 0xFEA700000005ull; };
    static List a, b; V v = Frame();
    assert(MakePortable(v.data(), uint32_t(v.size()), a, name, mask).bad == Bad::None && Valid(a.d, a.n));
    assert(a.n == 2 + 6 + 6 + 12 + 10 + 2 && Get64(a.d + 4) == 0xAAAA00000001ull && a.d[3] == 11);   // with the rig it was made for
    assert(Rebuild(a, b, clip, parts).bad == Bad::None && b.n == a.n);
    assert(Get64(b.d + 4) == 0x910000001000ull && b.d[3] == 0 && b.d[7] == 0x3F000000 && Get64(b.d + 10) == 0x910000002000ull);
    assert(Get64(b.d + 20) == 0x810000000010ull && Get64(b.d + 22) == 0x810000000020ull && b.d[24] == 77 && b.d[25] == 0 && b.d[18] == 7);
    assert(Get64(b.d + 34) == 0);   // the optional weights of the feet: an address, never carried
    // Whole or not at all.
    assert(Rebuild(a, b, [](uint64_t, uint32_t) { return uint64_t(0); }, parts).bad == Bad::Clip && !b.n);
    {   // Both in one list, run by a small machine: hers and the other's come out as they were, mixed at the end.
        const auto run = [](const V& l) {   // slot 0 after all steps; a clip is worth its phase, a plug-in adds a little, an empty one nothing
            float v[128]; for (float& x : v) x = 1e9f; float w;
            for (size_t i = 0; i < l.size(); i += SizeOf(l[i])) { const uint32_t* c = &l[i];
                switch (KindOf(c[0])) {
                case Clip: assert(c[4] < l[1]); std::memcpy(&v[c[4]], c + 5, 4); break;
                case Blend: case Mask: std::memcpy(&w, c + 5, 4); assert(c[1] < l[1] && c[2] < l[1] && c[3] < l[1]); v[c[3]] = v[c[1]] + (v[c[2]] - v[c[1]]) * w; break;
                case Flip: v[c[1]] = -v[c[1]]; break; case Empty: v[c[1]] = 0; break;
                case Kind0F: v[c[1]] += v[c[2]]; break; case Plugin: v[c[6]] += .01f; break; } }
            return v[0]; };
        const auto bits = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
        const auto fix = [](V& l, uint32_t s) { Add(l, Plugin, {0, uint32_t(kLegFix), uint32_t(kLegFix >> 32), 0, 0, s, s, 0, 0}); };
        uint32_t seed = 7; const auto rnd = [&](uint32_t n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
        static List other, more; int done = 0; uint32_t top = 0;
        for (int round = 0; round < 400; ++round) {
            const uint32_t n = 2 + rnd(58), m = 2 + rnd(58); V mine, theirs;
            for (V* l : {&mine, &theirs}) {   // a clip for each slot, then all mixed down to slot 0, as the game does
                const uint32_t k = l == &mine ? n : m; Add(*l, Header, {k});
                if (rnd(2)) { for (uint32_t s = 0; s < k; ++s) Add(*l, Clip, {0, 1, 0, s, bits(float(rnd(50)))}); for (uint32_t s = k - 1; s; --s) Add(*l, Blend, {s - 1, s, s - 1, 1, bits(.5f)}); }
                else { Add(*l, Clip, {0, 1, 0, 0, bits(3)}); for (uint32_t s = 1; s < k; ++s) { Add(*l, Clip, {0, 1, 0, s, bits(float(rnd(50)))}); if (rnd(4) == 0) Add(*l, Flip, {s}); if (rnd(9) == 0) Add(*l, Kind0F, {s, 0, 99}); Add(*l, Blend, {0, s, 0, 1, bits(.25f)}); } }
                if (rnd(2)) fix(*l, 0);
                Add(*l, End, {4});
            }
            other.n = uint32_t(theirs.size()); std::memcpy(other.d, theirs.data(), theirs.size() * 4); assert(Valid(other.d, other.n));
            uint32_t slots = 0; const Join how = Merge(mine.data(), uint32_t(mine.size()), other, 0.25f, more, slots);
            if (how != Join::Done) { assert(how == Join::Slots && n + m > 64); continue; }
            ++done; V both(mine.begin(), mine.end() - 2); both[1] = slots; both.insert(both.end(), more.d, more.d + more.n); top = std::max(top, slots);
            assert(slots <= kMostSlots && KindOf(both[both.size() - 2]) == End && std::fabs(run(both) - (run(mine) * .75f + run(theirs) * .25f)) < 1e-3f);
        }
        printf("mixed %d of 400, up to %u slots\n", done, top); assert(done > 250);
        V mine; Add(mine, Header, {60}); Add(mine, Clip, {0, 1, 0, 0, 0}); Add(mine, NoteSub, {1}); Add(mine, End, {4}); uint32_t slots = 0;   // a count larger than what is used
        other.n = 0; V t; Add(t, Header, {40}); for (uint32_t s = 0; s < 40; ++s) Add(t, Clip, {0, 1, 0, s, 0}); for (uint32_t s = 39; s; --s) Add(t, Blend, {s - 1, s, s - 1, 1, 0}); Add(t, End, {4});
        other.n = uint32_t(t.size()); std::memcpy(other.d, t.data(), t.size() * 4);
        assert(Merge(mine.data(), uint32_t(mine.size()), other, 1, more, slots) == Join::Done && slots == 60);
        for (size_t n = 0; n < mine.size(); ++n) assert(Merge(mine.data(), uint32_t(n), other, 1, more, slots) == Join::Own);
        V odd; Add(odd, Header, {60}); Add(odd, Restore, {1, 2, 3}); Add(odd, End, {4}); assert(Merge(odd.data(), uint32_t(odd.size()), other, 1, more, slots) == Join::Slots);   // a step not known: its count is believed
        V e; Add(e, Header, {4}); Add(e, Clip, {0, 1, 0, 0, 0}); Add(e, Kind0F, {2, 0, 7}); Add(e, Blend, {0, 2, 0, 1, 0}); Add(e, End, {4});   // a step that fills a slot of its own
        other.n = uint32_t(e.size()); std::memcpy(other.d, e.data(), e.size() * 4); V m; Add(m, Header, {2}); Add(m, Clip, {0, 1, 0, 1, 0}); Add(m, Clip, {0, 1, 0, 0, 0}); Add(m, End, {4});
        assert(Merge(m.data(), uint32_t(m.size()), other, 1, more, slots) == Join::Done && slots == 4 && more.d[7] == 3 && more.d[8] == 2 && more.d[9] == 7 && more.d[12] == 3);
    }
    {
        Fade f; double t = 1000; float top = 0; for (int i = 0; i < 30; ++i) { const float now = f.Go(t += 10, true); assert(now >= top && now - top < 0.1f); top = now; } assert(top == 1);
        for (int i = 0; i < 30; ++i) top = f.Go(t += 10, false); assert(top == 0); f.Go(t += 5000, true); assert(f.weight < 0.1f);
    }
    // A clip that is not there: the layer over the other goes, the frame stays; without the lower one it does not.
    { Left l; assert(Rebuild(a, b, [&](uint64_t n, uint32_t r) { return n == 0xAAAA00000002ull ? 0 : clip(n, r); }, parts, &l).bad == Bad::None);
      assert(l.clips == 1 && l.name == 0xAAAA00000002ull && b.n == a.n - 4 && Valid(b.d, b.n) && b.d[8] == (2u << 16 | Empty) && b.d[9] == 1 && b.d[15] == 0); }
    { Left l; assert(Rebuild(a, b, [&](uint64_t n, uint32_t r) { return n == 0xAAAA00000001ull ? 0 : clip(n, r); }, parts, &l).bad == Bad::Clip && !b.n && l.clips == 1); }
    for (int first = 0; first < 2; ++first) for (float w : {0.2f, 0.8f}) {   // a plain blend: whichever is there, if it was most of it
        V p; uint32_t wb; std::memcpy(&wb, &w, 4);
        Add(p, Header, {2}); Add(p, Clip, {99, 0x1000, 0, 0, 0}); Add(p, Clip, {99, 0x2000, 0, 1, 0}); Add(p, Blend, {0, 1, 0, 1, wb}); Add(p, End, {0});
        static List q, r; assert(MakePortable(p.data(), uint32_t(p.size()), q, name, mask).bad == Bad::None);
        const uint64_t gone = first ? 0xAAAA00000001ull : 0xAAAA00000002ull;
        const bool ok = Rebuild(q, r, [&](uint64_t n, uint32_t g) { return n == gone ? 0 : clip(n, g); }, parts).bad == Bad::None;
        assert(ok == (first ? w > 0.5f : w < 0.5f));
        if (ok) { float now; std::memcpy(&now, r.d + 15, 4); assert(now == (first ? 1.f : 0.f)); }
    }
    assert(Rebuild(a, b, clip, [](uint64_t, MaskParts&) { return false; }).bad == Bad::Mask && !b.n);
    assert(MakePortable(v.data(), uint32_t(v.size()), a, [](uint64_t, uint32_t&) { return uint64_t(0); }, mask).bad == Bad::Clip && !a.n);
    assert(MakePortable(v.data(), uint32_t(v.size()), a, name, [](uint32_t) { return uint64_t(0); }).bad == Bad::Mask && !a.n);
    for (uint32_t k : {uint32_t(Retarget), uint32_t(Restore), uint32_t(Pose20), uint32_t(JointPose), 0x55u}) {
        V w; Add(w, Header, {1}); Add(w, k, {0, 1, 2}); Add(w, End, {0});
        const auto r = MakePortable(w.data(), uint32_t(w.size()), a, name, mask); assert(r.bad == Bad::Kind && r.what == k && !a.n);
    }
    // Slots out of the count, no end, nothing in slot 0, a size past the end.
    { V w; Add(w, Header, {1}); Add(w, Empty, {1}); Add(w, End, {0}); assert(!Valid(w.data(), uint32_t(w.size()))); }
    { V w; Add(w, Header, {1}); Add(w, Empty, {0}); assert(!Valid(w.data(), uint32_t(w.size()))); Add(w, End, {0}); assert(Valid(w.data(), uint32_t(w.size()))); }
    { V w; Add(w, Header, {2}); Add(w, Empty, {1}); Add(w, End, {0}); assert(!Valid(w.data(), uint32_t(w.size()))); }
    { V w = Frame(); for (size_t n = 0; n < w.size(); ++n) { V cut(w.begin(), w.begin() + long(n)); assert(MakePortable(cut.data(), uint32_t(n), a, name, mask).bad != Bad::None && !a.n); } }
    // Anything at all: refused or valid, never past the end.
    uint32_t seed = 7; const auto rnd = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    for (int k = 0; k < 200000; ++k) {
        V w = Frame(); for (int j = 0; j < 3; ++j) w[rnd() % w.size()] = rnd() % 3 ? rnd() % 70 : (rnd() % 16) << 16 | rnd() % 40;
        if (MakePortable(w.data(), uint32_t(w.size()), a, name, mask).bad == Bad::None) { assert(Valid(a.d, a.n)); Rebuild(a, b, clip, parts); }
    }
    // mov [rsp+8],rbx; mov [rsp+10h],rsi; push rdi; sub rsp,20h
    const uint8_t p1[] = {0x48,0x89,0x5C,0x24,0x08, 0x48,0x89,0x74,0x24,0x10, 0x57, 0x48,0x83,0xEC,0x20, 0xCC};
    assert(WholeInstructions(p1, sizeof p1, 12) == 15);
    // push rbp; push rbx; push r12; lea rbp,[rsp-1180h]; sub rsp,1280h
    const uint8_t p2[] = {0x40,0x55, 0x53, 0x41,0x54, 0x48,0x8D,0xAC,0x24,0x80,0xEE,0xFF,0xFF, 0x48,0x81,0xEC,0x80,0x12,0,0};
    assert(WholeInstructions(p2, sizeof p2, 12) == 13 && WholeInstructions(p2, sizeof p2, 14) == 20 && WholeInstructions(p2, 12, 12) == 0);
    // mov rax,rsp; mov [rax+8],rbx; push rbp; movaps [rax-28h],xmm6; mov eax,[r8+0Ch]
    const uint8_t p3[] = {0x48,0x8B,0xC4, 0x48,0x89,0x58,0x08, 0x55, 0x0F,0x29,0x70,0xD8, 0x41,0x8B,0x40,0x0C};
    assert(WholeInstructions(p3, sizeof p3, 12) == 12 && WholeInstructions(p3, sizeof p3, 13) == 16);
    const uint8_t rip[] = {0x48,0x8B,0x05,1,2,3,4, 0x57,0x57,0x57,0x57,0x57}, jmp[] = {0xE9,1,2,3,4,0x57,0x57,0x57,0x57,0x57,0x57,0x57}, je[] = {0x48,0x85,0xC9,0x74,0x10,0x57,0x57,0x57,0x57,0x57,0x57,0x57};
    assert(!WholeInstructions(rip, 12, 12) && !WholeInstructions(jmp, 12, 12) && !WholeInstructions(je, 12, 12));
    std::puts("PASS: animlist");
}
