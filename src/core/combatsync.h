// Combat animations on the clone (2026-10-21): the partner aiming, shooting, reloading, throwing, swinging and
// switching weapons shows on their clone (player 1) on the other PC within ~0.3 s.
//
// Engine state drives it, not copied pad buttons: PC B plays with keyboard and mouse, whose raw pad holds no
// trigger bits (10-19), while the game's natives say what the player does on any device. Each PC reads its own
// player every 33 ms (script natives, rva; all use GetPlayer(), so the same reads work for the clone with the
// GetPlayer override):
//   get-player-weapon-id 0xC8F1D0           weapon in hand (PlayerItemController = Player+12128), 0 = none
//   get-player-weapon-ammo-in-clip 0xC8EF60 rounds in that weapon's clip (arg 0 = in hand), -1 = none
//   player-is-reloading? 0xC9E3A0, is-player-switching-weapon? 0xC90B80, player-is-aiming? 0xC9DEC0,
//   player-is-aiming-throwable? 0xC9DF00, player-get-aimed-grenade 0xC9B110, player-is-firing? 0xB92990,
//   and the player state machine state (Melee).
// and sends a CombatWire in its PlayerState: what is in hand and the held states as flags, and every one-shot
// event (shot, throw, reload start, melee swing) as a counter, so a lost datagram loses no shot: the next one
// carries the count. The other PC's CombatReplay turns it into actions on the clone.
// Game-free so it can be unit-tested.
#pragma once
#include "meleeswing.h"
#include <cstdint>
#include <cmath>

namespace coop {

constexpr uint64_t CombatFnv(const char* s) {
    uint64_t h = 0xcbf29ce484222325ull;
    while (*s) { h ^= static_cast<unsigned char>(*s++); h *= 0x100000001b3ull; }
    return h;
}
constexpr uint64_t kStateMelee = CombatFnv("Melee"), kStateGrenadeMove = CombatFnv("GrenadeMove"),
                   kStateGunMove = CombatFnv("GunMove"), kStateBowMove = CombatFnv("BowMove");

// One read of a player's weapon state (the bridge fills it from the natives above).
struct CombatReading {
    uint64_t weapon = 0;     // in hand, 0 = none
    uint64_t grenade = 0;    // the throwable being aimed, 0 = none
    int clip = -1;           // rounds in the clip of the weapon in hand, -1 = none (or a throwable)
    int total = -1;          // get-player-weapon-total-ammo of the weapon in hand (clip + reserve), -1 = none
    bool aiming = false, aimingThrowable = false, reloading = false, switching = false, firing = false;
    uint64_t state = 0;      // player state machine state (FNV-1a name)
    float sinceAttack = -1;  // get-player-time-since-last-attack, -1 = not read; always moving, so not compared below
    uint64_t attack = 0;     // get-current-melee-attack: which blow of a combo this is, 0 = none
    uint64_t action = 0;     // get-current-melee-action-name, 0 = none or not read
    bool defending = false;  // the move is an enemy's and our player is its victim: not a blow of ours
    bool operator==(const CombatReading& o) const {
        return weapon == o.weapon && grenade == o.grenade && clip == o.clip && total == o.total && aiming == o.aiming &&
               aimingThrowable == o.aimingThrowable && reloading == o.reloading && switching == o.switching && firing == o.firing && state == o.state;
    }
    bool operator!=(const CombatReading& o) const { return !(*this == o); }
};

// CombatWire.flags
constexpr uint8_t kCombatAim = 1, kCombatAimThrow = 2, kCombatReload = 4, kCombatSwitch = 8, kCombatFiring = 16, kCombatMelee = 32, kCombatReleaseCue = 64, kCombatQuickThrow = 128;

struct CombatWire {
    uint64_t weapon = 0, grenade = 0;
    int16_t clip = -1;
    uint8_t flags = 0;
    uint8_t fireSeq = 0, throwSeq = 0, reloadSeq = 0, meleeSeq = 0;
    uint64_t meleeAction = 0;   // the last blow's action name while in Melee, 0 = unknown (then X is pressed)
    bool operator==(const CombatWire& o) const {
        return weapon == o.weapon && grenade == o.grenade && clip == o.clip && flags == o.flags && fireSeq == o.fireSeq &&
               throwSeq == o.throwSeq && reloadSeq == o.reloadSeq && meleeSeq == o.meleeSeq && meleeAction == o.meleeAction;
    }
    bool operator!=(const CombatWire& o) const { return !(*this == o); }
};

// Sender: readings in, wire out.
// - Shot: the same weapon stays in hand and its clip drops (a round per shot, whatever the trigger or device;
//   player-is-firing? stays true ~1 s per shot, so it can't count them, 10-17). A drop while reloading or
//   right after a weapon change is not a shot.
// - Throw: player-is-firing? turns on while a throwable is in hand or aimed (aiming one, or aimed in the last
//   throwWindowMs) and no clip dropped: throwables have no clip.
// - Reload: player-is-reloading? turns on. Melee: one per blow (meleeswing.h).
struct CombatSender {
    unsigned throwWindowMs = 600;
    // The player's own throw count from the throw hooks (FastGrenadeController::Release, throw-object launch;
    // core/weaponsync.h): when set, throws come from it and not from the firing heuristic below.
    bool useThrowCount = false; uint32_t throwCount = 0;
    CombatWire wire;
    // Events counted by the last Update (for the log).
    int shots = 0; bool threw = false, reloaded = false, swung = false;

    const CombatWire& Update(unsigned long long now, const CombatReading& r) {
        shots = 0; threw = reloaded = swung = false;
        if (r.aimingThrowable || r.grenade) throwableAt_ = now ? now : 1;
        bool clipDrop = have_ && r.weapon && r.weapon == prev_.weapon && prev_.clip >= 0 && r.clip >= 0 && r.clip < prev_.clip &&
                        !r.reloading && !prev_.reloading;
        if (clipDrop) {
            int d = prev_.clip - r.clip;
            shots = d > 3 ? 3 : d;
            wire.fireSeq = static_cast<uint8_t>(wire.fireSeq + shots);
        }
        bool throwable = r.aimingThrowable || r.grenade || (throwableAt_ && now - throwableAt_ <= throwWindowMs);
        if (useThrowCount) {
            if (haveCount_ && throwCount != lastCount_) {
                uint32_t d = throwCount - lastCount_;
                threw = true; wire.throwSeq = static_cast<uint8_t>(wire.throwSeq + (d > 3 ? 3 : d));
            }
            lastCount_ = throwCount; haveCount_ = true;
        } else if (have_ && r.firing && !prev_.firing && throwable && !clipDrop && r.clip < 0) { threw = true; ++wire.throwSeq; }
        if (have_ && r.reloading && !prev_.reloading) { reloaded = true; ++wire.reloadSeq; }
        if (melee_.Update(now, r.state == kStateMelee, r.sinceAttack, r.attack) && !r.defending) { swung = true; ++wire.meleeSeq; wire.meleeAction = r.action; }
        if (r.state != kStateMelee) wire.meleeAction = 0;
        wire.weapon = r.weapon; wire.grenade = r.grenade;
        wire.clip = static_cast<int16_t>(r.clip < -1 ? -1 : (r.clip > 30000 ? 30000 : r.clip));
        wire.flags = static_cast<uint8_t>((r.aiming ? kCombatAim : 0) | (r.aimingThrowable ? kCombatAimThrow : 0) |
                                          (r.reloading ? kCombatReload : 0) | (r.switching ? kCombatSwitch : 0) |
                                          (r.firing ? kCombatFiring : 0) | (r.state == kStateMelee ? kCombatMelee : 0));
        prev_ = r; have_ = true;
        return wire;
    }
    const MeleeSwing& Melee() const { return melee_; }
private:
    MeleeSwing melee_;
    CombatReading prev_; bool have_ = false, haveCount_ = false;
    uint32_t lastCount_ = 0;
    unsigned long long throwableAt_ = 0;
};

// New events since the last counter seen, capped so a long gap (lost packets, a reload of the mod) never
// replays a burst.
inline int CombatNew(uint8_t seen, uint8_t now, int cap) {
    int d = static_cast<uint8_t>(now - seen);
    return d > cap ? cap : d;
}

// Receiver: the partner's wire and the clone's own reading in, actions on the clone out. Called every ~33 ms.
struct ThrowView {
    float yaw = 0, pitch = 0;
    bool Valid() const { return std::fabs(yaw) <= 3.142f && std::fabs(pitch) <= 1.571f; }
};

struct CombatActions {
    bool throwPressed = false, throwCancelled = false, throwByX = false;
    bool holdView = false;
    ThrowView view;
    uint64_t draw = 0;        // draw this weapon (player-draw-weapon-by-name); give it first if she lacks it
    bool holster = false;     // holster what she holds
    uint64_t selectGrenade = 0;   // player-select-grenade
    int setClip = -1;         // set her clip to this (set-player-weapon-clip-ammo), -1 = leave
    bool reload = false;      // player-reload
    int fire = 0;             // shots to fire now (engine fire mode)
    int shotSeq = -1;         // a shot was just asked of her: which of the partner's (their fireSeq), for its line (shotray.h)
    uint64_t meleeStart = 0;  // start this melee action on her (player-start-melee-action)
    bool aim = false;         // hold aim (LT)
    unsigned long long triggerUntil = 0, meleeUntil = 0;   // RT / X held until (pad fire mode, throws, melee)
};

struct CombatReplay {
    // A blow waits for the weapon it was made with: X is lost on her while she is still drawing it (live 2026-12-22:
    // pressed at 0 ms, weapon in hand at 57 ms and still switching, no blow). meleeWaitMs: press anyway after this.
    // meleeRetryMs: she never got into Melee, try again. X did nothing on her six times out of six on 1.6 (19:37-19:38,
    // weapon in hand, not switching), so a blow whose action name is known is started by name; X is what is left.
    unsigned meleeWaitMs = 1000, meleeRetryMs = 400, meleeAskMs = 900;
    unsigned pressMs = 70, gapMs = 60, meleeMs = 100, drawRetryMs = 1200, clipEveryMs = 250, clipHoldMs = 500;
    // A throw without aiming is the attack button (X): the game's launch clears "melee-attack" when it is not aimed
    // (+0xD208F4), and RT alone did nothing on her four times out of four (2026-12-23). If X gives no throw within
    // quickWaitMs she aims and throws, which is known to work; after one such failure she does that at once.
    unsigned quickWaitMs = 600;
    bool quickByX = true;
    bool padFire = true;      // shots as RT presses; false = the engine fire native (CombatActions.fire)

    // After a stale link or section split the first fresh sample establishes
    // a new baseline. The other player may have restarted their counters.
    CombatActions Update(unsigned long long now, const CombatWire& p, const CombatReading& clone, bool fresh, ThrowView view = {}) {
        CombatActions a;
        if (!fresh) {
            have_ = false;
            pendingAim_ = pendingQuick_ = false; quickXAt_ = 0; quickRetry_ = false;
            lastGrenade_ = throwAimUntil_ = throwViewUntil_ = 0;
            pendingShots_ = pendingThrows_ = pendingSwings_ = 0;
            soloThrow_ = false;
            shotTriggerWeapon_ = pendingShotDeadline_ = 0;
            triggerFreeAt_ = triggerUntil_ = meleeUntil_ = meleeFreeAt_ = 0;
            meleeUnseen_ = meleeAsking_ = false; meleeTries_ = 0; meleeAction_ = meleeActions_[0] = meleeActions_[1] = 0;
            return a;
        }
        if (!have_) { seen_ = p; have_ = true; }
        int shots = CombatNew(seen_.fireSeq, p.fireSeq, 3), throws = CombatNew(seen_.throwSeq, p.throwSeq, 1);
        int reloads = CombatNew(seen_.reloadSeq, p.reloadSeq, 1), swings = CombatNew(seen_.meleeSeq, p.meleeSeq, 2);
        // A count spanning a change cannot be attributed to the new weapon.
        const bool stableWireGun = p.weapon && p.weapon == seen_.weapon && p.clip >= 0 && seen_.clip >= 0;
        if (!stableWireGun) { pendingShots_ = 0; shots = 0; }
        if (pendingShots_ && now >= pendingShotDeadline_) pendingShots_ = 0;
        if (shots && !pendingShots_) pendingShotDeadline_ = now + 1500;
        if (shotTriggerWeapon_ &&
            (p.weapon != shotTriggerWeapon_ || p.clip < 0 || clone.weapon != shotTriggerWeapon_ || clone.switching)) {
            triggerUntil_ = 0;
            shotTriggerWeapon_ = 0;
        }
        if (throws) {
            soloThrow_ = false;  // A real wire event always takes priority.
            // In Watchtower the aimed object was in weapon, grenade stayed zero.
            pendingQuick_ = (p.flags & kCombatQuickThrow) != 0;   // RT without aiming, as the partner did
            pendingAim_ = !pendingQuick_ && (lastGrenade_ || p.grenade ||
                ((p.flags | seen_.flags) & (kCombatAim | kCombatAimThrow)));
            quickXAt_ = 0; quickRetry_ = false;
            pendingView_ = view;
            cueWeapon_ = (p.flags & (kCombatReleaseCue | kCombatQuickThrow)) ? p.weapon : 0;
            cueDeadline_ = now + 1350;
            if (pendingQuick_ && !quickByX) { pendingQuick_ = false; pendingAim_ = true; }
        }
        if (quickXAt_ && now - quickXAt_ >= quickWaitMs) {
            quickXAt_ = 0; quickByX = false; quickRetry_ = true;
            pendingThrows_ = 1; pendingQuick_ = false; pendingAim_ = true;
            cueDeadline_ = now + 1350;
        }
        seen_ = p;
        pendingShots_ += shots; if (pendingShots_ > 3) pendingShots_ = 3;
        pendingThrows_ += throws; if (pendingThrows_ > 1) pendingThrows_ = 1;
        if (swings && !pendingSwings_) meleeDeadline_ = now + meleeWaitMs;
        if (swings) {   // the wire names only the latest blow
            if (pendingSwings_ + swings > 2) meleeActions_[0] = pendingSwings_ == 2 ? meleeActions_[1] : 0;
            pendingSwings_ += swings; if (pendingSwings_ > 2) pendingSwings_ = 2;
            if (swings == 2) meleeActions_[0] = 0;
            meleeActions_[pendingSwings_ - 1] = p.meleeAction;
        }
        a.aim = (p.flags & (kCombatAim | kCombatAimThrow)) != 0;

        // Weapon in hand: the partner's. Not while she is already switching; a refused draw is retried after
        // drawRetryMs (the event lands on her next update, and a switch takes ~0.5-1 s).
        // Only for a reason: the partner just drew it (owed until she holds it), aims, shoots or reloads, or she holds
        // another weapon. Both games put an idle weapon away after ~10 s on their own (live 10-21 08:04: hers at 9.6 s,
        // theirs at 10.4 s); redrawing whenever she put hers away first had her draw it again for a second.
        if (p.weapon != lastPartnerWeapon_) { drawOwed_ = p.weapon != 0; lastPartnerWeapon_ = p.weapon; }
        if (p.weapon && clone.weapon == p.weapon) drawOwed_ = false;
        // Hers has just been thrown and the partner's hand is only held up on the wire: no second one from nowhere.
        const bool thrown = !pendingThrows_ && (p.flags & (kCombatReleaseCue | kCombatQuickThrow));
        bool drawReason = drawOwed_ || pendingThrows_ || a.aim || pendingShots_ || shots || reloads || (p.flags & kCombatReload) || clone.weapon != 0;
        if (p.weapon && clone.weapon != p.weapon && drawReason && !thrown && !clone.switching && now >= nextDrawAt_) { a.draw = p.weapon; nextDrawAt_ = now + drawRetryMs; }
        else if (!p.weapon && clone.weapon && !a.aim && !(p.flags & kCombatSwitch) && !clone.switching && now >= nextDrawAt_) { a.holster = true; nextDrawAt_ = now + drawRetryMs; }
        if (p.grenade && p.grenade != lastGrenade_) { a.selectGrenade = p.grenade; }
        lastGrenade_ = p.grenade;
        bool sameGun = p.weapon && clone.weapon == p.weapon && p.clip >= 0 && clone.clip >= 0;
        // Her clip mirrors the partner's, plus the shots she still owes: she never runs dry before a replayed
        // shot, and a reload starts on her too (the game refuses one with a full clip).
        if (sameGun && !clone.switching && !clone.reloading && !(p.flags & kCombatReload) && now >= nextClipAt_) {
            int want = p.clip + pendingShots_;
            if (clone.clip != want) { a.setClip = want; nextClipAt_ = now + clipEveryMs; }
        }
        if (reloads && !clone.reloading) a.reload = true;
        // Shots: one press of pressMs, then gapMs up (a semi-automatic weapon fires once per press).
        if (pendingShots_ && sameGun && clone.clip > 0 && !clone.switching &&
            now >= triggerFreeAt_ && !clone.reloading) {
            if (padFire) {
                shotTriggerWeapon_ = p.weapon;
                triggerUntil_ = now + pressMs;
                triggerFreeAt_ = triggerUntil_ + gapMs;
            }
            else { a.fire = 1; triggerFreeAt_ = now + pressMs + gapMs; }
            --pendingShots_;
            a.shotSeq = static_cast<uint8_t>(p.fireSeq - pendingShots_);
            // No clip write until her own round has left (live 10-21 08:04: the mirror took the round 50 ms into
            // the press, before her trigger could).
            if (nextClipAt_ < triggerFreeAt_ + clipHoldMs) nextClipAt_ = triggerFreeAt_ + clipHoldMs;
        }
        bool waitingForItem = false;
        if (pendingThrows_ && cueWeapon_) {
            if (now >= cueDeadline_ || p.weapon != cueWeapon_ || p.clip >= 0) {
                a.throwCancelled = true;
                pendingThrows_ = 0; // never press RT on a substitute firearm
                soloThrow_ = false;
            } else if (clone.weapon != cueWeapon_ || clone.switching || clone.clip >= 0 || (!pendingQuick_ && !clone.aimingThrowable)) {
                waitingForItem = true;
                a.aim = !pendingQuick_;
                a.holdView = pendingView_.Valid();
                a.view = pendingView_;
            }
        }
        if (pendingThrows_ && !waitingForItem && now >= triggerFreeAt_) {
            shotTriggerWeapon_ = 0;
            if (pendingQuick_) { a.throwByX = true; quickXAt_ = now; meleeUntil_ = now + meleeMs; meleeFreeAt_ = meleeUntil_ + gapMs; triggerFreeAt_ = meleeFreeAt_; }
            else { triggerUntil_ = now + pressMs; triggerFreeAt_ = triggerUntil_ + gapMs; }
            --pendingThrows_;
            soloThrow_ = false;
            a.throwPressed = true;
            heldView_ = pendingView_;
            throwAimUntil_ = pendingAim_ && heldView_.Valid() ? now + 250 : 0;
            // The object leaves her hand some 300 ms after the press (2026-12-22): she looks there until then.
            throwViewUntil_ = (pendingAim_ || pendingQuick_) && heldView_.Valid() ? now + 700 : 0;
            if (cueWeapon_) drawOwed_ = true;   // the partner may have more of them
        }
        if (p.clip >= 0 && p.weapon) throwAimUntil_ = throwViewUntil_ = 0;
        if (clone.state == kStateMelee) meleeUnseen_ = false;
        const bool named = pendingSwings_ && meleeActions_[0];   // by name: no need to wait for the end of the switch
        const bool meleeReady = !p.weapon || (clone.weapon == p.weapon && (named || !clone.switching)) || now >= meleeDeadline_;
        const bool meleeAgain = meleeUnseen_ && !pendingSwings_ && now >= meleeUntil_ + meleeRetryMs;
        if (meleeAgain || (pendingSwings_ && now >= meleeFreeAt_ && meleeReady)) {
            if (meleeAgain) ++meleeTries_;
            else { meleeTries_ = 0; meleeAction_ = meleeActions_[0]; meleeActions_[0] = meleeActions_[1]; meleeActions_[1] = 0; --pendingSwings_; if (!meleeAsking_) meleeAskedAt_ = now; meleeAsking_ = false; }
            // By name twice, then X once; without a name, X twice.
            const bool byName = meleeAction_ && meleeTries_ < 2;
            if (byName) a.meleeStart = meleeAction_;
            meleeUntil_ = byName ? now : now + meleeMs; meleeFreeAt_ = now + meleeMs + gapMs;
            // clone.state 0 = not read: nothing to judge a retry by.
            meleeUnseen_ = meleeTries_ < (meleeAction_ ? 2 : 1) && clone.state && clone.state != kStateMelee;
        }
        // The throw pose must not prevent holstering the previous firearm.
        if (now < throwAimUntil_) a.aim = true;
        if (now < throwViewUntil_) { a.holdView = true; a.view = heldView_; }
        a.triggerUntil = triggerUntil_; a.meleeUntil = meleeUntil_;
        return a;
    }
    // What the game said to meleeStart. A refusal is normal while she still switches or is in the middle of the blow
    // before: ask again every 50 ms for meleeAskMs, then go on as for a blow that never showed.
    void MeleeAnswer(unsigned long long now, bool accepted) {
        meleeAsking_ = false;
        if (accepted) { meleeUnseen_ = false; return; }
        if (now - meleeAskedAt_ >= meleeAskMs || pendingSwings_ >= 2 || meleeTries_) return;
        meleeActions_[1] = meleeActions_[0]; meleeActions_[0] = meleeAction_; ++pendingSwings_;
        meleeFreeAt_ = now + 50; meleeUnseen_ = false; meleeAsking_ = true;
    }
    // An object has left her hand: what was tried has worked, and nothing more is owed for it.
    void ThrowSeen() {
        if (quickRetry_ && pendingThrows_) { pendingThrows_ = 0; quickByX = true; }   // X did work, only late
        quickXAt_ = 0; quickRetry_ = false;
    }
    int PendingShots() const { return pendingShots_; }
    bool ThrowPending() const { return pendingThrows_ != 0; }
    bool SoloThrowPending() const { return soloThrow_; }
    bool HasWireThrow(const CombatWire& p) const { return have_ && seen_.throwSeq != p.throwSeq; }
    bool RequestSoloThrow(unsigned long long now, const CombatWire& p, uint64_t item, ThrowView view) {
        if (!have_ || pendingThrows_ || HasWireThrow(p) || !item || !view.Valid()) return false;
        pendingThrows_ = 1;
        pendingQuick_ = false;
        pendingAim_ = soloThrow_ = true;
        pendingView_ = view;
        cueWeapon_ = item;
        cueDeadline_ = now + 1000;
        return true;
    }
    void CancelSoloThrow() {
        if (!soloThrow_) return;
        soloThrow_ = false;
        pendingThrows_ = 0;
        cueWeapon_ = 0;
    }
    bool IgnoreSoloWireEcho(const CombatWire& p) {
        if (!have_ || static_cast<uint8_t>(p.throwSeq - seen_.throwSeq) != 1) return false;
        seen_.throwSeq = p.throwSeq;
        return true;
    }
private:
    bool soloThrow_ = false;
    CombatWire seen_; bool have_ = false;
    int pendingShots_ = 0, pendingThrows_ = 0, pendingSwings_ = 0;
    uint64_t lastGrenade_ = 0, lastPartnerWeapon_ = 0, shotTriggerWeapon_ = 0;
    unsigned long long pendingShotDeadline_ = 0;
    bool drawOwed_ = false;
    bool pendingAim_ = false, pendingQuick_ = false, quickRetry_ = false;
    unsigned long long quickXAt_ = 0;
    uint64_t cueWeapon_ = 0, cueDeadline_ = 0;
    ThrowView pendingView_, heldView_;
    unsigned long long throwAimUntil_ = 0, throwViewUntil_ = 0;
    unsigned long long nextDrawAt_ = 0, nextClipAt_ = 0, triggerUntil_ = 0, triggerFreeAt_ = 0, meleeUntil_ = 0, meleeFreeAt_ = 0, meleeDeadline_ = 0;
    uint64_t meleeActions_[2] = {}, meleeAction_ = 0; int meleeTries_ = 0;
    unsigned long long meleeAskedAt_ = 0; bool meleeAsking_ = false;
    bool meleeUnseen_ = false;   // X pressed, her Melee state not seen yet
};

} // namespace coop
