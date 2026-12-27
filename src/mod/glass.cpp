// Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), tools/ext/glass.c: the place of
// the hook, the event of a break and its fields, and how a pane is found. Modified 2026-12-27: rewritten
// for this mod; every read of the game's memory is guarded; what is kept and sent is decided in core/glass.h.
// The event comes after the glass is in pieces and does not break it (logs 0c903815, 47b58d99), so the pane is broken with the
// game's own function for it, the one that a level uses for the panes it wants broken from the start (its code read in log 864a5bd9):
// a thing's pieces are at +0x258: how many at +0x14, the first at +0x60, 0x110 each; a piece's +0xC8 has bit 19 when it can break and bit 20 once it did.
// That function is made to be silent (the hit it makes up has the flag 0x20, which skips the effects). What the physics calls for a
// real hit is kNatural(piece, hit); the hits of the moment are in a list: how many at kHits, the first at kHits+18h, 60h each, the hit at +10h.
#include "mod/glass.h"
#include "mod/code_patch.h"
#include "mod/log.h"
#include <atomic>
#include <unordered_map>

namespace coop {
uint8_t* TrampolineSlot(uintptr_t target);   // fiber_hook.cpp
namespace {
constexpr uintptr_t kHandle = 0x84A820, kFind = 0x1B0A970, kPieceOf = 0x1E04AC0, kShatter = 0x1E7AD70, kNatural = 0x1E7ACB0, kHits = 0x92A3600;
constexpr uint32_t kMute = 0x20;
constexpr uint64_t kBreak = 0x2CCC09D462355D58ull;
// mov [rsp+18h],rbx; push rbp,rsi,rdi,r12,r13,r14,r15
constexpr uint8_t kHandleHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
// push rbp,rsi,rdi,r12..r15; sub rsp,30h; lea rbp,[rsp+20h]
constexpr uint8_t kPieceHead[21] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x6C, 0x24, 0x20};
// mov r11,rsp; push rbx; sub rsp,0C0h ... at +1Dh: mov rbx,rcx; mov eax,[rcx+0C8h]; bt eax,13h
constexpr uint8_t kShatterHead[11] = {0x4C, 0x8B, 0xDC, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00}, kShatterAsks[13] = {0x48, 0x8B, 0xD9, 0x8B, 0x81, 0xC8, 0x00, 0x00, 0x00, 0x0F, 0xBA, 0xE0, 0x13};
// mov [rsp+18h],rbx; push rdi; sub rsp,50h ... at +19h: mov rdi,rdx; mov rbx,rcx; mov eax,[rcx+0C8h]; bt eax,13h
constexpr uint8_t kNaturalHead[10] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x50}, kNaturalAsks[16] = {0x48, 0x8B, 0xFA, 0x48, 0x8B, 0xD9, 0x8B, 0x81, 0xC8, 0x00, 0x00, 0x00, 0x0F, 0xBA, 0xE0, 0x13};
using HandleFn = uint64_t (*)(uintptr_t, uintptr_t);
using FindFn = uintptr_t (*)(uint64_t);
using PieceFn = uint32_t (*)(uintptr_t, uint32_t, uint32_t);
using ShatterFn = void (*)(uintptr_t);
struct alignas(16) Hit { float at[4], way[4]; float force; uint32_t flags; uint64_t unknown; float damage, radius, more[2]; float when; uint8_t who, rest[27]; };   // who 0xFF: nobody in particular
static_assert(sizeof(Hit) == 0x60 && offsetof(Hit, damage) == 0x30 && offsetof(Hit, who) == 0x44);
using NaturalFn = uint8_t (*)(uintptr_t, const Hit*);
bool g_natural = false;
uintptr_t g_base = 0, g_target = 0; uint8_t* g_tramp = nullptr; uint8_t g_saved[16]; unsigned g_placeAt = 0;
SRWLOCK g_mu = SRWLOCK_INIT; std::unordered_map<uint64_t, uintptr_t> g_panes; GlassSeen g_ring[512]; unsigned g_count = 0, g_lost = 0;
std::atomic<uint64_t> g_fast[256]{}; std::atomic<uint64_t> g_ours{0}; std::atomic<bool> g_findBad{false};
struct Lock { Lock() { AcquireSRWLockExclusive(&g_mu); } ~Lock() { ReleaseSRWLockExclusive(&g_mu); } };

bool Copy(void* to, uintptr_t from, size_t n) { if (from < 0x10000 || from > 0x7FFFFFFFFFFFull) return false; __try { std::memcpy(to, reinterpret_cast<const void*>(from), n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
template <class T> T Peek(uintptr_t a) { T v{}; if (!Copy(&v, a, sizeof v)) std::memset(&v, 0, sizeof v); return v; }
uint64_t NameOf(uintptr_t pane) { return Peek<uint64_t>(pane + 0xC0); }
bool BrokenNow(uintptr_t pane) { return Peek<uint8_t>(pane + 0x640) & 1; }
uintptr_t Find(uint64_t name) {
    if (g_findBad) return 0;
    uintptr_t p = 0;
    __try { p = reinterpret_cast<FindFn>(g_base + kFind)(name); } __except (EXCEPTION_EXECUTE_HANDLER) { g_findBad = true; return 0; }
    return p && NameOf(p) == name && Peek<uint64_t>(p) ? p : 0;
}
// By who it is, so that a place in memory used again for another one counts as new.
uint64_t Mark(uintptr_t pane, uint64_t name) { return (pane * 0x9E3779B97F4A7C15ull) ^ name ^ 1; }
// The hit that is breaking the pane right now: the only one of the list, or the nearest.
GlassHit HitOf(const Vec3& at) {
    GlassHit best; float least = 6; const auto n = Peek<uint32_t>(g_base + kHits); const auto first = Peek<uintptr_t>(g_base + kHits + 0x18); if (!n || n > 512) return best;
    for (uint32_t i = 0; i < n; ++i) {
        Hit h; if (!Copy(&h, first + 0x60ull * i + 0x10, 0x48)) break;
        GlassHit g; g.on = true; g.flags = h.flags; std::memcpy(g.v, h.at, 32); g.v[8] = h.force; g.v[9] = h.damage; g.v[10] = h.radius; g.v[11] = h.more[0]; g.v[12] = h.more[1];
        if (!g.Sound() || (h.flags & kMute)) continue;
        if (const float d = Distance({h.at[0], h.at[1], h.at[2]}, at); n == 1 || d < least) { least = d; best = g; }
    }
    return best;
}
void Seen(uintptr_t pane, uintptr_t event) {
    const uint64_t name = NameOf(pane), what = Peek<uint64_t>(event); if (!name) return;
    auto& fast = g_fast[(pane >> 5) & 255]; const uint64_t mark = Mark(pane, name);
    if (what != kBreak) {   // any event makes a pane known; nearly all of them end here
        if (fast.load(std::memory_order_relaxed) == mark) return;
        Lock lk; if (g_panes.size() > 8192) g_panes.clear();
        g_panes[name] = pane; fast.store(mark, std::memory_order_relaxed); return;
    }
    if (g_ours.load() == name) return;   // the one we break for the partner; by its name, since the game may go on in another thread
    GlassSeen s; s.thing = pane; s.fresh = !BrokenNow(pane); s.b.pane = name; s.at = g_placeAt ? Peek<Vec3>(pane + g_placeAt) : Vec3{};
    const int n = Peek<int16_t>(event + 0x128); s.b.n = uint8_t(n < 0 ? 0 : n > 3 ? 3 : n);
    for (int i = 0; i < s.b.n; ++i) { const uintptr_t a = event + 0x28 + 0x10 * i; s.b.args[i] = {Peek<uint64_t>(a), Peek<uint32_t>(a + 8), Peek<uint16_t>(a + 12)}; if (!s.b.args[i].Plain() && !s.b.args[i].Whole()) s.b.args[i].v = 0; }
    s.b.hit = HitOf(s.at);
    s.b.piece = s.b.n >= 3 ? s.b.args[2].Number() : kNoPiece;
    Lock lk; if (g_panes.size() > 8192) g_panes.clear();
    g_panes[name] = pane; if (g_count < 512) g_ring[g_count++] = s; else ++g_lost;
}
uint64_t HookedHandle(uintptr_t pane, uintptr_t event) {
    if (pane && event) Seen(pane, event);
    return reinterpret_cast<HandleFn>(g_tramp)(pane, event);
}
struct Pieces { uint32_t n = 0; uintptr_t first = 0; };
Pieces PiecesOf(uintptr_t pane) { Pieces p; const auto of = Peek<uintptr_t>(pane + 0x258); if (of) { p.n = Peek<uint32_t>(of + 0x14); p.first = Peek<uintptr_t>(of + 0x60); } if (p.n > kMostPieces || !p.first) p = {}; return p; }
bool CanBreak(uintptr_t piece) { const auto f = Peek<uint32_t>(piece + 0xC8); return (f >> 19 & 1) && !(f >> 20 & 1) && !(Peek<uint32_t>(piece + 0x58) & 0x10000); }   // as the game asks
bool InPieces(uintptr_t piece) { return Peek<uint32_t>(piece + 0xC8) >> 20 & 1; }
bool Shatter(uint64_t name, uintptr_t piece) {
    bool ok = true; g_ours = name;
    __try { reinterpret_cast<ShatterFn>(g_base + kShatter)(piece); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    g_ours = 0; return ok;
}
bool Natural(uint64_t name, uintptr_t piece, const GlassHit& g) {   // false: it faulted
    Hit h{}; std::memcpy(h.at, g.v, 32); h.force = g.v[8]; h.flags = g.flags & ~kMute; h.damage = g.v[9]; h.radius = g.v[10]; h.more[0] = g.v[11]; h.more[1] = g.v[12]; h.who = 0xFF;
    bool ok = true; g_ours = name;
    __try { reinterpret_cast<NaturalFn>(g_base + kNatural)(piece, &h); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    g_ours = 0; return ok;
}
uint32_t PieceOf(uintptr_t of, uint32_t number) { __try { return reinterpret_cast<PieceFn>(g_base + kPieceOf)(of, number, 0); } __except (EXCEPTION_EXECUTE_HANDLER) { return kNoPiece; } }
} // namespace

bool GlassInstall(uintptr_t base, unsigned placeAt) {
    static bool tried = false; if (tried) return g_target != 0;
    tried = true; g_base = base; g_placeAt = placeAt; uint8_t h[16], p[21], s[11], q[13];
    if (!base || !Copy(h, base + kHandle, 16) || !Copy(p, base + kPieceOf, 21) || !Copy(s, base + kShatter, 11) || !Copy(q, base + kShatter + 0x1D, 13) || std::memcmp(h, kHandleHead, 16) || std::memcmp(p, kPieceHead, 21) || std::memcmp(s, kShatterHead, 11) || std::memcmp(q, kShatterAsks, 13)) { Log("glass: another build of the game, left alone"); return false; }
    { uint8_t a[10], c[16]; g_natural = Copy(a, base + kNatural, 10) && Copy(c, base + kNatural + 0x19, 16) && !std::memcmp(a, kNaturalHead, 10) && !std::memcmp(c, kNaturalAsks, 16); if (!g_natural) Log("glass: the partner's will break without noise"); }
    g_tramp = TrampolineSlot(base + kHandle); if (!g_tramp) { Log("glass: no room for the hook"); return false; }
    std::memcpy(g_tramp, h, 16); uint8_t back[14] = {0xFF, 0x25}; const uintptr_t ret = base + kHandle + 16; std::memcpy(back + 6, &ret, 8); std::memcpy(g_tramp + 16, back, 14);
    uint8_t jump[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; const auto to = reinterpret_cast<uintptr_t>(&HookedHandle); std::memcpy(jump + 2, &to, 8);
    std::memcpy(g_saved, h, 16);
    if (!WriteCodeSafely(reinterpret_cast<void*>(base + kHandle), jump, sizeof jump)) { Log("glass: the hook could not be written"); return false; }
    g_target = base + kHandle; Log("glass: on: what breaks here breaks for the partner, and the other way round"); return true;
}
void GlassRemove() { if (g_target) { WriteCodeSafely(reinterpret_cast<void*>(g_target), g_saved, 16); g_target = 0; } }
std::vector<GlassSeen> GlassTake(unsigned& lost) { Lock lk; std::vector<GlassSeen> v(g_ring, g_ring + g_count); g_count = 0; lost = g_lost; g_lost = 0; return v; }
bool GlassSame(uint64_t name, uintptr_t thing, uintptr_t& found) { found = g_target ? Find(name) : 0; return found && found == thing; }
uintptr_t GameThing(uint64_t name) { return g_target ? Find(name) : 0; }
unsigned GlassKnown() { Lock lk; return unsigned(g_panes.size()); }
GlassDid GlassDo(const GlassBreak& b, uintptr_t* thing) {
    if (!g_target || !GlassValid(b)) return GlassDid::Failed;
    uintptr_t pane = Find(b.pane);
    if (!pane) { { Lock lk; if (const auto i = g_panes.find(b.pane); i != g_panes.end()) pane = i->second; } if (pane && (NameOf(pane) != b.pane || !Peek<uint64_t>(pane))) pane = 0; }
    if (thing) *thing = pane;
    if (!pane) return GlassDid::NotHere;
    const Pieces all = PiecesOf(pane); if (!all.n) return GlassDid::Failed;
    if (Peek<uintptr_t>(Peek<uintptr_t>(pane + 0x80) + 8) != pane) return GlassDid::Failed;   // its handle does not lead back to it: on its way out
    uint32_t at = b.piece == kNoPiece ? kNoPiece : PieceOf(Peek<uintptr_t>(pane + 0x258), b.piece);
    if (at >= all.n) { if (all.n > 1 && b.piece != kNoPiece) return GlassDid::Failed; at = all.n == 1 ? 0 : kNoPiece; }
    int tried = 0, broke = 0, before = 0, loud = 0;
    for (uint32_t i = at == kNoPiece ? 0 : at; i < all.n && (at == kNoPiece || i == at); ++i) {
        const uintptr_t piece = all.first + 0x110ull * i;
        if (InPieces(piece)) { ++before; continue; }
        if (!CanBreak(piece)) continue;
        ++tried;
        if (g_natural && b.hit.on) { if (!Natural(b.pane, piece, b.hit)) { g_natural = false; return GlassDid::Failed; } if (InPieces(piece)) { ++broke; ++loud; continue; } }
        if (!Shatter(b.pane, piece)) return GlassDid::Failed;
        broke += InPieces(piece);
    }
    return loud ? GlassDid::Broke : broke ? GlassDid::Quiet : tried ? GlassDid::Sent : before ? GlassDid::Before : GlassDid::Failed;
}
} // namespace coop
