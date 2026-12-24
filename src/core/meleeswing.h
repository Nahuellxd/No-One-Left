// One count per melee blow (2026-12-22). Live 19:38: get-current-melee-attack names the attack being made, changes at
// each blow of a combo (3 values in each of two 3-blow combos) and is 0 outside. When it reads, it alone counts.
// The clock below never started over in those swings at the air; it stays for a build where the attack does not read. The state machine stays in "Melee" through a combo, so its entry counts
// one for several blows. get-player-time-since-last-attack (named in the exe's native table) should start over at
// each one. Its meaning comes from its name only, so it is used only while it behaves like that: a number of
// seconds that rises with the real clock. Until then, or if it stops doing so, the state entry alone counts.
#pragma once
#include <cmath>
#include <cstdint>

namespace coop {

class MeleeSwing {
public:
    // The clock may start over as the blow starts, just before the state shows, or only as it lands. So the blow
    // that entered the state owns one restart: one this soon before the entry, or else the first one after it.
    static constexpr uint64_t kBeforeMs = 250, kLandMs = 1200;
    static constexpr uint64_t kTrustMs = 500;
    // since: seconds, negative or not finite = not read.
    // attack: get-current-melee-attack, 0 = none or not read.
    bool Update(uint64_t now, bool melee, float since, uint64_t attack = 0) {
        const bool entry = have_ && melee && !melee_;
        const bool restart = Clock(now, since);
        have_ = true; melee_ = melee;
        byClock = false;
        if (!melee || entry) { attack_ = 0; byAttack_ = false; }
        if (melee && (attack || byAttack_)) {
            // The first attack seen in this Melee is the entry's own blow, even when it reads a moment later.
            const bool next = byAttack_ && attack && attack != attack_;
            byAttack_ = true; attack_ = attack;
            if (!entry) return next;
        }
        if (restart) { restarted_ = true; restartAt_ = now; }
        if (entry) {
            owed_ = !(restarted_ && now - restartAt_ <= kBeforeMs);
            entryAt_ = now;
            return true;
        }
        if (!melee || !restart) return false;
        if (owed_ && now - entryAt_ <= kLandMs) { owed_ = false; return false; }
        owed_ = false;
        return byClock = true;
    }
    bool Trusted() const { return trusted_; }
    bool byClock = false;       // the last counted blow came from the clock, inside one Melee state

private:
    bool Clock(uint64_t now, float v) {
        if (!std::isfinite(v) || v < 0.f) { anchored_ = trusted_ = false; return false; }
        if (!anchored_) { Anchor(now, v); return false; }
        const float gap = (now - t_) / 1000.f;
        const bool back = v < v_ - 0.05f;
        if (back) {
            const bool real = trusted_ && v <= gap + 0.1f;   // started over since the last read
            if (!real) trusted_ = false;
            Anchor(now, v);
            return real;
        }
        const float ran = (now - t0_) / 1000.f;
        v_ = v; t_ = now;
        if (v < 0.1f) { t0_ = now; v0_ = v; return false; }   // may be held at zero during the blow itself
        if (std::fabs((v - v0_) - ran) > 0.05f + 0.15f * ran) { trusted_ = false; Anchor(now, v); return false; }
        if (now - t0_ >= kTrustMs) trusted_ = true;
        return false;
    }
    void Anchor(uint64_t now, float v) { anchored_ = true; t0_ = t_ = now; v0_ = v_ = v; }
    bool have_ = false, melee_ = false, anchored_ = false, trusted_ = false, restarted_ = false, owed_ = false;
    uint64_t attack_ = 0; bool byAttack_ = false;
    uint64_t restartAt_ = 0, entryAt_ = 0, t0_ = 0, t_ = 0;
    float v0_ = 0, v_ = 0;
};

} // namespace coop
