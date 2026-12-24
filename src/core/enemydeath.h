// How an enemy that died on the other PC dies on this one (2026-12-23). npc-kill was used; on the partner's PC the bodies
// were seen to vanish. The game has a second native, npc-die. It is asked first; npc-kill only if the enemy still lives.
// Game-free, unit-tested (tests/follow_test.cpp).
#pragma once
#include <cstdint>
#include <map>

namespace coop {

class EnemyDeaths {
public:
    enum class Do : uint8_t { None, Die, Kill, Done };
    unsigned dieAgainMs = 400, killMs = 1600;
    uint64_t holdMs = 5000;
    // waitMs: it was just put where it died on the other PC; let it arrive.
    void Ask(uint64_t sid, uint64_t now, unsigned waitMs = 0) { open_.emplace(sid, One{now + waitMs, 0, false, now}); }
    bool Any() const { return !open_.empty(); }
    bool Open(uint64_t sid) const { return open_.count(sid) != 0; }
    // Every tick for each open one. Done is said once; after that it is no longer followed.
    // busy: the clone or our own player is in the middle of the move that kills it. That move ends it by itself.
    Do Step(uint64_t sid, uint64_t now, bool alive, bool busy = false) {
        auto it = open_.find(sid);
        if (it == open_.end()) return Do::None;
        auto& o = it->second;
        if (!alive) { open_.erase(it); return Do::Done; }
        if (!o.last && busy && now - o.asked < holdMs) { o.since = now; return Do::None; }
        if (now < o.since) return Do::None;
        if (o.killed) { if (now - o.last > 3000) open_.erase(it); return Do::None; }
        if (now - o.since >= killMs) { o.killed = true; o.last = now; return Do::Kill; }
        if (!o.last || now - o.last >= dieAgainMs) { o.last = now; return Do::Die; }
        return Do::None;
    }
    template <class F> void Each(F f) { for (auto it = open_.begin(); it != open_.end();) { const uint64_t sid = (it++)->first; f(sid); } }
    void Clear() { open_.clear(); }
private:
    struct One { uint64_t since, last; bool killed; uint64_t asked = 0; };
    std::map<uint64_t, One> open_;
};

} // namespace coop
