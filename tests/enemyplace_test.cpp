// The same enemies on both PCs: deaths, places, medkit and fire rules. No game.
#include "core/combat.h"
#include "core/enemyscene.h"
#include "core/gesturesync.h"
#include "core/healwatch.h"
#include <cstdio>
#include <cstdlib>
#include <limits>
using namespace coop;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using M = EnemyTables::Missing;

// The log of 2026-12-23, 16:04:47: one blow took it from 100 to 50, the next killed it before the next list.
static void PartnerKill() {
    EnemyTables p; p.Enter(1);
    const Vec3 me{0, 0, 0}, at{2, 0, 0};
    p.SawAlive(1, at);
    CHECK(p.OnMissing(1, 1000, me, true) == M::ReportKill);
    CHECK(p.OnMissing(1, 1200, me, true) == M::Wait);
    CHECK(p.OnMissing(1, 2000, me, true) == M::ReportKill);           // until the host agrees
    for (uint64_t t = 3000; t < 60000; t += 200) CHECK(p.OnMissing(1, t, me, true) != M::Spawn);
    CHECK(p.OnMissing(1, 61000, {500, 0, 0}, true) != M::Spawn);       // walking away changes nothing
    p.HostSaysDead(1, 62000);
    p.HostSaysAlive(1, 62100);                                        // a late list
    CHECK(p.OnMissing(1, 62200, me, true) != M::Spawn);
    p.HostSaysDead(1, 62300);
    p.HostSaysAlive(1, 70000);                                        // its spawner is used again
    CHECK(p.OnMissing(1, 70001, me, true) == M::Spawn);

    EnemyTables h; h.Enter(1);
    h.SawAlive(1, at);
    h.PartnerKilled(1);
    CHECK(h.orderedDead.count(1) && h.alive.count(1) && !h.alive[1] && !h.MaySpawnForPartner(1, 90000));
    h.PartnerKilled(2);                                               // never here
    CHECK(!h.MaySpawnForPartner(2, 90000));
}
static void Unloaded() {
    EnemyTables p; p.Enter(1);
    p.SawAlive(1, {0, 0, 0});
    CHECK(p.OnMissing(1, 1000, {200, 0, 0}, false) == M::Wait);        // far away: not a kill
    CHECK(p.OnMissing(1, 2000, {5, 0, 0}, true) == M::Spawn);          // back again
    CHECK(p.OnMissing(1, 3000, {5, 0, 0}, true) == M::Wait);
    CHECK(p.OnMissing(7, 1000, {0, 0, 0}, false) == M::Wait);          // never seen, its ground is not loaded
    CHECK(p.OnMissing(7, 1100, {0, 0, 0}, true) == M::Spawn);
    p.killedHere.insert(8);
    CHECK(p.OnMissing(8, 1100, {0, 0, 0}, true) == M::Wait);
    p.SawAlive(1, {0, 0, 0});
    CHECK(p.OnMissing(1, 9000, {5, 0, 0}, true) == M::ReportKill);     // seen again, then killed
    CHECK(p.Enter(2) && p.lastSeen.empty() && p.killSent.empty());
}
static void OwnHitWhileMirrored() {
    using H = EnemyTables::Health;
    EnemyTables t; t.Enter(1);
    t.OnHostHealth(9, 100, 100, false, 1000);
    auto r = t.OnHostHealth(9, 20, 100, true, 1100, 30.f);             // 30 ours, 50 the copy of the host's shot
    CHECK(r.act == H::Report && r.value == 30.f && t.BaseHp(9) == 70.f);
    r = t.OnHostHealth(9, 40, 70, true, 2000);
    CHECK(r.act == H::SetHere && r.value == 70.f);
}
static void Places() {
    EnemyPlace p;
    CHECK(!p.PartnerOwns(1) && !p.PartnerOwns(1, 10, 9) && p.PartnerOwns(1, 10, 7) && p.PartnerOwns(1));
    CHECK(p.PartnerOwns(1, 8, 9) && !p.PartnerOwns(1, 5, 9) && !p.PartnerOwns(1, 7, 6));
    const Vec3 me{0, 0, 0}, here{10, 0, 0}, near{12, 0, 0}, off{16, 0, 0}, far{40, 0, 0};
    CHECK(!p.Bring(1, 1000, here, near, me) && !p.Bring(1, 5000, here, near, me));
    CHECK(!p.Bring(1, 6000, here, off, me) && !p.Bring(1, 6800, here, off, me) && p.Bring(1, 6900, here, off, me));
    CHECK(!p.Bring(1, 7000, here, off, me) && !p.Bring(1, 9000, here, off, me) && p.Bring(1, 9400, here, off, me));   // not twice in 2.5 s
    CHECK(!p.Bring(2, 1000, here, far, me) && p.Bring(2, 1400, here, far, me));
    CHECK(!p.Bring(3, 1000, {1, 0, 0}, far, me) && !p.Bring(3, 9000, {1, 0, 0}, far, me));       // we are fighting it
    CHECK(!p.Bring(4, 1000, here, {0.5f, 0, 0}, me) && !p.Bring(4, 9000, here, {0.5f, 0, 0}, me)); // on top of us
    CHECK(!p.Bring(5, 1000, here, {90, 0, 0}, me) && !p.Bring(5, 9000, here, {90, 0, 0}, me));     // not loaded here
    for (int i = 0; i < 20; ++i) CHECK(!p.Bring(6, 1000 + i * 200, here, {16, float(i), 0}, me)); // falling over there
    CHECK(!p.Bring(8, 1000, here, near, me, true) && p.Bring(8, 1400, here, near, me, true) && !p.Bring(8, 2500, here, near, me, true) && p.Bring(8, 2900, here, near, me, true));
    CHECK(!p.Bring(7, 1000, here, {std::numeric_limits<float>::quiet_NaN(), 0, 0}, me));
}
static void Heal() {
    HealWatch h;
    CHECK(!h.Update(1000, 0, 40) && !h.Update(1100, 0, 40));
    CHECK(h.Update(1200, 0.1f, 40) && h.Update(1300, 0.2f, 40) && h.Update(1700, 0.2f, 40) && !h.Update(1800, 0.2f, 40));
    CHECK(!h.Update(1900, 0, 40) && h.Update(2000, NAN, 45) && !h.Update(3000, NAN, 45));
    CHECK(!h.Update(3100, NAN, 100) && !h.Update(3200, NAN, 0) && !h.Update(3300, NAN, 20));       // checkpoint, death, back
    HealWatch n; CHECK(!n.Update(1, NAN, NAN) && !n.Update(2, NAN, NAN));
    GestureSync g;
    CHECK(g.Update(5, true, 0) == 0 && g.Update(5, true, 0, true, true) == 5 && g.Update(5, true, 0, true, true) == 0);
}
static void Fire() {
    using V = AttackVerdict;
    CombatRules r; r.mirrorEnemyHits = r.friendlyFlames = true;
    CHECK(JudgeAttack(r, -1, 1, kAttackBullet) == V::MirrorCloneAttacker && JudgeAttack(r, -1, 1, kAttackFlame) == V::MirrorCloneAttacker);
    CHECK(JudgeAttack(r, 0, 1, kAttackFlame) == V::Allow);
    for (uint32_t k : {0u, 1u, 2u}) CHECK(JudgeAttack(r, 0, 1, k) == V::DropFriendlyFire);
    CHECK(JudgeAttack(r, 1, 1, kAttackFlame) == V::DropCloneVictim);
    r.cloneBurning = true;
    CHECK(JudgeAttack(r, 1, 1, kAttackFlame) == V::BurnClone && JudgeAttack(r, 1, 0, kAttackFlame) == V::BurnClone);
    for (uint32_t k : {0u, 1u, 2u}) CHECK(JudgeAttack(r, 1, 0, k) == V::DropCloneVictim);
    r.friendlyFlames = false;
    CHECK(JudgeAttack(r, 0, 1, kAttackFlame) == V::DropFriendlyFire);
}
static void Wire() {
    std::vector<EnemyState> v(kEnemiesPerPacket, EnemyState{7, 50.f, kEnemyPlaced | kEnemyPartnerOwns, {1, 2, 3}, 0.5f}), got;
    Writer w; Write(w, v); w.u32(9);
    CHECK(w.data().size() + 64 <= kMaxPacket);
    Reader r(w.data().data(), w.data().size());
    CHECK(Read(r, got) && got.size() == v.size() && got.back().pos.z == 3 && got.back().yaw == 0.5f && got.back().flags == v[0].flags && r.u32() == 9);
}
int main() {
    PartnerKill(); Unloaded(); OwnHitWhileMirrored(); Places(); Heal(); Fire(); Wire();
    std::printf("enemyplace: PASS\n");
}
