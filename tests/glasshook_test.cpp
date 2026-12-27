// The part of the glass that touches the game (src/mod/glass.cpp): put on a stretch of memory laid out as the game has it, with the
// same first bytes, and run: what breaks is seen, the partner's is given to the pane, and that one is not told back.
#include "../src/mod/glass.cpp"
#include <cstdarg>
#include <cstdio>
namespace coop {
void Log(const char* f, ...) { va_list a; va_start(a, f); std::vprintf(f, a); va_end(a); std::puts(""); }
uint8_t* g_near; uint8_t* TrampolineSlot(uintptr_t) { return g_near; }
}
using namespace coop;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
struct Pane { alignas(16) uint8_t m[0x700]; uintptr_t slot[2]; };
static Pane g_one, g_two; static int g_handled, g_sent; static uint32_t g_piece; static bool g_find = true;
template <class T> static void Put(uint8_t* m, size_t at, T v) { std::memcpy(m + at, &v, sizeof v); }
static uintptr_t At(const void* p) { return reinterpret_cast<uintptr_t>(p); }
struct Event { alignas(16) uint8_t m[0x140]{}; Event(uint64_t what, uint32_t piece, int n = 3) { Put(m, 0, what); Put<int16_t>(m, 0x128, n); Put(m, 0x28, At(&g_one)); Put<uint16_t>(m, 0x34, 15); Put<uint64_t>(m, 0x38, 1); Put<uint16_t>(m, 0x44, 1); Put<uint64_t>(m, 0x48, piece); Put<uint16_t>(m, 0x54, 2); } };
static uint64_t Handle(uintptr_t pane, uintptr_t event) { ++g_handled; if (Peek<uint64_t>(event) == kBreak) { reinterpret_cast<uint8_t*>(pane)[0x640] |= 1; g_piece = Peek<uint32_t>(event + 0x48); } return 77; }
static uint64_t FakeFind(uint64_t name) { if (!g_find) return 0; return name == NameOf(At(&g_one)) ? At(&g_one) : name == NameOf(At(&g_two)) ? At(&g_two) : 0; }
// Its pieces, as the game has them; the fake of its function breaks one and sends the event, as the real one does.
struct Set { alignas(16) uint8_t head[0x80]; alignas(16) uint8_t piece[3][0x110]; uint32_t number[3]; Pane* of; }; static Set g_sets[2]; static bool g_stuck = false;
static uint32_t FakePieceOf(uint64_t head, uint32_t number, uint32_t from) { for (auto& s : g_sets) if (At(s.head) == head) for (uint32_t i = from; i < Peek<uint32_t>(head + 0x14); ++i) if (s.number[i] == number) return i; return 0xFFFFFFFF; }
static void FakeShatter(uint64_t piece) {
    ++g_sent; if (g_stuck) return;
    for (auto& s : g_sets) for (int i = 0; i < 3; ++i) if (At(s.piece[i]) == piece) { s.piece[i][0xCA] |= 0x10; Event e(kBreak, s.number[i]); reinterpret_cast<HandleFn>(g_base + kHandle)(At(s.of->m), At(e.m)); }
}
static int g_loud = 0; static bool g_soft = false; static Hit g_hit;
static uint8_t FakeNatural(uint64_t piece, const Hit* h) { if (g_soft) return 0; ++g_loud; g_hit = *h; FakeShatter(piece); return 1; }
static void Code(uint8_t* at, std::initializer_list<uint8_t> undo, const void* to) { for (auto b : undo) *at++ = b; *at++ = 0x48; *at++ = 0xB8; std::memcpy(at, &to, 8); at += 8; *at++ = 0xFF; *at++ = 0xE0; }
int main() {
    auto* game = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x92B0000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)); CHECK(game); g_near = game + 0x1000;
    std::memcpy(game + kHandle, kHandleHead, 16); Code(game + kHandle + 16, {0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5F, 0x5E, 0x5D, 0x48, 0x8B, 0x5C, 0x24, 0x18}, reinterpret_cast<void*>(&Handle));
    std::memcpy(game + kPieceOf, kPieceHead, 21); Code(game + kPieceOf + 21, {0x48, 0x83, 0xC4, 0x30, 0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5F, 0x5E, 0x5D}, reinterpret_cast<void*>(&FakePieceOf));
    std::memcpy(game + kShatter, kShatterHead, 11); std::memset(game + kShatter + 11, 0x90, 0x12); std::memcpy(game + kShatter + 0x1D, kShatterAsks, 13); Code(game + kShatter + 0x2A, {0x48, 0x81, 0xC4, 0xC0, 0x00, 0x00, 0x00, 0x5B}, reinterpret_cast<void*>(&FakeShatter));
    std::memcpy(game + kNatural, kNaturalHead, 10); std::memset(game + kNatural + 10, 0x90, 15); std::memcpy(game + kNatural + 0x19, kNaturalAsks, 16); Code(game + kNatural + 0x29, {0x48, 0x83, 0xC4, 0x50, 0x5F, 0x48, 0x8B, 0x5C, 0x24, 0x18}, reinterpret_cast<void*>(&FakeNatural));
    Pane* const panes[2] = {&g_one, &g_two}; for (int k = 0; k < 2; ++k) { auto& s = g_sets[k]; s.of = panes[k]; Put(s.of->m, 0x258, At(s.head)); Put<uint32_t>(s.head, 0x14, k ? 3 : 1); Put(s.head, 0x60, At(s.piece)); for (int i = 0; i < 3; ++i) { s.number[i] = k ? 5 + i : 0; Put<uint32_t>(s.piece[i], 0xC8, 1u << 19); } }
    Code(game + kFind, {}, reinterpret_cast<void*>(&FakeFind));
    uint64_t name = 0x1111; for (Pane* p : {&g_one, &g_two}) { Put<uint64_t>(p->m, 0, 0xABC); Put(p->m, 0xC0, name); name += 0x1111; Put(p->m, 0x80, At(p->slot)); Put<uint32_t>(p->m, 0x94, 5); Put(p->m, 0x40, Vec3{1, 2, 3}); p->slot[1] = At(p->m); }
    const auto call = [&](Pane& p, uint64_t what, uint32_t piece, int n = 3) { Event e(what, piece, n); return reinterpret_cast<HandleFn>(game + kHandle)(At(&p), At(e.m)); };
    CHECK(GlassInstall(At(game), 0x40) && GlassInstall(At(game), 0x40)); unsigned lost = 0;
    CHECK(call(g_one, 123, 0) == 77 && g_handled == 1 && GlassTake(lost).empty() && GlassKnown() == 1);            // any other event
    CHECK(call(g_one, kBreak, 6) == 77 && call(g_one, kBreak, 7) == 77); auto v = GlassTake(lost);
    CHECK(v.size() == 2 && v[0].fresh && !v[1].fresh && v[0].b.pane == 0x1111 && v[0].b.piece == 6 && v[1].b.piece == 7 && v[0].at.z == 3 && v[0].b.args[0].v == 0);
    // As the partner's, through the wire.
    GlassWire g; CHECK(GlassUnpack(GlassPack({false, 1, {v[0].b}}), g)); g.breaks[0].pane = 0x2222;
    CHECK(GlassDo(g.breaks[0]) == GlassDid::Quiet && g_sent == 1 && g_piece == 6 && (g_two.m[0x640] & 1) && GlassTake(lost).empty());   // not told back
    CHECK(g_sets[1].piece[1][0xCA] == 0x18 && g_sets[1].piece[0][0xCA] == 8 && g_sets[1].piece[2][0xCA] == 8);        // that piece and no other
    CHECK(GlassDo(g.breaks[0]) == GlassDid::Before && g_sent == 1);
    { GlassBreak b = g.breaks[0]; b.piece = 99; CHECK(GlassDo(b) == GlassDid::Failed); b.piece = 7; g_stuck = true; CHECK(GlassDo(b) == GlassDid::Sent); g_stuck = false; Put<uint32_t>(g_sets[1].piece[2], 0x58, 0x10000); CHECK(GlassDo(b) == GlassDid::Failed); Put<uint32_t>(g_sets[1].piece[2], 0x58, 0); }
    uintptr_t f = 0; CHECK(GlassSame(0x2222, At(&g_two), f) && !GlassSame(0x2222, At(&g_one), f));
    g_find = false; g_two.m[0x640] = 0; g_sets[1].piece[1][0xCA] = 8; call(g_two, 123, 0); CHECK(GlassDo(g.breaks[0]) == GlassDid::Quiet);         // by having seen it
    Put<uint64_t>(g_two.m, 0xC0, 0x9999); CHECK(GlassDo(g.breaks[0]) == GlassDid::NotHere);                         // that memory is another one's now
    Put<uint64_t>(g_two.m, 0xC0, 0x2222); g_two.slot[1] = 0; CHECK(GlassDo(g.breaks[0]) == GlassDid::Failed); g_two.slot[1] = At(g_two.m);
    GlassTake(lost); for (int i = 0; i < 600; ++i) call(g_one, kBreak, i); CHECK(GlassTake(lost).size() == 512 && lost == 88);
    { GlassBreak all; all.pane = 0x2222; g_find = true; CHECK(GlassDo(all) == GlassDid::Quiet && g_sets[1].piece[0][0xCA] == 0x18 && g_sets[1].piece[2][0xCA] == 0x18 && GlassDo(all) == GlassDid::Before); GlassTake(lost); }
    CHECK(call(g_one, kBreak, 0, 0) == 77); v = GlassTake(lost); CHECK(v.size() == 1 && v[0].b.piece == kNoPiece && v[0].b.n == 0);
    // The hit of the moment: the nearest of the list, never a silent one; and given to the partner's pane as it was.
    { static struct { alignas(16) uint8_t m[3][0x60]; } list; for (int i = 0; i < 3; ++i) { const float at[4] = {i == 1 ? 1.5f : i == 2 ? 1.f : 4.f, 2, 3, 1}; std::memcpy(list.m[i] + 0x10, at, 16); Put<float>(list.m[i], 0x24, -1.f); Put<float>(list.m[i], 0x30, 50.f); Put<uint32_t>(list.m[i], 0x34, i == 2 ? 0x70 : 8 + i); Put<float>(list.m[i], 0x40, 30.f); Put<float>(list.m[i], 0x44, .3f); Put<uint8_t>(list.m[i], 0x54, 3); }
      Put<uint32_t>(game, kHits, 3); Put(game, kHits + 0x18, At(list.m)); call(g_one, kBreak, 0); v = GlassTake(lost);
      CHECK(v.size() == 1 && v[0].b.hit.on && v[0].b.hit.flags == 9 && v[0].b.hit.v[0] == 1.5f && v[0].b.hit.v[5] == -1 && v[0].b.hit.v[8] == 50 && v[0].b.hit.v[9] == 30 && v[0].b.hit.v[10] == .3f);
      GlassWire w; CHECK(GlassUnpack(GlassPack({false, 1, {v[0].b}}), w)); auto b = w.breaks[0]; b.pane = 0x2222; b.piece = 6; const auto whole = [] { g_sets[1].piece[1][0xCA] = 8; };
      const int sent = g_sent; whole(); CHECK(GlassDo(b) == GlassDid::Broke && g_loud == 1 && g_sent == sent + 1 && GlassTake(lost).empty());
      CHECK(g_hit.at[0] == 1.5f && g_hit.at[3] == 1 && g_hit.way[1] == -1 && g_hit.force == 50 && g_hit.flags == 9 && g_hit.damage == 30 && g_hit.radius == .3f && g_hit.who == 0xFF && !g_hit.unknown);
      whole(); g_soft = true; CHECK(GlassDo(b) == GlassDid::Quiet && g_loud == 1); g_soft = false; whole(); b.hit = {}; CHECK(GlassDo(b) == GlassDid::Quiet && g_loud == 1);
      Put<uint32_t>(game, kHits, 0); call(g_one, kBreak, 0); v = GlassTake(lost); CHECK(v.size() == 1 && !v[0].b.hit.on); }
    GlassRemove(); CHECK(!std::memcmp(game + kHandle, kHandleHead, 16) && call(g_one, kBreak, 0) == 77 && GlassTake(lost).empty());
    std::puts(bad ? "glasshook: FAILED" : "glasshook: PASS"); return bad != 0;
}
