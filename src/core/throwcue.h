#pragma once
#include "core/combatsync.h"

namespace coop {
constexpr uint64_t kInventoryState = CombatFnv("Inventory");
// Layer 1 in the Watchtower mirror trace. Never infer a throw from aim ending alone.
inline bool ReleaseGesture(uint64_t g) {
    return g == 0x9f9110dcbdc3183dull || g == 0xf290644379a2a05eull;
}

struct ThrowCue {
    uint64_t aimedAt = 0, weapon = 0, previous = 0, lastEvent = 0, inferredAt = 0, holdUntil = 0;
    ThrowView view{};
    bool inferred = false;
    // The item last seen in the hand: when a quick throw is counted the hand is already empty.
    uint64_t inHand = 0, inHandAt = 0;
    bool awaiting = false;   // told by the gesture, the engine's own count of the same throw still to come
    bool quick = false;      // the throw being held up on the wire was made without aiming
    bool Update(uint64_t now, const CombatReading& r, uint64_t gesture, ThrowView camera,
                CombatWire& wire, bool counted, uint8_t prior) {
        inferred = false;
        bool edge = gesture != previous && ReleaseGesture(gesture);
        previous = gesture;
        if (r.weapon && r.clip < 0 && !r.switching && r.state != kInventoryState) { inHand = r.weapon; inHandAt = now; }
        if (counted && inferredAt && now - inferredAt < (awaiting ? 1500u : 500u)) {
            wire.throwSeq = prior; // late engine confirmation, even after changing weapons
            counted = awaiting = false;
        }
        if (r.state == kInventoryState || r.clip >= 0 || (r.weapon && r.weapon != weapon)) {
            aimedAt = holdUntil = 0;
        }
        if (r.state == kInventoryState) {
            // Don't equip the next item while the owner is still in the inventory.
            wire.weapon = wire.grenade = 0;
            wire.clip = -1;
            wire.flags = 0;
            return counted;
        }
        if ((!inferredAt || now - inferredAt >= 500) && r.aimingThrowable && r.weapon && r.clip < 0 && camera.Valid()) {
            aimedAt = now;
            weapon = r.weapon;
            view = camera;
        }
        // One standing release appeared 715 ms after aim ended, still holding the same item.
        bool recent = aimedAt && now - aimedAt <= (r.weapon == weapon ? 900u : 400u);
        if (counted && !recent && !r.grenade && r.state != kInventoryState) {
            // Thrown without aiming. Nothing in our hand, or a throw of ours a moment ago: it is not ours (her copy
            // taken for ours would come back to her, and so on).
            if (!inHand || now - inHandAt > 600 || r.clip >= 0 || (lastEvent && now - lastEvent < 1200)) {
                wire.throwSeq = prior;
                counted = false;
            } else {
                weapon = inHand;
                view = camera;
                quick = true;
                inHand = 0;
                holdUntil = now + 1400;
            }
        } else if (counted && recent && r.clip < 0) {   // aimed, and the gesture was not seen
            quick = false;
            aimedAt = 0;
            holdUntil = now + 1400;
        }
        if (counted) lastEvent = now;
        if (!counted && edge && recent && !r.reloading && (!lastEvent || now - lastEvent >= 600)) {
            ++wire.throwSeq;
            inferred = true;
            inferredAt = now;
            awaiting = true;
            quick = false;
            aimedAt = 0;
            lastEvent = now;
            holdUntil = now + 1400;
        }
        if (now < holdUntil) {
            wire.weapon = weapon;
            wire.flags |= quick ? kCombatQuickThrow : kCombatAimThrow | kCombatReleaseCue;
        }
        return counted || inferred;
    }
};
}
