// Late enemy hits must not reach the enemies of another scene or connection (core/enemyscene.h).
// Rules plus real loopback UDP. No game: this does not show an enemy losing health in Story.
#include "core/enemy_report_outbox.h"
#include "core/enemyscene.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>
using namespace coop;

#define CHECK(x) do { if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static void Clock() {
    EnemySceneClock c;
    const auto a = c.Now();
    CHECK(a.epoch != 0 && c.Usable(a, 0));
    c.NewEpoch();                                  // a peer joined: tables stay, old reports don't count
    const auto b = c.Now();
    CHECK(b.scene == a.scene && b.epoch != a.epoch && !c.Usable(a, 0) && c.Usable(b, 0));
    c.NewScene(1000, true);                        // restart
    const auto d = c.Now();
    CHECK(d.scene != b.scene && d.epoch != b.epoch && !c.Usable(b, 9000));
    CHECK(!c.Usable(d, 1000) && !c.Usable(d, 2999) && c.Usable(d, 3000));
    c.NewScene(1500, false);                       // the host's new epoch arrives while we still reload
    CHECK(!c.Usable(c.Now(), 2999) && c.Usable(c.Now(), 3000));
}

static void HostEpoch() {
    using T = HostEnemyEpoch::Take;
    HostEnemyEpoch h;
    CHECK(h.Accept(7) == T::Same && h.Accept(7) == T::Same);
    CHECK(h.Accept(8) == T::Changed && h.Accept(7) == T::Stale && h.Last() == 8);   // reordered
    CHECK(h.Accept(0) == T::Same && h.Last() == 8);
    h.Reset();
    CHECK(h.Accept(1) == T::Same);                 // another host starts lower
    HostEnemyEpoch w;
    w.Accept(0xFFFFFFFFu);
    CHECK(w.Accept(1) == T::Changed && w.Accept(0xFFFFFFFFu) == T::Stale);
}

static void Usable() {
    CHECK(EnemyReportUsable({1, 10.f, 0, 5}, 5));
    CHECK(!EnemyReportUsable({1, 10.f, 0, 4}, 5));
    CHECK(!EnemyReportUsable({1, 10.f, 0, 0}, 5));
    CHECK(!EnemyReportUsable({1, -10.f, 0, 5}, 5));
    CHECK(!EnemyReportUsable({1, std::numeric_limits<float>::quiet_NaN(), 0, 5}, 5));
    CHECK(!EnemyReportUsable({1, std::numeric_limits<float>::infinity(), 0, 5}, 5));
}

static void Tables() {
    using H = EnemyTables::Health;
    EnemyTables t;
    CHECK(t.Enter(1) && !t.Enter(1));
    CHECK(t.OnHostHealth(9, 100, 100, false, 1000).act == H::Keep);
    auto hit = t.OnHostHealth(9, 70, 100, false, 1100);
    CHECK(hit.act == H::Report && hit.value == 30.f);
    CHECK(t.OnHostHealth(9, 70, 100, false, 1200).act == H::Keep);    // the host has not applied it yet
    CHECK(t.OnHostHealth(9, 70, 70, false, 1300).act == H::Keep);     // and not reported twice
    auto undo = t.OnHostHealth(9, 50, 70, true, 1400);
    CHECK(undo.act == H::SetHere && undo.value == 70.f);              // the host's own mirrored shot
    auto follow = t.OnHostHealth(9, 70, 40, false, 1500);
    CHECK(follow.act == H::SetHere && follow.value == 40.f);
    t.killedHere.insert(9); t.alive[9] = true;

    // Without forgetting, the enemy that comes back with other health counts as a hit nobody made.
    EnemyTables old = t;
    CHECK(old.OnHostHealth(9, 25, 60, false, 9000).act == H::Report);
    CHECK(t.Enter(2));
    CHECK(t.killedHere.empty() && t.alive.empty());                   // can be killed again
    t.SawAlive(5);
    CHECK(t.Enter(3) && !t.alive.count(5));
    CHECK(!t.MaySpawnForPartner(5, 50000));                           // killed here before the restart: stays dead
    CHECK(t.MaySpawnForPartner(6, 50000) && !t.MaySpawnForPartner(6, 60000) && t.MaySpawnForPartner(6, 60001));
    CHECK(t.Enter(4) && t.MaySpawnForPartner(6, 60002));              // the limit does not outlive the scene
    auto first = t.OnHostHealth(9, 25, 60, false, 9000);
    CHECK(first.act == H::SetHere && first.value == 60.f);
}

static void Lan() {
    Session host, client;
    EnemySceneClock hostScene, mine;
    HostEnemyEpoch seen;
    EnemyReportOutbox out;
    std::vector<EnemyDamage> applied, refused;
    int lists = 0, changed = 0;
    Session::Callbacks hc;
    hc.onPeerJoined = [&](uint8_t, const Hello&) { hostScene.NewEpoch(); };
    hc.onPeerLeft = [&](uint8_t) { hostScene.NewEpoch(); };
    hc.onEnemyDamage = [&](uint8_t, const EnemyDamage& d) { (EnemyReportUsable(d, hostScene.Now().epoch) ? applied : refused).push_back(d); };
    host.setCallbacks(std::move(hc));
    Session::Callbacks cc;
    cc.onWelcome = [&](const Welcome&) { seen.Reset(); mine.NewScene(0, false); };
    cc.onEnemyStates = [&](const std::vector<EnemyState>& v, uint32_t e) {
        CHECK(v.size() == 1 && v[0].sid == 42);
        ++lists;
        if (seen.Accept(e) == HostEnemyEpoch::Take::Changed) { ++changed; mine.NewScene(0, false); }
    };
    client.setCallbacks(std::move(cc));
    auto pump = [&](auto ready) {
        for (int i = 0; i < 2000 && !ready(); ++i) {
            host.Poll(); client.Poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ready();
    };
    auto list = [&] {
        const int before = lists;
        host.SendEnemyStates({{42, 100.f, 0}}, hostScene.Now().epoch);
        CHECK(pump([&] { return lists > before; }));
    };
    CHECK(host.StartHost("enemyscene", 48981, 2, false));
    CHECK(client.StartClient("127.0.0.1", 48981, Hello{}));
    CHECK(pump([&] { return client.connected(); }));

    list();
    const EnemyDamage first{42, 10.f, 0, seen.Last()};
    out.Push(client.CaptureDamageOrigin(), first, mine.Now().scene);
    CHECK(out.Flush(client, mine.Now().scene) == 1);
    CHECK(pump([&] { return applied.size() == 1; }));

    // The host restarts while a hit is on its way: same enemy id, other enemy.
    client.SendEnemyDamage({42, 20.f, 0, seen.Last()});
    hostScene.NewScene(0, false);
    CHECK(pump([&] { return refused.size() == 1; }));
    CHECK(applied.size() == 1);

    // A hit still waiting on the partner when the new list arrives never leaves.
    out.Push(client.CaptureDamageOrigin(), {42, 30.f, 0, seen.Last()}, mine.Now().scene);
    list();
    CHECK(changed == 1);
    CHECK(out.Flush(client, mine.Now().scene) == 0);

    // The first new hit counts at once.
    out.Push(client.CaptureDamageOrigin(), {42, 40.f, 0, seen.Last()}, mine.Now().scene);
    CHECK(out.Flush(client, mine.Now().scene) == 1);
    CHECK(pump([&] { return applied.size() == 2; }));

    // Reconnect to the same host: same session id and slot, only the epoch differs.
    const uint32_t before = seen.Last();
    client.Stop();
    CHECK(pump([&] { return host.peerCount() == 0; }));
    CHECK(client.StartClient("127.0.0.1", 48981, Hello{}));
    CHECK(pump([&] { return client.connected(); }));
    client.SendEnemyDamage({42, 50.f, 0, before});
    CHECK(pump([&] { return refused.size() == 2; }));
    list();
    client.SendEnemyDamage({42, 60.f, 0, seen.Last()});
    CHECK(pump([&] { return applied.size() == 3; }));
    CHECK(applied[0].amount == 10.f && applied[1].amount == 40.f && applied[2].amount == 60.f);
    CHECK(refused[0].amount == 20.f && refused[1].amount == 50.f);
}

int main() {
    Clock(); HostEpoch(); Usable(); Tables(); Lan();
    std::puts("PASS enemyscene: restart, reconnect, reordered list, queued work and stale baseline; new hits accepted");
}
