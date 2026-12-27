#include "core/protocol.h"
#include "core/throwland.h"
#include <algorithm>
#include <cmath>

namespace coop {

float Distance(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void Writer::str(const std::string& s) {
    size_t n = s.size() > 255 ? 255 : s.size();
    u8(static_cast<uint8_t>(n));
    raw(s.data(), n);
}

void Writer::bytes(const std::vector<uint8_t>& b) {
    size_t n = b.size() > 1024 ? 1024 : b.size();
    u16(static_cast<uint16_t>(n));
    raw(b.data(), n);
}

bool Reader::take(void* out, size_t n) {
    if (!ok_ || n_ - off_ < n) { ok_ = false; std::memset(out, 0, n); return false; }
    std::memcpy(out, p_ + off_, n);
    off_ += n;
    return true;
}
uint8_t Reader::u8() { uint8_t v; take(&v, 1); return v; }
uint16_t Reader::u16() { uint16_t v; take(&v, 2); return v; }
uint32_t Reader::u32() { uint32_t v; take(&v, 4); return v; }
uint64_t Reader::u64() { uint64_t v; take(&v, 8); return v; }
float Reader::f32() {
    float v; take(&v, 4);
    if (!std::isfinite(v)) { ok_ = false; return 0.f; }
    return v;
}
std::string Reader::str() {
    uint8_t n = u8();
    std::string s(n, '\0');
    if (n) take(s.data(), n);
    return ok_ ? s : std::string();
}
std::vector<uint8_t> Reader::bytes() {
    uint16_t n = u16();
    if (n > 1024) { ok_ = false; return {}; }
    std::vector<uint8_t> b(n);
    if (n) take(b.data(), n);
    return ok_ ? b : std::vector<uint8_t>();
}

void Write(Writer& w, const Header& h) {
    w.u16(h.magic); w.u16(h.version); w.u8(static_cast<uint8_t>(h.type));
    w.u8(h.flags); w.u16(h.seq); w.u32(h.sessionId);
}
bool Read(Reader& r, Header& h) {
    h.magic = r.u16(); h.version = r.u16(); h.type = static_cast<MsgType>(r.u8());
    h.flags = r.u8(); h.seq = r.u16(); h.sessionId = r.u32();
    return r.ok() && h.magic == kMagic && h.version == kProtocolVersion;
}

void Write(Writer& w,const FlightWire& s) {
    w.u64(s.section);w.u32(s.launch);w.u16(s.sample);w.u16(s.age);
    for (const auto v:{s.start,s.p}) { w.f32(v.x);w.f32(v.y);w.f32(v.z); }
}
bool Read(Reader& r,FlightWire& s) {
    FlightWire next;
    next.section=r.u64();next.launch=r.u32();next.sample=r.u16();next.age=r.u16();
    next.start={r.f32(),r.f32(),r.f32()};next.p={r.f32(),r.f32(),r.f32()};
    if (!r.ok() || r.remaining()!=0 || !next.Valid()) return false;
    s=next; return true;
}

bool ShotRayValid(const ShotRay& r) {
    auto in = [](const Vec3& v, float most) { return std::fabs(v.x) <= most && std::fabs(v.y) <= most && std::fabs(v.z) <= most; };   // false for NaN
    const float n = r.dir.x * r.dir.x + r.dir.y * r.dir.y + r.dir.z * r.dir.z;
    return in(r.from, 1e5f) && in(r.dir, 1.01f) && std::fabs(n - 1.f) < 0.02f;
}

void Write(Writer& w, const PlayerState& s) {
    w.u32(s.tick); w.vec(s.pos); w.vec(s.vel); w.f32(s.yaw); w.f32(s.pitch);
    w.u16(s.animState); w.u8(s.health); w.u8(s.stance); w.u8(s.flags);
    w.u8(static_cast<uint8_t>(s.character));
    w.u8(s.shots); w.u64(s.shotTarget);
    w.f32(s.moveX); w.f32(s.moveZ); w.u64(s.padHeld);
    w.f32(s.aimYaw); w.f32(s.aimPitch);
    w.u64(s.gesture);
    w.u64(s.state);
    w.u64(s.weapon); w.u32(s.throws); w.u32(s.clock);
    w.u64(s.combat.weapon); w.u64(s.combat.grenade); w.u16(static_cast<uint16_t>(s.combat.clip)); w.u8(s.combat.flags);
    w.u8(s.combat.fireSeq); w.u8(s.combat.throwSeq); w.u8(s.combat.reloadSeq); w.u8(s.combat.meleeSeq);
    const size_t rays = std::min(s.shotRays.size(), kShotRaysWire);
    if (s.releaseView || s.storyDina || s.combat.meleeAction || s.throwFrom || s.throwLanding || rays || s.meleeFoe || s.door) {
        w.u8((s.releaseView ? 1 : 0) | (s.storyDina ? 2 : 0) | (s.combat.meleeAction ? 4 : 0) | (s.throwFrom ? 8 : 0) | (s.throwLanding ? 16 : 0) | (rays ? 32 : 0) | (s.meleeFoe ? 64 : 0) | (s.door ? 128 : 0));
        if (s.releaseView) { w.f32(s.releaseView->yaw); w.f32(s.releaseView->pitch); }
        if (s.storyDina) w.vec(*s.storyDina);
        if (s.combat.meleeAction) w.u64(s.combat.meleeAction);
        if (s.throwFrom) w.vec(*s.throwFrom);
        if (s.throwLanding) { w.vec(s.throwLanding->at); w.f32(s.throwLanding->time); w.u8(s.throwLanding->n); }
        if (rays) { w.u8(static_cast<uint8_t>(rays)); for (size_t i = 0; i < rays; ++i) { w.u8(s.shotRays[i].seq); w.vec(s.shotRays[i].from); w.vec(s.shotRays[i].dir); } }
        if (s.meleeFoe) { w.u64(s.meleeFoe->sid); w.vec(s.meleeFoe->pos); w.f32(s.meleeFoe->yaw); }
        if (s.door) w.u64(s.door);
    }
}
bool Read(Reader& r, PlayerState& s) {
    s.tick = r.u32(); s.pos = r.vec(); s.vel = r.vec(); s.yaw = r.f32(); s.pitch = r.f32();
    s.animState = r.u16(); s.health = r.u8(); s.stance = r.u8(); s.flags = r.u8();
    uint8_t c = r.u8();
    s.character = c < static_cast<uint8_t>(CharacterId::Count) ? static_cast<CharacterId>(c) : CharacterId::None;
    s.shots = r.u8(); s.shotTarget = r.u64();
    // Optional tail: an older build sends none (a version bump would have kept it from
    // connecting, and so from fetching the update).
    if (r.ok() && r.remaining() >= 8) { s.moveX = r.f32(); s.moveZ = r.f32(); } else { s.moveX = s.moveZ = 0; }
    s.padHeld = (r.ok() && r.remaining() >= 8) ? r.u64() : 0;
    if (r.ok() && r.remaining() >= 8) { s.aimYaw = r.f32(); s.aimPitch = r.f32(); } else { s.aimYaw = s.aimPitch = 0; }
    s.gesture = (r.ok() && r.remaining() >= 8) ? r.u64() : 0;
    s.state = (r.ok() && r.remaining() >= 8) ? r.u64() : 0;
    s.weapon = (r.ok() && r.remaining() >= 8) ? r.u64() : 0;
    if (r.ok() && r.remaining() >= 8) { s.throws = r.u32(); s.clock = r.u32(); } else s.throws = s.clock = 0;
    s.releaseView.reset();
    s.storyDina.reset();
    s.throwFrom.reset();
    s.throwLanding.reset();
    s.meleeFoe.reset();
    s.door = 0;
    s.shotRays.clear();
    s.combat = CombatWire{};
    if (r.ok() && r.remaining() >= 23) {
        s.combat.weapon = r.u64(); s.combat.grenade = r.u64(); s.combat.clip = static_cast<int16_t>(r.u16()); s.combat.flags = r.u8();
        s.combat.fireSeq = r.u8(); s.combat.throwSeq = r.u8(); s.combat.reloadSeq = r.u8(); s.combat.meleeSeq = r.u8();
        if (r.remaining()) {
            const auto ext = r.u8();
            if (ext & 1) {
                ThrowView v{r.f32(), r.f32()};
                if (!v.Valid()) return false;
                s.releaseView = v;
            }
            if (ext & 2) {
                Vec3 pos = r.vec();
                if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
                s.storyDina = pos;
            }
            if (ext & 4) s.combat.meleeAction = r.u64();
            if (ext & 8) {
                Vec3 pos = r.vec();
                if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
                s.throwFrom = pos;
            }
            if (ext & 16) {
                ThrowLanding l; l.at = r.vec(); l.time = r.f32(); l.n = r.u8();
                if (!ThrowLandingValid(l)) return false;
                s.throwLanding = l;
            }
            if (ext & 32) {
                const auto n = r.u8();
                if (!n || n > kShotRaysWire) return false;
                for (int i = 0; i < n; ++i) {
                    ShotRay ray; ray.seq = r.u8(); ray.from = r.vec(); ray.dir = r.vec();
                    if (!r.ok() || !ShotRayValid(ray)) return false;
                    s.shotRays.push_back(ray);
                }
            }
            if (ext & 64) {
                MeleeFoe f; f.sid = r.u64(); f.pos = r.vec(); f.yaw = r.f32();
                if (!r.ok() || !f.sid || !std::isfinite(f.pos.x) || !std::isfinite(f.pos.y) || !std::isfinite(f.pos.z) || !std::isfinite(f.yaw)) return false;
                s.meleeFoe = f;
            }
            if (ext & 128) { s.door = r.u64(); if (!r.ok() || !s.door) return false; }
        }
    }
    return r.ok();
}

void Write(Writer& w, const InputFrame& s) {
    w.u32(s.tick); w.i8(s.moveX); w.i8(s.moveY); w.f32(s.lookYaw); w.f32(s.lookPitch); w.u32(s.buttons);
}
bool Read(Reader& r, InputFrame& s) {
    s.tick = r.u32(); s.moveX = r.i8(); s.moveY = r.i8(); s.lookYaw = r.f32(); s.lookPitch = r.f32(); s.buttons = r.u32();
    return r.ok();
}

void Write(Writer& w, const std::vector<EnemyState>& v) {
    w.u16(static_cast<uint16_t>(v.size()));
    for (auto& e : v) { w.u64(e.sid); w.f32(e.health); w.u8(e.flags); w.vec(e.pos); w.f32(e.yaw); }
}
bool Read(Reader& r, std::vector<EnemyState>& v) {
    uint16_t n = r.u16();
    if (!r.ok() || n > kEnemiesPerPacket) return false;
    v.resize(n);
    for (auto& e : v) { e.sid = r.u64(); e.health = r.f32(); e.flags = r.u8(); e.pos = r.vec(); e.yaw = r.f32(); }
    return r.ok();
}
void Write(Writer& w, const EnemyDamage& d) { w.u64(d.sid); w.f32(d.amount); w.u8(d.flags); w.u32(d.epoch); if (d.flags & kReportPlaced) w.vec(d.pos); }
bool Read(Reader& r, EnemyDamage& d) {
    d.sid = r.u64(); d.amount = r.f32(); d.flags = r.u8();
    d.epoch = r.remaining() >= 4 ? r.u32() : 0;   // optional tail
    d.pos = {};
    if (d.flags & kReportPlaced) {
        d.pos = r.vec();
        if (!std::isfinite(d.pos.x) || !std::isfinite(d.pos.y) || !std::isfinite(d.pos.z)) return false;
    }
    return r.ok();
}

void Write(Writer& w, const CheckpointEvent& e) { w.u32(e.seq); w.str(e.task); }
bool Read(Reader& r, CheckpointEvent& e) { e.seq = r.u32(); e.task = r.str(); return r.ok(); }
void Write(Writer& w, const RestartEvent& e) { w.u32(e.seq); w.u8(static_cast<uint8_t>(e.reason)); }
bool Read(Reader& r, RestartEvent& e) {
    e.seq = r.u32(); uint8_t k = r.u8();
    if (k > 1) return false;
    e.reason = static_cast<RestartReason>(k);
    return r.ok();
}
void Write(Writer& w, const PauseEvent& e) { w.u8(e.paused); }
bool Read(Reader& r, PauseEvent& e) { e.paused = r.u8(); return r.ok(); }

void Write(Writer& w, const Objective& s) {
    w.u32(s.id); w.vec(s.pos); w.f32(s.radius); w.u8(s.isTransition); w.str(s.label);
}
bool Read(Reader& r, Objective& s) {
    s.id = r.u32(); s.pos = r.vec(); s.radius = r.f32(); s.isTransition = r.u8(); s.label = r.str();
    return r.ok();
}

void Write(Writer& w, const Announce& s) {
    w.str(s.sessionName); w.u8(s.players); w.u8(s.maxPlayers); w.u16(s.gamePort); w.str(s.chapter);
}
bool Read(Reader& r, Announce& s) {
    s.sessionName = r.str(); s.players = r.u8(); s.maxPlayers = r.u8(); s.gamePort = r.u16(); s.chapter = r.str();
    return r.ok();
}

void Write(Writer& w, const Hello& s) { w.str(s.playerName); w.u8(static_cast<uint8_t>(s.wanted)); }
bool Read(Reader& r, Hello& s) {
    s.playerName = r.str();
    uint8_t c = r.u8();
    s.wanted = c < static_cast<uint8_t>(CharacterId::Count) ? static_cast<CharacterId>(c) : CharacterId::None;
    return r.ok();
}

void Write(Writer& w, const Welcome& s) { w.u8(s.slot); w.u8(static_cast<uint8_t>(s.character)); w.u32(s.sessionId); }
bool Read(Reader& r, Welcome& s) {
    s.slot = r.u8();
    uint8_t c = r.u8();
    s.character = c < static_cast<uint8_t>(CharacterId::Count) ? static_cast<CharacterId>(c) : CharacterId::None;
    s.sessionId = r.u32();
    return r.ok();
}

void Write(Writer& w, const TeleportTo& s) { w.vec(s.pos); w.f32(s.yaw); w.u32(s.objectiveId); }
bool Read(Reader& r, TeleportTo& s) { s.pos = r.vec(); s.yaw = r.f32(); s.objectiveId = r.u32(); return r.ok(); }

void Write(Writer& w, const WorldEvent& s) { w.u32(s.eventId); w.bytes(s.args); }
bool Read(Reader& r, WorldEvent& s) { s.eventId = r.u32(); s.args = r.bytes(); return r.ok(); }

} // namespace coop
