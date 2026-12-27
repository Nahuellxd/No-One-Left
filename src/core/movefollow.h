// A jump over something, or a ladder, after the partner (2026-12-26). Until now the clone pressed the button once, at the
// moment the partner did, wherever she was: a metre short of the fence, or 26 ms after a teleport at the foot of a ladder
// (log of 2026-12-25 16:10:18). Of 13 jumps she did 7, of 2 ladders up none. Now she goes to where the partner began,
// presses there, and again if nothing came of it. On a ladder she climbs to the partner's height by herself: their stick
// already leads somewhere else by then, and she hung there halfway (16:10:36).
// The button never put her on a ladder (0 of 10 presses on the spot, 2026-12-26 16:40:41 and 16:41:51), so there the game's own
// order is asked for first. And while the partner goes down she is not sent back up for having started sooner (16:42:07).
// A rope up a wall is the ladder's way too (log de3c81ce, 2026-12-26 23:26:49: nothing was asked of her, she stood below and was
// teleported 3.3 and 4.9 m up). A jump at it puts her on (both times in log bb0ddbe2),
// the button is the other way. Two on one rope and its physics go wild (user, 2026-12-27), so she waits below, or above, until
// the partner is off it, and then goes to where they left it.
// On a rope the stick works the other way round than on a ladder, seen from her heading (log 90851d0a: towards the wall she came
// down and off, 00:07:35; away from it she went back up over the edge, 00:07:14). Should she end at the wrong end all the same,
// it is turned round and she takes the rope once more.
// She jumps at it from in front of where the partner hung, not from where they stood: both times it failed they had taken it from
// between it and the wall (0.46 m past it), so she had it at her back and jumped at the wall (logs 90851d0a, cb06cebe).
// Ledges, dodges and letting go stay with TraversalCopy. Game-free, unit-tested (tests/movefollow_test.cpp).
#pragma once
#include "core/protocol.h"
#include "core/traversal.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace coop {

// Where the game looks for a ladder: not at the feet but some way above and ahead of them (its own code, read 2026-12-26).
inline Vec3 LadderPoint(const Vec3& feet, float yaw, float up, float ahead) { return {feet.x + std::sin(yaw) * ahead, feet.y + up, feet.z + std::cos(yaw) * ahead}; }

class MoveFollow {
public:
    enum class Say : uint8_t { None, Began, Done, GaveUp };
    struct Out {
        bool on = false;              // the stick is ours, and nothing else moves her
        float x = 0, z = 0;           // world stick
        uint64_t press = 0;           // button held now
        int ask = 0;                  // the game's order to take the ladder: 1 from where the partner took it, 2 where they are on it now
        bool rope = false;            // about a rope, and getting on: her place is not to be mended meanwhile
        bool place = false;           // put her on Spot() facing Yaw()
        Say say = Say::None;
    };
    unsigned walkMs = 450, settleMs = 250, pressMs = 130, againMs = 480, giveUpMs = 3200;
    unsigned ropeMs = 5000; float ropeOffM = 0.25f; int tries = 5, asks = 10; unsigned askMs = 250;
    float ladderM = 0.7f, reachM = 0.3f, farM = 1.2f, runM = 0.9f;

    static bool Mine(uint64_t state) { return state == tstate::Jump || Climbs(state); }
    static bool Climbs(uint64_t state) { return state == tstate::Ladder || state == tstate::Rope; }
    // Each packet.
    void Partner(uint64_t now, uint64_t state, const Vec3& pos, float yaw) {
        if (Climbs(state)) {
            if (prev_ != state) { rung_ = turn_ = pos; way1_ = 0; }
            if (std::fabs(pos.y - turn_.y) > 0.2f) { way1_ = pos.y > turn_.y ? 1.f : -1.f; turn_ = pos; }
        }
        if (prev_ == tstate::Rope && state != tstate::Rope) leaving_ = true;
        if (leaving_ && Ground(state)) { leaving_ = false; ropeEnd_ = pos.y; }
        height_ = pos.y; partner_ = state;
        if (Climbs(state)) { if (prev_ != state) { rungYaw_ = yaw; since_ = now; } on_ = pos; onYaw_ = yaw; }
        if (Mine(state) && prev_ && state != prev_ && !way_.empty()) {
            kind_ = state; at_ = now; fresh_ = true; again_ = 0; placed_ = false; presses_ = 0; pressAt_ = readyAt_ = 0; yaw_ = yaw;
            spot_ = take_ = way_.back().pos;
            if (state == tstate::Jump) {
                // The run-up: ground the partner has just been on, so never inside something.
                for (size_t i = way_.size(); i-- > 0;) { spot_ = way_[i].pos; if (Flat(spot_, take_) >= runM || now - way_[i].at > 900) break; }
                const float d = Flat(spot_, take_);
                if (d > 0.25f) yaw_ = std::atan2(take_.x - spot_.x, take_.z - spot_.z);
            }
        }
        if (state == tstate::Rope && kind_ == tstate::Rope && at_ && pos.y > take_.y + 0.5f && pos.y < take_.y + 1.5f) {
            take_.x = pos.x - std::sin(yaw) * ropeOffM; take_.z = pos.z - std::cos(yaw) * ropeOffM; spot_ = take_; yaw_ = yaw;
        }
        if (Ground(state)) { way_.push_back({now, pos}); while (way_.size() > 200 || now - way_.front().at > 1500) way_.pop_front(); }
        prev_ = state;
    }
    // Each tick on her PC.
    Out Update(uint64_t now, uint64_t her, const Vec3& pos, float herYaw) {
        Out o;
        if (her == tstate::Rope) { onRope_ = true; ropeSeen_ = now; }
        else if (onRope_ && Ground(her)) {   // off it, and standing
            onRope_ = false;
            if (!at_ && ropeEnd_ > -1e8f && now - ropeSeen_ < 4000 && std::fabs(ropeEnd_ - pos.y) > 1.f && std::fabs(take_.y - pos.y) < 1.f && kind_ == tstate::Rope && partner_ != tstate::Rope && again_ < 2) {
                ++again_; ropeWay_ = -ropeWay_; at_ = now; presses_ = 0; pressAt_ = readyAt_ = 0; placed_ = wait_ = false; fresh_ = true;
            }
        }
        if (!Climbs(her)) onAt_ = 0;
        else {   // up or down to where the partner is, and off at that end
            if (!onAt_) { onAt_ = now; first_ = !at_; movedAt_ = now; movedY_ = pos.y; }
            if (at_) { at_ = 0; o.say = Say::Done; }
            const bool rope = her == tstate::Rope, over = rope && !leaving_ && partner_ != tstate::Rope;   // to where they left it, wherever they are now
            const float up = (over && ropeEnd_ > -1e8f ? ropeEnd_ : height_) - pos.y;
            if (std::fabs(up) > 0.15f) climb_ = up > 0 ? 1.f : -1.f;
            const bool level = std::fabs(up) <= 0.15f && Climbs(partner_);
            o.on = true;
            // She is ahead of them: wait. Before they are on it too, for a moment at most.
            const bool ahead = Climbs(partner_) ? (!way1_ || way1_ != climb_) && std::fabs(up) < 1.8f : first_ && now - onAt_ < 2000;
            if (Climbs(partner_)) first_ = false;
            // At the foot of a rope and still holding on, while the partner stands there: let go.
            if (std::fabs(pos.y - movedY_) > 0.05f) { movedY_ = pos.y; movedAt_ = now; }
            o.rope = rope && now - movedAt_ < 4000;
            if (rope && Ground(partner_) && !ahead && std::fabs(up) < 0.6f && climb_ < 0 && now - movedAt_ > 700) { if (now - movedAt_ < 850) o.press = 0x80; else if (now - movedAt_ > 1500) movedAt_ = now; }
            if (!level && !ahead) { const float way = climb_ * (rope ? ropeWay_ : 1.f); o.x = way * std::sin(herYaw); o.z = way * std::cos(herYaw); }
            return o;
        }
        if (!at_) return o;
        if (fresh_) { fresh_ = false; o.say = Say::Began; }
        if (kind_ == tstate::Rope && !presses_ && !placed_ && (partner_ == tstate::Rope || leaving_) && now - at_ < 60000) {   // one at a time
            o.on = o.rope = true; wait_ = true;
            if (const float d = Flat(pos, take_); d > ladderM + 0.6f && now - at_ < 4000) { o.x = (take_.x - pos.x) / d; o.z = (take_.z - pos.z) / d; }
            return o;
        }
        if (wait_) { wait_ = false; at_ = now; if (kind_ == tstate::Rope && std::fabs(ropeEnd_ - pos.y) < 1.f) { at_ = 0; return o; } }   // back down again: nothing to climb
        const bool jump = kind_ == tstate::Jump, rope = kind_ == tstate::Rope;
        if (jump && (her == tstate::Jump || her == tstate::Fall || her == tstate::Edge)) { at_ = 0; o.say = Say::Done; return o; }
        if (now - at_ > (rope ? ropeMs : giveUpMs) || (presses_ >= (jump ? tries : asks) && now - pressAt_ > againMs)) { at_ = 0; o.say = Say::GaveUp; return o; }
        o.on = true; o.rope = rope;
        const float dx = std::sin(yaw_), dz = std::cos(yaw_), off = Flat(pos, take_);
        const float along = (pos.x - take_.x) * dx + (pos.z - take_.z) * dz;   // before the spot is negative
        const float side = std::fabs((pos.x - take_.x) * dz - (pos.z - take_.z) * dx);
        const bool there = off <= (jump || rope ? reachM : ladderM) || (jump && along > -reachM && along < farM && side < 0.6f);
        // She walks. Not in time, on another level, or tried twice for nothing: put there, once.
        const bool wrong = std::fabs(pos.y - take_.y) > 1.f || off > farM;
        if (!placed_ && ((now - at_ > walkMs && !there) || (wrong && now - at_ > walkMs / 3) || ((jump || rope) && presses_ >= 2 && now - pressAt_ > againMs))) {
            placed_ = true; readyAt_ = now + settleMs; o.place = true; return o;
        }
        if (now < readyAt_) return o;   // the game puts her through another state for a moment
        if (jump) { o.x = dx; o.z = dz; }
        if (!there) {
            if (!jump || along < -reachM) { const float d = std::max(off, 0.01f); o.x = (take_.x - pos.x) / d; o.z = (take_.z - pos.z) / d; }
            // Run up against it without getting there: from here, then.
            if (!placed_ || now - readyAt_ < 700) return o;
        }
        if (rope) {
            if (presses_ && now - pressAt_ < pressMs) { o.press = presses_ % 2 ? 0x20 : 0x10; return o; }
            if (!presses_ || now - pressAt_ >= againMs) { ++presses_; pressAt_ = now; o.press = presses_ % 2 ? 0x20 : 0x10; }
            return o;
        }
        if (!jump) {
            // The order from the foot, at once; the button, which takes it from the top; then onto it where the partner is.
            if (presses_ == 2 && now - pressAt_ < pressMs) o.press = Button();
            else if (!presses_ || now - pressAt_ >= askMs) {
                const bool climbing = Climbs(partner_);
                if (presses_ >= 2 && climbing && !way1_ && now - since_ < 1000) return o;   // they are still stepping onto it
                ++presses_; pressAt_ = now;
                if (presses_ == 2) o.press = Button(); else o.ask = presses_ > 2 && climbing ? 2 : 1;
            }
            return o;
        }
        if (presses_ && now - pressAt_ < pressMs) { o.press = Button(); return o; }
        if (!presses_ || now - pressAt_ >= againMs) { ++presses_; pressAt_ = now; o.press = Button(); }
        return o;
    }
    const Vec3& Spot() const { return spot_; }
    float Yaw() const { return yaw_; }
    const Vec3& Rung(int ask) const { return ask == 2 ? on_ : rung_; }   // the partner on the ladder: as they took it, or now
    float RungYaw(int ask) const { return ask == 2 ? onYaw_ : rungYaw_; }
    int Presses() const { return presses_; }
    const char* Name() const { return kind_ == tstate::Jump ? "jump" : Rope() ? "rope" : "ladder"; }
    int Again() const { return again_; }
    bool Rope() const { return kind_ == tstate::Rope; }
    void Reset() { at_ = 0; wait_ = leaving_ = onRope_ = false; prev_ = 0; way_.clear(); }

private:
    struct Step { uint64_t at; Vec3 pos; };
    static float Flat(const Vec3& a, const Vec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }
    static bool Ground(uint64_t s) { return s && !FindTraversal(s) && s != tstate::Fall; }
    uint64_t Button() const { return kind_ == tstate::Jump ? 0x20 : 0x10; }
    std::deque<Step> way_;
    uint64_t kind_ = 0, prev_ = 0, partner_ = 0, at_ = 0, pressAt_ = 0, readyAt_ = 0;
    int presses_ = 0; bool fresh_ = false, placed_ = false;
    uint64_t onAt_ = 0, movedAt_ = 0; float movedY_ = 0, ropeEnd_ = -1e9f; bool leaving_ = false, wait_ = false, onRope_ = false; float ropeWay_ = -1.f; int again_ = 0; uint64_t ropeSeen_ = 0; bool first_ = false;
    Vec3 spot_, take_, rung_, turn_; float way1_ = 0; Vec3 on_; float onYaw_ = 0, rungYaw_ = 0; uint64_t since_ = 0; float yaw_ = 0, height_ = 0, climb_ = 1.f;
};

} // namespace coop
