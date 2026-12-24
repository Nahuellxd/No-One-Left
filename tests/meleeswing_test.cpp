#include "core/meleeswing.h"
#include "core/combatsync.h"
#include <cassert>
#include <iostream>
#include <vector>
using namespace coop;
// blows: times of each blow (ms). The state is Melee from the first to 700 ms after the last.
static int Count(std::vector<int> blows, float scale, bool frozen = false, float hold = 0, int step = 33, int land = 0) {
    MeleeSwing m; int n = 0; const int end = 4000 + blows.back() + 2000;
    for (int t = 1; t < end; t += step) {
        const int g = t - 3000; int last = -9000;
        for (int b : blows) if (b <= g) last = b;
        const bool melee = last >= 0 && g - last < 700;
        int hit = -9000;   // the clock starts over `land` ms after (before) the blow starts
        for (int b : blows) if (b + land <= g) hit = b + land;
        float v = (g - hit) / 1000.f; if (v < hold) v = 0; else v -= hold;
        n += m.Update(t + 10000, melee, frozen ? 7.f : scale < 0 ? -1.f : v * scale);
    }
    return n;
}
int main() {
    assert(Count({0}, 1) == 1);
    assert(Count({0, 450, 900, 1400}, 1) == 4);              // a combo inside one Melee state
    assert(Count({0, 450, 900, 1400}, 1, false, 0.15f) == 4);// held at zero during each blow
    for (int land : {-100, -40, 30, 100, 300, 400}) {        // whenever in the blow the clock starts over
        assert(Count({0}, 1, false, 0, 33, land) == 1);
        assert(Count({0, 450, 900, 1400}, 1, false, 0, 33, land) == 4);
        assert(Count({0, 1500, 3000}, 1, false, 0, 33, land) == 3);
    }
    assert(Count({0, 450, 900}, 1, false, 0, 120) == 3);     // slow frames
    assert(Count({0, 1500, 3000}, 1) == 3);                  // separate blows: not twice for entry + restart
    assert(Count({0, 450, 900}, -1) == 1);                   // unreadable: state entry only, as before
    assert(Count({0, 450, 900}, 1, true) == 1);              // a constant
    assert(Count({0, 450, 900}, 30) == 1);                   // frames, not seconds: not believed
    CombatSender s; CombatReading r; r.state = CombatFnv("Move"); uint64_t t = 1000;
    auto run = [&](int ms, float from) { for (int i = 0; i < ms; i += 33) { t += 33; r.sinceAttack = from + i / 1000.f; s.Update(t, r); } };
    run(1000, 5); r.state = kStateMelee; run(450, 0); run(450, 0); run(450, 0);
    assert(s.wire.meleeSeq == 3);
    r.state = CombatFnv("Move"); run(300, .5f); run(600, 0); assert(s.wire.meleeSeq == 3);   // a restart outside Melee (a shot) is no blow
    {   // By attack (live 19:38, combo of 15, 19 and 51 reads), with a clock that never starts over or does so on a hit.
        for (bool hit : {false, true}) for (int late : {0, 1}) {
            MeleeSwing m; int n = 0; uint64_t at = 1000; float v = 100;
            auto go = [&](int reads, bool melee, uint64_t attack) { for (int i = 0; i < reads; ++i) { at += 45; v += .045f; if (hit && melee && i == 5) v = 0; n += m.Update(at, melee, v, i < late && !n ? 0 : attack); } };
            go(30, false, 0); go(15, true, 0x60b0); go(19, true, 0x5ec0); go(51, true, 0x5cd0); assert(n == 3);
            go(20, false, 0); go(27, true, 0x60b0); assert(n == 4);
        }
    }
    std::cout << "PASS meleeswing: one count per blow, falls back to state entry when the clock is not one\n";
}
