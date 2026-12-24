#undef NDEBUG
#include "core/shotray.h"
#include "core/protocol.h"
#include <cassert>
#include <cstdio>
using namespace coop;

static std::vector<ShotRay> Over(const std::vector<ShotRay>& r) {   // through the wire
    PlayerState s, got; s.clock = 77; s.shotRays = r; s.throwFrom = Vec3{1, 2, 3};
    Writer w; Write(w, s); Reader rd(w.data().data(), w.data().size());
    assert(Read(rd, got) && rd.remaining() == 0 && got.clock == 77 && w.data().size() < kMaxPacket - 40);
    return got.shotRays;
}

int main() {
    const Vec3 a{1, 0, 0}, b{0, 0, 1}, c{0.6f, 0, 0.8f};
    {   // three shots; packets late, repeated, some lost; each of her bullets gets its own line
        ShotRayLog log; ShotRayBook book;
        log.Note(1000, {1, 1, 1}, a); log.Assign(1030, 255, 1);
        log.Note(1200, {2, 1, 1}, b); log.Assign(1230, 0, 1);      // the counter wraps
        auto w = Over(log.Wire(1240)); assert(w.size() == 2 && w[0].seq == 0 && w[1].seq == 255);
        book.Add(5000, w); book.Add(5030, w);
        book.Arm(5010, 255); auto r = book.Take(5080); assert(r && r->from.x == 1 && r->dir.x == 1);
        book.Arm(5140, 0); r = book.Take(5200); assert(r && r->seq == 0 && r->dir.z == 1);
        assert(!book.Take(5400));                                  // a bullet nobody asked for: her own aim
        assert(log.Wire(2000).empty());
    }
    {   // two rounds seen in one poll; a shot of hers that never left; then the right line again
        ShotRayLog log; ShotRayBook book;
        log.Note(100, {1, 0, 0}, a); log.Note(140, {2, 0, 0}, c); log.Assign(150, 8, 2); book.Add(200, Over(log.Wire(150)));
        book.Arm(200, 7); book.Arm(1000, 8); auto r = book.Take(1050); assert(r && r->seq == 8 && r->from.x == 2);
    }
    {   // a shotgun: every pellet its line, more calls than lines go round; the clip seen before the line
        ShotRayLog log; ShotRayBook book;
        log.Assign(90, 4, 1); for (int i = 0; i < 6; ++i) log.Note(100, {float(i), 0, 0}, a);
        const auto w = Over(log.Wire(110)); assert(w.size() == 6 && w[0].seq == 4);
        book.Add(1, w); book.Arm(1, 4); for (int i = 0; i < 7; ++i) assert(book.Take(60)->from.x == i % 6);
    }
    {   // rubbish
        ShotRayLog log; log.Note(1, {0, 0, 0}, {5, 0, 0}); log.Note(1, {NAN, 0, 0}, a); log.Assign(2, 1, 1); assert(log.Wire(3).empty());
        PlayerState s, got; s.shotRays = {{1, {}, {0, 3, 0}}}; Writer w; Write(w, s); Reader rd(w.data().data(), w.data().size()); assert(!Read(rd, got));
        s.shotRays.assign(40, {1, {}, a}); Writer v; Write(v, s); Reader rv(v.data().data(), v.data().size()); assert(Read(rv, got) && got.shotRays.size() == kShotRaysWire);
    }
    {   // the replay says which shot it is asking of her
        CombatReplay r; CombatWire p; p.weapon = 5; p.clip = 6; CombatReading her; her.weapon = 5; her.clip = 6;
        r.Update(100, p, her, true); p.fireSeq = 2; p.clip = 4;
        assert(r.Update(133, p, her, true).shotSeq == 1); int next = -1;
        for (int t = 166; t < 500 && next < 0; t += 33) next = r.Update(t, p, her, true).shotSeq;
        assert(next == 2);
    }
    std::puts("PASS: shotray");
}
