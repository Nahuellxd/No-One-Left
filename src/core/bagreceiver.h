// Reconstructed with 02-dina-identity-mod.patch semantics integrated directly.
// A bare pointer is never sufficient to select or stop an actor.
#pragma once
#include "bagvisual.h"
#include "clonecontext.h"
#include "protocol.h"
#include <array>
#include <cstdint>
#include <mutex>

namespace coop {

class BagReceiver {
    std::mutex mu_;
    uint64_t epoch_ = 1, applied_ = 0, lastAt_ = 0;
    CloneSlot target_{}; // game-fiber owned; a pointer by itself is not identity
    struct Sample {
        uint64_t state;
        uint8_t stance;
    };
    std::array<Sample, 32> queue_{};
    size_t count_ = 0;
    bool enabled_ = true;
    BagVisual visual_{};

    void clear() {
        count_ = 0;
        lastAt_ = 0;
        ++epoch_;
    }

public:
    void Enable(bool on) {
        std::lock_guard lock(mu_);
        if (enabled_ == on) return;
        enabled_ = on;
        clear();
    }

    void Reset() {
        std::lock_guard lock(mu_);
        clear();
    }

    void Push(uint64_t state, uint8_t stance, uint64_t now) {
        std::lock_guard lock(mu_);
        if (!enabled_ || state == 0) return; // missing state must not arm an edge or postpone timeout
        if (count_ == queue_.size()) clear();
        lastAt_ = now;
        queue_[count_++] = {state, stance};
    }

    // A bare address is never sufficient to select an actor. The runtime
    // supplies the identity validated during its current game-fiber tick.
    void Poll(uintptr_t, uint64_t now, BagPlayback& b) {
        Poll(CloneSlot{}, now, b);
    }

    void Poll(CloneSlot observed, uint64_t now, BagPlayback& b) {
        if (!observed.Live()) observed = {};
        CloneSlot clone{};
        std::array<Sample, 32> batch{};
        size_t n = 0;
        uint64_t epoch;
        {
            std::lock_guard lock(mu_);
            if (enabled_) clone = observed;
            if (target_ != clone || (lastAt_ && now > lastAt_ && now - lastAt_ > 1000)) clear();
            epoch = epoch_;
            if (clone.Live()) {
                batch = queue_;
                n = count_;
            }
            count_ = 0;
        }
        if (epoch != applied_) {
            // If the old actor is gone or replaced, cancel bookkeeping only:
            // Stop is an effect on an actor and is not safe across this boundary.
            if (target_.Live() && target_ != observed) visual_ = {};
            else visual_.Bind(0, b);
            target_ = clone;
            applied_ = epoch;
            b.Target(clone);
            if (clone.Live()) visual_.Bind(epoch, b);
        }
        for (size_t i = 0; i < n; ++i)
            visual_.Update(batch[i].state, DecodeBagStance(batch[i].stance), b);
        visual_.Advance(b);
    }
};

} // namespace coop
