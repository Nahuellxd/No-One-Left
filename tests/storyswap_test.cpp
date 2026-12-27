// Which of the two Dinas is shown.
#undef NDEBUG
#include "core/solotour.h"
#include "core/storyswap.h"
#include <cassert>
#include <cstdio>
using namespace coop;
int main() {
    using Show = StorySwap::Show;
    StorySwap s; uint64_t t = 1000;
    assert(!s.Update(t, false, true, true, true, true) && s.Now() == Show::Both);
    assert(!s.Update(t, true, false, true, false, false) && !s.Update(t, true, true, false, false, false));   // one of them is missing
    assert(s.Update(t, true, true, true, false, false) && s.Now() == Show::Partner && !s.Ended());
    assert(!s.Update(t += 33, true, true, true, false, true) && !s.Update(t += 33, true, true, true, false, false));   // a flicker
    s.Update(t += 33, true, true, true, false, true); assert(s.Update(t += 160, true, true, true, false, true) && s.Now() == Show::Story);
    assert(!s.Update(t += 100, true, true, true, false, false) && !s.Update(t += 1000, true, true, true, false, false));   // between two moves
    assert(!s.Update(t += 33, true, true, true, false, true) && !s.Update(t += 33, true, true, true, false, false));
    assert(s.Update(t += 1300, true, true, true, false, false) && s.Now() == Show::Partner && s.Ended());
    s.Update(t += 33, true, true, true, false, false); assert(!s.Ended());
    assert(s.Update(t += 33, true, true, true, true, false) && s.Now() == Show::Story);   // a cutscene: at once, and nobody is moved after it
    s.Update(t += 33, true, true, true, false, false); assert(s.Update(t += 1300, true, true, true, false, false) && !s.Ended());
    assert(s.Update(t += 33, false, true, true, false, false) && s.Now() == Show::Both);   // off: both again
    // The long test waits meanwhile, and goes on from there.
    SoloTour tour; tour.Start(1000); SoloIn in; in.her.present = true; in.own.state = in.her.state = kStateMove; PlayerState last;
    const auto run = [&](int n, bool scene) { for (int i = 0; i < n; ++i) { in.now += 33; if (scene) tour.Skip(); const auto o = tour.Tick(in, "t"); if (o.partner) last = *o.partner; } };
    in.now = 1000; run(30, false); const Vec3 before = last.pos;
    for (int i = 0; i < 90; ++i) { in.own.pos.z += .1f; in.own.pos.y += .03f; run(1, true); }
    assert(Distance(last.pos, before) < .01f);
    in.her.pos = {1, 2.7f, 9}; tour.GoOnFrom(in.her.pos); run(60, false); assert(Distance(last.pos, in.her.pos) < .01f);
    for (int i = 0; i < 90; ++i) { in.own.pos.z += .1f; run(1, false); }
    assert(last.pos.z > 10.f && last.pos.z < in.own.pos.z);
    {   // She waits on the wall: with us in the move she has her part, by herself she does not get it.
        StorySwap w; using Sh = StorySwap::Show; uint64_t t = 1000; const auto go = [&](bool scripted, bool ours, float d) { t += 60; w.Update(t, true, true, true, false, w.Helps(scripted, ours, d)); return w.Now(); };
        assert(go(false, false, 3) == Sh::Partner);
        for (int i = 0; i < 100; ++i) assert(go(true, false, 3) == Sh::Partner);
        for (int i = 0; i < 5; ++i) go(true, true, 11);
        assert(w.Now() == Sh::Story);
        for (int i = 0; i < 100; ++i) assert(go(true, false, 3.3f) == Sh::Story);   // between the two halves
        for (int i = 0; i < 25; ++i) go(false, false, 2);
        assert(w.Now() == Sh::Partner);
        for (int i = 0; i < 100; ++i) assert(go(true, false, 7) == Sh::Partner);
    }
    std::puts("PASS: storyswap");
}
