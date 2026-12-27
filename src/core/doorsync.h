// Doors (2026-12-23). The game puts a player who opens a door in the state "Door" (seen in the client's v4 log,
// 17:03:41.5-42.2, id = FNV-1a of "Door"), and that state already travels in PlayerState. So when the partner enters it,
// the clone stands where they stood, faces the door and presses the interact button (Y): the game opens this PC's own
// door with her own animation. Nothing is written to the door itself.
// 2026-12-25: the button never did anything for her. The game keeps one single "best interactable", our own player's
// (get-best-nearby-interactable answers one global), so hers is asked for by name: interact-with <door> <who>.
// Game-free, unit-tested (tests/follow_test.cpp).
#pragma once
#include <cmath>
#include <cstdint>
#include "protocol.h"

namespace coop {

constexpr uint64_t kStateDoor = 0x037CF773608CE6C9ull;

class DoorFollow {
public:
    struct Out {
        bool busy = false;        // she is at a door: no stick, no nudging
        bool press = false;       // hold the interact button now
        bool place = false;       // put her on Spot(), once
        int ask = 0;              // the try that begins now: 1 interact-with, 2 request-interact, more: the button alone
        enum class Say : uint8_t { None, Asked, Opened, GaveUp } say = Say::None;
    };
    unsigned pressMs = 130, retryMs = 900, walkMs = 500, giveUpMs = 6000;
    float nearMetres = 0.35f;
    int maxPresses = 5;

    // Each packet.
    void Partner(uint64_t now, uint64_t state, const Vec3& pos, float yaw) {
        if (state == kStateDoor && prev_ != kStateDoor && prev_) { at_ = now; spot_ = pos; yaw_ = yaw; presses_ = 0; pressAt_ = 0; placed_ = 0; fresh_ = true; }
        prev_ = state;
    }
    // Each tick on her PC.
    Out Update(uint64_t now, uint64_t herState, const Vec3& her) {
        Out o;
        if (!at_) return o;
        if (fresh_) { fresh_ = false; o.say = Out::Say::Asked; }
        if (herState == kStateDoor) { o.say = Out::Say::Opened; at_ = 0; return o; }   // from here on the door's own animation has her
        if (now - at_ > giveUpMs || (presses_ >= maxPresses && now - pressAt_ > retryMs)) { o.say = Out::Say::GaveUp; at_ = 0; return o; }
        o.busy = true;
        const float off = std::hypot(spot_.x - her.x, spot_.z - her.z);
        // Walk there first; exactly there and facing it when she cannot, and once more after two presses that did nothing.
        if ((!placed_ && (off > nearMetres ? now - at_ > walkMs : presses_ >= 2 && now - pressAt_ > pressMs)) || (placed_ == 1 && presses_ >= 3 && now - pressAt_ > pressMs)) {
            ++placed_; readyAt_ = now + 120; o.place = true; return o;
        }
        if (off > nearMetres && !placed_) { o.busy = false; return o; }
        if (now < readyAt_) return o;
        if (presses_ && now - pressAt_ < pressMs) { o.press = presses_ > 2; return o; }
        if (!presses_ || now - pressAt_ >= retryMs) { pressAt_ = now; o.ask = ++presses_; o.press = o.ask > 2; }
        return o;
    }
    const Vec3& Spot() const { return spot_; }
    float Yaw() const { return yaw_; }
    int Presses() const { return presses_; }
    void Reset() { at_ = 0; prev_ = 0; fresh_ = false; }
private:
    uint64_t at_ = 0, prev_ = 0, pressAt_ = 0, readyAt_ = 0; int presses_ = 0, placed_ = 0; bool fresh_ = false;
    Vec3 spot_; float yaw_ = 0;
};

} // namespace coop
