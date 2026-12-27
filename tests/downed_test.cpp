// Down and up again between two PCs that hear each other late and not always, and the same alone with the clone.
#undef NDEBUG
#include "core/downed.h"
#include "core/simlink.h"
#include <cassert>
#include <cstdio>
#include <deque>
using namespace coop;
struct Pc {   // one player's game: health as the game would keep it
    Downed d; float hp = 100; bool dead = false, held = false, usable = true, dying = false, bound = false; float dist = 1.5f; DownOut o; std::optional<DownWire> heard; int logs = 0; int guards = 0;
    void Hit(float by) { hp = o.guard ? std::max(1.f, hp - by) : hp - by; if (hp <= 0) dead = true; }
    void Tick(uint64_t t) {
        DownIn in; in.now = t; in.usable = usable && !dead; in.health = hp; in.partner = heard; in.partnerNear = true; in.distance = dist; in.held = held; in.dying = dying; in.bound = bound;
        o = d.Tick(in); if (o.health) hp = float(o.health); if (o.die) { hp = 0; dead = true; } logs += !o.log.empty(); guards += o.guard;
    }
};
struct Two {
    Pc a, b; uint64_t t = 1000; SimLink ab, ba; LinkSpec spec;
    explicit Two(LinkSpec s = {}) : spec(s) { ab.Start(s, 5); ba.Start(s, 9); }
    static void Post(SimLink& l, uint64_t t, const Pc& p) { Writer w; Write(w, p.d.Wire()); l.Send(t, 1, w.data()); }
    static void Hear(SimLink& l, uint64_t t, Pc& p) { for (auto& k : l.Take(t)) { Reader r(k.bytes.data(), k.bytes.size()); DownWire w; assert(Read(r, w)); p.heard = w; } }
    void Run(unsigned ms) { for (unsigned i = 0; i < ms; i += 16) { t += 16; Hear(ab, t, b); Hear(ba, t, a); a.Tick(t); b.Tick(t); if (t % 96 < 16) { Post(ab, t, a); Post(ba, t, b); } } }
};
int main() {
    {   // a deadly blow: down, not dead; the partner holds the key; up with 40
        Two g; g.Run(400); assert(g.a.o.guard); g.a.Hit(130); g.Run(300); assert(g.a.d.IsDown() && g.a.o.down && g.a.hp == 50 && !g.a.dead && g.b.o.reach && !g.b.o.helping);
        g.b.held = true; g.Run(2000); assert(g.b.o.helping && g.a.o.text.find(L"reanimando") != std::wstring::npos && g.a.o.progress > .2f);
        g.Run(3600); assert(!g.a.d.IsDown() && g.a.hp == 40 && !g.b.o.helping && !g.a.dead);
        g.Run(2200); assert(g.a.d.Wire().raised == 0 && g.b.d.Wire().raised == 0 && g.a.o.guard);
        // the key is still held: nothing begins by itself the next time
        g.a.Hit(60); g.Run(400); assert(g.a.d.IsDown() && !g.b.o.helping); g.b.held = false; g.Run(100); g.b.held = true; g.Run(5600); assert(!g.a.d.IsDown());
    }
    {   // let go half way: it begins from the start, and the time went on only in between
        Two g; g.Run(400); g.a.Hit(500); g.Run(300); g.b.held = true; g.Run(4000); const int left = g.a.d.Wire().left; g.b.held = false; g.Run(300); assert(left >= 29 && g.a.d.IsDown());
        g.b.held = true; g.Run(4000); assert(g.a.d.IsDown()); g.Run(1600); assert(!g.a.d.IsDown());
    }
    {   // walks away: over; too far to begin with: only told so
        Two g; g.b.dist = 6; g.Run(400); g.a.Hit(500); g.b.held = true; g.Run(500); assert(!g.b.o.reach && !g.b.o.text.empty()); g.b.dist = 2.f; g.b.held = false; g.Run(50); g.b.held = true; g.Run(1000); assert(g.b.o.helping);
        g.b.dist = 2.8f; g.Run(500); assert(g.b.o.helping); g.b.dist = 3.5f; g.Run(100); assert(!g.b.o.helping && g.a.d.IsDown());
    }
    {   // a hit on the one who helps breaks it off until the key is let go
        Two g; g.Run(400); g.a.Hit(500); g.Run(300); g.b.held = true; g.Run(1000); g.b.Hit(20); g.Run(500); assert(!g.b.o.helping && g.a.d.IsDown()); g.b.held = false; g.Run(50); g.b.held = true; g.Run(5600); assert(!g.a.d.IsDown());
    }
    {   // nobody comes: 30 s, then the game's own death. Hits make it shorter, and never end it in the same moment
        Two g; g.Run(400); g.a.Hit(500); g.Run(29000); assert(!g.a.dead); g.Run(1500); assert(g.a.dead);
        Two h; h.Run(400); h.a.Hit(500); h.Run(1000); h.a.Hit(40); h.Run(200); assert(h.a.d.Wire().left < 18 && h.a.hp == 50); for (int i = 0; i < 3; ++i) { h.a.Hit(49); h.Run(100); } assert(!h.a.dead); h.Run(1200); assert(h.a.dead);
    }
    {   // the partner is down: the next deadly blow kills, there is nobody left
        Two g; g.Run(400); g.a.Hit(500); g.Run(300); assert(!g.b.o.guard); g.b.Hit(500); assert(g.b.dead);
    }
    {   // both in the same moment
        Two g; g.Run(400); g.a.Hit(500); g.b.Hit(500); g.Run(600); assert(g.a.dead && g.b.dead);
    }
    {   // an older version on the other side says nothing: everything as before
        Pc a; for (uint64_t t = 1000; t < 3000; t += 16) a.Tick(t); assert(!a.guards && a.o.text.empty()); a.Hit(500); assert(a.dead);
    }
    {   // shorter every time: 30, 22, 15, 15; a restart forgets it
        Two g; g.Run(400); int want[] = {30, 23, 15, 15};
        for (int w : want) { g.a.Hit(500); g.Run(300); assert(std::abs(int(g.a.d.Wire().left) - w) <= 1); g.b.held = true; g.Run(5600); assert(!g.a.d.IsDown()); g.b.held = false; g.Run(2200); }
        g.a.d.Reset(); g.a.Hit(500); g.Run(300); assert(g.a.d.Wire().left >= 29);
    }
    {   // a pause while down stops the time; a stall while helping finishes nothing
        Two g; g.Run(400); g.a.Hit(500); g.Run(300); g.a.usable = false; g.Run(60000); assert(!g.a.dead); g.a.usable = true; g.Run(1000); assert(g.a.d.IsDown());
        g.b.held = true; g.Run(500); g.t += 60000; g.Run(500); assert(g.a.d.IsDown());
    }
    {   // the partner's game was started again and counts from 1: its first down can be helped too
        Two g; g.Run(400); g.a.Hit(500); g.b.held = true; g.Run(6500); assert(!g.a.d.IsDown()); g.b.held = false; g.a = Pc{}; g.Run(500); g.a.Hit(500); g.Run(300); assert(g.b.o.reach); g.b.held = true; g.Run(5600); assert(!g.a.d.IsDown());
    }
    {   // the blows that come right after the one that knocked it down cost nothing; the same for whoever has just got up
        Two g; g.Run(400); g.a.Hit(500); g.Run(300); g.a.Hit(40); g.Run(200); g.a.Hit(49); g.Run(100); assert(g.a.d.Wire().left >= 29 && g.a.hp == 50);
        g.b.held = true; g.Run(5600); assert(!g.a.d.IsDown() && g.a.hp == 40); g.a.Hit(500); g.Run(50); assert(!g.a.d.IsDown() && g.a.hp == 40 && !g.a.dead); g.Run(2200); g.a.Hit(500); g.Run(50); assert(g.a.d.IsDown());
    }
    {   // knocked down in a grab: it keeps its keys and its time until it is out, and lies down then; or after 4 s whatever it is
        Two g; g.Run(400); g.a.bound = true; g.a.Hit(500); g.Run(1500); assert(g.a.d.IsDown() && !g.a.o.down && g.a.o.guard && g.a.hp == 50); g.a.Hit(45); g.Run(100); assert(g.a.d.Wire().left == 30 && !g.a.o.down);
        g.a.bound = false; g.Run(100); assert(g.a.o.down); g.a.bound = true; g.Run(500); assert(g.a.o.down);
        Two h; h.Run(400); h.a.bound = true; h.a.Hit(500); h.Run(3900); assert(!h.a.o.down); h.Run(300); assert(h.a.o.down);
    }
    {   // the game kills it all the same: taken as a death, the partner is told, nothing is given nor asked for; and again after the restart
        Two g; g.Run(400); g.a.hp = 0; g.a.dying = true; g.Run(500); assert(g.a.d.Wire().state == DownWire::Dead && !g.a.o.guard && !g.a.o.down && !g.a.o.health && !g.a.o.die && g.a.hp == 0 && !g.b.o.guard);
        g.a.hp = 100; g.a.dying = false; g.Run(500); assert(g.a.d.Wire().state == DownWire::Up && g.a.o.guard && g.b.o.guard);
        g.a.Hit(500); g.Run(1500); assert(g.a.o.down); g.a.hp = 0; g.a.dying = true; g.Run(300); assert(!g.a.o.down && !g.a.o.die && g.a.hp == 0);
    }
    {   // which states are a grab, and what is written down
        assert(!Bound(0) && !Bound(kStateMove) && !Bound(kStateHit) && !Bound(kStateDeath) && Bound(kStateGrapple) && Bound(0x1234) && kStateDeath == 0xB05F8BDC266380CDull);
        DownTrace r; r.Note(1000, 100, 1, 0); r.Note(9000, 60, 2, 0); r.Note(9010, 60, 2, 0); r.Mark(10000); r.Note(10000, 1, 3, 2); assert(r.Take(12000).empty()); const auto s = r.Take(16000); assert(s.find("-1.00 s 60") != s.npos && s.find("100") == s.npos && s.find("+0.00 s 1 ") != s.npos && r.Take(30000).empty());
        SoloDown ready; ready.Start(1000, true); std::string log; assert(ready.On() && !ready.HerDown() && ready.Tick(9000, {}, Vec3{}, 1, log).empty() && !ready.TakeKnock());
    }
    for (const auto& s : {kLinkNormal, kLinkBad}) for (int k = 0; k < 20; ++k) {   // the same over the pretended line, ten minutes' worth
        Two g(s); g.ab.Start(s, 100 + k); g.ba.Start(s, 200 + k); g.Run(1000); g.a.Hit(500); g.Run(1500); assert(g.a.d.IsDown() && g.b.o.reach); g.b.held = true; g.Run(7500); assert(!g.a.d.IsDown() && !g.a.dead && g.a.hp == 40);
    }
    {   // alone: she falls, we pick her up, we fall by a made blow, she picks us up; a fight later the same again
        Pc me; SoloDown solo; uint64_t t = 1000; solo.Start(t); std::string all; int said = 0; bool frameDown = false, frameNear = false; uint64_t upAt = 0; int calm = 0; me.dist = 2.f;
        const auto run = [&](unsigned ms) { for (unsigned i = 0; i < ms; i += 16) { t += 16; std::string log; if (!solo.Tick(t, me.d.Wire(), Vec3{2, 0, 0}, me.dist, log).empty()) ++said; if (!log.empty()) all += log + "\n";
            if (solo.TakeKnock()) { assert(me.o.guard); me.hp = 1; }
            me.heard = solo.Wire(); me.Tick(t); solo.OwnLies(me.d.IsDown());
            PlayerState own, f; own.stance = me.d.IsDown() ? 2 : 0; f.pos = {5, 0, 5}; solo.Shape(f, own, Vec3{2, 0, 0}); frameDown |= f.stance == 2 && f.pos.x == 2; frameNear |= me.d.IsDown() && std::fabs(f.pos.x - 1.3f) < .01f;
            if (!log.empty() && log.find("picked") != log.npos) upAt = t;   // just picked up, the game may still say that we lie: she is not to lie down for that
            if (upAt && t - upAt < 2000 && !solo.HerDown()) { PlayerState g; own.stance = g.stance = 2; solo.Shape(g, own, Vec3{2, 0, 0}); assert(g.stance == 0); ++calm; } } };
        run(5000); assert(solo.HerDown() && me.o.reach && frameDown); me.held = true; run(5400); assert(!solo.HerDown()); me.held = false;
        run(9000); assert(me.d.IsDown()); run(8500); assert(!me.d.IsDown() && me.hp == 40 && frameNear && !me.dead && said >= 3); run(3000);
        me.Hit(300); run(500); assert(me.d.IsDown()); run(8500); assert(!me.d.IsDown() && !me.dead);
        assert(calm > 300);
        std::printf("%s", all.c_str());
    }
    std::puts("downed: PASS");
}
