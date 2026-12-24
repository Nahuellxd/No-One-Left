#include "core/throwowner.h"
#include "core/throwcue.h"
#include "core/throwland.h"
#include "core/protocol.h"
#include <cstdio>
#include <cstdlib>
using namespace coop;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

static void Owner() {
    CHECK(ThrowOwner({}) == -1);
    CHECK(ThrowOwner({0, 0, 0, {0.4f, 1.9f}}) == 0);
    CHECK(ThrowOwner({0, 0, 0, {1.9f, 0.4f}}) == 1);
    CHECK(ThrowOwner({0, 0, 0, {0.4f, 0.6f}}) == -1);           // side by side, nothing else known
    CHECK(ThrowOwner({2, 0, 0, {0.4f, 0.6f}}) == 1);
    CHECK(ThrowOwner({3, 1, 0, {0.4f, 0.6f}}) == 0);            // both named in one place says nothing
    CHECK(ThrowOwner({0, 0, 0, {0.4f, -1}}) == -1);
    CHECK(ThrowOwner({0, 0, 1, {NAN, NAN}}) == 0);
    CHECK(ThrowOwner({0, 0, 0, {500, 700}}) == -1);
}

constexpr uint64_t kBrick = 0xf9236d1e24832c9aull;

// Tap without aiming: the engine's count goes up as the brick leaves the hand. Her side draws nothing else, does not
// aim, and presses once.
static void Quick(bool xWorks) {
    CombatSender snd; snd.useThrowCount = true; ThrowCue cue; CombatReplay rep;
    CombatReading own, her; own.weapon = her.weapon = kBrick; own.state = her.state = 1;
    int presses = 0, xs = 0, holsters = 0, draws = 0; bool held = false; uint64_t gone = 0;
    for (uint64_t t = 1000; t < 6000; t += 33) {
        if (t >= 2000) { snd.throwCount = 1; own.weapon = 0; }
        const auto prior = snd.wire.throwSeq;
        auto w = snd.Update(t, own);
        snd.threw = cue.Update(t, own, 0, {.7f, .1f}, w, snd.threw, prior);
        snd.wire.throwSeq = w.throwSeq;
        CHECK(!snd.threw || (w.weapon == kBrick && (w.flags & kCombatQuickThrow) && cue.view.yaw == .7f));
        auto a = rep.Update(t, w, her, true, {.7f, .1f});
        her.aimingThrowable = a.aim;
        presses += a.throwPressed; xs += a.throwByX; holsters += a.holster; draws += a.draw != 0;
        if (a.throwPressed) {
            held = a.holdView && a.view.yaw == .7f;
            CHECK(a.throwByX ? a.triggerUntil <= t && a.meleeUntil > t && !a.aim : a.triggerUntil > t && a.aim);
            if (xWorks || !a.throwByX) gone = t + 330;
        }
        if (gone && t >= gone) { gone = 0; her.weapon = 0; rep.ThrowSeen(); }
    }
    CHECK(xs == 1 && presses == (xWorks ? 1 : 2) && draws == 0 && holsters <= 1 && held && !her.weapon);
    CHECK(rep.quickByX == xWorks);
}

// The numbers of the game's own launches (log of 2026-12-23).
static void Landing() {
    // Aimed: arc from 170.47 7.61 -412.78 at 12.97 4.54 -0.87, the game says it lands at 182.74 7.53 -413.59.
    const Vec3 arc{170.47f, 7.61f, -412.78f}, v{12.97f, 4.54f, -.87f}, land{182.74f, 7.53f, -413.59f};
    const auto l = LandingOf(arc, v, land, 6.26f);
    CHECK(l && Distance(l->at, land) < .1f && l->time > .9f && l->time < 1.f);
    // Hers leaves from 171.09 8.20 -414.33: another speed, the same place.
    const Vec3 her{171.09f, 8.2f, -414.33f};
    const auto s = SpeedTo(her, *l);
    CHECK(s && Distance(ThrowAt(her, *s, l->time), land) < .1f && s->x > 11 && s->z > 0);
    // Not aimed, no target: to the floor.
    const auto f = LandingOf({171.28f, 8.16f, -412.48f}, {16.87f, 4.13f, -2.17f}, {}, 6.26f);
    CHECK(f && std::fabs(f->at.y - 6.26f) < .01f && f->time > 1 && f->time < 1.3f);
    // A target the flight does not pass is not believed.
    const auto g = LandingOf({171.28f, 8.16f, -412.48f}, {16.87f, 4.13f, -2.17f}, Vec3{0, 0, 0}, 6.26f);
    CHECK(g && Distance(g->at, f->at) < .01f);
    CHECK(!LandingOf({0, 0, 0}, {0, 0, 0}, {}, 0) && !LandingOf({NAN, 0, 0}, v, land, 0) && !LandingOf(arc, v, {}, NAN));
    CHECK(!SpeedTo({900, 0, 0}, *l) && !SpeedTo(her, {{0, NAN, 0}, 1, 0}) && !SpeedTo(her, {land, 0, 0}));
    const auto a = SpeedAlong({0, 4.5f, 13}, 1, 0);
    CHECK(a && std::fabs(a->x - 13) < .01f && a->y == 4.5f && std::fabs(a->z) < .01f && !SpeedAlong({0, 4.5f, 13}, 0, 0));
    PlayerState p, r; p.throwLanding = *l; p.throwLanding->n = 7;
    Writer w; Write(w, p); Reader rd(w.data().data(), w.data().size());
    CHECK(Read(rd, r) && r.throwLanding && r.throwLanding->n == 7 && r.throwLanding->at.x == l->at.x && !r.throwFrom);
    p.throwLanding->time = 0;
    Writer bad; Write(bad, p); Reader rb(bad.data().data(), bad.data().size());
    CHECK(!Read(rb, r));
}

// Aimed: the arm gesture is seen first and the count about 300 ms (or, for a slow release, 1 s) later. One throw.
static void AimedOnce(uint64_t late) {
    CombatSender snd; snd.useThrowCount = true; ThrowCue cue;
    CombatReading own; own.weapon = kBrick; own.state = 1; int threw = 0;
    for (uint64_t t = 1000; t < 6000; t += 33) {
        own.aimingThrowable = t < 2000; own.aiming = t < 2300;
        if (t >= 2033 + late) { snd.throwCount = 1; own.weapon = 0; }
        const auto prior = snd.wire.throwSeq;
        auto w = snd.Update(t, own);
        snd.threw = cue.Update(t, own, t >= 2030 ? 0x9f9110dcbdc3183dull : 0, {1, 0}, w, snd.threw, prior);
        snd.wire.throwSeq = w.throwSeq;
        threw += snd.threw;
        CHECK(!(w.flags & kCombatQuickThrow));
    }
    CHECK(threw == 1 && snd.wire.throwSeq == 1);
}

// A launch counted for us with nothing in our hand, or right after our own (hers, taken for ours), is not a throw.
static void NotOurs() {
    ThrowCue cue; CombatReading own; CombatWire w; own.state = 1; w.throwSeq = 5;
    CHECK(!cue.Update(1000, own, 0, {}, w, true, 4) && w.throwSeq == 4);
    own.weapon = kBrick; w.throwSeq = 5;
    CHECK(cue.Update(2000, own, 0, {}, w, true, 4) && w.throwSeq == 5);
    w.throwSeq = 6;
    CHECK(!cue.Update(2500, own, 0, {}, w, true, 5) && w.throwSeq == 5);
    w.throwSeq = 6;
    CHECK(cue.Update(4500, own, 0, {}, w, true, 5) && w.throwSeq == 6);
}

static void Wire() {
    PlayerState s, r; s.throwFrom = Vec3{1, 2, 3}; s.combat.meleeAction = 9;
    Writer w; Write(w, s); Reader rd(w.data().data(), w.data().size());
    CHECK(Read(rd, r) && r.throwFrom && r.throwFrom->z == 3 && r.combat.meleeAction == 9 && !r.releaseView);
    s.throwFrom->y = NAN;
    Writer bad; Write(bad, s); Reader rb(bad.data().data(), bad.data().size());
    CHECK(!Read(rb, r));
}
int main() { Owner(); Quick(true); Quick(false); Landing(); AimedOnce(300); AimedOnce(1000); NotOurs(); Wire(); std::puts("throwowner PASS"); }
