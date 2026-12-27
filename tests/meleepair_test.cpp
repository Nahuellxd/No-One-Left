#undef NDEBUG
#include "core/enemydeath.h"
#include "core/healreplay.h"
#include "core/meleepair.h"
#include <cassert>
#include <cstdio>
using namespace coop;
int main() {
    using Do = MeleePair::Do;
    const uint64_t swing = CombatFnv("ellie-2h-blunt-attack-1"), grab = 0xbb2d5a6ea6d7ff81ull, intro = 0x5eb29c018fdf03b4ull, front = 0x96ea0914a59eb223ull, slit = 0x79a269561f2eea35ull, jab = 0x4932f8c0f66803cdull;
    assert(swing == 0x34442df9701737beull && MeleeSoloAction(swing));   // the id in the logs
    for (const char* n : {"meatshield-stealth-attack-grab-intro", "meatshield-switchblade-human-stealth-neck-jab-finisher", "ellie-2h-blunt-back-head-bash-finisher-sync"}) assert(!MeleeSoloAction(CombatFnv(n)));
    assert(CombatFnv("meatshield-stealth-attack-grab") == grab && CombatFnv("meatshield-stealth-attack-grab-front-intro") == intro && CombatFnv("meatshield-stealth-attack-grab-front") == front && CombatFnv("meatshield-switchblade-human-stealth-neck-jab-finisher") == jab);
    auto in = [](uint64_t a, uint8_t seq, float apart) { MeleePair::In i; i.action = a; i.seq = seq; i.foe = 9; i.canPair = i.here = true; i.apart = apart; return i; };
    {   // in place: at once; a metre away: brought first, then started
        MeleePair p; assert(p.Next(1000, in(swing, 1, .2f)) == Do::Pair);
        assert(p.Next(2000, in(grab, 2, 3.f)) == Do::Place && p.Next(2033, in(grab, 2, 3.f)) == Do::Wait && p.Next(2066, in(grab, 2, .1f)) == Do::Pair);
    }
    {   // it will not come: a swing goes on alone, two bodies never do
        MeleePair p; Do last{}; int places = 0;
        for (uint64_t t = 1000; t < 2500; t += 50) { last = p.Next(t, in(jab, 3, 3.f)); places += last == Do::Place; assert(last != Do::Pair && last != Do::Solo && last != Do::Opener); }
        assert(last == Do::Drop && places == 2);
        MeleePair q; for (uint64_t t = 1000; t < 1300; t += 50) last = q.Next(t, in(swing, 3, 3.f));
        assert(last == Do::Solo);
    }
    {   // dead or missing here, our own player at it, no native, partner's victim not known
        MeleePair p; auto i = in(jab, 1, 0); i.here = false; assert(p.Next(1, i) == Do::Drop);
        i = in(jab, 2, 0); i.ours = true; assert(p.Next(1, i) == Do::Drop);
        i = in(jab, 3, 0); i.canPair = false; assert(p.Next(1, i) == Do::Drop);
        i = in(jab, 4, 0); i.foe = 0; assert(p.Next(1, i) == Do::Opener);
        i = in(swing, 5, 0); i.foe = 0; assert(p.Next(1, i) == Do::Solo);
        i = in(jab, 6, 1.f); i.ourPlayer = .3f; assert(p.Next(1, i) == Do::Pair);   // never onto our player; near enough to start
        i = in(jab, 7, .1f); i.turned = 2.f; assert(p.Next(1, i) == Do::Place);
    }
    {   // refused by the game all along: given up in time
        MeleePair p; Do last{}; for (uint64_t t = 1000; t < 1900; t += 50) last = p.Next(t, in(jab, 1, 0)); assert(last == Do::Drop);
        assert(p.Next(1900, in(jab, 2, 0)) == Do::Pair);
    }
    {   // v8, 17:29:58: the approach is walked, the victim brought meanwhile, and the grab started once
        MeleePair p; auto i = in(intro, 1, 1.01f); i.turned = 1.4f;
        assert(MeleeApproach(intro) && !MeleeApproach(front) && !MeleeApproach(grab));
        assert(p.Next(1000, i) == Do::Place && p.Next(1050, i) == Do::Drop && !p.Paired());
        i = in(front, 2, .1f); i.reach = 2.2f; assert(p.Next(1260, i) == Do::Wait);   // still on her way
        i.reach = 1.2f; assert(p.Next(1310, i) == Do::Pair); p.Started(1310, 9, front);
        // The kill from the hold: her victim is not moved, whatever its place; somebody else is left alone.
        for (uint64_t t = 1310; t < 6000; t += 33) p.Watch(t, t < 2000 ? kStateMelee : kStateGunGrapple);
        i = in(slit, 3, .69f); i.turned = 2.89f; i.holding = i.taken = true; assert(p.Next(6000, i) == Do::Pair);
        i.seq = 4; i.foe = 8; assert(p.Next(6050, i) == Do::Drop);
        i = in(swing, 5, .1f); i.holding = true; assert(p.Next(6100, i) == Do::Drop);
        i = in(intro, 6, 3.f); i.foe = 0; assert(p.Next(6200, i) == Do::Drop);
    }
    {   // never over another move of two bodies, nor moving who is in one; the game going on by itself counts
        const uint64_t ko = CombatFnv("ellie-2h-blunt-right-ko-finisher-2"), sync = CombatFnv("ellie-2h-blunt-right-ko-finisher-2-sync");
        // A finisher (v8.4, 13:41:59): the first half alone, its victim brought meanwhile, the end over it with the victim.
        assert(meleehits::Begins(ko) && !meleehits::Ends(ko) && meleehits::Ends(sync) && !meleehits::Begins(sync) && sync == 0xf96515d3065f6d03ull);
        MeleePair p; assert(p.Next(1000, in(ko, 1, 1.f)) == Do::Place && p.Next(1030, in(ko, 1, .1f)) == Do::Wait && p.Next(1050, in(ko, 1, .1f)) == Do::Pair); p.Started(1050, 9, ko); assert(p.Paired());
        auto i = in(sync, 2, .3f); i.inMelee = true; i.doing = ko; assert(p.Next(1700, i) == Do::Pair);
        p.Reset(); i.seq = 3; i.apart = 3.f; assert(p.Next(1800, i) == Do::Place); i.apart = .1f; assert(p.Next(1850, i) == Do::Pair);
        i.seq = 4; i.apart = 3.f; i.taken = true; assert(p.Next(1900, i) == Do::Drop);   // in a move already: not moved
        i.seq = 5; i.doing = sync; assert(p.Next(2000, i) == Do::Already);
        MeleePair q; i = in(sync, 1, .1f); i.taken = true; assert(q.Next(1000, i) == Do::Wait && q.Next(1500, i) == Do::Drop);   // in somebody else's
        i = in(sync, 2, .1f); i.here = false; assert(q.Next(1550, i) == Do::Drop);
        i = in(ko, 3, .1f); i.reach = 2.5f; assert(q.Next(2000, i) == Do::Wait && q.Next(2300, i) == Do::Pair);
        i.seq = 4; i.ours = true; i.reach = 1.f; assert(q.Next(2400, i) == Do::Solo);   // ours to fight: she swings, nothing more
        // Any other move of two bodies still waits for the end of the one before.
        MeleePair g; i = in(grab, 1, .1f); i.inMelee = true; i.doing = swing; assert(g.Next(1000, i) == Do::Wait && g.Next(1800, i) == Do::Drop);
    }
    {   // a combo (v8.5, 14:01:15): her swing is left to touch; then the game goes on by itself
        MeleePair p; const uint64_t two = CombatFnv("ellie-2h-blunt-attack-2"), hit = CombatFnv("ellie-2h-blunt-attack-hit-1"), hit2 = CombatFnv("ellie-2h-blunt-attack-hit-2");
        assert(meleehits::Lands(hit) && !meleehits::Lands(swing) && MeleeTransfer(0xa6a073d940211cbcull) && !MeleeTransfer(intro) && MeleeApproach(0xa6a073d940211cbcull));
        assert(p.Next(1000, in(swing, 1, .1f)) == Do::Pair); p.Started(1000, 9, swing);
        auto i = in(hit, 2, .1f); i.inMelee = true; i.doing = swing;
        for (uint64_t t = 1200; t < 1400; t += 50) assert(p.Next(t, i) == Do::Wait);
        { MeleePair b = p; auto l = i; l.landed = true; assert(b.Next(1400, l) == Do::Already); b.Started(1400, 9, hit); assert(b.Paired());
          l = in(two, 3, .7f); l.inMelee = l.taken = true; l.doing = hit; assert(b.Next(1900, l) == Do::Pair); }     // the next swing has its victim too
        { MeleePair b = p; auto l = i; l.doing = hit; assert(b.Next(1400, l) == Do::Already); }
        { MeleePair b = p; auto l = i; l.ours = true; assert(b.Next(1400, l) == Do::Wait && b.Next(1450, l) == Do::Solo); }
        // It did not touch: the move is started for her, and the next swing the other way; missed again: back.
        assert(p.Next(1420, i) == Do::Pair); p.Started(1420, 9, hit);
        i = in(two, 3, .7f); i.inMelee = true; i.doing = hit; assert(p.Next(2000, i) == Do::Solo);
        i = in(hit2, 4, .1f); i.inMelee = true; i.doing = two; assert(p.Next(2200, i) == Do::Wait && p.Next(2420, i) == Do::Pair); p.Started(2420, 9, hit2);
        i = in(swing, 5, .1f); i.inMelee = true; i.doing = hit2; assert(p.Next(3000, i) == Do::Pair);
        i.seq = 6; i.apart = 3.f; assert(p.Next(3400, i) == Do::Solo);                                    // out of reach
        i = in(0x5d3db3a5a0b3f4efull, 7, 3.f); i.inMelee = i.taken = true; assert(p.Next(3500, i) == Do::Wait && p.Next(3800, i) == Do::Drop);
        assert(p.Next(3900, in(0xa6a073d940211cbcull, 8, .1f)) == Do::Pair && p.Next(3950, in(0xa6a073d940211cbcull, 9, 2.f)) == Do::Solo);
        for (const char* n : {"player-dodge-back-rt-a-open-relax", "player-dodge-left-lt-a-open-combat"}) assert(p.Next(5000, in(CombatFnv(n), 10, .1f)) == Do::Solo);
        assert(MeleeDodge(0x2cdd0fcb27b4799full) && !MeleeDodge(swing));
    }
    {   // the first swing from afar goes alone, and the ones after it with their victim once she is near (v8.8, 15:01:59)
        MeleePair p; auto i = in(swing, 1, .0f); i.gap = 1.75f; assert(p.Next(1000, i) == Do::Solo);
        const uint64_t hit = CombatFnv("ellie-2h-blunt-attack-hit-1"), two = CombatFnv("ellie-2h-blunt-attack-2");
        auto h = in(hit, 2, .0f); h.inMelee = true; h.doing = swing; h.gap = 1.f;
        { MeleePair b = p; auto l = h; l.landed = true; assert(b.Next(1300, l) == Do::Already); b.Started(1300, 9, hit);
          l = in(two, 3, .3f); l.inMelee = l.taken = true; l.doing = hit; l.gap = .8f; assert(b.Next(1900, l) == Do::Pair);
          l.seq = 4; l.gap = 1.4f; assert(b.Next(2500, l) == Do::Solo); }
        assert(p.Next(1230, h) == Do::Wait && p.Next(1460, h) == Do::Pair); p.Started(1460, 9, hit);   // alone it missed: the next with it
        i = in(two, 3, .3f); i.inMelee = true; i.doing = hit; i.gap = .8f; assert(p.Next(2000, i) == Do::Pair);
    }
    {   // who she is at: through the grab and the hold, until she is done
        MeleePair p; p.Started(1000, 9, grab); assert(p.Busy(9) && !p.Busy(8) && !p.Busy(0) && p.Paired());
        for (uint64_t t = 1000; t < 9000; t += 33) { p.Watch(t, t < 1700 ? kStateMelee : kStateGrapple); assert(p.Busy(9)); }
        p.Watch(9050, kStateMelee); assert(p.Busy(9)); p.Watch(9100, CombatFnv("Move")); assert(!p.Busy(9) && !p.Paired());
        p.Started(10000, 9, swing); assert(!p.Paired()); p.Watch(10600, kStateMelee); assert(p.Busy(9)); p.Watch(10700, kStateMelee); assert(!p.Busy(9));
    }
    {   // let go
        HoldRelease h; const uint64_t move = CombatFnv("Move"); int n = 0;
        for (uint64_t t = 0; t < 3000; t += 33) assert(!h.Update(t, kStateGrapple, kStateGrapple) && !h.Update(t, 0, kStateGrapple));
        for (uint64_t t = 3000; t < 3600; t += 33) assert(!h.Update(t, move, kStateGrapple));
        for (uint64_t t = 3600; t < 5000; t += 33) n += h.Update(t, move, kStateGrapple); assert(n == 1);
        assert(!h.Update(5000, move, move));
    }
    {   // a death waits for the move that kills it, but not for ever; it waits for the copy to arrive
        EnemyDeaths e; using D = EnemyDeaths::Do; e.Ask(1, 1000);
        assert(e.Step(1, 1000, true, true) == D::None && e.Step(1, 3000, true, true) == D::None && e.Step(1, 3033, false, true) == D::Done);
        e.Ask(2, 1000); for (uint64_t t = 1000; t < 6000; t += 100) assert(e.Step(2, t, true, true) == D::None);
        assert(e.Step(2, 6000, true, true) == D::Die && e.Step(2, 6100, true, true) == D::None);
        e.Ask(3, 1000); e.Step(3, 1000, true, true); assert(e.Step(3, 2000, true, false) == D::Die);
        e.Ask(4, 1000, 120); assert(e.Step(4, 1100, true) == D::None && e.Step(4, 1120, true) == D::Die && e.Any());
    }
    {   // medkit: 300 ms late, so 300 ms longer; the trigger works
        HealReplay h; int began = 0, ended = 0; uint64_t off = 0; float pr = 0;
        for (uint64_t t = 1000; t < 6000; t += 33) {
            const auto o = h.Update(t, t < 3500, t >= 1300, pr); began += o.began; if (o.ended) { ++ended; off = t; }
            if (o.hold) { assert(!o.byX && t >= 1300); pr = std::min(1.f, pr + .013f); }
        }
        assert(began == 1 && ended == 1 && off >= 3780 && off <= 3900);
    }
    {   // the trigger does nothing: the other button, and at once the next time
        HealReplay h; float pr = 0; int x = 0; bool sw = false;
        for (uint64_t t = 1000; t < 6000; t += 33) { const auto o = h.Update(t, t < 4000, true, pr); sw |= o.switched; if (o.hold && o.byX) { ++x; pr += .01f; } }
        assert(sw && x > 30);
        assert(!h.Update(7000, false, true, 0).hold && h.Update(7033, true, true, 0).byX);
        HealReplay n; assert(!n.Update(1, true, false, 0).hold && !n.Update(5000, false, true, 0).hold);   // she never held one
    }
    {   // the wire
        PlayerState s, g; s.meleeFoe = MeleeFoe{77, {1, 2, 3}, .5f}; Writer w; Write(w, s); Reader r(w.data().data(), w.data().size());
        assert(Read(r, g) && g.meleeFoe && g.meleeFoe->sid == 77 && g.meleeFoe->pos.z == 3 && g.meleeFoe->yaw == .5f && !r.remaining());
        Reader cut(w.data().data(), w.data().size() - 4); assert(!Read(cut, g));
        EnemyDamage d{5, 0, kReportKilled | kReportPlaced, 3, {4, 5, 6}}, b; Writer v; Write(v, d); Reader q(v.data().data(), v.data().size());
        assert(Read(q, b) && b.epoch == 3 && b.pos.y == 5);
        EnemyDamage plain{5, 2, 0, 3}; Writer u; Write(u, plain); Reader z(u.data().data(), u.data().size()); assert(Read(z, b) && b.pos.y == 0 && !z.remaining());
    }
    {   // an enemy's move on our player is not a blow of ours
        CombatSender c; CombatReading r; r.state = CombatFnv("Move"); c.Update(1, r); r.state = kStateMelee; r.defending = true; r.attack = 4;
        c.Update(34, r); assert(!c.swung && c.wire.meleeSeq == 0);
        r.state = CombatFnv("Move"); c.Update(67, r); r.state = kStateMelee; r.defending = false; c.Update(100, r); assert(c.swung);
    }
    std::puts("PASS: meleepair");
}
