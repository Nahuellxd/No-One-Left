// The clone after a jump or a ladder: from behind, from far, after a press that did nothing, and one that never works.
#undef NDEBUG
#include "core/movefollow.h"
#include <cassert>
#include <cstdio>
using namespace coop;
struct Run {
    MoveFollow f; Vec3 her; uint64_t state = kStateMove, t = 1000; int places = 0, edges = 0, asks = 0, deaf = 0; float ropeSign = -1; bool was = false, busy = false; MoveFollow::Say last{}; float pressedAt = 99;
    void Tick(float speed = 4.f) {
        const auto o = f.Update(t, state, her, 0.f);
        if (o.say != MoveFollow::Say::None) last = o.say;
        busy = o.rope;
        if (o.place) { ++places; her = f.Spot(); }
        if ((o.press && !was) || o.ask) { asks += o.ask != 0; ++edges; if (deaf-- <= 0) { state = f.Name()[0] == 'j' ? tstate::Jump : f.Rope() ? tstate::Rope : tstate::Ladder; pressedAt = her.z; } }
        was = o.press != 0;
        if (o.on && state == kStateMove) { her.x += o.x * speed * .033f; her.z += o.z * speed * .033f; }
        if (MoveFollow::Climbs(state)) her.y += o.z * (state == tstate::Rope ? ropeSign : 1.f) * .033f;
        t += 33;
    }
};
static void RunUp(Run& r, float to) { for (float z = to - 4; z <= to; z += .13f) { r.f.Partner(r.t, kStateMove, {0, 0, z}, 0); r.t += 33; } }
int main() {
    using Say = MoveFollow::Say;
    {   // a metre behind, running: she jumps at the fence, not where she was
        Run r; RunUp(r, 10); r.her = {0, 0, 9.f}; r.f.Partner(r.t, tstate::Jump, {0, .1f, 10}, 0);
        for (int i = 0; i < 60 && r.state == kStateMove; ++i) { r.Tick(); if (r.her.z > 10.1f) r.her.z = 10.1f; }
        assert(r.state == tstate::Jump && r.pressedAt > 9.6f && !r.places); r.Tick(); assert(r.last == Say::Done);
        assert(!r.f.Update(r.t, tstate::Jump, r.her, 0).on);
    }
    {   // far behind: put at the run-up, which is a place the partner was
        Run r; RunUp(r, 10); r.her = {3, 0, 4}; r.f.Partner(r.t, tstate::Jump, {0, .1f, 10}, 0);
        for (int i = 0; i < 90 && r.state == kStateMove; ++i) r.Tick();
        assert(r.state == tstate::Jump && r.places == 1 && r.f.Spot().z > 8.4f && r.f.Spot().z < 9.3f && r.pressedAt > 9.6f);
    }
    {   // the ladder: the first press is lost, the second is not; then up to the partner and over the top
        Run r; RunUp(r, 10); r.her = {0, 0, 9.95f}; r.deaf = 1; r.f.Partner(r.t, tstate::Ladder, {0, 0, 10}, 0);
        for (int i = 0; i < 60 && r.state == kStateMove; ++i) r.Tick();
        assert(r.state == tstate::Ladder && r.edges == 2 && r.asks == 1 && !r.places && r.f.Rung(1).z == 10);
        r.f.Partner(r.t, tstate::Ladder, {0, 2, 10}, 0); for (int i = 0; i < 100; ++i) r.Tick(); assert(std::fabs(r.her.y - 2) < .2f);
        r.f.Partner(r.t, kStateMove, {0, 4, 11}, 0); for (int i = 0; i < 100; ++i) r.Tick(); assert(r.her.y > 3.8f);
        r.f.Partner(r.t, kStateMove, {0, 0, 12}, 0); for (int i = 0; i < 100; ++i) r.Tick(); assert(r.her.y < 1.f);
        r.state = kStateMove; assert(!r.f.Update(r.t, kStateMove, r.her, 0).on);
    }
    {   // neither the order nor the button: onto it where the partner is, once they are on their way
        Run r; RunUp(r, 10); r.her = {0, 0, 9.95f}; r.deaf = 2; const auto t0 = r.t;
        for (int i = 0; i < 90 && r.state == kStateMove; ++i) { r.f.Partner(r.t, tstate::Ladder, {0, -std::max(0.f, float(r.t - t0) - 900.f) * .001f, 11.6f}, 3.f); r.Tick(); }
        assert(r.state == tstate::Ladder && r.edges == 3 && r.asks == 2 && r.t - t0 < 1500 && r.f.Rung(2).y < -.1f && r.f.RungYaw(2) == 3.f);
        const Vec3 p = LadderPoint({1, 2, 3}, 0, 1.25f, .5f); assert(p.x == 1 && p.y == 3.25f && p.z == 3.5f);
    }
    {   // down, she sooner than the partner: she waits for them on the way, and is not sent back up (16:42:07)
        Run r; for (int i = 0; i < 30; ++i) { r.f.Partner(r.t, kStateMove, {0, 5, 8}, 0); r.t += 33; }
        r.state = tstate::Ladder; r.her = {0, 4.6f, 10}; float top = 0;
        for (int i = 0; i < 30; ++i) { r.f.Partner(r.t, kStateMove, {0, 5, 9}, 0); r.Tick(); top = std::max(top, r.her.y); }
        r.her.y = 3.9f;
        for (float y = 5; y > 1; y -= .04f) { r.f.Partner(r.t, tstate::Ladder, {0, y, 10}, 0); r.Tick(); top = std::max(top, r.her.y); }
        assert(top < 4.65f && r.her.y < 2.f);
        r.f.Partner(r.t, kStateMove, {0, 0, 9}, 0); for (int i = 0; i < 60; ++i) r.Tick(); assert(r.her.y < .2f);
    }
    {   // on a ladder nobody takes: back to where the partner is, after a moment
        Run r; RunUp(r, 10); r.state = tstate::Ladder; r.her = {0, 1.5f, 10}; for (int i = 0; i < 150; ++i) r.Tick(); assert(r.her.y < .2f);
    }
    for (int deaf = 0; deaf < 5; ++deaf) {   // a rope: she waits below until the partner is off it, jumps at it or presses the button, and goes up to where they left it
        Run r; RunUp(r, 10); r.her = {0, 0, 9.5f}; r.deaf = deaf; float y = 0;
        for (int i = 0; i < 150; ++i) { r.f.Partner(r.t, tstate::Rope, {0, y += .024f, 10.2f}, 0); r.Tick(); assert(r.state == kStateMove && !r.edges && r.her.z < 10.1f); }
        for (int i = 0; i < 40; ++i) { r.f.Partner(r.t, tstate::ClimbUp, {0, y += .04f, 10.5f}, 0); r.Tick(); assert(!r.edges); }
        for (int i = 0; i < 240; ++i) { r.f.Partner(r.t, kStateMove, {0, i < 60 ? y : -3.f, 11 + i * .1f}, 0); r.Tick(); if (r.state == tstate::Rope && r.her.y < 5) assert(r.busy); }
        assert(r.state == tstate::Rope && r.last == Say::Done && r.edges == deaf + 1 && !r.asks && r.her.y > 4.5f);   // though they are down somewhere else by now
        r.state = tstate::ClimbUp; assert(!r.f.Update(r.t, r.state, r.her, 0).on);
    }
    {   // the stick after all the other way: off at the foot, turned round, once more, and up
        Run r; RunUp(r, 10); r.her = {0, 0, 9.9f}; r.ropeSign = 1; float y = 0; int offs = 0;
        for (int i = 0; i < 100; ++i) { r.f.Partner(r.t, tstate::Rope, {0, y += .05f, 10.2f}, 0); r.Tick(); }
        for (int i = 0; i < 400 && r.state != tstate::ClimbUp; ++i) { r.f.Partner(r.t, kStateMove, {0, 5, 12}, 0); r.Tick(); if (r.state == tstate::Rope && r.her.y < -.1f) { r.her.y = 0; r.state = kStateMove; ++offs; } if (r.her.y > 4.9f) r.state = tstate::ClimbUp; }
        assert(offs == 1 && r.state == tstate::ClimbUp && r.edges == 2);
    }
    {   // half a metre beside it: to the very spot first (10 jumps for nothing, 00:06:48)
        Run r; RunUp(r, 10); r.her = {.5f, 0, 10.4f}; float y = 0; for (int i = 0; i < 60; ++i) { r.f.Partner(r.t, tstate::Rope, {0, y += .08f, 10.2f}, 0); r.Tick(); }
        for (int i = 0; i < 60 && r.state == kStateMove; ++i) { r.f.Partner(r.t, kStateMove, {0, 5, 12}, 0); r.Tick(); if (r.edges) assert(std::hypot(r.her.x, r.her.z - 10) < .35f); }
        assert(r.state == tstate::Rope && r.edges == 1);
    }
    {   // the partner went past it and took it with the wall before them: she stops in front of it, facing it
        Run r; RunUp(r, 10.7f); r.her = {.3f, 0, 10.6f}; float y = 0; for (int i = 0; i < 60; ++i) { r.f.Partner(r.t, tstate::Rope, {0, y += .08f, 10.2f}, 0); r.Tick(); }
        for (int i = 0; i < 60 && r.state == kStateMove; ++i) { r.f.Partner(r.t, kStateMove, {0, 5, 12}, 0); r.Tick(); if (r.edges) assert(r.her.z < 10.26f - .01f && r.her.z > 9.6f && r.f.Yaw() == 0); }
        assert(r.state == tstate::Rope && r.edges == 1 && std::fabs(r.f.Spot().z - 9.95f) < .01f);
    }
    {   // the partner thinks better of it and lets go at the foot: she stays where she is
        Run r; RunUp(r, 10); r.her = {0, 0, 9.5f}; for (int i = 0; i < 30; ++i) { r.f.Partner(r.t, tstate::Rope, {0, .5f, 10.2f}, 0); r.Tick(); }
        for (int i = 0; i < 60; ++i) { r.f.Partner(r.t, kStateMove, {0, 0, 9}, 0); r.Tick(); } assert(!r.edges && !r.f.Update(r.t, kStateMove, r.her, 0).on);
    }
    {   // down one, and still holding on at its foot: she lets go
        Run r; RunUp(r, 10); r.state = tstate::Rope; r.her = {0, 2, 10}; uint64_t pressed = 0; r.f.Partner(r.t, kStateMove, {0, 0, 9}, 0);
        for (int i = 0; i < 200; ++i) { const auto o = r.f.Update(r.t, r.state, r.her, 0); pressed |= o.press; assert(!o.press || r.her.y < .4f); r.her.y = std::max(.3f, r.her.y - o.z * .033f); r.t += 33; }
        assert(pressed == 0x80);
    }
    {   // a rope she cannot take: let go after a while
        Run r; RunUp(r, 10); r.her = {0, 0, 10}; r.deaf = 1000; r.f.Partner(r.t, tstate::Rope, {0, 0, 10}, 0); r.Tick(); r.f.Partner(r.t, kStateMove, {0, 5, 10}, 0); const auto t0 = r.t;
        while (r.last != Say::GaveUp) { r.Tick(); assert(r.t - t0 < 5600); } assert(r.edges >= 5);
    }
    {   // a place where it cannot be: a few tries, then she is let go
        Run r; RunUp(r, 10); r.her = {0, 0, 10}; r.deaf = 1000; r.f.Partner(r.t, tstate::Ladder, {0, 0, 10}, 0); const auto t0 = r.t;
        while (r.last != Say::GaveUp) { r.Tick(); assert(r.t - t0 < 4000); }
        assert(r.asks >= 4 && r.edges - r.asks == 1 && r.edges <= 11 && !r.places && !r.f.Update(r.t, kStateMove, r.her, 0).on);
    }
    { Run r; r.f.Partner(1, tstate::Jump, {}, 0); assert(!r.f.Update(2, kStateMove, {}, 0).on); }   // joined in the middle of one
    std::puts("PASS: movefollow");
}
