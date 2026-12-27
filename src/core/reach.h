// The hand that takes something, shown on the other PC (user, 2026-12-27: "cuando el otro jugador agarra un objeto no se
// reproduce la animacion"). core/gesturesync.h copies what the partner's body plays on top only while they stand still, and
// most things are taken on the move. Taking is told apart here and sent as an event of its own, so it is shown moving or not.
//
// A taking is one of three things, in this order of trust:
//   Gesture: the body began something on top while the button to use was down (or just before) and something could be used;
//   Taken:   the game's own "this pickup was taken", with no such beginning near it;
//   Gone:    what could be used when the button went down is no longer in the world.
// The last two have nothing to copy: gesture 0, and the other PC plays the game's own reaching hand.
// Game-free, unit-tested (tests/reach_test.cpp). The bridge feeds it every 33 ms.
#pragma once
#include "core/protocol.h"
#include "core/throwcue.h"
#include <string>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <vector>
#include <utility>
#include <algorithm>

namespace coop {
constexpr uint32_t kWorldReach = 6;       // WorldEvent id; an older version leaves it alone

struct Reach {
    enum Why : uint8_t { None, Gesture, Taken, Gone };
    uint64_t gesture = 0, thing = 0;
    Why why = None;
};
inline const char* ReachWhy(Reach::Why w) { return w == Reach::Gesture ? "seen on the body" : w == Reach::Taken ? "told by the game" : w == Reach::Gone ? "the thing is gone" : "nothing"; }
inline std::vector<uint8_t> ReachArgs(const Reach& r) {
    std::vector<uint8_t> a(17);
    for (int i = 0; i < 8; ++i) { a[i] = uint8_t(r.gesture >> (8 * i)); a[8 + i] = uint8_t(r.thing >> (8 * i)); }
    a[16] = r.why;
    return a;
}
inline bool ReadReach(const std::vector<uint8_t>& a, Reach& r) {
    if (a.size() < 17 || !a[16] || a[16] > Reach::Gone) return false;
    r = {};
    for (int i = 0; i < 8; ++i) { r.gesture |= uint64_t(a[i]) << (8 * i); r.thing |= uint64_t(a[8 + i]) << (8 * i); }
    r.why = Reach::Why(a[16]);
    return !ReleaseGesture(r.gesture);
}

struct ReachIn {
    uint64_t now = 0;
    bool pressed = false;       // the button to use is down
    bool blocked = false;       // a door, a ladder, a fight, the backpack: those have their own way across
    uint64_t usable = 0;          // what the player could use at this moment
    bool gone = false;          // Thing() was in the world and is not any more
    uint32_t taken = 0;         // how many times the game has said "taken" so far
    uint64_t gesture[4] = {};   // what the body plays on top, by layer
};

class ReachWatch {
public:
    static constexpr uint64_t kArmed = 1000, kBefore = 1500, kQuiet = 1200, kWait = 400;
    uint64_t Thing() const { return thing_; }                                 // whose presence is to be watched, 0 = nothing
    bool Watching(uint64_t now) const { return now < rowsUntil_; }
    Reach Update(const ReachIn& in) {
        const uint64_t now = in.now;
        for (int l = 0; l < 4; ++l) if (first_ || in.gesture[l] != was_[l]) {
            was_[l] = in.gesture[l];
            began_[l] = first_ || !in.gesture[l] || ReleaseGesture(in.gesture[l]) || in.blocked ? 0 : now;
        }
        if (first_) { first_ = false; taken_ = in.taken; }
        if (in.taken != taken_) { taken_ = in.taken; if (!Lately(now)) hookAt_ = now; rowsUntil_ = now + 1500; }
        if (in.pressed && !in.blocked) rowsUntil_ = now + 1500;   // with nothing said to be near too: for the log
        if (in.blocked) { armedUntil_ = 0; thing_ = 0; }
        else if (in.pressed && in.usable) {
            if (now >= armedUntil_ || in.usable != thing_) armedFrom_ = now;
            thing_ = in.usable; armedUntil_ = now + kArmed; goneUntil_ = now + 2500;
        }
        if (thing_ && now >= goneUntil_) thing_ = 0;
        // Layer 0 is left out: the body's own look and aim are on it.
        int best = 0;
        for (int l : {1, 2, 3}) {
            const uint64_t b = began_[l];
            const bool armed = b && armedUntil_ && b + 100 >= armedFrom_ && b < armedUntil_, told = b && hookAt_ && b + kBefore >= hookAt_;
            if ((armed || told) && (!best || b > began_[best])) best = l;
        }
        if (best) { const Reach r{was_[best], thing_, Reach::Gesture}; Done(now); return r; }
        if (hookAt_ && now - hookAt_ >= kWait) { hookAt_ = 0; if (!Lately(now)) { const Reach r{0, thing_, Reach::Taken}; Done(now); return r; } }
        if (in.gone && thing_) { const Reach r{0, thing_, Reach::Gone}; thing_ = 0; if (!Lately(now)) { Done(now); return r; } }
        return {};
    }
private:
    bool Lately(uint64_t now) const { return last_ && now - last_ < kQuiet; }
    void Done(uint64_t now) { last_ = now; hookAt_ = 0; armedUntil_ = 0; thing_ = 0; for (auto& b : began_) b = 0; }
    bool first_ = true;
    uint32_t taken_ = 0;
    uint64_t was_[4] = {}, began_[4] = {}, thing_ = 0, armedFrom_ = 0, armedUntil_ = 0, goneUntil_ = 0, hookAt_ = 0, last_ = 0, rowsUntil_ = 0;
};

// The game's own hands that take something, by how one stands, how high it lies and on which side. The list and the way to choose are
// adapted from Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), tools/ext/supplybox.c BOXC / bog_play.
struct Hand { bool crouched; int height; bool left; uint64_t gesture, clip; const char* name; };
#define COOP_HAND(c, st, h, arm, l) {c, h, l, CombatFnv("ellie-scav-tense-" st "pickup-" #h "cm-" arm "-arm--move-fw-part--gesture"), CombatFnv("ellie-scav-tense-" st "pickup-" #h "cm-" arm "-arm--move-fw-part"), "ellie-scav-tense-" st "pickup-" #h "cm-" arm "-arm"}
inline constexpr Hand kHands[] = {
    COOP_HAND(false, "", 50, "right", false), COOP_HAND(false, "", 50, "left", true), COOP_HAND(false, "", 110, "right", false), COOP_HAND(false, "", 110, "left", true),
    COOP_HAND(true, "crouch-", 60, "right", false), COOP_HAND(true, "crouch-", 60, "left", true), COOP_HAND(true, "crouch-", 0, "right", false), COOP_HAND(true, "crouch-", 0, "left", true)};
#undef COOP_HAND
// The nearest one for which has(hand); nullptr if there is none.
template <class Has> const Hand* PickHand(bool crouched, int height, bool left, const Has& has) {
    const Hand* best = nullptr; int cost = 0;
    for (const auto& h : kHands) {
        const int c = (h.crouched != crouched ? 1000 : 0) + (h.height > height ? h.height - height : height - h.height) + (h.left != left ? 25 : 0);
        if ((!best || c < cost) && has(h)) { best = &h; cost = c; }
    }
    return best;
}
inline const Hand* HandOf(uint64_t gesture) { for (const auto& h : kHands) if (h.gesture == gesture) return &h; return nullptr; }

// A drawer, cabinet or locker (user, 2026-12-27): the game calls them OpenableObject, puts the player who opens one in the state
// "Script" (log 8911e77c) and plays one animation on the player and one on the furniture. The names of both travel, and the other
// PC plays them on its clone and on its own copy of the furniture. The furniture is not told that it was opened: what is inside
// stays there for the player of that PC, so everybody finds their own.
constexpr uint32_t kWorldOpen = 7;        // WorldEvent id; an older version leaves it alone
inline bool IsContainer(const std::string& name) {
    if (name.rfind("door", 0) == 0) return false;
    for (const char* part : {"drawer", "cab-", "cabinet", "locker", "dresser", "toolbox", "fridge"}) if (name.find(part) != std::string::npos) return true;
    return false;
}
inline bool IsLocker(const std::string& name) { return name.rfind("drawer", 0) != 0 && (name.find("cab-") != std::string::npos || name.find("locker") != std::string::npos); }
// A place in the world: where, and turned how (a unit quaternion).
struct Place {
    float p[3] = {}, q[4] = {0, 0, 0, 1};
    static void Turn(const float* q, const float* v, float* o) {
        const float x = 2 * (q[1] * v[2] - q[2] * v[1]), y = 2 * (q[2] * v[0] - q[0] * v[2]), z = 2 * (q[0] * v[1] - q[1] * v[0]);
        o[0] = v[0] + q[3] * x + q[1] * z - q[2] * y; o[1] = v[1] + q[3] * y + q[2] * x - q[0] * z; o[2] = v[2] + q[3] * z + q[0] * y - q[1] * x;
    }
    Place operator*(const Place& b) const {   // b, said against this one, in the world
        Place o; Turn(q, b.p, o.p); for (int i = 0; i < 3; ++i) o.p[i] += p[i]; const float* c = b.q;
        o.q[0] = q[3] * c[0] + q[0] * c[3] + q[1] * c[2] - q[2] * c[1]; o.q[1] = q[3] * c[1] - q[0] * c[2] + q[1] * c[3] + q[2] * c[0];
        o.q[2] = q[3] * c[2] + q[0] * c[1] - q[1] * c[0] + q[2] * c[3]; o.q[3] = q[3] * c[3] - q[0] * c[0] - q[1] * c[1] - q[2] * c[2]; return o;
    }
    Place Back() const { Place o; for (int i = 0; i < 3; ++i) o.q[i] = -q[i]; o.q[3] = q[3]; const float m[3] = {-p[0], -p[1], -p[2]}; Turn(o.q, m, o.p); return o; }
    bool Sound() const {
        float l = 0; for (float v : q) { if (!std::isfinite(v)) return false; l += v * v; }
        for (float v : p) if (!std::isfinite(v) || std::fabs(v) > 100000) return false;
        return l > 0.98f && l < 1.02f;
    }
    float Yaw() const { return std::atan2(2 * (q[3] * q[1] + q[0] * q[2]), 1 - 2 * (q[0] * q[0] + q[1] * q[1])); }
    float From(const Place& b) const {   // metres and a third of the angle, together
        const float d = std::fabs(q[0] * b.q[0] + q[1] * b.q[1] + q[2] * b.q[2] + q[3] * b.q[3]);
        return std::sqrt((p[0] - b.p[0]) * (p[0] - b.p[0]) + (p[1] - b.p[1]) * (p[1] - b.p[1]) + (p[2] - b.p[2]) * (p[2] - b.p[2])) + 0.67f * std::acos(d > 1 ? 1.f : d);
    }
};
// pos, yaw: where the player stood. at: what the body's animation is laid out around, as the game had it (log 8afb5f63: without it the
// clone walked her own way at the lockers, 0.9 m from where our player ended). Behind the rest on the wire: a version without it reads on.
struct Opened { uint64_t thing = 0, thingClip = 0, bodyClip = 0; Vec3 pos; float yaw = 0; bool fixed = false; Place at; bool twin = false; };
// The same thing done at another piece of furniture of the kind: everything moves along with it. For the test alone.
inline Opened Twin(const Opened& o, const Place& from, uint64_t thing, const Place& to) {
    const Place move = to * from.Back(); Place stood; stood.p[0] = o.pos.x; stood.p[1] = o.pos.y; stood.p[2] = o.pos.z; stood.q[1] = std::sin(o.yaw / 2); stood.q[3] = std::cos(o.yaw / 2);
    Opened t = o; t.thing = thing; t.at = move * o.at; stood = move * stood; t.pos = {stood.p[0], stood.p[1], stood.p[2]}; t.yaw = stood.Yaw(); t.twin = true; return t;
}
// How a drawer and a short locker are opened, from the logs (5afe2446 11:28:17, 03110fab 11:07:37), with where that one stood: for the test,
// at one of a kind our player has not opened since the game began. The floor is where our player stands, not as far below as there.
inline std::pair<Opened, Place> KnownOpening(bool locker) {
    const auto at = [](float x, float y, float z, float yaw) { Place p; p.p[0] = x; p.p[1] = y; p.p[2] = z; p.q[1] = std::sin(yaw / 2); p.q[3] = std::cos(yaw / 2); return p; };
    Opened o; o.fixed = true;
    if (locker) { o.thingClip = 0x4103fcc0788cac44ull; o.bodyClip = 0xccc2865b6968e50cull; o.pos = {48.92f, 2.56f, -271.65f}; o.yaw = -0.01f; o.at = at(48.66f, 2.56f, -270.88f, 2.73f); return {o, at(48.85f, 3.73f, -270.52f, 3.14f)}; }
    o.thingClip = 0x2fe7bf14d4142b48ull; o.bodyClip = 0x66ed1fc3005832dbull; o.pos = {48.42f, 2.56f, -277.67f}; o.yaw = 0.85f; o.at = at(48.87f, 2.56f, -277.44f, -1.75f); return {o, at(49.15f, 3.26f, -277.44f, -1.57f)};
}
inline void OnFloor(Opened& o, float y) { o.pos.y = y; o.at.p[1] = y; }
constexpr uint64_t kPlayerName = CombatFnv("player"), kCloneName = CombatFnv("player-2");
// A message to a thing of the world: its name and up to four values, each with what it is. The kind of a name is from Twelve Weeks
// (winmm/src/engine/script.hpp).
struct Heard {
    static constexpr uint16_t kName = 7;
    uint64_t name = 0, value[4] = {}; uint16_t kind[4] = {};
    // What starts a container's script when our player opens it, from the player: its own name, and a second one that was the same for a
    // drawer and a locker (log 474e9fbe, 12:23:59 and 12:25:14). What that second one says is not known.
    static Heard Open(uint64_t thing) { Heard h; h.name = CombatFnv("player-requested-interact"); h.value[0] = thing; h.value[1] = 0xd727b4c11db7e1b6ull; h.kind[0] = h.kind[1] = kName; return h; }
};
inline std::vector<uint8_t> OpenedArgs(const Opened& o) {
    std::vector<uint8_t> a(40); const float f[4] = {o.pos.x, o.pos.y, o.pos.z, o.yaw};
    std::memcpy(a.data(), &o.thing, 8); std::memcpy(a.data() + 8, &o.thingClip, 8); std::memcpy(a.data() + 16, &o.bodyClip, 8); std::memcpy(a.data() + 24, f, 16);
    if (o.fixed) { a.resize(68); std::memcpy(a.data() + 40, o.at.p, 12); std::memcpy(a.data() + 52, o.at.q, 16); }
    return a;
}
inline bool ReadOpened(const std::vector<uint8_t>& a, Opened& o) {
    if (a.size() < 40) return false;
    float f[4]; std::memcpy(&o.thing, a.data(), 8); std::memcpy(&o.thingClip, a.data() + 8, 8); std::memcpy(&o.bodyClip, a.data() + 16, 8); std::memcpy(f, a.data() + 24, 16);
    for (float v : f) if (!std::isfinite(v) || std::fabs(v) > 100000) return false;
    o.pos = {f[0], f[1], f[2]}; o.yaw = f[3]; o.fixed = false; o.at = {};
    if (a.size() >= 68) { std::memcpy(o.at.p, a.data() + 40, 12); std::memcpy(o.at.q, a.data() + 52, 16); o.fixed = o.at.Sound(); if (!o.fixed) o.at = {}; }
    return o.thing != 0;
}
// Our own player at one: from the moment the game has them open it, the clips are read for a while, because they begin a little later.
class OpenWatch {
public:
    static constexpr uint64_t kScript = CombatFnv("Script"), kFor = 450;
    // near: the container the player could use a moment ago, 0 none. True, once, when it is time to tell.
    bool Update(uint64_t now, uint64_t state, uint64_t near_, const Vec3& pos, float yaw, uint64_t thingClip, uint64_t bodyClip, Opened& out, const Place* at = nullptr) {
        const bool begins = state == kScript && was_ && was_ != kScript; was_ = state;
        if (begins && near_) { at_ = now; o_ = {}; o_.thing = near_; o_.pos = pos; o_.yaw = yaw; }
        if (!at_) return false;
        if (thingClip) o_.thingClip = thingClip;
        if (bodyClip && state == kScript) { if (o_.bodyClip != bodyClip) o_.fixed = false; o_.bodyClip = bodyClip; if (at) { o_.at = *at; o_.fixed = true; } }   // the last one: by then the start is blended away
        if (now - at_ < kFor && state == kScript) return false;
        const bool real = now - at_ >= 200; at_ = 0; out = o_; return real;   // broken off at once: nothing was opened
    }
    uint64_t Thing() const { return at_ ? o_.thing : 0; }
    void Is(uint64_t thing) { if (o_.thing != thing) { o_.thing = thing; o_.thingClip = 0; } }   // it is that one after all
private:
    uint64_t at_ = 0, was_ = 0; Opened o_;
};
// A container opened for the partner by the game's own script: it moves who opens it, gives out what is in it and stays open for this PC's player
// as well (user, 2026-12-27: "cuando ella abra una cosa primero, para mi ya este abierto tambien"). That script always speaks of "player"; while it
// runs for the partner, it is given the clone in that place (mod/fiber_hook.h ScriptFor).
// The values a script hands to the game, with the clone where our player was named. False: none was, or too many to copy.
inline bool SpeakOfClone(const uint64_t* in, unsigned n, uint64_t* out, unsigned room) {
    bool any = false; if (!in || n > room) return false;
    for (unsigned i = 0; i < n; ++i) { out[i] = in[i] == kPlayerName ? kCloneName : in[i]; any |= in[i] == kPlayerName; }
    return any;
}
class RealOpen {
public:
    enum class Do { Nothing, Use, Tell, Began, Over, GaveUp, TookOurs };   // Use: tell it, as the game does for our player; Tell: once more
    static constexpr uint64_t kScriptMove = CombatFnv("ScriptMove");
    struct In { uint64_t now = 0; float phase = 0; uint64_t hers = 0, ours = 0; unsigned calls = 0; };   // calls: by its script so far
    void Begin(const In& in) { *this = {}; from_ = in.now; ours_ = Moved(in.ours); step_ = 1; }
    bool On() const { return step_ != 0; }
    bool Moving() const { return step_ == 4; }
    Do Update(const In& in) {
        if (!step_) return Do::Nothing;
        const uint64_t t = in.now - from_; const bool begun = in.phase > 0.01f;
        if (step_ > 1 && (step_ != 4 || in.now - at_ < 500) && !ours_ && Moved(in.ours) && !Moved(in.hers)) { step_ = 0; return Do::TookOurs; }   // it moves our player after all
        if (step_ == 1) { if (t < 100) return Do::Nothing; step_ = 2; at_ = in.now; return Do::Use; }                      // she is there by now
        if (step_ == 4) {
            if (in.phase < 0.985f || Moved(in.hers)) end_ = in.now;   // done: a moment more, for what its script does last
            if (in.now - end_ > 600 || in.now - at_ > 6000 || (in.now - at_ > 700 && !begun && !Moved(in.hers))) { step_ = 0; return Do::Over; }
            return Do::Nothing;
        }
        if (begun) { step_ = 4; at_ = end_ = in.now; return Do::Began; }
        const bool quiet = !in.calls && !Moved(in.hers) && in.now - at_ >= 350;   // its script did nothing at all: the next way
        if (step_ == 2 && quiet) { step_ = 3; at_ = in.now; return Do::Tell; }
        if (in.now - at_ >= (Moved(in.hers) ? 3500u : 1200u)) { step_ = 0; return Do::GaveUp; }
        return Do::Nothing;
    }
    static bool Moved(uint64_t state) { return state == kScriptMove || state == OpenWatch::kScript; }
private:
    uint64_t from_ = 0, at_ = 0, end_ = 0; int step_ = 0; bool ours_ = false;
};
// Our own player's arm while the partner opens: does it reach for the thing? By how far the wrist is from the shoulder towards it, on the ground plane.
class ArmWatch {
public:
    static float Towards(const Vec3& shoulder, const Vec3& wrist, const Vec3& thing) {
        const float x = thing.x - shoulder.x, z = thing.z - shoulder.z, l = std::sqrt(x * x + z * z);
        return l < 0.01f ? 0.f : ((wrist.x - shoulder.x) * x + (wrist.z - shoulder.z) * z) / l;
    }
    void Saw(float towards) { if (!n_++) first_ = towards; most_ = std::max(most_, towards); run_ = towards > 0.33f && towards > first_ + 0.15f ? run_ + 1 : 0; if (run_ >= 4) reached_ = true; }
    bool Reached() const { return reached_; }   // a swing of the arm while walking is shorter than four looks
    float First() const { return first_; } float Most() const { return most_; } int Looks() const { return n_; }
private:
    float first_ = 0, most_ = -9; int n_ = 0, run_ = 0; bool reached_ = false;
};
// What bends our own player's arm when the partner opens something (log aef13b37, the code that writes the arm only while it reaches, +0xED3BD0): a
// process of its own that ties the hand of a body to a joint of a thing, after the pose of the body is finished. It keeps whose hand (+0x240) and of
// what (+0x250), each as the table of the players does: where the process is kept, and its number.
struct BodyHandle { uint64_t node = 0; uint32_t id = 0, pad = 0; bool Is(const BodyHandle& o) const { return node && node == o.node && id == o.id; } };
static_assert(sizeof(BodyHandle) == 16);
enum class Tie { Leave, Hers, Nobody };
// While she opens: a hand of ours tied to what she opens, or to something no arm gets to, is hers; nobody's when she is not there either.
inline Tie TieFor(bool ours, float fromThing, float fromUs, float fromHer) {
    if (!ours || !(fromThing < 1.8f || fromUs > 1.8f)) return Tie::Leave;
    // What the hand is tied to has just been made and has no place yet (log 5a06d19f: 280 m away in its first frame, three openings out of three): hers.
    return fromHer < 1.8f || fromUs > 50.f ? Tie::Hers : Tie::Nobody;
}
class ArmProbe {
public:
    // Tied: that hand is given to her. Alone: besides, the other job that bends arms and legs towards goals (+0x7B4FB0) leaves ours alone.
    enum Way { Tied, Alone, kWays };
    Way Now() const { return way_; }
    bool Kept() const { return kept_; }
    bool Failed() const { return failed_; }
    bool Result(bool reached) {   // after an opening in which the arm was measured. True: the next one is different, or this way is the one
        if (failed_ || (kept_ && !reached)) return false;
        if (!reached) { kept_ = true; return true; }
        kept_ = false; if (way_ + 1 == kWays) { failed_ = true; way_ = Tied; } else way_ = Way(way_ + 1);
        return true;
    }
private:
    Way way_ = Tied; bool kept_ = false, failed_ = false;
};
// One setting of an animation as the scripts give it (Twelve Weeks, tools/ext/paired.c psync_animate): what it is, and its value.
struct AnimSetting { int32_t key = 0; int32_t pad = 0; uint64_t value = 0; };
static_assert(sizeof(AnimSetting) == 16);
// True: changed.
inline bool ForHer(AnimSetting& s) { if (s.value != kPlayerName) return false; s.value = kCloneName; return true; }
// What a container's script asks of the pad while it waits for whoever opened it to take what is inside: with the partner that is nobody here. Our own
// player got the button and the taking from afar (user, 2026-12-27). It hears no button, and once she is done a stick moved away, which ends the wait.
enum class PadAsk { No, Button, Stick, Towards, Icon, Block };
inline uint64_t PadAnswer(PadAsk a, bool leave) { return a == PadAsk::Stick && leave ? 0x3F800000u : 0u; }
// The containers our player could use a moment ago, the last one first.
class Lately {
public:
    static constexpr uint64_t kFor = 5000;
    void Saw(uint64_t now, uint64_t id) {
        for (size_t i = 0; i < v_.size(); ++i) if (v_[i].second == id) { v_.erase(v_.begin() + i); break; }
        v_.insert(v_.begin(), {now, id}); if (v_.size() > 4) v_.pop_back();
    }
    std::vector<uint64_t> Since(uint64_t now) const { std::vector<uint64_t> o; for (const auto& e : v_) if (now - e.first <= kFor) o.push_back(e.second); return o; }
private:
    std::vector<std::pair<uint64_t, uint64_t>> v_;
};
// Furniture given its animation may take it and stand still at the first pose: a locker did, for all of its 2 s (log 776441e9, "the clip at
// 0.00"), while a drawer ran by itself. So the clip is watched, and if it does not run, it is first set going, then moved by hand, and last begun
// again at every step from where it should be. Begun by hand it starts late and catches up.
class ClipRun {
public:
    enum class Do { Nothing, Speed, Phase, Again };
    struct Out { Do what = Do::Nothing; float value = 0; };
    static constexpr float kEnd = 0.995f;
    void Begin(uint64_t now, float length) { *this = {}; from_ = last_ = now; length_ = length > 0.1f ? length : 0.1f; way_ = 1; }
    int Way() const { return way_; }
    bool Over() const { return way_ < 3 || at_ >= kEnd; }
    const char* Name() const { return way_ == 2 ? "set going" : way_ == 3 ? "moved by hand" : way_ == 4 ? "begun again at every step" : "by itself"; }
    // phase: where the game says it is, below 0 unknown. path: how far its parts went, below 0 it has none we know.
    Out Update(uint64_t now, float phase, float path) {
        const float t = float(now - from_) / 1000, step = float(now - last_) / 1000 / length_, want = std::min(t / length_, kEnd), ph = std::max(phase, 0.f); last_ = now;
        if (!way_) return {};
        top_ = std::max(top_, ph);
        if (way_ == 1) {   // once over it says 0 again
            if (t < 0.2f || top_ > 0.5f || ph >= want - 0.08f || path > 0.1f) return {};
            way_ = 2; wayAt_ = now; stood_ = ph; return {Do::Speed, 1.f};
        }
        if (way_ == 2) {
            if (top_ > stood_ + 0.02f || path > 0.1f) return {};
            if (now - wayAt_ < 120) return {};
            way_ = 3; wayAt_ = now; at_ = stood_; begun_ = path;
        }
        if (at_ >= kEnd) return {};
        at_ = std::min(at_ + step * (at_ < want ? 1.6f : 1.f), kEnd);
        // By now it should have obeyed: what the game says, and past the middle its parts as well.
        if (way_ == 3 && now - wayAt_ > 200 && ((phase >= 0 && ph < at_ - 0.2f) || (path >= 0 && at_ > 0.6f && path - begun_ < 0.04f))) way_ = 4;
        return {way_ == 3 ? Do::Phase : Do::Again, at_};
    }
private:
    uint64_t from_ = 0, last_ = 0, wayAt_ = 0; float length_ = 1, top_ = 0, stood_ = 0, at_ = 0, begun_ = 0; int way_ = 0;
};
} // namespace coop
