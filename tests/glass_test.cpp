// Two PCs' books of broken glass (core/glass.h), and the test alone.
#include "core/glass.h"
#include <cassert>
#include <cstdio>
using namespace coop;
static GlassBreak B(uint64_t pane, uint32_t piece) { GlassBreak b; b.pane = pane; b.piece = piece; b.n = 3; b.args[0] = {0x7FF612345678ull, 0, 15}; b.args[1] = {1, 0, 1}; b.args[2] = {piece, 0, 2}; b.hit.on = true; b.hit.flags = 9; for (int i = 0; i < 13; ++i) b.hit.v[i] = float(i) + .5f; return b; }
struct Pc {   // its panes: name -> pieces broken; and what the level has
    GlassBook book; std::map<uint64_t, std::set<uint32_t>> level; int broke = 0;
    void Smash(uint64_t now, const GlassBreak& b) { const bool fresh = level[b.pane].empty(); level[b.pane].insert(b.piece); book.Ours(now, b, fresh); }
    void Load(uint64_t now, std::initializer_list<uint64_t> panes) { book.Clear(now); level.clear(); for (auto p : panes) level[p]; }
    void Work(uint64_t now) { for (const auto& b : book.Due(now)) { const auto p = level.find(b.pane); if (p != level.end()) { p->second.insert(b.piece); ++broke; } book.Tried(b, p != level.end()); } }
};
static void Carry(uint64_t now, Pc& from, Pc& to) {
    for (auto out = from.book.Out(); !out.empty(); out = from.book.Out()) {
        const auto bytes = GlassPack({false, 7, out}); assert(bytes.size() < kMaxPacket - 60);
        GlassWire g; assert(GlassUnpack(bytes, g) && !g.ask && g.world == 7 && g.breaks.size() == out.size()); for (const auto& b : g.breaks) to.book.Theirs(now, b);
    }
}
int main() {
    Pc a, b; uint64_t t = 100000; a.Load(t, {1, 2, 3}); b.Load(t, {1, 2});
    t += 2000; assert(a.book.Here(t) && !a.book.Here(t) && b.book.Here(t));
    a.Smash(t + 100, B(2, 0)); Carry(t, a, b); b.Work(t + 200); assert(b.broke == 0);                              // the level's own, right after a load
    t += 6000;
    for (uint32_t i = 0; i < 40; ++i) a.Smash(t, B(1, i));
    a.Smash(t, B(1, 3));                                      // one window, forty pieces, one of them twice
    Carry(t, a, b); for (int i = 0; i < 5; ++i) b.Work(t + i * 16); assert(b.broke == 40 && b.level[1].size() == 40 && !b.book.Waiting());
    Carry(t, b, a); a.Work(t); assert(a.broke == 0);                                                              // nothing comes back
    b.Smash(t, B(1, 5)); assert(b.book.Out().empty());                                                            // her own bullet got there too
    a.Smash(t, B(3, 0)); Carry(t, a, b); for (int i = 0; i < 100; ++i) b.Work(t += 100); assert(b.broke == 40 && b.book.Waiting() == 1);   // not in his part of the level yet
    b.level[3]; for (int i = 0; i < 60; ++i) b.Work(t += 100); assert(b.broke == 41 && !b.book.Waiting());
    b.Load(t, {1, 2, 3}); b.book.Theirs(t + 500, B(1, 0)); t += 9000; assert(b.book.Here(t)); b.Work(t); assert(b.broke == 41);            // still on its way from before the load
    t += 6000; a.book.TellAll(); Carry(t, a, b); for (int i = 0; i < 9; ++i) b.Work(t += 1000); assert(b.level[1].size() == 40 && b.level[3].size() == 1);   // asked for all after it
    a.level[1].clear(); a.Smash(t, B(1, 3)); assert(a.book.Out().size() == 1);                                     // put up again without a load
    a.book.Away(); a.Smash(t, B(2, 9)); assert(a.book.Out().empty() && a.book.Here(t)); a.Smash(t += 6000, B(2, 8)); assert(a.book.Out().size() == 1);   // a long load
    GlassBreak none; none.pane = 9; assert(GlassValid(none));
    GlassArg f{0, 0, 6}; const float six = 6; std::memcpy(&f.v, &six, 4); assert(f.Number() == 6);
    // The hit goes along, unless it is nonsense or old news.
    { GlassWire h; assert(GlassUnpack(GlassPack({false, 7, {B(1, 1)}}), h) && h.breaks[0].hit.on && h.breaks[0].hit.flags == 9 && h.breaks[0].hit.v[12] == 12.5f);
      auto x = B(1, 1); x.hit.v[3] = NAN; assert(!GlassUnpack(GlassPack({false, 7, {x}}), h)); x.hit.v[3] = 1e8f; assert(GlassUnpack(GlassPack({false, 7, {x, B(1, 2)}}), h) && !h.breaks[0].hit.on && h.breaks[1].hit.on);
      std::vector<GlassBreak> full(kGlassPerPacket, B(1, 1)); assert(GlassPack({false, 7, full}).size() <= 1024);
      a.book.TellAll(); const auto old = a.book.Out(); assert(!old.empty() && !old[0].hit.on); while (!a.book.Out().empty()) {} }
    // Bad bytes.
    GlassWire g; auto bytes = GlassPack({false, 7, {B(1, 1), B(1, 2)}}); for (size_t n = 0; n < bytes.size(); ++n) assert(!GlassUnpack({bytes.begin(), bytes.begin() + n}, g));
    assert(!GlassUnpack(GlassPack({false, 7, {B(1, 5000)}}), g) && !GlassUnpack(GlassPack({false, 7, {B(0, 1)}}), g)); assert(GlassUnpack(GlassPack({true, 7, {}}), g) && g.ask);
    // Alone.
    SoloGlass s; s.Start(); std::vector<GlassBreak> give; Vec3 far{50, 0, 0}, near{2, 0, 0}; using S = SoloGlass::Say;
    s.Loaded(); assert(s.Tick(t, near, give) == S::None); s.Broke(B(1, 0), {0, 0, 0}); assert(s.Tick(t, near, give) == S::Noted); s.Broke(B(1, 1), {0, 0, 0}); assert(s.Tick(t, near, give) == S::None);
    s.Loaded(); assert(s.Tick(t, near, give) == S::None); s.Away(); t += 9000; assert(s.Tick(t, far, give) == S::None); assert(s.Tick(t += 6100, far, give) == S::GoThere && s.Tick(t, far, give) == S::None); assert(s.Tick(t, near, give) == S::Soon && s.Tick(t + 100, near, give) == S::None);
    assert(s.Tick(t += 5100, near, give) == S::Now && give.size() == 2 && s.Tick(t, near, give) == S::None);
    std::puts("glass: PASS");
}
