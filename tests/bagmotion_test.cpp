#include "core/bagmotion.h"
#include "core/bagreceiver.h"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>
using namespace coop;
constexpr uint64_t kIdle = 0xa7bab3ef2c54087d, kMove = CombatFnv("Move");
struct Fake : BagMotionEngine {
    uint64_t now = 1000, base = kIdle, at = 0; CloneSlot live{1, 2, 3, 3, true};
    std::string calls;
    bool free = true, takes = true, autoLoop = true, startOk = true, outroEnds = true, steals = false, skips = false;
    void Set(uint64_t b) { base = b; at = now; }
    void Step() {
        const auto age = now - at;
        if (base == kBagIntro && age >= 900 && autoLoop) Set(kBagLoop);
        if (base == kBagOutro && age >= 800 && outroEnds) Set(kIdle);
        if (steals && BagBase(base) && age >= 100) Set(kIdle);
    }
    bool Live(const CloneSlot& s) override { return s == live; }
    bool CanStart() override { return free; }
    uint64_t Base() override { return base; }
    bool Start() override { calls += 'S'; if (startOk && takes) Set(skips ? kBagLoop : kBagIntro); return startOk; }
    uint64_t Queued() override { return takes ? base : 0; }
    bool Push(uint64_t s) override { calls += s == kBagLoop ? 'L' : s == kBagIntro ? 'I' : 'O'; if (takes) Set(s); return true; }
    bool Clear() override { calls += 'C'; Set(kIdle); return true; }
    bool Leave() override { calls += 'V'; return true; }
    void Note(const char*, uint64_t) override {}
};
struct Rig {
    Fake e; BagMotion p{e}; BagReceiver r;
    void Run(uint64_t state, int ms, uint8_t stance = 0) {
        for (int t = 0; t < ms; t += 50) { e.now += 50; e.Step(); r.Push(state, stance, e.now); p.Now(e.now); r.Poll(e.live, e.now, p); p.Tick(); }
    }
    Rig() { Run(kMove, 200); assert(e.calls.empty()); }
};
int main() {
    {   // open, long hold, close, open again
        Rig g; g.Run(kInventoryState, 8000); assert(g.e.calls == "S" && g.e.base == kBagLoop && g.p.Showing());
        g.Run(kMove, 3000); assert(g.e.calls == "SVO" && g.e.base == kIdle && !g.p.Showing());
        g.Run(kInventoryState, 500); assert(g.e.calls == "SVOS");
        g.e.now += 3000; g.p.Now(g.e.now); g.r.Poll(g.e.live, g.e.now, g.p);   // link lost while open
        assert(g.e.calls == "SVOSCV" && g.e.base == kIdle);
    }
    { Rig g; g.e.autoLoop = false; g.Run(kInventoryState, 5000); assert(g.e.calls == "SL" && g.e.base == kBagLoop); }
    { Rig g; g.Run(kInventoryState, 300); g.Run(kMove, 3000); assert(g.e.calls == "SVO" && g.e.base == kIdle); }   // closed during the intro
    { Rig g; g.e.outroEnds = false; g.Run(kInventoryState, 2000); g.Run(kMove, 4000); assert(g.e.calls == "SVOC" && g.e.base == kIdle); }
    {   // never shows: a few tries, given up for this opening; the next one tries again, three openings in all
        Rig g; g.e.takes = false; g.Run(kInventoryState, 8000); assert(!g.p.Failed() && !g.p.Showing() && g.e.calls == "SLLLV");
        g.Run(kMove, 500); assert(g.e.calls == "SLLLV");
        g.Run(kInventoryState, 8000); g.Run(kMove, 500); assert(g.e.calls == "SLLLVSLLLV");
        g.Run(kInventoryState, 8000); g.Run(kMove, 500); assert(g.p.Failed() && g.e.calls == "SLLLVSLLLVSLLLV");
        g.Run(kInventoryState, 8000); assert(g.e.calls == "SLLLVSLLLVSLLLV");
    }
    {   // the start goes straight to the hold: the opening is placed, then everything as always
        Rig g; g.e.skips = true; g.Run(kInventoryState, 500); assert(g.e.calls == "SI" && g.e.base == kBagIntro);
        g.Run(kInventoryState, 4000); assert(g.e.calls == "SI" && g.e.base == kBagLoop);
        g.Run(kMove, 3000); assert(g.e.calls == "SIVO" && g.e.base == kIdle);
    }
    {   // refused once, then it works
        Rig g; g.e.takes = false; g.Run(kInventoryState, 8000); g.Run(kMove, 500); g.e.takes = true; g.e.calls.clear();
        g.Run(kInventoryState, 3000); g.Run(kMove, 3000); assert(g.e.calls == "SVO" && g.e.base == kIdle && !g.p.Showing());
    }
    { Rig g; g.e.steals = true; g.Run(kInventoryState, 8000); assert(!g.p.Showing() && g.e.calls == "SLLLV"); }
    { Rig g; g.e.startOk = false; g.Run(kInventoryState, 1000); assert(!g.p.Showing() && g.e.calls == "SV"); }
    {   // busy at first: waits; busy for long: this opening is skipped, the next one works
        Rig g; g.e.free = false; g.Run(kInventoryState, 500); assert(g.e.calls.empty());
        g.e.free = true; g.Run(kInventoryState, 200); assert(g.e.calls == "S");
        g.e.free = false; g.Run(kInventoryState, 100); assert(g.e.calls == "SV" && !g.p.Showing());   // a blow takes her
        g.Run(kMove, 300); g.Run(kInventoryState, 3000); g.e.free = true; g.Run(kInventoryState, 1000); g.Run(kMove, 500); assert(g.e.calls == "SV");
        g.Run(kInventoryState, 300); assert(g.e.calls == "SVS");
    }
    {   // the body is replaced: the new one is never touched for the old one's bag
        Rig g; g.Run(kInventoryState, 1500); g.e.live = {9, 9, 9, 9, true}; g.e.base = kIdle;
        g.p.Stop(); assert(g.e.calls == "S");
        g.Run(kInventoryState, 1000); g.Run(kMove, 1000); assert(g.e.calls == "S");
        g.Run(kInventoryState, 300); assert(g.e.calls == "SS");
    }
    {   // moved in memory while open: same body, nothing is stopped or started again
        Rig g; g.e.live = SameBody({5, 70, 3, 3, true}); g.Run(kMove, 200); g.Run(kInventoryState, 2000);
        g.e.live = SameBody({5, 90, 3, 3, true}); g.Run(kInventoryState, 2000); assert(g.e.calls == "S" && g.p.Showing());
        assert(!(SameBody({5, 90, 4, 4, true}) == g.e.live) && !SameBody({5, 0, 3, 0, true}).Live());
    }
    { Rig g; g.Run(kMove, 100, 2); g.Run(kInventoryState, 1000, 2); g.Run(kMove, 500, 2); assert(g.e.calls.empty()); }   // prone
    std::cout << "PASS bagmotion: open/hold/close, early close, no auto hold, stuck close, never shows, stolen, busy, new body, prone\n";
}
