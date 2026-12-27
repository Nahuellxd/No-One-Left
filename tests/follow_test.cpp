// Sprint, doors and deaths of the partner copied on this PC (core/sprintfollow.h, doorsync.h, enemydeath.h).
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include "core/doorsync.h"
#include "core/enemydeath.h"
#include "core/sprintfollow.h"
using namespace coop;

// The partner runs at 4.4 m/s for a minute; she jogs at 2.95 unless the way that works on her is used.
static float RunBehind(int works, bool buttonStops, float* worst) {
    SprintFollow s; float her = 0, they = 0; *worst = 0;
    for (uint64_t t = 1000; t < 61000; t += 33) {
        they += 4.4f * 0.033f;
        const auto o = s.Update(t, 4.4f, they - her, true, {her, 0, 0});
        const int way = o.native ? o.button ? 1 : 0 : o.button ? 2 : -1;
        her += (way >= 0 && way == works ? 4.6f : buttonStops && o.button ? 0.f : they - her > 0 ? 2.95f : 2.f) * 0.033f;
        *worst = std::max(*worst, they - her);
    }
    return they - her;
}

int main() {
    float worst;
    assert(RunBehind(0, true, &worst) < 0.5f && worst < 1.f);          // the first way: v4 was 3.4 m behind after 2.3 s
    assert(RunBehind(1, false, &worst) < 0.5f && worst < 5.f);
    assert(RunBehind(2, false, &worst) < 0.5f && worst < 7.f);
    RunBehind(-1, true, &worst); assert(worst < 112.f);                 // nothing works: she still jogs, the button is let go
    {   // a jogging partner is never sprinted after; one who stops ends it; a wall does not lose a way that worked
        SprintFollow s; for (uint64_t t = 1; t < 5000; t += 33) assert(!s.Update(t, 2.95f, 0.4f, true, {2.95f * t / 1000.f, 0, 0}).want);
        float x = 0; uint64_t t = 6000;
        for (; t < 9000; t += 33) { x += 0.15f; assert(s.Update(t, 4.5f, 0.3f, true, {x, 0, 0}).native); }
        assert(s.Proven() && s.Speed() > 4);
        for (; t < 11500; t += 33) s.Update(t, 4.5f, 3.f, true, {x, 0, 0});
        assert(s.Current() == SprintFollow::Native);
        assert(!s.Update(t, 0, 0.1f, false, {x, 0, 0}).want);
        s.Moved(); assert(s.Speed() == 0);
    }
    {   // a door: she walks up, presses, the game takes over
        DoorFollow d; assert(!d.Update(1, 0, {}).busy);
        d.Partner(100, kStateMove, {5, 0, 5}, 1.f); d.Partner(130, kStateDoor, {5, 0, 5}, 1.f); d.Partner(160, kStateDoor, {6, 0, 6}, 1.f);
        assert(d.Spot().x == 5);
        auto o = d.Update(170, kStateMove, {4, 0, 5}); assert(o.say == DoorFollow::Out::Say::Asked && !o.press && !o.busy);   // still walking
        o = d.Update(300, kStateMove, {4.9f, 0, 5}); assert(o.ask == 1 && !o.press && o.busy && !o.place);   // by name first
        o = d.Update(400, kStateMove, {4.9f, 0, 5}); assert(!o.ask && !o.press && o.busy);
        o = d.Update(420, kStateDoor, {4.9f, 0, 5}); assert(o.say == DoorFollow::Out::Say::Opened && !o.busy);
        assert(!d.Update(500, kStateDoor, {4.9f, 0, 5}).busy);
        d.Partner(600, kStateMove, {}, 0); d.Partner(5000, kStateDoor, {1, 0, 1}, 0); assert(d.Update(5001, kStateMove, {1, 0, 1}).ask == 1);   // the next door
    }
    {   // she cannot get there: put there once, faced again after three presses, and given up in the end
        DoorFollow d; d.Partner(1, kStateMove, {}, 0); d.Partner(2, kStateDoor, {5, 0, 5}, 0);
        int places = 0, edges = 0; bool was = false, gave = false; Vec3 her{0, 0, 0};
        for (uint64_t t = 3; t < 9000; t += 33) {
            const auto o = d.Update(t, kStateMove, her);
            if (o.place) { ++places; her = d.Spot(); assert(t > 500); }
            if (o.press && !was) ++edges;
            was = o.press; gave |= o.say == DoorFollow::Out::Say::GaveUp;
        }
        assert(places == 2 && edges == 3 && gave && d.Presses() == 5);
    }
    { DoorFollow d; d.Partner(1, kStateDoor, {}, 0); assert(!d.Update(2, 0, {}).busy); }   // joined while they were at it: not ours to repeat
    {   // deaths: npc-die, again, then npc-kill once; nothing more when it is dead
        EnemyDeaths e; e.Ask(7, 1000); e.Ask(7, 1200); using D = EnemyDeaths::Do;
        assert(e.Step(7, 1000, true) == D::Die && e.Step(7, 1100, true) == D::None && e.Step(7, 1400, true) == D::Die);
        assert(e.Step(7, 2600, true) == D::Kill && e.Step(7, 2700, true) == D::None && e.Step(7, 2800, false) == D::Done && !e.Open(7));
        assert(e.Step(7, 2900, true) == D::None);
        e.Ask(8, 1); e.Ask(9, 1); int n = 0; e.Each([&](uint64_t s) { ++n; e.Step(s, 2, false); }); assert(n == 2 && !e.Open(8) && !e.Open(9));
    }
    std::puts("PASS: follow");
}
