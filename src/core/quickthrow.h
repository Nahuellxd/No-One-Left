#pragma once
#include <optional>
#include "core/throwcue.h"

namespace coop {
struct QuickThrowCue {
    uint64_t weapon = 0;
    ThrowView view{};
    const char* reason = nullptr;
};

// A release-to-arm detector for one already-scoped physical button sample.
class QuickThrowClick {
public:
    bool Update(std::optional<bool> state) {
        if (!state) { ready_ = false; return false; }
        const bool down = *state;
        if (!down) { ready_ = true; return false; }
        if (!ready_) return false;
        ready_ = false;
        return true;
    }
private:
    bool ready_ = false; // Never arm from a button held when entering the context.
};

// Q2 accepts an opt-in solo experiment, never modifies the sender/wire.
// The raw observation is a corroborating count, not authoritative ownership.
class QuickThrowTrial {
public:
    void Reset() { *this = {}; }
    unsigned long long LastClick() const { return lastClick_; }
    bool WantsClick(const CombatReading& own, uint64_t cloneWeapon) const {
        return known_ && cloneWeapon == known_ && (own.weapon == known_ || (!own.weapon && armedAt_)) &&
            own.state != kInventoryState && own.clip < 0 && !own.switching && !own.reloading &&
            !own.aiming && !own.aimingThrowable && !own.grenade;
    }

    QuickThrowCue Update(unsigned long long now, const CombatReading& own,
        uint64_t cloneWeapon, bool cloneQuiet, bool ordinary, ThrowView camera,
        const uint32_t (&raw)[3], uint32_t ownCount, std::optional<bool> leftDown) {
        uint32_t delta[3]{};
        bool reset = primed_ && ownCount < ownCount_;
        const bool counted = primed_ && ownCount != ownCount_;
        for (int i = 0; i < 3; ++i) {
            if (primed_ && raw[i] < raw_[i]) reset = true;
            if (primed_ && !reset) delta[i] = raw[i] - raw_[i];
            raw_[i] = raw[i];
        }
        const bool click = click_.Update(leftDown);
        primed_ = true;
        ownCount_ = ownCount;
        if (click) lastClick_ = now;
        const bool gearSafe = own.state != kInventoryState && own.clip < 0 && !own.switching && !own.reloading;
        const bool aiming = own.aiming || own.aimingThrowable || own.grenade;
        if (gearSafe && own.aimingThrowable && own.weapon) {
            if (known_ != own.weapon) {
                known_ = own.weapon;
                lastAim_ = now;
                armedAt_ = 0;
                return {0, {}, "learned_exact_throwable"};
            }
        }
        if (aiming) lastAim_ = now;
        if (reset || ordinary || counted || !gearSafe || aiming || !cloneQuiet || !known_ ||
            (own.weapon && own.weapon != known_) || cloneWeapon != known_ ||
            (lastAim_ && now - lastAim_ < 650)) {
            if (armedAt_) {
                armedAt_ = 0;
                return {0, {}, reset ? "counter_reset" : "candidate_cancelled"};
            }
            if (click && !aiming) return {0, {}, "click_not_eligible"};
            return {};
        }
        if (click && armedAt_) {
            armedAt_ = 0;
            return {0, {}, "second_click_cancelled_candidate"};
        }
        if (click && own.weapon == known_ && camera.Valid() && (!lastQueued_ || now - lastQueued_ >= 2500)) {
            armedAt_ = now;
            observedAt_ = 0;
            view_ = camera;
        }
        if (!armedAt_) {
            if (delta[2] == 1 && !delta[0] && !delta[1] &&
                (!lastRawNotice_ || now - lastRawNotice_ >= 1500)) {
                lastRawNotice_ = now;
                return {0, {}, "raw_launch_without_eligible_click"};
            }
            return {};
        }
        if (delta[0] || delta[1] || delta[2] > 1 || (observedAt_ && delta[2])) {
            armedAt_ = 0;
            return {0, {}, "overlap_or_unexpected_launch_count"};
        }
        const auto age = now - armedAt_;
        if (age > 800 || (!observedAt_ && age > 600)) {
            armedAt_ = 0;
            return {0, {}, "no_timely_single_launch"};
        }
        if (delta[2]) observedAt_ = now;
        if (age >= 330 && observedAt_ && now - observedAt_ >= 150) {
            armedAt_ = 0;
            lastQueued_ = now;
            return {known_, view_, "candidate_confirmed"};
        }
        return {};
    }

private:
    uint64_t known_ = 0;
    uint32_t raw_[3]{}, ownCount_ = 0;
    bool primed_ = false;
    QuickThrowClick click_{};
    ThrowView view_{};
    unsigned long long armedAt_ = 0, observedAt_ = 0, lastAim_ = 0, lastQueued_ = 0, lastClick_ = 0, lastRawNotice_ = 0;
};
} // namespace coop
