// Reconstructed from public TLOU-COOP base + patch 03 contract.
// Tracks local Inventory state-machine phases (NOT clip names or asset IDs).
#pragma once
#include "throwcue.h"
#include <cstdint>
#include <optional>

namespace coop {

enum class BagGraphPhase { Opening, Loop, Closing };

class BagGraphProbe {
public:
    void Reset() {
        inInventory_ = false;
        inLoop_ = false;
        leaving_ = false;
        openBase_ = 0;
        leaveAt_ = 0;
    }

    // state: PlayerStateOf(proc); base: AnimStateOf(proc) (0 = unavailable or zero).
    // No magic base-state hashes are assumed here: Opening fires on Inventory entry;
    // Loop fires only when a different non-zero base state appears while still open;
    // Closing fires on exit from Inventory (once per cycle).
    std::optional<BagGraphPhase> Observe(uint64_t now, uint64_t state, uint64_t base) {
        const bool inventory = (state == kInventoryState);
        if (inventory) {
            if (!inInventory_) {
                inInventory_ = true;
                inLoop_ = false;
                leaving_ = false;
                openBase_ = base;
                return BagGraphPhase::Opening;
            }
            if (!inLoop_) {
                if (openBase_ && base && base != openBase_) {
                    inLoop_ = true;
                    return BagGraphPhase::Loop;
                }
                if (!openBase_ && base) openBase_ = base;
                return BagGraphPhase::Opening;
            }
            return BagGraphPhase::Loop;
        }
        if (inInventory_) {
            inInventory_ = false;
            inLoop_ = false;
            leaving_ = true;
            leaveAt_ = now;
            openBase_ = 0;
            return BagGraphPhase::Closing;
        }
        if (leaving_) {
            if (now >= leaveAt_ && now - leaveAt_ >= 700) leaving_ = false;
            return std::nullopt;
        }
        return std::nullopt;
    }

private:
    bool inInventory_ = false;
    bool inLoop_ = false;
    bool leaving_ = false;
    uint64_t openBase_ = 0;
    uint64_t leaveAt_ = 0;
};

} // namespace coop
