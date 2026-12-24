// Reconstructed from patches 02/03 contract (original private file unavailable).
// Playback remains disabled in GameBridge until clip, Dina compatibility, and
// isolated stop of that exact playback are proven in Historia.
#pragma once
#include "baggraph.h"
#include "clonecontext.h"
#include "throwcue.h"
#include <cstdint>

namespace coop {

enum class BagStance : uint8_t { Standing = 0, Crouched = 1, Prone = 2, Unknown = 3 };

inline BagStance DecodeBagStance(uint8_t s) {
    return s <= 2 ? static_cast<BagStance>(s) : BagStance::Unknown;
}

class BagPlayback {
public:
    virtual void Stop() = 0;
    virtual bool Replace(BagGraphPhase, BagStance) = 0;
    virtual bool IntroFinished() = 0;
    // Changing actor identity must forget the retired ownership record without
    // touching it or its replacement. A live backend must still validate the
    // current actor and exact clip at every engine commit.
    virtual void Target(CloneSlot) = 0;
    virtual ~BagPlayback() = default;
};

class BagVisual {
public:
    void Bind(uint64_t epoch, BagPlayback& b) {
        if (epoch_ && active_) {
            b.Stop();
            active_ = false;
            phase_ = BagGraphPhase::Closing;
            inInventory_ = false;
        }
        epoch_ = epoch;
        sawClosed_ = false; // never treat an already-open state after bind/rebind as an opening edge
        if (!epoch_) {
            active_ = false;
            inInventory_ = false;
            phase_ = BagGraphPhase::Closing;
        }
    }

    void Update(uint64_t state, BagStance stance, BagPlayback& b) {
        if (!epoch_ || state == 0) return; // protocol: zero is unknown, not closed
        const bool inventory = (state == kInventoryState);
        if (!sawClosed_) {
            if (!inventory) sawClosed_ = true;
            return;
        }
        if (inventory) {
            if (!inInventory_) {
                inInventory_ = true;
                // Consume an unknown opening; a later posture cannot revive the edge.
                // A previously owned close may still be playing on this same target.
                if (stance == BagStance::Unknown) {
                    if (active_) b.Stop();
                    active_ = false;
                    phase_ = BagGraphPhase::Closing;
                    cycleStance_ = BagStance::Unknown;
                    return;
                }
                phase_ = BagGraphPhase::Opening;
                cycleStance_ = stance;
                active_ = b.Replace(BagGraphPhase::Opening, cycleStance_);
            }
            return;
        }
        if (inInventory_) {
            inInventory_ = false;
            if (active_) {
                phase_ = BagGraphPhase::Closing;
                active_ = b.Replace(BagGraphPhase::Closing, cycleStance_);
            }
        }
    }

    // Completion is local to this playback, not another network edge. Poll it
    // once per game tick after newer close/rebind information has been drained.
    void Advance(BagPlayback& b) {
        if (epoch_ && inInventory_ && active_ && phase_ == BagGraphPhase::Opening && b.IntroFinished()) {
            phase_ = BagGraphPhase::Loop;
            active_ = b.Replace(BagGraphPhase::Loop, cycleStance_);
        }
    }

    uint64_t epoch() const { return epoch_; }
    bool active() const { return active_; }

private:
    uint64_t epoch_ = 0;
    BagStance cycleStance_ = BagStance::Unknown;
    bool sawClosed_ = false;
    bool inInventory_ = false;
    bool active_ = false;
    BagGraphPhase phase_ = BagGraphPhase::Closing;
};

} // namespace coop
