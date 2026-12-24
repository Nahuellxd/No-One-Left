// Backpack on the remote Dina with the game's own backpack start (2026-12-23).
//
// From the game's code, read in the field logs:
// - +0xAFA930(controller) is what the game runs when a player opens the bag. It works on the player who owns the
//   controller, puts "inventory-intro" (from Move) as her full-body action and hides what she holds. The
//   menu is not opened there but by the caller, the Inventory state, which is never entered on her.
// - The same three calls that place that action (clear, begin, push) place "inventory-loop" and "inventory-outro".
// - The controller's leave call ("leave-backpack") gives back what she had in her hands. The Inventory state makes it
//   when it ends, before the close plays.
// - Ours in the game (short run 15): intro 1.4 s, then the hold by itself; outro 1.4 s, then her stance.
// - The names are states of the full-body layer: that layer is what says whether she really plays them. The clip
//   natives do not know them (short run 1), so nothing here asks for a length.
// - Short run 16: all of it ran on her without a fault and never showed. In Inventory our own body does not run the update
//   of the Move state (+0xC211B0), only the part every state shares; she stayed in Move and ran it. The engine side
//   therefore leaves the Move part out for her while Showing() (fiber_hook.h, MoveHold).
// - Short run 17: she shows it. The start goes straight to the hold when the state she was in before Move is one of a few
//   (+0xAFB19F); on a body that had not done anything since it appeared it did. The opening is then placed by us.
//   Her opening gives way to the hold by itself after 1.5 s; her close does not end by itself, ours takes 1.45 s.
// Nothing assumes success: every step is confirmed on the layer, and a body that does not follow is left alone.
#pragma once
#include "bagvisual.h"
#include "combatsync.h"
#include <cstdint>

namespace coop {

constexpr uint64_t kBagIntro = CombatFnv("inventory-intro"), kBagLoop = CombatFnv("inventory-loop"), kBagOutro = CombatFnv("inventory-outro");
static_assert(kBagIntro == 0xa02bef1bd87c99f0ull && kBagLoop == 0xefa56fbec7d56a2cull && kBagOutro == 0x87818a2f9e95e5d5ull,
              "the three base-layer ids captured on 2026-12-21");
inline bool BagBase(uint64_t b) { return b == kBagIntro || b == kBagLoop || b == kBagOutro; }

class BagMotionEngine {
public:
    virtual bool Live(const CloneSlot&) = 0;     // this exact actor is still the one in slot 1
    virtual bool CanStart() = 0;                 // on her feet and free (state Move)
    virtual uint64_t Base() = 0;                 // full-body state now, 0 = not readable
    virtual bool Start() = 0;                    // the game's own start
    virtual uint64_t Queued() = 0;               // the action the start chose, 0 = not readable
    virtual bool Push(uint64_t state) = 0;       // place this state as her full-body action
    virtual bool Clear() = 0;                    // take our action off
    virtual bool Leave() = 0;                    // the end of Start: her hands as before
    virtual void Note(const char* what, uint64_t id) = 0;
    virtual ~BagMotionEngine() = default;
};

class BagMotion : public BagPlayback {
public:
    static constexpr uint64_t kConfirmMs = 800, kWaitMs = 1500, kIntroMs = 1900, kOutroMs = 1450, kGapMs = 400;
    static constexpr int kFailures = 3;   // openings that failed on this body before it is left alone for good
    explicit BagMotion(BagMotionEngine& e) : e_(e) {}
    void Now(uint64_t now) { now_ = now; }
    bool Showing() const { return step_ == Step::Intro || step_ == Step::Loop || step_ == Step::Outro; }
    bool Failed() const { return failures_ >= kFailures; }

    void Target(CloneSlot s) override {   // forget only: the old actor may be gone (bagvisual.h)
        if (s == target_) return;
        target_ = s; step_ = Step::Idle; failures_ = 0;
    }
    void Stop() override {
        if (Showing() && Mine()) {
            if (BagBase(e_.Base())) e_.Clear();
            e_.Leave();
            e_.Note("stopped", 0);
        }
        step_ = Step::Idle;
    }
    bool Replace(BagGraphPhase phase, BagStance stance) override {
        if (Failed() || !Mine()) { step_ = Step::Idle; return false; }
        if (phase == BagGraphPhase::Opening) {
            if (stance == BagStance::Prone) return false;   // other states, never seen
            Enter(Step::Waiting); retries_ = 0;
            return true;
        }
        if (phase == BagGraphPhase::Loop) {
            if (step_ != Step::Intro) return Showing();
            const bool there = e_.Base() == kBagLoop;
            Enter(Step::Loop); seen_ = there;
            if (there) { e_.Note("holds by itself", kBagLoop); return true; }
            return e_.Push(kBagLoop) || Fail("the hold was not taken", kBagLoop);
        }
        if (step_ == Step::Waiting) { step_ = Step::Idle; return false; }   // closed before it could start
        if (!Showing()) return false;
        Enter(Step::Outro);
        e_.Leave();   // first, as the Inventory state does when it ends
        return e_.Push(kBagOutro) || Fail("the close was not taken", kBagOutro);
    }
    bool IntroFinished() override {
        return step_ == Step::Intro && seen_ && (e_.Base() == kBagLoop || now_ - at_ >= kIntroMs);
    }
    // Once per tick, after BagReceiver::Poll.
    void Tick() {
        if (step_ == Step::Idle) return;
        if (!Mine()) { step_ = Step::Idle; return; }
        const uint64_t age = now_ - at_;
        if (step_ == Step::Waiting) {
            if (!e_.CanStart()) { if (age >= kWaitMs) { e_.Note("she was busy, not opened", 0); step_ = Step::Idle; } return; }
            Enter(Step::Intro);
            if (!e_.Start()) { Fail("the start failed", kBagIntro); return; }
            if (const uint64_t q = e_.Queued(); q && q != kBagIntro) {
                e_.Note("the start skipped the opening, placing it", q);
                if (!e_.Push(kBagIntro)) Fail("the opening was not taken", kBagIntro);
            }
            return;
        }
        const uint64_t base = e_.Base();
        if (!base) return;   // not readable this instant
        if (step_ == Step::Outro) {
            if (base == kBagOutro && !seen_) { seen_ = true; e_.Note("closing", base); }
            if (seen_ ? base != kBagOutro : age >= kConfirmMs) End(seen_ ? "closed" : "closed without its movement", base);
            else if (age >= kOutroMs) { e_.Clear(); End("the close did not end by itself, taken off", base); }
            return;
        }
        // A blow, a fall or a throw took her: that wins, and her bag goes back.
        if (!e_.CanStart()) { e_.Leave(); End("something else took her", base); return; }
        if (BagBase(base)) { if (!seen_) { seen_ = true; e_.Note("showing", base); } return; }
        if (!seen_ ? age < kConfirmMs : age < kGapMs) return;
        // Her own standing action came back over it.
        if (++retries_ > 3) { Fail("she does not keep it", base); return; }
        e_.Note(seen_ ? "lost it, again" : "never showed, placing the hold", base);
        Enter(Step::Loop);
        if (!e_.Push(kBagLoop)) Fail("the hold was not taken", kBagLoop);
    }

private:
    enum class Step { Idle, Waiting, Intro, Loop, Outro };
    bool Mine() { return target_.Live() && e_.Live(target_); }
    void Enter(Step s) { step_ = s; at_ = now_; seen_ = false; }
    void End(const char* why, uint64_t id) { e_.Note(why, id); step_ = Step::Idle; }
    bool Fail(const char* why, uint64_t id) {   // this opening; the next one tries again
        e_.Note(why, id);
        if (BagBase(e_.Base())) e_.Clear();
        e_.Leave();
        ++failures_; step_ = Step::Idle;
        return false;
    }
    BagMotionEngine& e_;
    CloneSlot target_{};
    Step step_ = Step::Idle;
    uint64_t now_ = 0, at_ = 0;
    int retries_ = 0, failures_ = 0;
    bool seen_ = false;
};

} // namespace coop
