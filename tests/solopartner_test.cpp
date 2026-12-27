// The solo partner against a clone that does what it is told, one that does nothing, and one that vanishes.
#undef NDEBUG
#include "core/solopartner.h"
#include <cassert>
#include <map>
using namespace coop;
struct World {
    SoloPartner solo; SoloIn in; std::map<std::string, std::string> got; std::vector<EnemyDamage> reports;
    bool lands = true, obeys = true, done = false; float maxStep = 0; int finite = 0; uint8_t blows = 0, reload = 0, shots = 0; Vec3 last; bool haveLast = false;
    uint64_t bagUntil = 0; std::vector<uint64_t> actions; int foePackets = 0;
    World() {
        in.now = 100000; in.usable = 77; in.own.pos = {50, 3, 80}; in.own.state = kStateMove; in.her.present = true; in.her.pos = in.own.pos; in.her.state = kStateMove;
        in.foes = {{11, 100.f, kEnemyPlaced, {50, 3, 104}, 0.f}, {12, 100.f, kEnemyPlaced, {53, 3, 105}, 1.5f}, {13, 100.f, kEnemyPlaced, {47, 3, 106}, -2.f}, {14, 90.f, kEnemyPlaced, {50, 3, 107}, 3.f}, {15, 90.f, kEnemyPlaced, {51, 9, 100}, 3.f}};
    }
    PlayerState Step(unsigned ms = 16) {
        in.now += ms;
        SoloOut o = solo.Tick(in); in.mark = false;
        const auto& p = o.partner;
        if (!solo.On() && !o.finished) return p;
        if (o.finished) { done = true; return p; }
        assert(std::isfinite(p.pos.x) && std::isfinite(p.yaw) && std::isfinite(p.moveX) && p.pos.y > 2.9f && p.pos.y < 3.6f);
        if (haveLast) maxStep = std::max(maxStep, std::hypot(p.pos.x - last.x, p.pos.z - last.z) / (ms / 1000.f));
        last = p.pos; haveLast = true;
        // goes over the wire like any other
        Writer w; Write(w, p); Reader r(w.data().data(), w.data().size()); PlayerState back; assert(Read(r, back) && back.combat == p.combat && back.door == p.door && (p.state != kStateDoor || p.door == 77) && bool(back.meleeFoe) == bool(p.meleeFoe));
        for (auto& r : o.results) { assert(!got.count(r.first)); got[r.first] = r.second; }
        for (auto& r : o.reports) { reports.push_back(r); if (r.flags & kReportKilled) for (auto& e : in.foes) if (e.sid == r.sid) e.flags |= kEnemyDead; }
        if (p.meleeFoe) { ++foePackets; assert(p.meleeFoe->sid != 15 && p.meleeFoe->sid != in.ownFoe); }
        in.her.pos = p.pos;   // even one that does nothing is brought along
        if (obeys) {
            auto& h = in.her;
            h.weapon = p.weapon; h.state = p.state; h.action = p.state == kStateMelee ? p.combat.meleeAction : 0;
            h.clip = p.combat.clip; h.reloading = p.combat.flags & kCombatReload; h.healMoved = p.flags & kHealing;
            h.pairFoe = p.meleeFoe ? p.meleeFoe->sid : 0; h.shots = p.combat.fireSeq;
            if (lands && p.combat.meleeSeq != blows && (meleehits::Lands(p.combat.meleeAction) || meleehits::Ends(p.combat.meleeAction))) ++h.hits;
            if (p.state == kInventoryState) bagUntil = in.now + 1500;
            h.bag = in.now < bagUntil;
        }
        if (p.combat.meleeSeq != blows) { assert(uint8_t(p.combat.meleeSeq - blows) == 1 && p.state == kStateMelee); blows = p.combat.meleeSeq; actions.push_back(p.combat.meleeAction); }
        return p;
    }
};
static std::vector<int> All() { return SoloReport{}.Left(); }
int main() {
    assert(int(All().size()) == SoloPartner::kSteps);
    {   // everything, with a clone that obeys
        World w; w.solo.Start(All(), w.in.now);
        for (int i = 0; i < 60000 && !w.done; ++i) {   // our own player walks to 6 m from the first enemies and stands
            if (w.in.own.pos.z < 98) w.in.own.pos.z += 0.05f;
            if (w.solo.Current() == SoloPartner::Door && !w.solo.Acting()) { static int n = 0; ++n; if (n == 200) w.in.mark = true; if (n > 260 && w.in.own.pos.x < 53) w.in.own.pos.x += 0.05f; }
            else if (w.solo.Current() == SoloPartner::Jump && w.solo.Acting()) { w.in.own.pos.x += w.in.now % 8000 < 4000 ? 0.06f : -0.06f; }
            else if (w.solo.Current() > SoloPartner::Door && std::abs(w.in.own.pos.x - 50) > 0.06f) w.in.own.pos.x += w.in.own.pos.x > 50 ? -0.05f : 0.05f;
            w.Step();
        }
        for (auto& r : w.got) printf("%-9s %s\n", r.first.c_str(), r.second.c_str());
        assert(w.done && int(w.got.size()) == SoloPartner::kSteps && w.foePackets > 100);
        for (auto& r : w.got) assert(r.second.rfind("OK", 0) == 0);
        printf("fastest %.1f m/s, blows %d, reports %zu\n", w.maxStep, int(w.blows), w.reports.size());
        assert(w.maxStep < 60.f);   // only the door spot is a jump
        int killed = 0, hits = 0, alerts = 0; for (auto& r : w.reports) { killed += !!(r.flags & kReportKilled); hits += r.amount > 0; alerts += !!(r.flags & kReportAlert); }
        assert(killed == 2 && hits == 4 && alerts == 1);
        const uint64_t slit = CombatFnv("meatshield-ellie-neck-slit-finisher");
        assert(slit == 0x79a269561f2eea35ull && std::count(w.actions.begin(), w.actions.end(), slit) == 1);
        // every move of two bodies is one the pair logic knows as such; approaches are only walked
        for (auto a : w.actions) if (a == CombatFnv("meatshield-stealth-attack-grab-intro") || a == CombatFnv("meatshield-stealth-attack-grab-front-intro")) assert(MeleeApproach(a));
    }
    {   // v8.4, 13:41:46: she plays every blow and the enemy none of them
        World w; w.lands = false; w.in.own.pos = {50, 3, 98}; w.in.her.pos = {52, 3, 98}; w.solo.Start({SoloPartner::Combo}, w.in.now);
        for (int i = 0; i < 6000 && !w.done; ++i) w.Step();
        puts(w.got["combo"].c_str()); assert(w.done && w.got["combo"].rfind("FALLO - 6 de 6 movimientos, el enemigo recibio 0 de 3", 0) == 0);
    }
    {   // a clone that does nothing fails each, and nothing hangs
        World w; w.obeys = false; w.in.own.pos = {50, 3, 99}; w.in.her.pos = {52, 3, 99};
        w.solo.Start({SoloPartner::Draw, SoloPartner::Reload, SoloPartner::Bag, SoloPartner::Heal, SoloPartner::Dodge, SoloPartner::Swings, SoloPartner::Stealth, SoloPartner::Shots}, w.in.now);
        for (int i = 0; i < 20000 && !w.done; ++i) w.Step();
        assert(w.done && w.got.size() == 8); for (auto& r : w.got) assert(r.second.rfind("FALLO", 0) == 0);
        const uint64_t slit = CombatFnv("meatshield-ellie-neck-slit-finisher");
        assert(!std::count(w.actions.begin(), w.actions.end(), slit) && w.reports.empty());   // no kill of somebody she never held
    }
    {   // she vanishes in the middle; the step is skipped with F7; enemies out of reach are waited for; ours is left alone
        World w; w.solo.Start({SoloPartner::Bag, SoloPartner::Combo}, w.in.now);
        for (int i = 0; i < 300; ++i) w.Step();
        w.in.her.present = false; for (int i = 0; i < 100; ++i) w.Step();
        assert(w.got["mochila"].find("desaparecio") != std::string::npos);
        w.in.her.present = true; for (int i = 0; i < 3000; ++i) w.Step();
        assert(!w.done && !w.got.count("combo") && w.solo.Current() == SoloPartner::Combo && !w.solo.Acting());
        w.in.mark = true; w.Step(); w.Step(); assert(w.got["combo"] == "SALTADO" && w.done);
    }
    {   // the pause menu does not eat a move; an inner error is a failure even if it looked right
        World w; w.solo.Start({SoloPartner::Draw, SoloPartner::Swings}, w.in.now);
        while (!w.solo.Acting() || w.solo.Current() != SoloPartner::Swings) w.Step();
        for (int i = 0; i < 100; ++i) w.Step();
        w.Step(60000); assert(w.solo.Acting() && !w.got.count("golpes"));
        w.in.her.faults = 1; while (!w.done) w.Step();
        assert(w.got["arma"].rfind("OK", 0) == 0 && w.got["golpes"].rfind("FALLO - 3 de 3", 0) == 0);
    }
    {   // she never goes to and fro on the trail, however uneven the crumbs are (a slow frame leaves a long gap)
        World w; w.solo.Start({SoloPartner::Walk}, w.in.now); int turns = 0; float lx = 0, lz = 0;
        for (int i = 0; i < 900 && !w.done; ++i) {
            w.in.own.pos.z += i % 40 == 0 ? 1.3f : 0.03f; const auto p = w.Step();
            if (p.flags & kMoving) { if (p.moveX * lx + p.moveZ * lz < -0.05f) ++turns; lx = p.moveX; lz = p.moveZ; }
        }
        assert(w.done && turns <= 1 && w.got["caminar"].rfind("OK", 0) == 0);
    }
    {   // a door that only our own player opens is told apart from one that nobody opens; a jump waits for a run
        for (int opens = 0; opens < 2; ++opens) {
            World w; w.obeys = false; w.solo.Start({SoloPartner::Door}, w.in.now);
            for (int i = 0; i < 4000 && !w.done; ++i) {
                if (i == 300) w.in.mark = true;
                if (i > 310 && i < 900 && w.in.own.pos.x < 53) w.in.own.pos.x += 0.05f;
                if (opens && i > 1200) { w.in.own.pos.x = 50.5f; w.in.own.state = kStateDoor; }
                w.Step();
            }
            assert(w.done && (w.got["puerta"].find("Ellie si") != std::string::npos) == (opens == 1));
        }
        World w; w.solo.Start({SoloPartner::Jump}, w.in.now); for (int i = 0; i < 1500; ++i) { w.Step(); assert(w.in.her.state != tstate::Jump); }
        assert(!w.done && w.solo.Remaining().size() == 1);
    }
    {   SoloReport r; r.Set("arma", "OK - x"); r.Set("salto", "FALLO - x"); r.Set("combo", "SALTADO"); r.ForgetFailures(); assert(r.rows.size() == 1); }
    {   // the file: what the game stopped in is named, and not tried again
        SoloReport r; r.Set("caminar", "OK - x"); r.Set("sigilo", SoloReport::kOpen);
        SoloReport q; q.Read("\xEF\xBB\xBFTitulo\r\n" + r.Text() + "basura: 1\r\n");
        assert(q.rows.size() == 2 && q.Cut() == "sigilo" && q.Cut().empty() && int(q.Left().size()) == SoloPartner::kSteps - 2);
    }
    puts("solopartner: PASS");
}
