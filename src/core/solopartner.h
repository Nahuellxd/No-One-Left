// A partner without a second PC (2026-12-25). It writes the PlayerState a friend's PC would send, one move after
// another, and says of each whether the clone did it. The rest of the mod can't tell it from a real one: the same
// feedClone, the same reports on enemies. What it cannot show: the network, and a second game with enemies of its own.
//
// The moves and their timing are the ones a real game sent (host and client logs of 2026-12-24, 17:29:56 - 17:31:20):
// the grab with its approach 246 ms before, the hold, the shots from it, the throat cut with the knife in the hand
// 250 ms later, the finisher in three parts. She walks where our own player walked, so never through a wall, and only
// the last metres to an enemy are a straight line.
// Game-free, unit-tested (tests/solopartner_test.cpp).
#pragma once
#include "core/baggraph.h"
#include "core/combatsync.h"
#include "core/doorsync.h"
#include "core/healreplay.h"
#include "core/meleepair.h"
#include "core/protocol.h"
#include "core/traversal.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace coop {

// What the clone does, read from the game.
struct SoloClone {
    bool present = false;
    Vec3 pos;
    uint64_t state = 0, action = 0, weapon = 0, pairFoe = 0;   // pairFoe: whom the game started a move with
    int clip = -1, faults = 0, shots = 0, hits = 0;   // so far: her bullets, her blows that touched an enemy
    bool reloading = false, bag = false, healMoved = false;
};

struct SoloIn {
    uint64_t now = 0;
    PlayerState own;
    SoloClone her;
    std::vector<EnemyState> foes;
    uint64_t ownFoe = 0;      // whom our own player fights: never the same one
    uint64_t usable = 0;       // what our own player could use now (a door), by name
    bool mark = false;        // F7: "here", or "next one" where nothing is to be marked
};
struct SoloOut {
    PlayerState partner;
    std::vector<EnemyDamage> reports;   // without the epoch
    std::string say;                    // for the screen
    std::string began;                  // key of the move that starts now
    std::vector<std::pair<std::string, std::string>> results;   // key, "OK - ..." / "FALLO - ..." / "SALTADO"
    bool finished = false, restart = false;   // restart: stopped early, the rest needs a fresh game
};

class SoloPartner {
public:
    enum Step : int { Walk, Draw, Reload, Bag, Heal, Dodge, Swings, Jump, Door, Stealth, Shield, Combo, Finisher, Shots, kSteps };
    struct Info { const char* key; const char* title; const char* ask; };
    static const Info& About(int s) {
        static const Info t[kSteps] = {
            {"caminar", "Caminar", "Camina unos 10 metros. Dina te sigue"},
            {"arma", "Sacar un arma", ""},
            {"recarga", "Recargar", ""},
            {"mochila", "Mochila", ""},
            {"vendaje", "Vendaje", ""},
            {"esquive", "Esquive", ""},
            {"golpes", "Golpes al aire", ""},
            {"salto", "Salto", "Corre en linea recta unos segundos. Dina va detras y salta"},
            {"puerta", "Puerta", "Ponte frente a una puerta CERRADA, mirandola, y pulsa F7. Sin puerta: escribe dina saltar"},
            {"sigilo", "Agarre y corte por detras", "Acercate sin que te vean a unos 5 metros de un enemigo y quedate quieto"},
            {"escudo", "Agarre, disparos y soltar", "Acercate a unos 5 metros de otro enemigo y quedate quieto"},
            {"combo", "Combo a un enemigo", "Acercate a unos 5 metros de un enemigo y quedate quieto"},
            {"remate", "Remate a un enemigo", "Acercate a unos 5 metros de un enemigo y quedate quieto"},
            {"disparo", "Disparos", ""},
        };
        return t[s];
    }
    static int Find(const std::string& key) { for (int i = 0; i < kSteps; ++i) if (key == About(i).key) return i; return -1; }
    static bool NeedsFoe(int s) { return s == Stealth || s == Shield || s == Combo || s == Finisher; }

    static constexpr uint64_t kPistol = CombatFnv("pistol-beretta"), kPipe = CombatFnv("lead-pipe"), kKnife = CombatFnv("switchblade"),
                              kMove = CombatFnv("Move");
    float behindM = 1.7f, foeM = 9.f, foeUpM = 1.f, creep = 1.4f, runMax = 6.f;

    void Start(std::vector<int> steps, uint64_t now) {
        *this = SoloPartner{};
        todo_.assign(steps.begin(), steps.end());
        on_ = !todo_.empty(); at_ = last_ = now; phase_ = Phase::Settle;
    }
    void Stop() { on_ = false; }
    bool On() const { return on_; }
    int Current() const { return on_ && !todo_.empty() ? todo_.front() : -1; }
    std::vector<int> Remaining() const { return {todo_.begin(), todo_.end()}; }
    bool Acting() const { return on_ && phase_ == Phase::Act; }

    SoloOut Tick(const SoloIn& in) {
        SoloOut o;
        if (!on_) return o;
        const uint64_t now = in.now;
        // A pause menu or a load is not part of any move.
        if (now - last_ > 500) { const uint64_t gap = now - last_; at_ += gap; saidAt_ += gap; nearAt_ += gap; }
        const float dt = std::min<uint64_t>(now - last_, 100) / 1000.f;
        last_ = now;
        Trail(in.own);
        const Vec3 from = me_;
        if (todo_.empty()) { on_ = false; o.finished = true; o.restart = stopped_; }
        else switch (phase_) {
        case Phase::Settle: Settle(in, dt, o); break;
        case Phase::Wait: Wait(in, dt, o); break;
        case Phase::Go: Go(in, dt, o); break;
        case Phase::Act: Act(in, dt, o); break;
        }
        Fill(in, from, dt, o.partner);
        return o;
    }

private:
    enum class Phase { Settle, Wait, Go, Act };
    struct Blow { unsigned at; uint64_t action; };

    static float Flat(const Vec3& a, const Vec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }
    static float YawTo(const Vec3& a, const Vec3& b) { return std::atan2(b.x - a.x, b.z - a.z); }
    const EnemyState* Foe(const SoloIn& in, uint64_t sid) const {
        for (const auto& e : in.foes) if (e.sid == sid && !(e.flags & kEnemyDead) && (e.flags & kEnemyPlaced)) return &e;
        return nullptr;
    }

    // --- where she goes ---
    void Trail(const PlayerState& own) {
        if (trail_.empty() || Flat(trail_.back(), own.pos) > 12.f || std::fabs(trail_.back().y - own.pos.y) > 8.f) {   // first time, or moved by a load
            trail_.assign(1, own.pos);
            me_ = {own.pos.x + 2.f * std::cos(own.yaw), own.pos.y, own.pos.z - 2.f * std::sin(own.yaw)};   // beside, as F7 does
            yaw_ = own.yaw;
            return;
        }
        const bool feet = own.state == kMove || own.state == kStateGunMove || !own.state;   // no crumbs in the air or on a ledge
        if (feet && Distance(trail_.back(), own.pos) > 0.4f) { walked_ += Flat(trail_.back(), own.pos); trail_.push_back(own.pos); }
        if (trail_.size() > 600) trail_.pop_front();
    }
    bool Toward(const Vec3& to, float speed, float dt) {
        const float d = Distance(me_, to), step = speed * dt;
        if (Flat(me_, to) > 0.05f) yaw_ = YawTo(me_, to);
        if (d <= step || d < 0.02f) { me_ = to; return true; }
        const float k = step / d;
        me_ = {me_.x + (to.x - me_.x) * k, me_.y + (to.y - me_.y) * k, me_.z + (to.z - me_.z) * k};
        return false;
    }
    void Follow(const PlayerState& own, float dt) {
        // The front of the trail is where she goes next, and she never goes back on it: looking for the nearest crumb each
        // time sent her to and fro between two of them for a minute (2026-12-25 13:03:24).
        if (rejoin_) {   // away from it, after a move
            rejoin_ = false;
            size_t near = 0; float best = 1e9f;
            for (size_t i = 0; i < trail_.size(); ++i) if (const float d = Distance(trail_[i], me_); d <= best) { best = d; near = i; }
            trail_.erase(trail_.begin(), trail_.begin() + near);
        }
        for (size_t i = trail_.size(); i-- > 0;) if (Distance(trail_[i], me_) < 0.3f) {   // got there, or our player came back this way
            trail_.erase(trail_.begin(), trail_.begin() + std::min(i + 1, trail_.size() - 1)); break;
        }
        float left = Flat(trail_.back(), own.pos) + Distance(trail_.front(), me_);
        for (size_t i = 0; i + 1 < trail_.size(); ++i) left += Flat(trail_[i], trail_[i + 1]);
        if (left <= behindM + (follows_ ? 0.f : 0.6f) || Flat(me_, own.pos) <= behindM) { follows_ = false; return; }
        follows_ = true;
        const float speed = std::clamp((left - behindM) * 2.f, 1.f, own.stance ? 2.5f : runMax);
        Toward(trail_.front(), speed, dt);
    }

    // --- the order of things ---
    void Enter(Phase p, uint64_t now) { phase_ = p; at_ = now; saidAt_ = nearAt_ = 0; }
    void Rest() {
        state_ = kMove; healing_ = jumped_ = aiming_ = false; attached_ = false; wire_.meleeAction = 0; rays_.clear();
        wire_.flags = 0; hop_ = 0;
    }
    void Finish(SoloOut& o, const std::string& text, uint64_t now) {
        o.results.push_back({About(todo_.front()).key, text});
        todo_.pop_front(); Rest(); rejoin_ = true; Enter(Phase::Settle, now);
    }
    void Settle(const SoloIn& in, float dt, SoloOut& o) {
        Follow(in.own, dt);
        if (in.mark) { Finish(o, "SALTADO", in.now); return; }
        if (!in.her.present || Flat(in.her.pos, me_) > 2.5f) {
            nearAt_ = 0;
            if (in.her.present && in.now - at_ > 20000 && in.now - saidAt_ > 15000) { saidAt_ = in.now; o.say = "Esperando a que Dina llegue. Aleja a Ellie de puertas y muebles"; }
            return;
        }
        if (!nearAt_) nearAt_ = in.now;
        if (in.now - at_ < 1500 || in.now - nearAt_ < 800) return;
        walked_ = 0; Enter(Phase::Wait, in.now);
    }
    void Begin(const SoloIn& in, SoloOut& o) {
        const int s = todo_.front();
        o.began = About(s).key; o.say = std::string("Dina: ") + About(s).title;
        Enter(Phase::Act, in.now); hereAt_ = 0; misses_ = 0;
        next_ = 0; seen_.clear(); states_ = 0; faults_ = in.her.faults; landed_ = 0; hitsFrom_ = in.her.hits; paired_ = deadSent_ = bag_ = reload_ = heal_ = held_ = false; clipFrom_ = -1; shotsFrom_ = in.her.shots; fell_ = false; far_ = 0; shotsLeft_ = 0; jumpAt_ = runSince_ = 0;
    }
    void Wait(const SoloIn& in, float dt, SoloOut& o) {
        const int s = todo_.front();
        Follow(in.own, dt);
        if (!in.her.present) { Enter(Phase::Settle, in.now); return; }
        const Info& info = About(s);
        if (s == Door && in.mark && !in.usable) { o.say = "Aqui no hay nada que abrir. Acercate hasta ver el boton y pulsa F7"; return; }
        if (s == Door && in.mark) { doorName_ = in.usable; door_ = in.own.pos; doorYaw_ = in.own.yaw; doorSet_ = true; o.say = "Puerta marcada. Alejate 3 metros sin abrirla"; return; }
        if (in.mark) { Finish(o, "SALTADO", in.now); return; }
        if (*info.ask && !doorSet_ && (!saidAt_ || in.now - saidAt_ > 9000)) { saidAt_ = in.now; o.say = info.ask; }
        if (s == Door) { if (doorSet_ && Flat(in.own.pos, door_) > 2.5f) { Begin(in, o); doorSet_ = false; } return; }
        if (!NeedsFoe(s)) { Begin(in, o); return; }
        const EnemyState* best = nullptr; float far = foeM;
        for (const auto& e : in.foes) {
            if ((e.flags & kEnemyDead) || !(e.flags & kEnemyPlaced) || e.sid == in.ownFoe || std::fabs(e.pos.y - me_.y) > foeUpM) continue;
            if (const float d = Flat(e.pos, me_); d < far) { far = d; best = &e; }
        }
        // Not while our own player is still on the way there.
        if (!best || Flat(best->pos, in.own.pos) < 1.2f) { nearAt_ = 0; return; }
        if (!nearAt_ || Flat(stood_, in.own.pos) > 0.5f) { nearAt_ = in.now; stood_ = in.own.pos; }
        if (in.now - nearAt_ < 1500) return;
        foe_ = best->sid;
        const Vec3 way{std::sin(best->yaw), 0, std::cos(best->yaw)};
        front_ = (me_.x - best->pos.x) * way.x + (me_.z - best->pos.z) * way.z > 0.3f * far;
        Enter(Phase::Go, in.now);
        o.say = "Dina va hacia el enemigo. No lo toques";
        const bool grab = s == Stealth || s == Shield;
        wire_.weapon = grab ? kPistol : kPipe; wire_.clip = grab ? 10 : -1;   // drawn on the way
    }
    float Reach() const { const int s = todo_.front(); return s == Shield ? 1.9f : 1.35f; }
    void Go(const SoloIn& in, float dt, SoloOut& o) {
        const EnemyState* e = Foe(in, foe_);
        if (in.mark) { Finish(o, "SALTADO", in.now); return; }
        if (!e || foe_ == in.ownFoe || in.now - at_ > 15000 || Flat(e->pos, me_) > foeM + 4) {
            if (e && in.now - at_ > 15000 && ++misses_ >= 2) { misses_ = 0; Finish(o, "SALTADO - Dina no pudo llegar hasta el enemigo, prueba con otro", in.now); return; }
            Enter(Phase::Settle, in.now); return;   // another one, or later
        }
        const int s = todo_.front();
        const bool grab = s == Stealth || s == Shield;
        // A grab from the side the game has it for: behind, or straight in front.
        const float side = front_ ? 1.f : -1.f;
        Vec3 to = grab ? Vec3{e->pos.x + side * std::sin(e->yaw) * Reach(), e->pos.y, e->pos.z + side * std::cos(e->yaw) * Reach()} : e->pos;
        const float left = grab ? Flat(me_, to) : Flat(me_, e->pos) - Reach();
        if (left > 0.12f) { Toward(to, std::min(grab ? creep : 2.5f, left / std::max(dt, 0.001f)), dt); nearAt_ = hereAt_ = 0; return; }
        yaw_ = YawTo(me_, e->pos);
        if (!nearAt_) nearAt_ = in.now;
        // The clone has to be there as well: the friend's own body never is late.
        // Begun without her, the blows meant nothing (2026-12-25 15:18:47: 7.5 m away; 15:19:31: 13 ms after a teleport).
        const float off = Flat(in.her.pos, me_);
        if (off > 0.9f) hereAt_ = 0; else if (!hereAt_) hereAt_ = in.now;
        if (!hereAt_ || in.now - hereAt_ < 400) return;
        if (off > (grab ? 0.9f : 0.45f) && in.now - nearAt_ < 4000) return;
        if (in.her.weapon != wire_.weapon && in.now - nearAt_ < 4000) return;
        hold_ = {me_.x + std::sin(yaw_) * (s == Shield ? 1.0f : Flat(me_, e->pos)), e->pos.y, me_.z + std::cos(yaw_) * (s == Shield ? 1.0f : Flat(me_, e->pos))};
        holdYaw_ = e->yaw;
        Begin(in, o);
    }

    // --- the moves ---
    void Play(const Blow* b, int n, uint64_t t) {
        while (next_ < n && t >= b[next_].at) { ++wire_.meleeSeq; wire_.meleeAction = b[next_].action; ++next_; }
    }
    void Shoot(const SoloIn& in, unsigned from, unsigned every, int count, uint64_t t) {
        const int due = t < from ? 0 : std::min<int>(count, static_cast<int>((t - from) / every) + 1);
        while (shotsLeft_ < due) {
            ++shotsLeft_; ++wire_.fireSeq; ++shots_; if (wire_.clip > 0) --wire_.clip;
            const Vec3 dir{std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), std::cos(yaw_) * std::cos(pitch_)};
            rays_.push_back({wire_.fireSeq, {me_.x + dir.x * 0.4f, me_.y + 1.45f, me_.z + dir.z * 0.4f}, dir});
            shotAt_ = in.now;
        }
        if (in.now - shotAt_ > 600) rays_.clear();
    }
    void Dead(SoloOut& o) {
        if (deadSent_) return;
        deadSent_ = true;
        EnemyDamage d; d.sid = foe_; d.flags = kReportKilled | kReportPlaced; d.pos = hold_;
        o.reports.push_back(d);
    }
    void Hit(const SoloIn& in, SoloOut& o, float part) {
        if (const auto* e = Foe(in, foe_)) { EnemyDamage d; d.sid = foe_; d.amount = std::max(1.f, e->health * part); o.reports.push_back(d); }
    }
    bool Saw(uint64_t action) const { return std::find(seen_.begin(), seen_.end(), action) != seen_.end(); }
    static const char* YesNo(bool b) { return b ? "si" : "NO"; }
    // Every reason in words, so that one log answers.
    void Say(SoloOut& o, const SoloIn& in, bool ok, const std::string& detail) {
        std::string t = ok && in.her.faults == faults_ ? "OK - " : "FALLO - ";
        t += detail;
        if (in.her.faults != faults_) t += "; el juego dio un error interno al iniciar el movimiento";
        const bool broke = in.her.faults != faults_;
        Finish(o, t, in.now);
        // After one of those the mod starts no more moves of two bodies until the game is restarted.
        if (broke && !todo_.empty()) { todo_.clear(); stopped_ = true; }
    }

    void Act(const SoloIn& in, float dt, SoloOut& o) {
        const uint64_t t = in.now - at_;
        const int s = todo_.front();
        const auto& her = in.her;
        // What she was seen doing since it began.
        if (her.action && !Saw(her.action)) seen_.push_back(her.action);
        held_ |= HoldsSomebody(her.state); reload_ |= her.reloading; bag_ |= her.bag; heal_ |= her.healMoved;
        paired_ |= foe_ && her.pairFoe == foe_;
        landed_ = her.hits - hitsFrom_;
        if (her.present) far_ = std::max(far_, Flat(her.pos, me_));
        if (!her.present) {
            if (++gone_ > 30) { gone_ = 0; Finish(o, "FALLO - Dina desaparecio durante la prueba", in.now); }
            return;
        }
        gone_ = 0;
        switch (s) {
        case Walk: {
            Follow(in.own, dt);
            if (in.mark) { Finish(o, "SALTADO", in.now); return; }
            if (t > 2000) { sum_ += Flat(her.pos, me_); ++sums_; } else { sum_ = 0; sums_ = 0; far_ = 0; }
            if ((!saidAt_ || in.now - saidAt_ > 9000) && walked_ < 1.f && t > 2500) { saidAt_ = in.now; o.say = About(s).ask; }
            if (walked_ < 10.f && t < 120000) return;
            char b[120]; const float mean = sums_ ? sum_ / sums_ : 99.f;
            snprintf(b, sizeof b, "distancia media a su lugar %.2f m, maxima %.2f m", mean, far_);
            Say(o, in, mean < 1.2f, b);
            return;
        }
        case Draw:
            wire_.weapon = kPistol; wire_.clip = 10;
            if (her.weapon == kPistol && t > 1200) Say(o, in, true, "tiene la pistola en la mano");
            else if (t > 5000) Say(o, in, false, "no saco la pistola");
            return;
        case Reload:
            wire_.weapon = kPistol;
            if (t < 1500) wire_.clip = 4;
            else if (t < 3300) { if (!(wire_.flags & kCombatReload)) ++wire_.reloadSeq; wire_.flags |= kCombatReload; }
            else { wire_.flags &= static_cast<uint8_t>(~kCombatReload); wire_.clip = 10; }
            if (t > 4500) Say(o, in, reload_, reload_ ? "recargo" : "no hizo la recarga");
            return;
        case Bag:
            wire_.weapon = 0; wire_.clip = -1;
            state_ = t > 1500 && t < 6000 ? kInventoryState : kMove;
            if (t > 9000) Say(o, in, bag_ && !her.bag, !bag_ ? "no abrio la mochila" : her.bag ? "la abrio y no la cerro" : "la abrio y la cerro");
            return;
        case Heal:
            wire_.weapon = t < 6500 ? kHealthKit : 0; wire_.clip = -1;
            healing_ = t > 1500 && t < 5500;
            if (t > 8500) Say(o, in, heal_, heal_ ? "se puso el vendaje" : her.weapon == kHealthKit ? "tiene el botiquin en la mano pero no lo usa" : "no hizo el vendaje");
            return;
        case Dodge: {
            static constexpr Blow b[] = {{1500, CombatFnv("player-dodge-back-lt-a-open-combat")}};
            wire_.weapon = kPipe; wire_.clip = -1;
            Play(b, 1, t); state_ = t > 1500 && t < 2100 ? kStateMelee : kMove;
            if (t > 3500) Say(o, in, Saw(b[0].action), Saw(b[0].action) ? "hizo el esquive" : "no hizo el esquive");
            return;
        }
        case Swings: {
            static constexpr Blow b[] = {{1500, CombatFnv("ellie-2h-blunt-attack-1")}, {2100, CombatFnv("ellie-2h-blunt-attack-2")}, {2700, CombatFnv("ellie-2h-blunt-attack-3")}};
            wire_.weapon = kPipe; wire_.clip = -1;
            Play(b, 3, t); state_ = t > 1500 && t < 3700 ? kStateMelee : kMove;
            if (t > 6000) { const int n = Count(b, 3); Say(o, in, n == 3, std::to_string(n) + " de 3 golpes"); }
            return;
        }
        case Jump: {
            // On the run, as people do it: standing still the button did nothing (2026-12-25 13:03:20).
            const Vec3 was = me_;
            Follow(in.own, dt);
            if (in.mark) { Finish(o, "SALTADO", in.now); return; }
            if (!jumpAt_) {
                const bool runs = dt > 0 && Flat(was, me_) / dt > 2.2f && in.own.state != tstate::Jump;
                if (!runs) runSince_ = 0; else if (!runSince_) runSince_ = in.now;
                if (runs && in.now - runSince_ > 700 && Flat(her.pos, me_) < 2.f) jumpAt_ = in.now;
                else if ((!saidAt_ && t > 2500) || (saidAt_ && in.now - saidAt_ > 9000)) { saidAt_ = in.now; o.say = About(s).ask; }
                return;
            }
            const uint64_t j = in.now - jumpAt_;
            const bool air = j < 700;
            state_ = air ? tstate::Jump : kMove; jumped_ = j < 300;
            const float k = air ? j / 700.f : 0.f;
            hop_ = 4.f * 0.45f * k * (1.f - k);
            fell_ |= her.state == tstate::Jump;
            if (j > 3500) { const float off = Flat(her.pos, me_); char far[64]; snprintf(far, sizeof far, "; quedo %.1f m atras", off); Say(o, in, fell_, (fell_ ? "salto corriendo" : "no salto corriendo") + std::string(far)); }
            return;
        }
        case Door: {
            fell_ |= her.state == kStateDoor;
            if (t < 1000) { state_ = kMove; me_ = door_; yaw_ = doorYaw_; return; }
            me_ = door_; yaw_ = doorYaw_;
            state_ = t < 1700 ? kStateDoor : kMove;
            if (fell_) { if (t > 3000) Say(o, in, true, "abrio la puerta"); return; }
            // Not every door opens: our own player says whether this one does.
            if (t > 9000 && !saidAt_) { saidAt_ = in.now; o.say = "Dina no pudo. Ahora abre tu esa misma puerta"; }
            const bool ours = t > 9000 && in.own.state == kStateDoor && Flat(in.own.pos, door_) < 2.5f;
            if (ours || t > 29000 || in.mark) Say(o, in, false, ours ? "Dina no la abrio y Ellie si" : "Dina no la abrio, y no se vio a Ellie abrirla: puede que esa puerta no se abra");
            return;
        }
        case Stealth: {
            const uint64_t intro = front_ ? CombatFnv("meatshield-stealth-attack-grab-front-intro") : CombatFnv("meatshield-stealth-attack-grab-intro");
            const uint64_t grab = front_ ? CombatFnv("meatshield-stealth-attack-grab-front") : CombatFnv("meatshield-stealth-attack-grab");
            constexpr uint64_t slit = CombatFnv("meatshield-ellie-neck-slit-finisher");
            const Blow b[] = {{0, intro}, {246, grab}, {6896, slit}};
            attached_ = t < 9600;
            // Without a hold there is nobody to cut: stop there, as the friend's hands would be empty.
            if (t > 5000 && !held_ && next_ < 3) { Say(o, in, false, std::string("agarre NO") + Where()); return; }
            Play(b, 3, t);
            state_ = t < 1856 ? kStateMelee : t < 6896 ? kStateGrapple : t < 9600 ? kStateMelee : kMove;
            if (t > 7150) { wire_.weapon = kKnife; wire_.clip = -1; }
            if (t > 9000) Dead(o);
            if (t > 14000) {
                const bool cut = Saw(slit), dead = !Foe(in, foe_);
                Say(o, in, cut && dead, std::string("agarre si, corte ") + YesNo(cut) + ", enemigo muerto " + YesNo(dead) + Where());
            }
            return;
        }
        case Shield: {
            const uint64_t intro = front_ ? CombatFnv("meatshield-stealth-attack-grab-front-intro") : CombatFnv("meatshield-stealth-attack-grab-intro");
            const uint64_t grab = front_ ? CombatFnv("meatshield-stealth-attack-grab-front") : CombatFnv("meatshield-stealth-attack-grab");
            const Blow b[] = {{0, intro}, {246, grab}};
            attached_ = t < 6500;
            if (t > 5000 && !held_) { Say(o, in, false, std::string("agarre NO") + Where()); return; }
            Play(b, 2, t);
            const bool aim = t > 1856 && t < 5600;
            state_ = t < 1856 ? kStateMelee : aim ? kStateGunGrapple : t < 6500 ? kStateGrapple : kMove;
            aiming_ = aim; if (aim) wire_.flags |= kCombatAim; else wire_.flags &= static_cast<uint8_t>(~kCombatAim);
            if (t > 1856 && clipFrom_ < 0) clipFrom_ = her.clip;
            shot_ |= clipFrom_ >= 0 && her.clip >= 0 && her.clip < clipFrom_;
            Shoot(in, 2900, 900, 3, t);
            if (t > 10000) {
                const bool let = !HoldsSomebody(her.state), shot = shot_; shot_ = false;
                Say(o, in, let && shot, std::string("agarre si, disparos ") + YesNo(shot) + ", lo solto " + YesNo(let) + Where());
            }
            return;
        }
        case Combo: {
            static constexpr Blow b[] = {{0, CombatFnv("ellie-2h-blunt-attack-1")}, {230, CombatFnv("ellie-2h-blunt-attack-hit-1")}, {900, CombatFnv("ellie-2h-blunt-attack-2")},
                                         {1130, CombatFnv("ellie-2h-blunt-attack-hit-2")}, {1800, CombatFnv("ellie-2h-blunt-attack-3")}, {2030, CombatFnv("ellie-2h-blunt-attack-hit-3")}};
            attached_ = t < 2900;
            if (const int was = next_; Play(b, 6, t), next_ != was) {
                if (!was) { EnemyDamage d; d.sid = foe_; d.flags = kReportAlert; o.reports.push_back(d); }   // it has seen her
                if (next_ % 2 == 0) Hit(in, o, 0.2f);
            }
            state_ = t < 2900 ? kStateMelee : kMove;
            if (t > 6000) { const int n = Count(b, 6); Say(o, in, n >= 3 && landed_ >= 2, std::to_string(n) + " de 6 movimientos, el enemigo recibio " + std::to_string(landed_) + " de 3 golpes" + Where()); }
            return;
        }
        case Finisher: {
            static constexpr Blow b[] = {{0, CombatFnv("2h-blunt-far-finisher-transfer")}, {203, CombatFnv("ellie-2h-blunt-right-ko-finisher-2")}, {901, CombatFnv("ellie-2h-blunt-right-ko-finisher-2-sync")}};
            attached_ = t < 3700;
            if (!next_) Hit(in, o, 0.7f);   // a finisher is for somebody who is nearly down
            Play(b, 3, t); state_ = t < 3700 ? kStateMelee : kMove;
            if (t > 2600) Dead(o);
            if (t > 8000) {
                const bool first = Saw(b[1].action), last = Saw(b[2].action), dead = !Foe(in, foe_);
                Say(o, in, first && last && dead, std::string("envion ") + YesNo(first) + ", golpe final " + YesNo(last) + " (sobre el enemigo " + YesNo(landed_ > 0) + "), enemigo muerto " + YesNo(dead) + Where());
            }
            return;
        }
        case Shots: {
            wire_.weapon = kPistol; if (t < 100) wire_.clip = 10;
            const bool aim = t > 2000 && t < 5500;
            aiming_ = aim; state_ = aim ? kStateGunMove : kMove; pitch_ = aim ? 0.6f : 0.f;   // over the heads
            if (aim) wire_.flags |= kCombatAim; else wire_.flags &= static_cast<uint8_t>(~kCombatAim);
            Shoot(in, 3000, 700, 3, t);
            if (t > 7500) { const int n = her.shots - shotsFrom_; Say(o, in, n >= 3, std::to_string(n) + " de 3 disparos"); pitch_ = 0; }
            return;
        }
        default: Finish(o, "SALTADO", in.now);
        }
    }
    int Count(const Blow* b, int n) const { int c = 0; for (int i = 0; i < n; ++i) c += Saw(b[i].action); return c; }
    std::string Where() const { char b[80]; snprintf(b, sizeof b, "; por %s, se aparto hasta %.1f m", front_ ? "delante" : "detras", far_); return b; }

    // --- the packet ---
    void Fill(const SoloIn& in, const Vec3& from, float dt, PlayerState& p) {
        p = PlayerState{};
        p.tick = ++tick_; p.clock = static_cast<uint32_t>(in.now) | 1u; p.character = CharacterId::Dina;
        p.pos = me_; p.pos.y += hop_; p.yaw = yaw_;
        const bool quiet = phase_ == Phase::Go && todo_.size() && (todo_.front() == Stealth || todo_.front() == Shield);
        p.stance = quiet ? 1 : phase_ == Phase::Act || phase_ == Phase::Go ? 0 : in.own.stance == 2 ? 1 : in.own.stance;
        const float dx = me_.x - from.x, dz = me_.z - from.z, d = std::hypot(dx, dz);
        const float speed = dt > 0 ? d / dt : 0.f;
        if (speed > 0.3f && speed < 12.f) {
            const float k = speed > 2.2f ? 1.f : 0.55f;
            p.moveX = dx / d * k; p.moveZ = dz / d * k; p.flags |= kMoving;
            p.vel = {dx / dt, 0, dz / dt};
        }
        p.aimYaw = yaw_; p.aimPitch = pitch_;
        p.state = state_; p.weapon = wire_.weapon; p.combat = wire_;
        if (state_ == kStateDoor) p.door = doorName_;
        if (state_ == kStateMelee) p.combat.flags |= kCombatMelee;
        if (healing_) p.flags |= kHealing;
        if (jumped_) p.flags |= kJumped;
        if (aiming_) { p.flags |= 1; p.throwFrom = Vec3{me_.x - std::sin(yaw_) * 1.5f, me_.y + 1.6f, me_.z - std::cos(yaw_) * 1.5f}; }
        p.shots = shots_; p.shotRays = rays_;
        if (attached_ && phase_ == Phase::Act) p.meleeFoe = MeleeFoe{foe_, hold_, holdYaw_};
    }

    bool on_ = false, stopped_ = false;
    std::deque<int> todo_;
    Phase phase_ = Phase::Settle;
    uint64_t jumpAt_ = 0, runSince_ = 0, at_ = 0, last_ = 0, saidAt_ = 0, nearAt_ = 0, shotAt_ = 0;
    std::deque<Vec3> trail_; Vec3 me_, stood_, hold_, door_; float yaw_ = 0, pitch_ = 0, holdYaw_ = 0, doorYaw_ = 0, hop_ = 0, walked_ = 0;
    bool rejoin_ = false, follows_ = false, front_ = false, doorSet_ = false;
    uint64_t foe_ = 0, doorName_ = 0, state_ = kMove; CombatWire wire_;
    bool healing_ = false, jumped_ = false, aiming_ = false, attached_ = false;
    std::vector<ShotRay> rays_; uint8_t shots_ = 0; uint32_t tick_ = 0;
    // since the move began
    int next_ = 0, states_ = 0, faults_ = 0, clipFrom_ = -1, shotsFrom_ = 0, landed_ = 0, gone_ = 0, sums_ = 0, shotsLeft_ = 0; int hitsFrom_ = 0, misses_ = 0; uint64_t hereAt_ = 0; float far_ = 0, sum_ = 0;
    std::vector<uint64_t> seen_;
    bool paired_ = false, deadSent_ = false, bag_ = false, reload_ = false, heal_ = false, held_ = false, fell_ = false, shot_ = false;
};

// The results on disk: "key: text" per line. A move that began and never ended is the one the game stopped in.
struct SoloReport {
    static constexpr const char* kOpen = "EMPEZO";
    std::vector<std::pair<std::string, std::string>> rows;
    void Set(const std::string& key, const std::string& text) {
        for (auto& r : rows) if (r.first == key) { r.second = text; return; }
        rows.push_back({key, text});
    }
    // Another build may have mended what went wrong with the last one: tried again.
    void ForgetFailures() { std::erase_if(rows, [](const auto& r) { return r.second.rfind("OK", 0) != 0; }); }
    void Erase(const std::string& key) { std::erase_if(rows, [&](const auto& r) { return r.first == key; }); }
    std::string Text() const { std::string s; for (const auto& r : rows) s += r.first + ": " + r.second + "\r\n"; return s; }
    void Read(const std::string& text) {
        rows.clear();
        for (size_t at = 0; at < text.size();) {
            size_t end = text.find('\n', at); if (end == std::string::npos) end = text.size();
            std::string l = text.substr(at, end - at); at = end + 1;
            while (!l.empty() && l.back() == '\r') l.pop_back();
            const size_t c = l.find(": ");
            if (c != std::string::npos && SoloPartner::Find(l.substr(0, c)) >= 0) rows.push_back({l.substr(0, c), l.substr(c + 2)});
        }
    }
    // Marks the one the game stopped in; its key, or empty.
    std::string Cut() {
        for (auto& r : rows) if (r.second == kOpen) { r.second = "SE CORTO - el juego se cerro o la prueba se detuvo durante este paso"; return r.first; }
        return {};
    }
    // What is left: everything that has no line yet.
    std::vector<int> Left() const {
        std::vector<int> v;
        for (int i = 0; i < SoloPartner::kSteps; ++i) if (std::none_of(rows.begin(), rows.end(), [&](const auto& r) { return r.first == SoloPartner::About(i).key; })) v.push_back(i);
        return v;
    }
};

} // namespace coop
