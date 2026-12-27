// Broken glass (windows, showcases and whatever else breaks into pieces) is the same on both PCs. Each game breaks its own; what
// broke here is told to the other PC, which has its own pane break in the same way. What the game's event is, which of its fields
// say which piece, and that the pane is known by its level name is learned from Twelve Weeks by Kellie -
// https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), tools/ext/glass.c. Changed for the story: the two can be in
// different parts of the level, so a break of a pane that is not here yet waits until it is; what the level breaks by itself while
// it loads is not told; a load forgets everything, and whoever comes out of one asks for what is broken.
// Game-free (tests/glass_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>
#include "core/protocol.h"

namespace coop {

constexpr uint32_t kWorldGlass = 5;       // WorldEvent id; an older version leaves it alone
constexpr uint32_t kNoPiece = 0xFFFFFFFF, kMostPieces = 4096;
constexpr size_t kGlassPerPacket = 9;     // 109 bytes each at most

struct GlassArg {   // as the game's event has it: what it is, and of which kind
    uint64_t v = 0; uint32_t aux = 0; uint16_t kind = 0;
    bool Whole() const { return kind == 2 || kind == 3 || kind == 4 || kind == 5 || kind == 10; }
    bool Plain() const { return kind == 1 || kind == 2 || kind == 3 || kind == 6 || kind == 10; }   // no address and no handle of that PC
    uint32_t Number() const {
        if (kind == 1) return (v & 0xFF) != 0;
        if (kind == 6) { float f; const uint32_t b = uint32_t(v); std::memcpy(&f, &b, 4); return std::isfinite(f) && std::fabs(f) < 1e6f ? uint32_t(int32_t(f)) : kNoPiece; }
        return uint32_t(v);
    }
};
// What broke it, as the game's physics had it: where, which way, how hard, how wide. With it the partner's breaks the same way, noise
// and splinters too; without it (what was broken before the partner came) it breaks in silence.
struct GlassHit {
    bool on = false; uint32_t flags = 0;
    float v[13]{};   // place 0-3, way 4-7, force 8, damage 9, radius 10, and two more of the splinters 11, 12
    bool Sound() const { for (float f : v) if (!std::isfinite(f) || std::fabs(f) > 1e7f) return false; return true; }
};
struct GlassBreak { uint64_t pane = 0; uint32_t piece = kNoPiece; uint8_t n = 0; GlassArg args[3]; GlassHit hit; };
inline bool GlassValid(const GlassBreak& b) { return b.pane && b.n <= 3 && (b.piece < kMostPieces || b.piece == kNoPiece); }

struct GlassWire { bool ask = false; uint32_t world = 0; std::vector<GlassBreak> breaks; };   // ask: tell me all that is broken
inline std::vector<uint8_t> GlassPack(const GlassWire& g) {
    Writer w; w.u8(g.ask ? 2 : 1); w.u32(g.world); w.u8(uint8_t(g.breaks.size()));
    for (const auto& b : g.breaks) { w.u64(b.pane); w.u32(b.piece); w.u8(b.n); for (int i = 0; i < b.n && i < 3; ++i) { w.u64(b.args[i].v); w.u32(b.args[i].aux); w.u16(b.args[i].kind); } w.u8(b.hit.on); if (b.hit.on) { w.u32(b.hit.flags); for (float f : b.hit.v) w.f32(f); } }
    return w.data();
}
inline bool GlassUnpack(const std::vector<uint8_t>& p, GlassWire& g) {
    Reader r(p.data(), p.size()); const uint8_t kind = r.u8(); g.world = r.u32(); const unsigned n = r.u8(); g.breaks.clear();
    if (!r.ok() || (kind != 1 && kind != 2) || n > kGlassPerPacket) return false;
    g.ask = kind == 2;
    for (unsigned i = 0; i < n; ++i) {
        GlassBreak b; b.pane = r.u64(); b.piece = r.u32(); b.n = r.u8(); if (!r.ok() || !GlassValid(b)) return false;
        for (int k = 0; k < b.n; ++k) { b.args[k].v = r.u64(); b.args[k].aux = r.u32(); b.args[k].kind = r.u16(); }
        b.hit.on = r.u8() != 0; if (b.hit.on) { b.hit.flags = r.u32(); for (float& f : b.hit.v) f = r.f32(); if (!b.hit.Sound()) b.hit = {}; }
        if (!r.ok()) return false;
        g.breaks.push_back(b);
    }
    return true;
}

class GlassBook {
public:
    static constexpr uint64_t kLoadQuietMs = 5000, kStaleMs = 1500; static constexpr size_t kMost = 4096;
    // A load or a restart: every pane is as the level has it.
    void Clear(uint64_t now) { done_.clear(); all_.clear(); waiting_.clear(); out_.clear(); clearedAt_ = now; hereAt_ = 0; }
    // Our player is in the level. True once after each load: ask the other PC what is broken there.
    bool Here(uint64_t now) { if (hereAt_) return false; hereAt_ = now; return true; }

    void Away() { hereAt_ = 0; }                                          // no player: still loading

    // Broken in our game, by whoever it was. fresh: the pane was whole until now. True: news for the other PC.
    bool Ours(uint64_t now, const GlassBreak& b, bool fresh) {
        if (!GlassValid(b)) return false;
        if (fresh) Forget(b.pane);                                        // put up again without a load
        if (!Mark(b)) return false;
        if (!hereAt_ || now - hereAt_ < kLoadQuietMs) { all_.pop_back(); return false; }   // the level does that by itself, there as well
        if (out_.size() < kMost) out_.push_back(b);
        return true;
    }
    std::vector<GlassBreak> Out(size_t most = kGlassPerPacket) { return Cut(out_, most); }
    void TellAll() { out_.assign(all_.begin(), all_.end()); for (auto& b : out_) b.hit = {}; }   // old news: no noise

    void Theirs(uint64_t now, const GlassBreak& b) {
        if (!GlassValid(b) || (clearedAt_ && now - clearedAt_ < kStaleMs) || Done(b) || waiting_.size() >= kMost) return;   // from before our load
        for (const auto& w : waiting_) if (w.b.pane == b.pane && w.b.piece == b.piece) return;
        waiting_.push_back({b, now, 0});
    }
    // The ones to try now.
    std::vector<GlassBreak> Due(uint64_t now, size_t most = 24) {
        std::vector<GlassBreak> v; if (!hereAt_) return v;
        for (auto& w : waiting_) if (v.size() < most && now >= w.next) { w.next = now + std::min<uint64_t>(1000ull << std::min(w.tries, 3), 5000); ++w.tries; v.push_back(w.b); }
        return v;
    }
    // here: the pane was there, and it is broken now or was before. Else it goes on waiting.
    void Tried(const GlassBreak& b, bool here) {
        if (!here) return;
        for (auto w = waiting_.begin(); w != waiting_.end(); ++w) if (w->b.pane == b.pane && w->b.piece == b.piece) { waiting_.erase(w); break; }
        Mark(b);
    }
    bool Done(const GlassBreak& b) const { const auto p = done_.find(b.pane); return p != done_.end() && p->second.count(b.piece); }
    size_t Waiting() const { return waiting_.size(); }
    size_t Broken() const { return done_.size(); }

private:
    struct Wait { GlassBreak b; uint64_t next = 0; int tries = 0; };
    bool Mark(const GlassBreak& b) { if (!done_[b.pane].insert(b.piece).second) return false; all_.push_back(b); if (all_.size() > kMost) all_.pop_front(); return true; }
    void Forget(uint64_t pane) { done_.erase(pane); for (auto i = all_.begin(); i != all_.end();) i = i->pane == pane ? all_.erase(i) : i + 1; }
    static std::vector<GlassBreak> Cut(std::deque<GlassBreak>& q, size_t most) { const size_t n = std::min(most, q.size()); std::vector<GlassBreak> v(q.begin(), q.begin() + n); q.erase(q.begin(), q.begin() + n); return v; }
    std::map<uint64_t, std::set<uint32_t>> done_; std::deque<GlassBreak> all_, out_; std::vector<Wait> waiting_;
    uint64_t clearedAt_ = 0, hereAt_ = 0;
};

// "dina vidrio", without a second PC: what we break is written down; after a restart from the checkpoint, when it is whole again and
// we stand near it, it comes back as if the partner had broken it, through the same bytes.
class SoloGlass {
public:
    enum class Say : uint8_t { None, Noted, Nothing, GoThere, Soon, Now };
    void Start() { *this = {}; on_ = true; }
    void Stop() { on_ = false; }
    bool On() const { return on_; }
    size_t Noted() const { return noted_.size(); }
    void Broke(const GlassBreak& b, const Vec3& at) { if (on_ && !back_ && noted_.size() < 512) { if (noted_.empty()) at_ = at; noted_.push_back(b); fresh_ = true; } }
    void Loaded() { if (on_ && !noted_.empty()) { back_ = true; hereAt_ = soonAt_ = 0; told_ = false; } }
    void Away() { hereAt_ = soonAt_ = 0; }
    const Vec3& Place() const { return at_; }
    // Each round while we are in the level; give: what the partner "sends" now.
    Say Tick(uint64_t now, const Vec3& me, std::vector<GlassBreak>& give) {
        if (!on_) return Say::None;
        if (!back_) return std::exchange(fresh_, false) && noted_.size() == 1 ? Say::Noted : Say::None;
        if (!hereAt_) hereAt_ = now;
        if (now - hereAt_ < 6000) return Say::None;
        if (!soonAt_) {
            if (Distance(me, at_) > 15.f) { if (told_) return Say::None; told_ = true; return Say::GoThere; }
            soonAt_ = now; return Say::Soon;
        }
        if (now - soonAt_ < 5000) return Say::None;
        give = std::move(noted_); noted_.clear(); back_ = false; soonAt_ = 0; return Say::Now;
    }
private:
    bool on_ = false, back_ = false, fresh_ = false, told_ = false; uint64_t hereAt_ = 0, soonAt_ = 0; Vec3 at_; std::vector<GlassBreak> noted_;
};

} // namespace coop
