// The long test without a second PC (2026-12-25): the partner does what our own player did a moment before, in the same
// places. That is what a friend's PC would send on the way through a level: jumps, ledges, ladders, narrow gaps, slides.
// Our player goes on playing the story and never waits; of each such move it says whether the clone did it too and how far
// from the right spot she ended. Doors are the exception: ours is open once we went through, so a closed one is marked (F7).
// A cutscene, a load or a death puts it on hold; how long she takes to be back is a result as well.
// Blows, shots and throws are left out: the same enemy would be hit twice, and "dina pelea" is for those.
// Game-free, unit-tested (tests/solotour_test.cpp).
#pragma once
#include "core/solopartner.h"
#include <map>
#include <utility>

namespace coop {

class SoloTour {
public:
    unsigned lagMs = 1500, judgeMs = 2500, remindMs = 150000;
    uint64_t lengthMs = 600000;
    float behindM = 1.8f, lostM = 3.f, arriveM = 1.5f;

    struct Out {
        std::optional<PlayerState> partner;
        std::vector<std::string> log;       // for the log
        std::vector<std::string> say;       // for the screen
        bool finished = false;
    };

    void Start(uint64_t now) { *this = SoloTour{}; on_ = true; last_ = now; backFrom_ = 0; }
    void Stop() { on_ = held_ = false; }
    bool On() const { return on_; }           // it was asked for and is not over
    bool Held() const { return on_ && held_; }
    uint64_t Played() const { return played_; }

    void Hold(const std::string& why) {
        if (!on_ || held_) return;
        held_ = true; why_ = why;
        buffer_.clear(); chain_ = {}; door_ = Door::None; have_ = false; lostSince_ = 0;
    }
    void Resume(uint64_t now) { if (held_) { held_ = false; backFrom_ = now; last_ = now; } }

    // The story's own Dina has her part now: what our player does meanwhile is not repeated (each tick), and then she goes on from there.
    void Skip() { buffer_.clear(); chain_ = {}; budget_ = 0; sinceMark_ = 0; if (door_ == Door::Marked) door_ = Door::None; }
    void GoOnFrom(const Vec3& at) { Skip(); if (have_) { now_.pos = at; now_.state = kStateMove; side_ = {}; } }

    Out Tick(const SoloIn& in, const std::string& task) {
        Out o;
        if (!on_ || held_) return o;
        const uint64_t now = in.now;
        const unsigned dt = static_cast<unsigned>(std::min<uint64_t>(now - last_, 100));
        if (now - last_ > 500) { const uint64_t gap = now - last_; Shift(gap); }   // the pause menu
        last_ = now; played_ += dt;
        if (task != task_) { if (!task_.empty()) { ++tasks_; o.log.push_back("tarea nueva: " + task); } task_ = task; }
        if (!said_) { said_ = now; o.say.push_back("Prueba larga: juega normal. Dina repite lo que haces. Ante una puerta CERRADA pulsa F7"); }
        else if (now - said_ > remindMs) { said_ = now; if (const auto m = Missing(); !m.empty()) o.say.push_back("Todavia sin probar: " + m); }

        Record(in.own, now, o);
        if (in.mark) Mark(in, o);
        TickDoor(in, o);
        Back(in, o);
        PlayerState p = door_ == Door::Open ? AtDoor(in, o) : Play(in, dt, o);
        Judge(in, o);
        Distance3(in, dt, o);
        p.tick = ++tick_; p.clock = static_cast<uint32_t>(now) | 1u; p.character = CharacterId::Dina;
        o.partner = p;
        if (played_ >= lengthMs && !chain_.on && door_ == Door::None) { o.finished = true; on_ = false; }
        return o;
    }

    // Everything it saw, a line each. Also right when it is cut short.
    std::vector<std::string> Summary() const {
        std::vector<std::string> v;
        char b[200];
        snprintf(b, sizeof b, "%.1f min jugados, %d tareas nuevas", played_ / 60000.0, tasks_); v.push_back(b);
        for (const auto& [name, c] : kinds_) { snprintf(b, sizeof b, "%s: %d de %d", name.c_str(), c.good, c.all); v.push_back(b); }
        if (moves_.all) { snprintf(b, sizeof b, "termino en su sitio tras el movimiento: %d de %d", moves_.good, moves_.all); v.push_back(b); }
        if (doors_.all) { snprintf(b, sizeof b, "puertas marcadas: %d de %d", doors_.good, doors_.all); v.push_back(b); }
        snprintf(b, sizeof b, "puertas que abrio Ellie: %d", ownDoors_); v.push_back(b);
        for (const auto& [why, c] : backs_) { snprintf(b, sizeof b, "volvio tras %s: %d de %d", why.c_str(), c.good, c.all); v.push_back(b); }
        if (sums_ > 0) { snprintf(b, sizeof b, "distancia media a su sitio %.2f m, maxima %.1f m, se quedo atras %d veces", sum_ / sums_, far_, lost_); v.push_back(b); }
        for (const auto& [id, c] : other_) { snprintf(b, sizeof b, "estado sin nombre %016llx: Ellie %d, Dina %d", static_cast<unsigned long long>(id), c.all, c.good); v.push_back(b); }
        if (const auto m = Missing(); !m.empty()) v.push_back("sin probar: " + m);
        return v;
    }

private:
    struct Count { int good = 0, all = 0; };
    struct Sample { PlayerState s; unsigned ms = 0; };
    struct Want { uint64_t id = 0; bool did = false; };
    struct Chain { bool on = false; uint64_t from = 0, landed = 0; std::vector<Want> want; Vec3 at; };
    enum class Door { None, Marked, Open };

    static float Flat(const Vec3& a, const Vec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }
    // On her feet, or something this test leaves out: nothing special to copy.
    static bool Plain(uint64_t s) {
        return !s || s == kStateMove || s == kStateGunMove || s == kStateBowMove || s == kStateGrenadeMove || s == kStateMelee || HoldsSomebody(s) || s == kStateDoor || s == kInventoryState || Story(s) || s == CombatFnv("HitReaction");
    }
    // The game moves our player, for a scene or to help each other up.
    static bool Story(uint64_t s) { return s == CombatFnv("ScriptMove") || s == CombatFnv("Script") || s == CombatFnv("Investigate"); }
    static std::string Name(uint64_t s) {
        switch (const auto* t = FindTraversal(s); t ? t->kind : Traversal::None) {
        case Traversal::Jump: return "salto";
        case Traversal::Climb: return "trepar";
        case Traversal::Ladder: return "escalera";
        case Traversal::Dodge: return "esquive";
        case Traversal::Drop: return "soltarse";
        case Traversal::Slide: return "deslizarse";
        case Traversal::Squeeze: return "paso estrecho";
        case Traversal::Follow: { std::string n = t->name; return n == "WallShimmy" ? "cornisa" : n == "FreeRope" || n == "RopeClimb" ? "cuerda" : n == "LedgeClimbUp" ? "subir al borde" : n == "Zipline" ? "tirolesa" : n == "Swim" ? "nadar" : n; }
        default: if (s == CombatFnv("BalanceFall")) return "caer de un borde"; { char b[24]; snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(s)); return b; }
        }
    }
    std::string Missing() const {
        std::string m;
        for (const char* n : {"salto", "trepar", "escalera", "paso estrecho"}) if (!kinds_.count(n)) m += (m.empty() ? "" : ", ") + std::string(n);
        if (!doors_.all) m += (m.empty() ? "" : ", ") + std::string("puerta cerrada (F7)");
        return m;
    }
    void Shift(uint64_t gap) {
        for (uint64_t* t : {&said_, &lostSince_, &doorAt_, &marks_, &backFrom_, &chain_.from, &chain_.landed, &sampleAt_}) if (*t) *t += gap;
    }

    void Record(const PlayerState& own, uint64_t now, Out& o) {
        if (own.state == kStateDoor && prevOwn_ != kStateDoor) ++ownDoors_;
        prevOwn_ = own.state;
        if (!have_ || Distance(lastOwn_.pos, own.pos) > 12.f) {   // first time, or put elsewhere by the game
            if (have_) { o.log.push_back("Ellie cambio de lugar de golpe, Dina empieza de nuevo a su lado"); if (!backFrom_) { backFrom_ = now; why_ = "un cambio de lugar"; } }
            have_ = true; buffer_.clear(); chain_ = {}; if (door_ == Door::Marked) door_ = Door::None;
            now_ = own; now_.pos = {own.pos.x + 1.8f * std::cos(own.yaw), own.pos.y, own.pos.z - 1.8f * std::sin(own.yaw)};   // beside, as F7 does
            side_ = {now_.pos.x - own.pos.x, 0, now_.pos.z - own.pos.z};
            now_.state = kStateMove; lastOwn_ = own; sampleAt_ = now;
            return;
        }
        // Standing about is not repeated: she would fall further and further behind.
        const bool news = own.state != lastOwn_.state || !Plain(own.state) || own.state == kInventoryState || Distance(own.pos, lastOwn_.pos) > 0.02f ||
                          own.stance != lastOwn_.stance || own.weapon != lastOwn_.weapon || (own.flags & (1 | kHealing | kJumped)) || ((own.flags ^ lastOwn_.flags) & (1 | kHealing));
        if (!news) return;
        buffer_.push_back({own, static_cast<unsigned>(std::min<uint64_t>(now - sampleAt_, 100))});
        ++sinceMark_; lastOwn_ = own; sampleAt_ = now;
        if (buffer_.size() > 12000) buffer_.pop_front();
    }

    // The next part of what our player did, as the packet of a friend.
    PlayerState Play(const SoloIn& in, unsigned dt, Out&) {
        uint64_t lag = 0; bool ahead = false;
        for (const auto& s : buffer_) { lag += s.ms; ahead |= !Plain(s.s.state); }
        const bool still = in.now - sampleAt_ > 400;
        const bool mid = !Plain(now_.state);   // never stops halfway up a ladder
        bool go = !buffer_.empty() && (mid || lag > lagMs || still);
        if (go && !mid && !ahead && Flat(now_.pos, in.own.pos) < behindM && std::fabs(now_.pos.y - in.own.pos.y) < 1.5f) go = false;   // not into our player
        if (Story(in.own.state) && Flat(now_.pos, in.own.pos) < 4.f && !mid) go = false;   // room for the story's own Dina
        // Not before she is there: a friend's body starts from where it is.
        if (go && !mid && !Plain(buffer_.front().s.state) && in.her.present && Flat(in.her.pos, now_.pos) > 1.f && waited_ < 3000) { waited_ += dt; go = false; }
        if (go) {
            waited_ = 0;
            budget_ += mid ? dt : lag > 6000 ? dt * 5 / 4 : dt;
            uint8_t jumped = 0;
            const float w = std::hypot(side_.x, side_.z), k = w > 0.01f ? std::max(0.f, 1.f - dt * 0.0015f / w) : 0.f;   // from beside our player onto their way
            side_ = {side_.x * k, 0, side_.z * k};
            while (!buffer_.empty() && budget_ >= buffer_.front().ms) {
                const uint64_t was = now_.state;
                budget_ -= buffer_.front().ms; now_ = buffer_.front().s; buffer_.pop_front();
                if (!Plain(now_.state)) side_ = {};
                now_.pos.x += side_.x; now_.pos.z += side_.z;
                jumped |= now_.flags & kJumped;
                if (now_.state != was && !Plain(now_.state)) { Expect(now_.state, in.now); break; }   // each one gets a packet of its own
            }
            if (buffer_.empty()) budget_ = 0;
            now_.flags |= jumped;
        }
        PlayerState p = Clean(now_);
        if (!go) { p.moveX = p.moveZ = 0; p.vel = {}; p.flags &= static_cast<uint8_t>(~(kMoving | kJumped)); }
        return p;
    }
    // Only what this test is about.
    static PlayerState Clean(const PlayerState& s) {
        PlayerState p;
        p.pos = s.pos; p.vel = s.vel; p.yaw = s.yaw; p.pitch = s.pitch; p.stance = s.stance; p.moveX = s.moveX; p.moveZ = s.moveZ; p.aimYaw = s.aimYaw; p.aimPitch = s.aimPitch;
        const bool fight = s.state == kStateMelee || HoldsSomebody(s.state) || s.state == kStateGrenadeMove || s.state == kStateDoor || Story(s.state) || s.state == CombatFnv("HitReaction");
        const bool thrown = (s.combat.flags & kCombatAimThrow) || s.state == kStateGrenadeMove;
        p.state = fight || !s.state ? kStateMove : s.state;
        p.flags = s.flags & static_cast<uint8_t>(kMoving | kHealing | kJumped | (thrown || fight ? 0 : 1));
        if (!thrown) { p.weapon = s.weapon; p.combat.weapon = s.combat.weapon; p.combat.clip = s.combat.clip; if (!fight) p.combat.flags = s.combat.flags & kCombatAim; }
        return p;
    }

    void Expect(uint64_t state, uint64_t now) {
        if (chain_.on && chain_.landed) over_ = std::exchange(chain_, {});   // the one before is told now
        if (!chain_.on) { chain_ = {}; chain_.on = true; chain_.from = now; }
        chain_.want.push_back({state, false});
    }
    void Judge(const SoloIn& in, Out& o) {
        if (over_.on) { Tell(over_, in, o); over_ = {}; }
        if (!chain_.on) return;
        for (auto& w : chain_.want) w.did |= in.her.present && in.her.state == w.id;
        if (!Plain(now_.state)) { chain_.landed = 0; return; }
        if (!chain_.landed) { chain_.landed = in.now; }
        const bool rope = std::any_of(chain_.want.begin(), chain_.want.end(), [](const Want& w) { return w.id == tstate::Rope; });
        const bool done = std::all_of(chain_.want.begin(), chain_.want.end(), [](const Want& w) { return w.did; }) && Plain(in.her.state);
        if (in.now - chain_.landed < (rope && !done ? 20000u : judgeMs)) return;   // she goes after them, not with them
        Tell(chain_, in, o); chain_ = {};
    }
    void Tell(const Chain& c, const SoloIn& in, Out& o) {
        std::string what; bool all = true;
        for (const auto& w : c.want) {
            if (w.id == tstate::Fall || w.id == CombatFnv("GroundLanding")) continue;   // a part of every jump
            const std::string n = Name(w.id);
            Count& k = FindTraversal(w.id) || w.id == CombatFnv("BalanceFall") ? kinds_[n] : other_[w.id];
            ++k.all; k.good += w.did; all &= w.did;
            what += (what.empty() ? "" : ", ") + n + (w.did ? " si" : " NO");
        }
        if (what.empty()) what = "caida";
        const float off = in.her.present ? Distance(in.her.pos, now_.pos) : 99.f;
        const bool there = off < arriveM;
        ++moves_.all; moves_.good += there;
        char b[160]; snprintf(b, sizeof b, "; quedo a %.1f m (altura %.1f), en %.1f %.1f %.1f, ella %016llx", off, in.her.pos.y - now_.pos.y, now_.pos.x, now_.pos.y, now_.pos.z, static_cast<unsigned long long>(in.her.state));
        o.log.push_back(std::string(all && there ? "OK - " : "FALLO - ") + what + b);
        if (!there) o.say.push_back("Dina no llego: " + what);
    }

    void Distance3(const SoloIn& in, unsigned dt, Out& o) {
        if (!in.her.present || backFrom_ || chain_.on || door_ == Door::Open) { lostSince_ = 0; return; }
        const float d = Distance(in.her.pos, now_.pos);
        sum_ += d * dt; sums_ += dt; far_ = std::max(far_, d);
        char b[160];
        if (d > lostM) {
            if (!lostSince_) { lostSince_ = in.now; lostSaid_ = false; }
            if (!lostSaid_ && in.now - lostSince_ > 2000) {
                lostSaid_ = true; ++lost_;
                snprintf(b, sizeof b, "se quedo atras %.1f m: ella en %.1f %.1f %.1f, su sitio %.1f %.1f %.1f", d, in.her.pos.x, in.her.pos.y, in.her.pos.z, now_.pos.x, now_.pos.y, now_.pos.z); o.log.push_back(b);
            }
        } else if (lostSince_) {
            if (lostSaid_) { snprintf(b, sizeof b, "volvio a su sitio a los %.1f s", (in.now - lostSince_) / 1000.0); o.log.push_back(b); }
            lostSince_ = 0;
        }
    }

    void Back(const SoloIn& in, Out& o) {
        if (!backFrom_) return;
        const bool there = in.her.present && Distance(in.her.pos, now_.pos) < 2.5f;
        const uint64_t t = in.now - backFrom_;
        if (!there && t < 60000) return;
        if (!why_.empty()) {
            Count& c = backs_[why_]; ++c.all; c.good += there;
            char b[160];
            if (there) snprintf(b, sizeof b, "OK - Dina volvio tras %s en %.1f s", why_.c_str(), t / 1000.0);
            else snprintf(b, sizeof b, "FALLO - Dina no volvio tras %s en 60 s (%s)", why_.c_str(), in.her.present ? "esta, pero lejos" : "no aparecio");
            o.log.push_back(b); if (!there) o.say.push_back("Dina no volvio. Sigue jugando");
        }
        backFrom_ = 0; why_.clear();
    }

    void Mark(const SoloIn& in, Out& o) {
        if (door_ != Door::None) { door_ = Door::None; buffer_.clear(); o.say.push_back("Puerta cancelada"); return; }
        if (!in.usable) { o.say.push_back("Aqui no hay nada que abrir. Acercate hasta ver el boton y pulsa F7"); return; }
        doorName_ = in.usable;
        door_ = Door::Marked; at_ = in.own; sinceMark_ = 0; o.say.push_back("Puerta marcada. Alejate 3 metros sin abrirla");
        marks_ = in.now;
    }
    PlayerState AtDoor(const SoloIn& in, Out& o) {
        const uint64_t t = in.now - doorAt_;
        PlayerState p; p.pos = at_.pos; p.yaw = p.aimYaw = at_.yaw; p.state = t >= 1000 && t < 1700 ? kStateDoor : kStateMove; if (p.state == kStateDoor) p.door = doorName_;
        opened_ |= in.her.state == kStateDoor;
        const bool ours = t > 1000 && in.own.state == kStateDoor && Flat(in.own.pos, at_.pos) < 2.5f;
        if (t > 9000 && !opened_ && !asked_) { asked_ = true; o.say.push_back("Dina no pudo. Abre tu esa misma puerta"); }
        const bool done = opened_ ? t > 3500 : ours || t > 25000;
        if (done) {
            ++doors_.all; doors_.good += opened_;
            char b[200]; snprintf(b, sizeof b, "%s, en %.1f %.1f %.1f", opened_ ? "OK - Dina abrio la puerta" : ours ? "FALLO - Dina no abrio la puerta y Ellie si" : "FALLO - Dina no abrio la puerta, y no se vio a Ellie abrirla: puede que no se abra", at_.pos.x, at_.pos.y, at_.pos.z);
            o.log.push_back(b); o.say.push_back(opened_ ? "Dina abrio la puerta. Sigue jugando" : "Anotado. Sigue jugando");
            door_ = Door::None; now_ = at_; now_.state = kStateMove; side_ = {};   // from here she comes along the way our player took since
        }
        return p;
    }
    // Marked, and our player stepped back: her turn.
    void TickDoor(const SoloIn& in, Out& o) {
        if (door_ != Door::Marked) return;
        if (in.now - marks_ > 30000) { door_ = Door::None; o.say.push_back("Puerta olvidada: no te alejaste"); return; }
        if (Flat(in.own.pos, at_.pos) < 2.5f || !in.her.present || chain_.on) return;
        while (buffer_.size() > sinceMark_) buffer_.pop_front();   // only the way after the mark
        door_ = Door::Open; doorAt_ = in.now; opened_ = asked_ = false; o.log.push_back("puerta: turno de Dina");
    }

    bool on_ = false, held_ = false, have_ = false, opened_ = false, asked_ = false, lostSaid_ = false;
    std::string why_, task_;
    std::deque<Sample> buffer_;
    PlayerState now_, lastOwn_, at_; Vec3 side_;
    Chain chain_, over_;
    Door door_ = Door::None;
    uint64_t doorName_ = 0, last_ = 0, played_ = 0, said_ = 0, sampleAt_ = 0, backFrom_ = 0, lostSince_ = 0, doorAt_ = 0, marks_ = 0, prevOwn_ = 0;
    unsigned budget_ = 0, waited_ = 0; uint32_t tick_ = 0;
    std::map<std::string, Count> kinds_, backs_; std::map<uint64_t, Count> other_;
    Count moves_, doors_; size_t sinceMark_ = 0;
    int ownDoors_ = 0, tasks_ = 0, lost_ = 0; double sum_ = 0, sums_ = 0; float far_ = 0;
};

} // namespace coop
