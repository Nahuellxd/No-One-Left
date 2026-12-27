// The long test: the partner repeats our own player, against a clone that does it all and one that cannot.
#undef NDEBUG
#include "core/solotour.h"
#include <cassert>
using namespace coop;
struct World {
    SoloTour tour; SoloIn in; std::vector<std::string> log; std::string task = "a"; bool obeys = true, over = false; float maxStep = 0; int doorPackets = 0;
    PlayerState last; bool have = false, rope = false; int ropePackets = 0;
    World() { in.now = 1000000; in.usable = 77; in.own.pos = {10, 2, 10}; in.own.state = kStateMove; in.her.present = true; in.her.pos = {12, 2, 10}; in.her.state = kStateMove; tour.Start(in.now); }
    void Step() {
        in.now += 16;
        auto o = tour.Tick(in, task); in.mark = false;
        for (auto& l : o.log) { log.push_back(l); printf("  %s\n", l.c_str()); }
        over |= o.finished;
        if (!o.partner) return;
        const auto& p = *o.partner;
        assert(std::isfinite(p.pos.x) && !p.combat.meleeSeq && !p.combat.fireSeq && !p.meleeFoe && p.state != kStateMelee);
        Writer w; Write(w, p); Reader r(w.data().data(), w.data().size()); PlayerState back; assert(Read(r, back));
        if (have) maxStep = std::max(maxStep, Distance(p.pos, last.pos));
        last = p; have = true; doorPackets += p.state == kStateDoor; assert((p.state == kStateDoor) == (p.door == 77) && back.door == p.door);
        ropePackets += p.state == tstate::Rope;
        if (obeys) { in.her.pos = p.pos; in.her.state = p.state; }
    }
    void Go(float vx, float vy, float vz, int ms, uint64_t state = kStateMove) {
        in.own.state = state; in.own.moveX = vx ? 1.f : 0.f; in.own.moveZ = vz ? 1.f : 0.f; in.own.flags = vx || vz ? kMoving : 0;
        for (int t = 0; t < ms; t += 16) { in.own.pos.x += vx * .016f; in.own.pos.y += vy * .016f; in.own.pos.z += vz * .016f; Step(); }
    }
    bool Has(const char* s) const { for (auto& l : log) if (l.find(s) != std::string::npos) return true; return false; }
    bool Sum(const char* s) const { for (auto& l : tour.Summary()) if (l.find(s) != std::string::npos) return true; return false; }
};
static void Course(World& w) {
    w.Go(2, 0, 0, 4000);
    w.Go(3, 0, 0, 600, tstate::Jump); w.Go(0, 1.5f, 0, 1200, tstate::Edge); w.Go(2, 0, 0, 3000);
    w.Go(0, 0, 0, 20000);                                           // stands about: not repeated, and she catches up
    w.Go(0, 1, 0, 4000, tstate::Ladder); w.Go(2, 0, 0, 3000); w.Go(0, 0, 0, 9000);
    w.Go(1, 0, 0, 2000, 0xDD860669F287283Cull); w.Go(2, 0, 0, 2000); w.Go(0, 0, 0, 9000);
    w.in.own.weapon = 5; w.Go(1, 0, 0, 1500, kStateMelee); w.Go(2, 0, 0, 1500); w.Go(1, 0, 0, 1000, 0x1234); w.Go(2, 0, 0, 1000); w.Go(0, 0, 0, 9000);
}
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    {
        World w; Course(w);
        { World v; v.Go(2, 0, 0, 4000); for (int i = 0; i < 1; ++i) { v.rope = true; v.Go(0, 1, 0, 3400, tstate::Rope); v.Go(1, 1, 0, 1500, tstate::ClimbUp); } v.Go(2, 0, 0, 3000); v.Go(0, 0, 0, 9000); assert(v.ropePackets > 100 && v.Has("OK - cuerda si, subir al borde si")); }
        assert(w.Has("OK - salto si, trepar si; quedo a 0.0") && w.Has("OK - escalera si") && w.Has("OK - paso estrecho si") && !w.Has("FALLO"));
        assert(w.Sum("salto: 1 de 1") && w.Sum("0000000000001234: Ellie 1, Dina 1") && w.Sum("sin probar: puerta cerrada"));
        printf("largest step %.2f m\n", w.maxStep); assert(w.maxStep < 0.3f);
        assert(Distance(w.last.pos, w.in.own.pos) > 1.2f && Distance(w.last.pos, w.in.own.pos) < 2.5f);   // beside our player, not inside
        // a door: marked, stepped back from, her turn
        w.in.mark = true; const Vec3 at = w.in.own.pos; w.Go(-2, 0, 0, 1600); w.Go(0, 0, 0, 5000);
        assert(w.doorPackets > 20 && w.Has("OK - Dina abrio la puerta") && w.Sum("puertas marcadas: 1 de 1") && Distance(at, w.in.own.pos) > 2.5f);
        // a cutscene, another task, and she is back only after 4 s
        w.tour.Hold("una cinematica"); w.in.now += 30000; w.in.own.pos = {200, 0, 5}; w.tour.Resume(w.in.now); w.task = "b";
        w.obeys = false; w.in.her.present = false; w.Go(0, 0, 0, 4000); w.obeys = w.in.her.present = true; w.Go(2, 0, 0, 1000);
        assert(w.Has("OK - Dina volvio tras una cinematica en 4.") && w.Sum("1 tareas nuevas") && w.Has("tarea nueva: b"));
        // the pause menu is no part of it, and it ends by itself
        const auto before = w.tour.Played(); w.in.now += 60000; w.Step(); assert(w.tour.Played() - before <= 100);
        w.Go(0, 0, 0, 600000); assert(w.over && !w.tour.On());
    }
    {   // one that stays where she is
        World w; w.obeys = false; Course(w);
        assert(w.Has("FALLO - salto NO, trepar NO") && w.Has("se quedo atras") && w.Sum("escalera: 0 de 1") && w.Sum("termino en su sitio tras el movimiento: 0 de"));
        w.in.mark = true; w.Go(-2, 0, 0, 1600); w.Go(0, 0, 0, 10000); w.Go(2, 0, 0, 1600); w.Go(0, 0, 0, 500, kStateDoor);
        assert(w.Has("Dina no abrio la puerta y Ellie si") && w.Sum("puertas marcadas: 0 de 1"));
        w.in.own.pos.x += 50; w.in.her.present = false; w.Go(0, 0, 0, 61000); assert(w.Has("no aparecio"));
        for (auto& l : w.tour.Summary()) printf("%s\n", l.c_str());
    }
    puts("PASS: solotour");
}
