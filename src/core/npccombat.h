// What the other player's weapon does, shown by the stand-in NPC (Dina) on this PC (2026-12-13). Works with
// script natives that exist on the 1.6 exe and were confirmed in play: npc-request-firearm (draws a gun),
// npc-request-melee-weapon (draws the melee weapon), npc-reload-weapon (reloads). Fed with the CombatWire each
// PlayerState carries (core/combatsync.h); game-free so it can be unit-tested.
//   - what is in the partner's hand: a weapon with a clip is a firearm, one without is a melee weapon
//     (in the logs: rifle 1/4 and pistol 4/9 against -1 for the melee weapon). The kind must be seen kStable
//     updates in a row, since the clip reads -1 for a moment while they switch;
//   - holstering (weapon 0) does nothing: the NPC keeps what she has;
//   - a reload counts when the counter goes up; the first state only sets the baseline.
#pragma once
#include <cstdint>
#include "core/combatsync.h"

namespace coop {

struct NpcCombatActions { bool drawFirearm = false, drawMelee = false, reload = false, swing = false; };

class NpcCombatMirror {
public:
    static constexpr int kStable = 3;
    NpcCombatActions Update(const CombatWire& w) {
        NpcCombatActions a;
        const int kind = w.weapon == 0 ? 0 : (w.clip >= 0 ? 1 : 2);   // 0 none, 1 firearm, 2 melee
        if (!seen_) {
            seen_ = true;
            weapon_ = pendW_ = w.weapon; kind_ = pendK_ = kind; pendN_ = kStable;
            reloadSeq_ = w.reloadSeq; meleeSeq_ = w.meleeSeq;
            return a;
        }
        if (w.weapon == pendW_ && kind == pendK_) { if (pendN_ < kStable) ++pendN_; }
        else { pendW_ = w.weapon; pendK_ = kind; pendN_ = 1; }
        if (pendN_ >= kStable && (pendW_ != weapon_ || pendK_ != kind_)) {
            weapon_ = pendW_; kind_ = pendK_;
            if (kind_ == 1) a.drawFirearm = true;
            else if (kind_ == 2) a.drawMelee = true;
        }
        const uint8_t dr = static_cast<uint8_t>(w.reloadSeq - reloadSeq_);
        reloadSeq_ = w.reloadSeq;
        if (dr != 0 && dr <= 8) a.reload = true;       // a bigger jump is a restart of their game: resync only
        const uint8_t dm = static_cast<uint8_t>(w.meleeSeq - meleeSeq_);
        meleeSeq_ = w.meleeSeq;
        if (dm != 0 && dm <= 8) a.swing = true;
        return a;
    }
private:
    bool seen_ = false;
    uint64_t weapon_ = 0, pendW_ = 0;
    int kind_ = 0, pendK_ = 0, pendN_ = 0;
    uint8_t reloadSeq_ = 0, meleeSeq_ = 0;
};

}  // namespace coop
