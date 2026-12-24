// Where each enemy stands, the same on both PCs. Game-free.
// Every PC runs the AI of its own copies, so they wander apart ("each PC has its own enemy", owner 2026-12-23).
// One PC decides where an enemy is: the one whose player is nearest to it, so the enemy somebody is fighting is
// never pulled out of that fight. The other PC brings its copy there when the two are clearly apart.
// The AI stays on: an enemy with its AI off neither shoots nor takes cover, and militia did not walk when told to.
#pragma once
#include "core/protocol.h"
#include <cmath>
#include <cstdint>
#include <map>

namespace coop {

struct EnemyPlace {
    float driftM = 3.f;            // further apart than this for holdMs: bring it over
    float farM = 12.f;             // so far apart that it need not last
    float reachM = 70.f;           // only near our own player: further away the ground may not be loaded here
    float fightM = 2.2f;           // never one that our own player is fighting hand to hand
    float landM = 1.2f;            // never on top of our own player
    uint64_t holdMs = 900, farHoldMs = 400, againMs = 2500;
    // The other player is fighting it hand to hand: their clone here would swing at the air three metres away.
    float closeDriftM = 1.2f;
    uint64_t closeHoldMs = 400, closeAgainMs = 1500;
    float ownerMarginM = 2.f;      // the other player must be this much nearer to take an enemy over

    // Host: does the partner decide where this enemy is?
    bool PartnerOwns(uint64_t sid, float toHost, float toPartner) {
        bool& theirs = owner_[sid];
        if (theirs ? toHost + ownerMarginM < toPartner : toPartner + ownerMarginM < toHost) theirs = !theirs;
        return theirs;
    }
    bool PartnerOwns(uint64_t sid) const { auto o = owner_.find(sid); return o != owner_.end() && o->second; }

    // The PC that follows: put our copy, which stands at `here`, at `there` now?
    bool Bring(uint64_t sid, uint64_t now, const Vec3& here, const Vec3& there, const Vec3& me, bool closeFight = false) {
        if (!Finite(here) || !Finite(there) || !Finite(me)) return false;
        Track& t = track_[sid];
        // Climbing, vaulting or falling over there: wait until it stands on something.
        const bool steady = t.have && std::fabs(there.y - t.last.y) < 0.35f;
        t.last = there; t.have = true;
        const float apart = Distance(here, there);
        if (apart <= (closeFight ? closeDriftM : driftM)) { t.since = 0; return false; }
        if (!t.since) t.since = now ? now : 1;
        if (!steady || Distance(there, me) > reachM || Distance(there, me) < landM || Distance(here, me) < fightM) return false;
        if (now - t.since < (closeFight ? closeHoldMs : apart > farM ? farHoldMs : holdMs)) return false;
        if (t.moved && now - t.moved < (closeFight ? closeAgainMs : againMs)) return false;
        t.moved = now ? now : 1; t.since = 0;
        return true;
    }
    static bool Finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
private:
    struct Track { Vec3 last; bool have = false; uint64_t since = 0, moved = 0; };
    std::map<uint64_t, bool> owner_;
    std::map<uint64_t, Track> track_;
};

} // namespace coop
