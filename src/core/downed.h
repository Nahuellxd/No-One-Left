// Knocked down instead of dead, and the partner picks you up. The rules come from Twelve Weeks by Kellie -
// https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), tools/ext/t2r-ext.c "downed + revive": a blow that would kill
// leaves you lying with a small pool of health, you crawl and bleed out, a hit while down shortens that time, and a team mate
// next to you who holds the interact key for 5 s puts you back up with 40. Changed for a story with two players: 30 s instead
// of 15, the pool is 100 (enemies here hit harder), and with the partner down as well there is nobody left, so the blow kills.
// Each PC decides about its own body only and says over and over how it is (DownWire), so a lost packet changes nothing.
// Game-free (tests/downed_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "core/combatsync.h"
#include "core/meleepair.h"
#include "core/protocol.h"

namespace coop {

constexpr float kReviveRange = 2.1213f, kReviveKeep = 3.f;   // to begin, to go on (3-D)
constexpr float kReviveS = 5.f, kBleedS = 30.f, kDownPool = 100.f;
constexpr int kDownHealth = 50, kReviveHealth = 40;
// Hits that cost nothing: the rest of the blows that knocked us down, and those that wait for whoever has just been put on its feet.
constexpr uint64_t kDownMercyMs = 900, kUpMercyMs = 2000, kBoundMs = 4000;

// What our own body is in, as the game calls it.
constexpr uint64_t kStateDeath = CombatFnv("Death"), kStateHit = CombatFnv("HitReaction"), kStateProne = CombatFnv("Prone");
// In a move with somebody else, or one we do not know: it is not laid down out of that, and its keys stay (to get free of a grab they are needed).
constexpr bool Bound(uint64_t s) {
    return s && s != kStateMove && s != kStateGunMove && s != kStateBowMove && s != kStateGrenadeMove && s != kStateHit && s != kStateProne && s != kStateDeath && s != kStateJump &&
           s != 0x1999418517F28100ull /* Fall */ && s != 0x9565553D163FC92Aull && s != 0xDC08B4AA178A64D9ull;   // the last two: seen on every walk (logs since v8.30)
}

struct DownWire {
    enum : uint8_t { Up = 0, Down = 1, Dead = 2 };
    uint8_t state = Up;
    uint8_t epoch = 0;      // counts the sender's downs; 0 = none yet
    uint8_t left = 0;       // seconds until it bleeds out
    uint8_t helping = 0;    // the sender is picking us up right now
    uint8_t progress = 0;   // of that, in percent
    uint8_t raised = 0;     // the last down of ours (its epoch) the sender finished picking up
};
inline void Write(Writer& w, const DownWire& d) { w.u8(d.state); w.u8(d.epoch); w.u8(d.left); w.u8(d.helping); w.u8(d.progress); w.u8(d.raised); }
inline bool Read(Reader& r, DownWire& d) {
    d.state = r.u8(); d.epoch = r.u8(); d.left = r.u8(); d.helping = r.u8(); d.progress = r.u8(); d.raised = r.u8();
    return r.ok() && d.state <= DownWire::Dead && d.helping <= 1 && d.progress <= 100;
}

struct DownIn {
    uint64_t now = 0;
    bool usable = false;               // playing: no pause, load or cutscene
    float health = -1;                 // our own, < 0 = not known
    bool falling = false;              // far down a drop: that one still kills
    bool dying = false;                // the game is in its own death already (state Death)
    bool bound = false;                // Bound()
    std::optional<DownWire> partner;   // heard lately
    bool partnerNear = false;          // its body is here (a fresh place)
    float distance = 1e9f;             // to it
    bool held = false;                 // the interact key
};

struct DownOut {
    bool guard = false;       // a blow leaves us with 1
    bool down = false;        // lying: only camera and crawling
    bool helping = false;     // picking the partner up: only camera and the key
    bool reach = false;       // the partner lies within reach: the key is ours
    bool standing = false;    // getting up
    bool die = false;         // bled out: the game's own death
    int health = 0;           // > 0: set it to this
    std::wstring text; float progress = -1;   // prompt line
    std::string log;
};

class Downed {
public:
    DownWire Wire() const { return wire_; }
    bool IsDown() const { return wire_.state == DownWire::Down; }
    bool Busy() const { return wire_.state != DownWire::Up || help_ > 0; }
    // Restart, load, no more partner. What the partner was told about its own down stays true.
    void Reset() { wire_.state = DownWire::Up; wire_.left = wire_.helping = wire_.progress = 0; help_ = 0; standUntil_ = 0; revives_ = 0; dieSince_ = 0; gameDid_ = false; mercyUntil_ = 0; }

    DownOut Tick(const DownIn& in) {
        DownOut o;
        const float dt = last_ && in.now > last_ ? std::min<float>(float(in.now - last_), 250.f) / 1000.f : 0.f;   // a stall finishes nothing
        last_ = in.now;
        if (!in.usable) { StopHelp(); return o; }
        const bool there = in.partner && in.partnerNear;
        const bool partnerUp = there && (in.partner->state == DownWire::Up || (in.partner->state == DownWire::Down && in.partner->epoch == wire_.raised));
        if (in.partner && in.partner->state == DownWire::Up) wire_.raised = 0;   // it knows; its counting may begin again after a restart of the game
        // The game killed it although it was told not to (log 93a32ffb: a fall; some grabs may do the same). That death is taken as it is: giving health
        // and laying it down in the middle of it left a body that was neither.
        if (in.dying && wire_.state != DownWire::Dead) { o.log = wire_.state == DownWire::Down ? "the game's own death while down" : "the game's own death"; StopHelp(); wire_.state = DownWire::Dead; wire_.left = 0; gameDid_ = true; }
        if (gameDid_ && wire_.state == DownWire::Dead) {
            if (!in.dying && in.health > 1.05f) { o.log = "back after its death"; Reset(); }
            return o;
        }
        if (wire_.state == DownWire::Up) TickUp(in, o, dt, there, partnerUp);
        else if (wire_.state == DownWire::Down) TickDown(in, o, dt, there, partnerUp);
        if (wire_.state == DownWire::Dead) {
            if (!dieSince_) { dieSince_ = in.now; zero_ = false; }
            o.down = o.guard = false;
            const bool dead = in.health >= 0 && in.health < 0.5f;
            if (zero_ && in.health > 1.05f) { o.log = "back after its death"; Reset(); }                     // never killed twice for one down
            else if (in.now - dieSince_ > 10000 && in.health > 1.05f) { o.log = "asked for its death for 10 s and it is still here: up again"; o.health = kReviveHealth; Up(); }
            else o.die = !dead && (!zero_ || in.health >= 0);
            zero_ |= dead;
        }
        o.standing = in.now < standUntil_;
        return o;
    }

private:
    void TickUp(const DownIn& in, DownOut& o, float dt, bool there, bool partnerUp) {
        o.guard = partnerUp && !in.falling;
        if (in.now < mercyUntil_ && !in.falling && in.health >= 0 && in.health < kReviveHealth - 0.5f) { o.health = kReviveHealth; return; }
        if (o.guard && in.health >= 0 && in.health <= 1.05f) {
            StopHelp();
            wire_.state = DownWire::Down; if (!++wire_.epoch) wire_.epoch = 1;
            bleed_ = left_ = kBleedS * (1.f - std::min(revives_ * 0.25f, 0.5f));
            pool_ = lain_ = false; downAt_ = mercyUntil_ = in.now; wire_.left = Secs(left_);
            o.down = !in.bound; o.health = kDownHealth;
            o.log = "down #" + std::to_string(wire_.epoch) + ", " + std::to_string(int(left_)) + " s to bleed out, picked up " + std::to_string(revives_) + " times before";
            return;
        }
        const bool lies = there && in.partner->state == DownWire::Down && in.partner->epoch != wire_.raised;
        const bool reach = lies && in.distance <= (help_ > 0 ? kReviveKeep : kReviveRange);
        if (lies && !reach) { o.text = L"Tu companero esta caido (" + std::to_wstring(in.partner->left) + L" s). Acercate para reanimarlo"; }
        if (!reach) { if (help_ > 0) o.log = "pick up: too far or over"; StopHelp(); if (!in.held) release_ = false; return; }
        o.reach = true;
        if (!in.held) { if (help_ > 0) o.log = "pick up: let go at " + std::to_string(int(help_ / kReviveS * 100)) + " %"; StopHelp(); release_ = false; }
        // A hit on the one who helps breaks it off (2013: damage cancels a revive).
        else if (help_ > 0 && in.health >= 0 && helpHp_ >= 0 && in.health < helpHp_ - 0.5f) { o.log = "pick up: broken off by a hit"; StopHelp(); release_ = true; }
        else if (!release_) {
            if (help_ <= 0) o.log = "pick up: begins, " + std::to_string(in.distance).substr(0, 4) + " m away";
            help_ += std::max(dt, 0.001f); helpHp_ = in.health;
            wire_.helping = 1; wire_.progress = uint8_t(std::min(100.f, help_ / kReviveS * 100.f));
            o.helping = true;
            if (help_ >= kReviveS) { wire_.raised = in.partner->epoch; StopHelp(); release_ = true; o.helping = o.reach = false; o.log = "pick up: done, down #" + std::to_string(wire_.raised); return; }
        }
        o.text = help_ > 0 ? L"Reanimando..." : L"Mantene E para reanimar a tu companero (" + std::to_wstring(in.partner->left) + L" s)";
        o.progress = help_ > 0 ? help_ / kReviveS : -1.f;
    }
    void TickDown(const DownIn& in, DownOut& o, float dt, bool there, bool partnerUp) {
        // In a grab: first out of it, with all its keys; meanwhile no time goes by and no hit counts.
        if (!lain_ && (!in.bound || in.now - downAt_ >= kBoundMs)) { lain_ = true; mercyUntil_ = in.now + kDownMercyMs; if (in.now - downAt_ > 100) o.log = std::string(in.bound ? "still in it, lies down anyway" : "out of it, lies down") + " after " + std::to_string(in.now - downAt_) + " ms"; }
        o.guard = true; o.down = lain_;
        if (there && in.partner->raised == wire_.epoch) {
            ++revives_; Up(); standUntil_ = in.now + 700; mercyUntil_ = in.now + kUpMercyMs;
            o.down = false; o.health = kReviveHealth; o.log = "picked up by the partner"; return;
        }
        // The pool goes in a moment after the fall; from then on every hit takes its share of the time, and is given back.
        if (!pool_) { if (in.health >= kDownHealth - 1) pool_ = true; else o.health = kDownHealth; }
        else if (in.health >= 0 && in.health < kDownHealth - 0.5f) {
            const float took = in.now < mercyUntil_ || !lain_ ? 0.f : kDownHealth - in.health, before = left_;
            left_ = std::max(left_ - took / kDownPool * bleed_, std::min(left_, 1.f));
            o.health = kDownHealth; pool_ = false;
            o.log = "hit for " + std::to_string(int(took)) + " while down, " + std::to_string(int(before)) + " s left -> " + std::to_string(int(left_));
        }
        const bool helped = there && partnerUp && in.partner->helping;
        if (!helped && lain_) left_ -= dt;            // the time stands still while the partner is at it
        wire_.left = Secs(left_);
        if (left_ <= 0 || (there && in.partner->state != DownWire::Up && !partnerUp)) {
            o.log = left_ <= 0 ? "bled out" : "both down, nobody left to help";
            wire_.state = DownWire::Dead; wire_.left = 0; dieSince_ = 0; return;
        }
        o.text = helped ? L"Te estan reanimando..." : L"CAIDO - " + std::to_wstring(wire_.left) + L" s. Tu companero puede reanimarte";
        o.progress = helped ? in.partner->progress / 100.f : -1.f;
    }
    static uint8_t Secs(float s) { return uint8_t(std::clamp(std::ceil(s), 0.f, 255.f)); }
    void StopHelp() { help_ = 0; helpHp_ = -1; wire_.helping = 0; wire_.progress = 0; }
    void Up() { wire_.state = DownWire::Up; wire_.left = 0; dieSince_ = 0; }

    DownWire wire_;
    uint64_t last_ = 0, standUntil_ = 0, dieSince_ = 0, mercyUntil_ = 0, downAt_ = 0;
    float bleed_ = 0, left_ = 0, help_ = 0, helpHp_ = -1;
    int revives_ = 0;
    bool pool_ = false, release_ = false, zero_ = false, lain_ = false, gameDid_ = false;
};

// What happened to our own body around a down or a death, only to be written down: each change of health, state or stance.
class DownTrace {
public:
    void Note(uint64_t now, float health, uint64_t state, int stance) {
        if (!rows_.empty() && rows_.back().state == state && rows_.back().stance == stance && std::fabs(rows_.back().health - health) < 0.5f) return;
        rows_.push_back({now, health, state, stance}); if (rows_.size() > 24) rows_.pop_front();
    }
    void Mark(uint64_t now) { if (!at_) { at_ = now; from_ = now - 6000; } }
    std::string Take(uint64_t now) {   // a while after, once
        if (!at_ || now - at_ < 6000) return {};
        std::string s; char b[80]; for (const auto& r : rows_) if (r.at >= from_) { snprintf(b, sizeof b, " %+.2f s %.0f %016llx/%d;", (double(r.at) - double(at_)) / 1000., r.health, static_cast<unsigned long long>(r.state), r.stance); s += b; }
        at_ = 0; return s;
    }
private:
    struct Row { uint64_t at; float health; uint64_t state; int stance; };
    std::deque<Row> rows_; uint64_t at_ = 0, from_ = 0;
};

// The partner's half without a partner ("dina derribo"): first the clone falls and we pick her up, then we fall and she comes.
// Both go through Downed and DownWire, the same as with a friend. After that she stays ready for whenever a fight knocks us down.
class SoloDown {
public:
    // ready: without the rehearsal, only waiting for a fight.
    void Start(uint64_t now, bool ready = false) { on_ = true; step_ = ready ? Ready : Wait; at_ = now; wire_ = {}; her_ = {}; seen_ = 0; done_ = held_ = 0; knock_ = lying_ = false; last_ = calmUntil_ = 0; }
    void Stop() { on_ = false; }
    bool On() const { return on_; }
    bool HerDown() const { return on_ && step_ == HerTurn; }
    bool Helps() const { return on_ && wire_.helping; }
    DownWire Wire() const { return wire_; }
    bool TakeKnock() { return std::exchange(knock_, false); }     // now our own player is to fall
    // own: our wire; body: where she stands now; gives what to say.
    std::wstring Tick(uint64_t now, const DownWire& own, const std::optional<Vec3>& body, float distance, std::string& log) {
        if (!on_) return {};
        const float dt = last_ && now > last_ ? std::min<float>(float(now - last_), 250.f) / 1000.f : 0.f; last_ = now;
        std::wstring say;
        if (own.state == DownWire::Down && step_ != HerTurn) {
            if (own.epoch != seen_) { seen_ = own.epoch; helpAt_ = now + 3000; done_ = 0; log = "solo: she comes to help"; }
            calmUntil_ = now + 2500;   // while we lie she is not to do as we do, nor until we stand (video of v8.34: she lay down as well)
            if (now >= helpAt_ && distance <= kReviveKeep) {
                done_ += dt; wire_.helping = 1; wire_.progress = uint8_t(std::min(100.f, done_ / kReviveS * 100));
                if (done_ >= kReviveS) { wire_.raised = own.epoch; wire_.helping = wire_.progress = 0; log = "solo: she picked us up"; if (step_ == OurTurn) { step_ = Ready; say = L"Prueba de derribo terminada. Sigue activa: si te derriban en combate, Dina te levanta"; } }
            } else { wire_.helping = 0; }
            return say;
        }
        wire_.helping = wire_.progress = 0;
        switch (step_) {
        case Wait:
            if (now - at_ >= 4000 && body) { step_ = HerTurn; at_ = now; if (!++wire_.epoch) wire_.epoch = 1; wire_.state = DownWire::Down; her_ = *body; log = "solo: she falls"; say = L"Dina cayo. Acercate y mantene E"; }
            break;
        case HerTurn: {
            const float left = kBleedS - float(now - at_) / 1000.f; wire_.left = uint8_t(std::clamp(std::ceil(left + held_), 0.f, 255.f));
            if (own.helping) held_ += dt;
            if (own.raised == wire_.epoch) { Rise(now); log = "solo: we picked her up"; say = L"Bien. Ahora te toca caer a vos, en unos segundos"; }
            else if (left + held_ <= 0) { Rise(now); log = "solo: she bled out (up again, it is a test)"; say = L"Dina se desangro (en la prueba se levanta sola). Ahora te toca a vos"; }
            break; }
        case Pause:
            if (own.state == DownWire::Up && now - at_ >= 8000) { step_ = OurTurn; at_ = now; knock_ = true; log = "solo: our turn to fall"; }
            break;
        case OurTurn:   // it did not take: say so instead of waiting for ever
            if (now - at_ >= 6000 && own.state == DownWire::Up) { step_ = Ready; log = "solo: we did NOT fall"; say = L"No caiste: el golpe de prueba no funciono. Manda el log"; }
            break;
        case Ready: break;
        }
        return say;
    }
    // Her part of the frame she is fed with.
    void Shape(PlayerState& f, const PlayerState& own, const std::optional<Vec3>& body) const {
        if (HerDown()) { Quiet(f); f.pos = her_; f.stance = 2; }
        else if (on_ && seen_ && wire_.raised != seen_ && own.stance != 0 && body && lying_) {   // next to us, crouching
            Quiet(f);
            float dx = body->x - own.pos.x, dz = body->z - own.pos.z; const float d = std::sqrt(dx * dx + dz * dz);
            if (d < 0.05f) { dx = 1; dz = 0; } else { dx /= d; dz /= d; }
            f.pos = {own.pos.x + dx * 1.3f, own.pos.y, own.pos.z + dz * 1.3f};
            f.yaw = f.aimYaw = std::atan2(-dx, -dz);
            f.stance = wire_.helping ? 1 : 0;
            if (d > 1.7f) { f.moveX = -dx; f.moveZ = -dz; f.flags |= kMoving; }
        } else if (on_ && last_ < calmUntil_ && body) { Quiet(f); f.pos = *body; }   // stands up, and only then goes on
    }
    void OwnLies(bool v) { lying_ = v; }

private:
    enum Step { Wait, HerTurn, Pause, OurTurn, Ready };
    void Rise(uint64_t now) { wire_.state = DownWire::Up; wire_.left = 0; step_ = Pause; at_ = now; held_ = 0; calmUntil_ = now + 2500; }
    static void Quiet(PlayerState& f) {
        f.moveX = f.moveZ = 0; f.padHeld = 0; f.vel = {}; f.gesture = 0; f.state = 0; f.door = 0; f.stance = 0; f.flags &= uint8_t(~(1 | 2 | kMoving | kHealing | kBurning | kJumped));
        f.combat.flags = 0; f.combat.meleeAction = 0; f.meleeFoe.reset(); f.shotRays.clear(); f.throwFrom.reset(); f.throwLanding.reset(); f.releaseView.reset();
    }
    bool on_ = false, knock_ = false, lying_ = false;
    Step step_ = Wait;
    uint64_t at_ = 0, last_ = 0, helpAt_ = 0, calmUntil_ = 0;
    uint8_t seen_ = 0;
    float done_ = 0, held_ = 0;
    Vec3 her_;
    DownWire wire_;
};

} // namespace coop
