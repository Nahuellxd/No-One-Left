// A blow, a grab or a kill from behind with its victim (2026-12-24). The clone was told the move only, and the game
// chose a victim for her: none, so she swung at the air and never held anybody. Worse, a kill from behind started
// without a victim made the friend's game read a null 165 ms later (v7.2, 06:29:29). start-melee-action takes both the
// attacker and the victim, so the sender now says whom it fights and where that one stands, and here the copy is put
// there first. Game-free, unit-tested (tests/meleepair_test.cpp).
//
// v8 on two PCs: the grab, the hold, the shots from it and the kill were seen, and then the friend's game stopped. The
// game makes a grab out of two moves, the approach ("-intro") and 250 ms later the grab. The mod started the first,
// moved the victim, already taken, and started the second over it: that call broke off inside (+0x135667B) and twelve
// seconds later the game's own check of its processes stopped it (+0x133F9AA). So now: the approach is only walked, a
// victim that is taken is never moved, and no move of two bodies is started over another, the game goes on by itself.
//
// v8.4 alone: the grab, the kill and the hold worked, no blow landed. The game makes a blow out of two moves
// (core/meleehits.h) and only the first had its victim; the one that lands was started without. A finisher the other way
// round: its first half, started with a victim, never showed, she stood there for 700 ms and then all happened at once.
// So: the first half alone, the way it always showed, and the second one with its victim, over the first.
//
// v8.5 alone: started with its victim it still did not land. In every blow of our own player the weapon touches first
// (220 to 250 ms into the swing, "enemyhit") and that is what makes the enemy react and the game go on to the move that
// lands, 3 to 50 ms later. Ours was told that move at 200 ms: it cut her swing just before it touched. Now her swing is
// left to touch, for contactMs after the partner's did, and only then the move is started for her. The swings of a combo
// have their victim too; if one started so did not touch, the next is started the other way.
//
// v8.6 to v8.8: a swing begun from afar only gets there alone. Alone from 1.84 m she closed 0.75 m and touched (14:15:44);
// with its victim from 2.00 and 1.75 m she stopped 1.4 and 1.3 m short of it (14:48:07, 15:01:59). So: with it when near.
#pragma once
#include "core/combatsync.h"
#include "core/meleehits.h"
#include "core/protocol.h"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <iterator>

namespace coop {

constexpr uint64_t kStateGrapple = CombatFnv("GrappleNpc"), kStateGunGrapple = CombatFnv("GunMoveGrappleNpc");
constexpr bool HoldsSomebody(uint64_t state) { return state == kStateGrapple || state == kStateGunGrapple; }

// Moves of one body: a swing that also works at the air. Every other name (grabs, finishers, "-sync") moves two bodies.
// The names are the game's own; one that is missing here is only treated with more care than it needs.
inline bool MeleeSoloAction(uint64_t action) {
    static constexpr uint64_t names[] = {
#define A(n) CombatFnv(n)
        A("1h-blade-light-attack-1"), A("1h-blade-light-attack-2"), A("1h-blade-light-attack-3"), A("1h-blade-low-cover-attack-1"), A("1h-blunt-low-cover-attack-1"),
        A("1h-blunt-low-cover-attack-2"), A("1h-blunt-low-cover-attack-3"), A("1h-blade-glass-attack-1"), A("1h-blunt-glass-attack-1"), A("2h-glass-attack-1"),
        A("ellie-1h-blade-dodge-back-attack-1"), A("ellie-1h-blade-sprint-attack-hit"), A("ellie-1h-blade-sprinting-attack-1"), A("ellie-1h-blunt-dodge-back-attack-1"),
        A("ellie-1h-blunt-dodge-forward-attack-1"), A("ellie-1h-blunt-sprinting-attack-1"), A("ellie-2h-blade-attack-1"), A("ellie-2h-blade-attack-2"),
        A("ellie-2h-blade-light-attack-hit-1"), A("ellie-2h-blade-sprinting-attack-1"), A("ellie-2h-blade-sprinting-attack-hit-1"),
        A("ellie-2h-blunt-attack-1"), A("ellie-2h-blunt-attack-2"), A("ellie-2h-blunt-attack-3"), A("ellie-2h-blunt-attack-4"),
        A("ellie-2h-blunt-attack-hit-1"), A("ellie-2h-blunt-attack-hit-2"), A("ellie-2h-blunt-attack-hit-3"), A("ellie-2h-blunt-attack-hit-4"),
        A("ellie-2h-blunt-dodge-back-attack-1"), A("ellie-2h-blunt-dodge-back-attack-hit-1"), A("ellie-2h-blunt-sprinting-attack-1"), A("ellie-2h-blunt-sprinting-attack-hit-1"),
        A("ellie-2h-superheaby-attack-hit-1"), A("ellie-2h-superheaby-attack-hit-2"), A("ellie-2h-superheavy-attack-1"), A("ellie-2h-superheavy-attack-2"),
        A("ellie-2h-superheavy-dodge-back-attack-1"), A("ellie-2h-superheavy-dodge-forward-attack-1"), A("ellie-2h-superheavy-sprinting-attack-1"), A("ellie-knife-dodge-back-attack"),
        A("fist-dodge-back-attack-1"), A("fist-dodge-forward-attack-1"), A("fist-light-attack-1"), A("fist-light-attack-2"), A("fist-light-attack-3"), A("fist-light-attack-4"), A("fist-light-attack-left-1"),
        A("fist-glass-attack-1"), A("fist-low-cover-attack-1"), A("fist-low-cover-attack-2"), A("fist-low-cover-attack-3"), A("fist-low-cover-attack-4"),
        A("switchblade-dodge-back-attack-1"), A("switchblade-dodge-back-heavy-attack-1"), A("switchblade-dodge-forward-attack-1"), A("switchblade-glass-attack-1"),
        A("switchblade-light-attack-1"), A("switchblade-light-attack-2"), A("switchblade-light-attack-3"), A("switchblade-light-attack-4"),
        A("switchblade-low-cover-attack-1"), A("switchblade-low-cover-attack-2"), A("switchblade-low-cover-attack-3"), A("switchblade-low-cover-attack-4"),
        A("switchblade-sprinting-attack-1"), A("switchblade-trained-attack-1"), A("switchblade-trained-attack-2"), A("switchblade-trained-attack-3"), A("switchblade-trained-attack-4"),
#undef A
    };
    return std::find(std::begin(names), std::end(names), action) != std::end(names);
}

inline bool MeleeIn(uint64_t action, const uint64_t* from, const uint64_t* to) { return std::find(from, to, action) != to; }
// Dodges are melee actions too: one body, and nobody to hit.
inline bool MeleeDodge(uint64_t action) {
    static constexpr uint64_t names[] = {
#define A(n) CombatFnv("player-dodge-" n "-combat"), CombatFnv("player-dodge-" n "-relax")
        A("back-lt-a-open"), A("back-rt-a-open"), A("forward-lt-a-open"), A("forward-rt-a-open"), A("left-lt-a-open"), A("right-lt-a-open"),
#undef A
    };
    return MeleeIn(action, std::begin(names), std::end(names));
}
// The way to the victim, a quarter of a second before the move itself: nothing to start.
inline bool MeleeApproach(uint64_t action) {
    static constexpr uint64_t names[] = {
#define A(n) CombatFnv(n)
        A("meatshield-stealth-attack-grab-intro"), A("meatshield-stealth-attack-grab-front-intro"), A("meatshield-stealth-attack-grab-front-intro-scripted"),
        A("meatshield-stealth-attack-grab-left-intro"), A("meatshield-stealth-attack-grab-right-intro"), A("meatshield-knee-grab-back-intro"),
        A("meatshield-knee-grab-forward-intro"), A("meatshield-knee-grab-left-intro"), A("meatshield-knee-grab-right-intro"),
        A("1h-blade-far-finisher-transfer"), A("1h-blunt-far-finisher-transfer"), A("2h-blade-far-finisher-transfer"), A("2h-blunt-far-finisher-transfer"),
        A("fists-far-finisher-transfer"), A("switchblade-exhausted-far-finisher-transfer"), A("switchblade-far-finisher-transfer"), A("switchblade-jordan-far-finisher-transfer"),
#undef A
    };
    return MeleeIn(action, std::begin(names), std::end(names));
}

inline bool MeleeTransfer(uint64_t action) {
    static constexpr uint64_t names[] = {
#define A(n) CombatFnv(n "-finisher-transfer")
        A("1h-blade-far"), A("1h-blunt-far"), A("2h-blade-far"), A("2h-blunt-far"), A("fists-far"), A("switchblade-exhausted-far"), A("switchblade-far"), A("switchblade-jordan-far"),
#undef A
    };
    return MeleeIn(action, std::begin(names), std::end(names));
}

struct MeleePair {
    //   Place:   put the victim where the partner has it, then ask again
    //   Pair:    start the move with that victim
    //   Solo:    start it without one (a swing)
    //   Opener:  not this move: her own first blow
    //   Drop:    nothing. A move of two bodies without the second one crashed the game.
    //   Already: the game took her there by itself
    enum class Do : uint8_t { Wait, Place, Pair, Solo, Opener, Drop, Already };
    struct In {
        uint64_t action = 0; uint8_t seq = 0; uint64_t foe = 0;
        bool canPair = false, here = false, ours = false;   // the native is there; it is alive here; our own player fights it too
        float apart = 0, turned = 0;                        // our copy from the partner's: metres, radians
        float ourPlayer = 99;                               // the partner's copy's place from our own player
        float reach = 0;                                    // that place from her
        float gap = 0;                                      // our copy from her
        uint64_t doing = 0;                                 // the move she is in
        bool inMelee = false, holding = false;              // she is in one; she holds somebody
        bool taken = false;                                 // it is the victim of a move already
        bool landed = false;                                // her weapon touched it since her swing began
    };
    float placeM = 0.45f, placeRad = 0.6f, pairM = 1.2f, soloM = 2.f, landM = 0.9f;
    float reachM = 1.7f, secondM = 1.6f, nearM = 1.1f;
    unsigned giveUpMs = 750, settleMs = 45, restMs = 300, walkMs = 250, secondMs = 450, contactMs = 220;

    Do Next(uint64_t now, const In& in) {
        if (in.seq != seq_ || in.action != action_) { seq_ = in.seq; action_ = in.action; since_ = now; places_ = 0; missed_ = false; placedAt_ = 0; }
        const uint64_t waited = now - since_;
        if (MeleeDodge(in.action)) return Alone();
        const bool solo = MeleeSoloAction(in.action);
        // Another one than we started, so not the old one still running: the game went on to it by itself.
        if (in.inMelee && in.doing == in.action && last_ != in.action) { last_ = in.action; return Do::Already; }
        if (in.landed && meleehits::Lands(in.action)) { last_ = in.action; return Do::Already; }
        // The step before a finisher and its first half need to know whom they are for: without, the half was over 35 ms after
        // it began (v8.6, 14:16:16.683 and 14:17:04.110). So they start on their enemy if it is near.
        const bool aim = in.canPair && in.here && !in.ours && in.apart <= pairM && (!in.taken || Busy(in.foe));
        if (MeleeTransfer(in.action) && !in.holding) return aim && !in.inMelee ? Do::Pair : Alone();
        const bool off = in.apart > placeM || (!solo && in.turned > placeRad);
        // Never moved while it is in somebody's hands or in a move.
        const bool apart = in.canPair && in.here && !in.ours && !in.taken && !in.holding && !Busy(in.foe) && in.ourPlayer >= landM, movable = apart && !in.inMelee;
        if (MeleeApproach(in.action)) {
            if (!in.foe || !off || !movable || places_) return Do::Drop;
            ++places_; placedAt_ = now; return Do::Place;
        }
        if (!in.foe) return solo ? Alone() : Do::Opener;
        const auto without = [&] { return solo ? Alone() : Do::Drop; };
        if (!in.holding && (meleehits::Lands(in.action) || meleehits::Ends(in.action))) {
            if (meleehits::Lands(in.action) && in.here && in.inMelee && !places_) {
                if (waited < contactMs) return Do::Wait;
                if (!missed_) { missed_ = true; other_ = withVictim_; }
            }
            if (!in.canPair || !in.here || in.ours || waited > secondMs) return without();
            if (in.taken && !in.inMelee && !Busy(in.foe)) return Do::Wait;   // in somebody else's hands
            if (placedAt_ && now - placedAt_ < settleMs) return Do::Wait;
            if (in.apart <= secondM) return Do::Pair;
            if (apart && !places_) { ++places_; placedAt_ = now; return Do::Place; }   // her first half is a move of one body
            return without();
        }
        if (!in.holding && meleehits::Begins(in.action)) {
            if (placedAt_ && now - placedAt_ < settleMs) return Do::Wait;
            if (off && movable && !places_) { ++places_; placedAt_ = now; return Do::Place; }
            if (!in.inMelee && in.reach > reachM && waited < walkMs) return Do::Wait;
            return aim ? Do::Pair : Alone();
        }
        // Over another move: a swing goes the way every combo went since the first ones worked, two bodies wait.
        if (solo && in.holding) return Do::Drop;   // she lets go first (HoldRelease)
        const bool rests = startedAt_ && now - startedAt_ < restMs;
        if (solo && in.inMelee && !other_ && in.gap <= nearM && !rests && in.canPair && in.here && !in.ours && in.apart <= soloM && (!in.taken || Busy(in.foe))) return Do::Pair;
        if (solo && (in.inMelee || in.taken || rests)) return Alone();
        if (!in.canPair || !in.here || in.ours || waited > giveUpMs) return without();
        if (in.inMelee || (in.taken && !in.holding) || (startedAt_ && !in.holding && now - startedAt_ < restMs)) return Do::Wait;
        if (in.holding) return Busy(in.foe) && in.apart <= soloM ? Do::Pair : Do::Drop;   // the kill of the one she holds
        if (placedAt_ && now - placedAt_ < settleMs) return Do::Wait;
        if (!solo && in.reach > reachM && waited < walkMs) return Do::Wait;   // she is still on her way
        if (off && places_ < 2 && movable) { ++places_; placedAt_ = now; return Do::Place; }
        return in.apart <= (solo ? soloM : pairM) && !(solo && (other_ || in.gap > nearM)) ? Do::Pair : without();
    }

    // Who she is at: its copy is not pulled away and does not die some other way meanwhile.
    void Started(uint64_t now, uint64_t foe, uint64_t action) { last_ = action; startedAt_ = now; foe_ = foe; at_ = now; withVictim_ = true;
        const bool lands = meleehits::Lands(action);
        solo_ = !lands && MeleeSoloAction(action); until_ = now + (lands ? 900 : solo_ ? 700 : 4000); }
    void Watch(uint64_t now, uint64_t herState) {
        if (!foe_) return;
        if (HoldsSomebody(herState)) { until_ = now + 1000; solo_ = false; }
        else if (herState != kStateMelee && now - at_ > 400) until_ = std::min(until_, now);
        if (now >= until_) foe_ = 0;
    }
    bool Busy(uint64_t sid) const { return sid && sid == foe_; }
    bool Paired() const { return foe_ && !solo_; }
    uint64_t Foe() const { return foe_; }
    void Reset() { *this = {}; }
private:
    bool missed_ = false, other_ = false, withVictim_ = false;
    Do Alone() { last_ = action_; withVictim_ = false; return Do::Solo; }
    uint64_t last_ = 0, startedAt_ = 0;
    uint8_t seq_ = 0; uint64_t action_ = 0, since_ = 0, placedAt_ = 0; int places_ = 0;
    uint64_t foe_ = 0, at_ = 0, until_ = 0; bool solo_ = false;
};

// She holds somebody and the partner does not any more: let go. Not at once, their states never change together.
struct HoldRelease {
    unsigned afterMs = 700, againMs = 1500;
    bool Update(uint64_t now, uint64_t partner, uint64_t her) {
        if (!HoldsSomebody(her) || !partner || HoldsSomebody(partner) || partner == kStateMelee) { next_ = 0; return false; }
        if (!next_) { next_ = now + afterMs; return false; }
        if (now < next_) return false;
        next_ = now + againMs;
        return true;
    }
private:
    uint64_t next_ = 0;
};

} // namespace coop
