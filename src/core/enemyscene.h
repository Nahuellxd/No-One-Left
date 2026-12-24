// Which run of the enemies a list, a report or a queued job belongs to. Game-free.
// An enemy id is the hash of its spawner's name: the same id comes back after a checkpoint restart, so the
// id alone can't tell a hit on the enemy that is there now from a late hit on the one before the restart.
//   scene: our own game reloaded its enemies (restart, other world, section jump) or, on the partner, the host
//          did or we rejoined. The tables below start over.
//   epoch: goes over the wire. The host stamps its lists with it and the partner sends it back with each
//          report. It moves with the scene and also when a peer joins or leaves: a reconnect keeps the
//          session id, so nothing else tells a report from the previous connection apart.
#pragma once
#include "core/enemyplace.h"
#include "core/protocol.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace coop {

struct EnemyTicket {
    uint32_t scene = 0, epoch = 0;
    bool operator==(const EnemyTicket&) const = default;
};

// Changed by the session thread only; read from any thread.
class EnemySceneClock {
public:
    // The restart hook runs before the old enemies are gone. Nothing is read or written for this long after a
    // scene change. A cautious guess, not a measured load time.
    static constexpr uint64_t kSettleMs = 2000;

    EnemyTicket Now() const {
        const uint64_t v = state_.load();
        return {static_cast<uint32_t>(v >> 32), static_cast<uint32_t>(v)};
    }
    void NewScene(uint64_t now, bool settle) {
        if (settle) settleUntil_.store(now + kSettleMs);   // a change without one never cuts a pending one short
        EnemyTicket t = Now();
        Store({Next(t.scene), Next(t.epoch)});
    }
    void NewEpoch() {
        EnemyTicket t = Now();
        Store({t.scene, Next(t.epoch)});
    }
    // Ask when the work runs, not when it is queued.
    bool Usable(EnemyTicket t, uint64_t now) const { return t == Now() && now >= settleUntil_.load(); }
private:
    static uint32_t Next(uint32_t v) { return ++v ? v : 1; }   // 0 = "no epoch" on the wire
    void Store(EnemyTicket t) { state_.store((static_cast<uint64_t>(t.scene) << 32) | t.epoch); }
    std::atomic<uint64_t> state_{(1ull << 32) | 1u};
    std::atomic<uint64_t> settleUntil_{0};
};

// Partner: the epoch of the host's lists. They are unreliable, so an old one can arrive after a newer one.
class HostEnemyEpoch {
public:
    enum class Take { Stale, Same, Changed };
    Take Accept(uint32_t e) {
        if (!e || e == last_) return Take::Same;   // 0: a host build without epochs
        if (!last_) { last_ = e; return Take::Same; }
        if (static_cast<int32_t>(e - last_) < 0) return Take::Stale;
        last_ = e;
        return Take::Changed;
    }
    uint32_t Last() const { return last_; }
    void Reset() { last_ = 0; }
private:
    uint32_t last_ = 0;
};

// Host: may this report touch an enemy? One without an epoch can't be placed, so it may not.
inline bool EnemyReportUsable(const EnemyDamage& d, uint32_t epoch) {
    return d.epoch && d.epoch == epoch && std::isfinite(d.amount) && d.amount >= 0.f;
}

// What is remembered per enemy. Used on the game fiber only.
struct EnemyTables {
    std::map<uint64_t, bool> alive;          // host: ids seen alive (dead ones keep being sent)
    std::map<uint64_t, float> hostHp;        // partner: last health the host sent
    std::set<uint64_t> killedHere;           // partner: already npc-kill'ed
    std::map<uint64_t, uint64_t> hitAt;      // partner: when a local hit was reported
    std::set<uint64_t> hostKnown;            // partner: every id the host sent
    std::set<uint64_t> spawnReported;        // partner: already reported as partner-only
    std::map<uint64_t, uint64_t> spawnTried; // either side: last spawn attempt
    AlertLatch alerts;                       // one action per real alert
    // Host: ids ever seen alive, kept across scenes. One killed before the checkpoint stays dead after a
    // restart, so a partner who still has it must not bring it back here.
    std::set<uint64_t> everAlive;
    EnemyPlace place;                        // which PC decides where it stands, and when to follow
    std::map<uint64_t, Vec3> lastSeen;       // where it was the last time it was alive here
    std::map<uint64_t, bool> goneKilled;     // seen alive, now not: true = died, false = its area was unloaded
    std::set<uint64_t> orderedDead;          // host: the partner killed it
    std::map<uint64_t, uint64_t> killSent;   // partner: when its death here was last sent to the host
    std::map<uint64_t, uint64_t> hostDeadAt; // partner: when the host last said it is dead

    void SawAlive(uint64_t sid) { alive[sid] = true; everAlive.insert(sid); goneKilled.erase(sid); }
    void SawAlive(uint64_t sid, const Vec3& at) { SawAlive(sid); lastSeen[sid] = at; }

    // An enemy that was alive here and is not any more died, unless we are far from where it was: then its part of the
    // level was unloaded. Decided once, when it is first missed: walking back later must not turn one into the other.
    static constexpr float kUnloadM = 80.f;
    bool Died(uint64_t sid, const Vec3& me) {
        auto g = goneKilled.find(sid);
        if (g != goneKilled.end()) return g->second;
        auto at = lastSeen.find(sid);
        return goneKilled[sid] = at == lastSeen.end() || Distance(at->second, me) <= kUnloadM;
    }

    // Partner: the host has it alive and we do not.
    enum class Missing { Wait, Spawn, ReportKill };
    // hostNear: the host's copy stands where our level is loaded.
    // Before 2026-12-23 a kill made here between two lists was taken for an enemy that never spawned: it came back every
    // 10 s and the host never heard of its death.
    Missing OnMissing(uint64_t sid, uint64_t now, const Vec3& me, bool hostNear) {
        if (alive.count(sid) && Died(sid, me)) {
            auto s = killSent.find(sid);
            if (s != killSent.end() && now - s->second < 1000) return Missing::Wait;
            killSent[sid] = now;
            return Missing::ReportKill;
        }
        return hostNear && !killedHere.count(sid) && TrySpawn(sid, now) ? Missing::Spawn : Missing::Wait;
    }
    void HostSaysDead(uint64_t sid, uint64_t now) { hostDeadAt[sid] = now; hostHp.erase(sid); killSent.erase(sid); }
    // Alive again on the host well after its death: a spawner used twice. Lists are unreliable, so one that was only
    // late must not bring it back.
    void HostSaysAlive(uint64_t sid, uint64_t now) {
        auto d = hostDeadAt.find(sid);
        if (d == hostDeadAt.end() || now - d->second < 3000) return;
        hostDeadAt.erase(d); killedHere.erase(sid); goneKilled.erase(sid); alive.erase(sid); spawnTried.erase(sid);
    }
    // Host: the partner killed it.
    void PartnerKilled(uint64_t sid) { orderedDead.insert(sid); everAlive.insert(sid); alive[sid] = false; }
    // Host: spawn an enemy only the partner has? The caller also checks that it isn't alive here.
    bool MaySpawnForPartner(uint64_t sid, uint64_t now) {
        if (everAlive.count(sid)) return false;
        return TrySpawn(sid, now);
    }
    // At most one attempt per enemy every 10 s.
    bool TrySpawn(uint64_t sid, uint64_t now) {
        auto t = spawnTried.find(sid);
        if (t != spawnTried.end() && now - t->second <= 10000) return false;
        spawnTried[sid] = now;
        return true;
    }

    // True when this is a new scene and everything but everAlive was forgotten.
    bool Enter(uint32_t scene) {
        if (scene == scene_) return false;
        auto keep = std::move(everAlive);
        *this = {};
        everAlive = std::move(keep);
        scene_ = scene;
        return true;
    }

    // Partner: an enemy alive on both PCs, `here` its health on this one, `host` what the host just sent.
    struct Health {
        enum Act { Keep, SetHere, Report } act = Keep;
        float value = 0;   // SetHere: the health to set. Report: the damage to send.
    };
    // mirrored: the host's own shot, replayed here, may have caused the drop. own: what our own player's hits took off
    // since the last call; it counts even then, and the caller puts the rest back (SetHere of BaseHp).
    float BaseHp(uint64_t sid) const { auto h = hostHp.find(sid); return h == hostHp.end() ? 0.f : h->second; }
    Health OnHostHealth(uint64_t sid, float here, float host, bool mirrored, uint64_t now, float own = 0.f) {
        auto last = hostHp.find(sid);
        if (last != hostHp.end() && here < last->second - 0.5f) {
            if (mirrored && own > 0.5f && own < last->second) {
                last->second -= own;
                hitAt[sid] = now;
                return {Health::Report, own};
            }
            if (mirrored) return {Health::SetHere, last->second};
            // Hit on this PC: tell the host, which owns health. Keep the local value until the host's next
            // state includes the damage.
            const float damage = last->second - here;
            last->second = here;
            hitAt[sid] = now;
            return {Health::Report, damage};
        }
        // States sent before the host applied our hit still carry the old health: don't heal the enemy back
        // up for the round trip after a reported hit.
        auto hit = hitAt.find(sid);
        if (hit != hitAt.end() && host > here && now - hit->second < 700) return {};
        hostHp[sid] = host;
        if (std::fabs(here - host) > 0.5f) return {Health::SetHere, host};
        return {};
    }
private:
    uint32_t scene_ = 0;
};

} // namespace coop
