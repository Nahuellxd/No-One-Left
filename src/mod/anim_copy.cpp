// Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE): the place of the hook, the
// layout of the list and the functions for clips and masks. The prints of those functions are the ones that
// https://github.com/AlienEdam/tlou2-no-return-coop (GPL-3.0) checks. Modified 2026-12-26: the game's own list is always made
// first and stays; the copy is mixed in behind it when it came out whole.
#include "mod/anim_copy.h"
#include "core/animwire.h"
#include "core/session.h"
#include "core/prologue.h"
#include "mod/code_patch.h"
#include "mod/log.h"
#include "mod/sigscan.h"
#include <atomic>
#include <cstdio>
#include <string>
#include <tuple>
#include <emmintrin.h>

namespace coop {
uint8_t* TrampolineSlot(uintptr_t target);   // fiber_hook.cpp
namespace {
using namespace animlist;
constexpr uintptr_t kMake = 0x14427A0, kLookup = 0x167E1F0, kExact = 0x1351A30, kMaskTable = 0x84F8520, kMaskEntry = 0x14F1AC0, kMaskLogin = 0x14F1FC0, kMaskDerive = 0x14F1110;
constexpr uint64_t kBaseLayer = 0x9A7CE19BAA54C278ull;
struct Print { const char* name; uintptr_t rva; uint64_t fnv; unsigned n = 40; };
constexpr Print kPrints[] = {{"list", kMake, 0xA91B066E89C22C92ull}, {"clip", kLookup, 0xB7D35CEF2A1C9B41ull}, {"clip of a rig", kExact, 0x4D7700A15BF6CCB2ull, 32}, {"mask entry", kMaskEntry, 0x5EEF20129A2E857Dull},
                             {"mask login", kMaskLogin, 0xD72C25A9DDC8A730ull}, {"mask derive", kMaskDerive, 0xF121838A94956687ull}};
using MakeFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t);
uintptr_t g_base = 0, g_target = 0; uint8_t* g_tramp = nullptr; uint8_t g_saved[12];
std::atomic<uintptr_t> g_players{0}; std::atomic<unsigned> g_from{0};
std::atomic<unsigned long long> g_takeUntil{0}, g_giveUntil{0}; std::atomic<bool> g_broke{false};
struct Spin {   // a few hundred nanoseconds at most; gives up rather than wait
    std::atomic_flag& f; bool held = false;
    explicit Spin(std::atomic_flag& flag, int tries = 4000) : f(flag) { while (tries--) { if (!f.test_and_set(std::memory_order_acquire)) { held = true; return; } _mm_pause(); } }
    ~Spin() { if (held) f.clear(std::memory_order_release); }
};
std::atomic_flag g_takeBusy = ATOMIC_FLAG_INIT, g_giveBusy = ATOMIC_FLAG_INIT, g_pubBusy = ATOMIC_FLAG_INIT, g_trackBusy = ATOMIC_FLAG_INIT;
List g_made, g_pub, g_in, g_out; uint32_t g_raw[kMaxDwords]; PoseHead g_pubHead; bool g_pubNew = false;   // jobs have small stacks
PoseTrack g_track; List g_sent, g_got; List g_last, g_more; uint32_t g_own[kMaxDwords], g_lastRig = 0; Fade g_fade; int g_good = 0;   // g_good: frames in a row that could be shown
std::atomic<unsigned> g_hers{0}, g_mixed{0}, g_full{0}, g_slots{0}, g_cut[static_cast<int>(Join::kCount)]{}; std::atomic<uint32_t> g_cutSlots{0};
std::atomic<unsigned> g_packed{0}, g_packedBytes{0}, g_tooLong{0}, g_received{0}, g_unread{0}, g_empty{0}, g_leftClips{0}; std::atomic<uint64_t> g_leftName{0};
struct MaskRow { std::atomic<uint64_t> name{0}; uint32_t rig = 0; std::atomic<int> state{0}; uint32_t number = 0; };   // state: 0 asked, 1 known, 2 refused
MaskRow g_masks[192];
std::atomic<uint32_t> g_missRig{0}; std::atomic<int> g_missing{0};
struct Tally { std::atomic<unsigned> frames{0}, whole{0}, bad[5]{}; std::atomic<uint64_t> last[5]{}; };
Tally g_take, g_give;
std::atomic<uint32_t> g_rigs[4]{}, g_shape[5]{};   // both rigs and hierarchies; the list's own head, once

template <class T> T Peek(uintptr_t a) {
    T v{}; if (a < 0x10000 || a > 0x7FFFFFFFFFFFull) return v;
    __try { std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v); } __except (EXCEPTION_EXECUTE_HANDLER) { std::memset(&v, 0, sizeof v); }
    return v;
}
bool Copy(void* to, const void* from, size_t n) { __try { std::memcpy(to, from, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
// The game moves characters in memory, so they are looked up by their handle each time.
uintptr_t ControlOf(unsigned index) {
    const uintptr_t tab = g_players.load(); if (!tab) return 0;
    const uintptr_t node = Peek<uintptr_t>(tab + 16ull * index), proc = node ? Peek<uintptr_t>(node + 8) : 0;
    const uint32_t id = Peek<uint32_t>(tab + 16ull * index + 8);
    return proc && id && Peek<uint32_t>(proc + 148) == id ? Peek<uintptr_t>(proc + 0x1B8) : 0;
}
uintptr_t TableOf(uintptr_t control) {
    const uint32_t n = Peek<uint32_t>(control + 0x20); const uintptr_t rows = Peek<uintptr_t>(control + 0x28);
    for (uint32_t i = 0; rows && i < n && i < 128; ++i)
        if (Peek<uint64_t>(rows + 32ull * i) == kBaseLayer) { const uintptr_t layer = Peek<uintptr_t>(rows + 32ull * i + 8); return layer ? Peek<uintptr_t>(layer + 0x10) : 0; }
    return 0;
}
uint32_t HierarchyOf(uintptr_t rig) { const uintptr_t h = Peek<uintptr_t>(rig + 0x50); return h ? Peek<uint32_t>(h + 4) : 0; }
uintptr_t MaskEntry(uint32_t number) {
    __try { return reinterpret_cast<uintptr_t (*)(uintptr_t, uint32_t)>(g_base + kMaskEntry)(g_base + kMaskTable, number); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_broke = true; return 0; }
}
uintptr_t FindClip(uintptr_t table, uint64_t name) {
    alignas(16) uint8_t out[32] = {};
    __try { reinterpret_cast<void* (*)(uintptr_t, void*, uint64_t)>(g_base + kLookup)(table, out, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_broke = true; return 0; }
    uintptr_t at; std::memcpy(&at, out + 16, 8); return at;
}
// By the name and the rig the clip was made for: the game keeps them under both, and a body also plays clips of other rigs, which
// its own table does not have (log 7066be19: most frames of the clone refused for that).
uintptr_t ExactClip(uint32_t rig, uint64_t name) {
    if (!rig) return 0;
    alignas(16) uint8_t out[32] = {};
    __try { reinterpret_cast<void* (*)(void*, uint32_t, uint64_t)>(g_base + kExact)(out, rig, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_broke = true; return 0; }
    uintptr_t at; std::memcpy(&at, out + 16, 8);
    return at && Peek<uint64_t>(at + 0x18) == name && Peek<uint32_t>(at + 0x50) == rig && Peek<uintptr_t>(at + 0x38) ? at : 0;
}
bool DeriveMask(uintptr_t rig, uint32_t number, uint64_t* factors, uint64_t* counts) {
    __try { reinterpret_cast<float (*)(uintptr_t, uintptr_t, int, float, uint64_t*, uint64_t*, float)>(g_base + kMaskDerive)(g_base + kMaskTable, rig, static_cast<int>(number), 1.f, factors, counts, 1.f); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_broke = true; return false; }
}
uint32_t LoginMask(uint64_t name, uintptr_t data) {
    __try { return reinterpret_cast<uint32_t (*)(uintptr_t, uint64_t, uintptr_t)>(g_base + kMaskLogin)(g_base + kMaskTable, name, data); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_broke = true; return ~0u; }
}
void Count(Tally& t, Why w) {
    ++t.frames; if (w.bad == Bad::None) { ++t.whole; return; }
    const int i = static_cast<int>(w.bad); ++t.bad[i]; t.last[i] = w.what;
}
void Take(uintptr_t ctx, uintptr_t cmds, uint32_t begin) {
    Spin busy(g_takeBusy, 1); if (!busy.held) return;
    const uint32_t end = Peek<uint32_t>(cmds + 12); const uintptr_t buf = Peek<uintptr_t>(cmds), rig = Peek<uintptr_t>(ctx);
    if (!buf || end <= begin || end - begin > kMaxDwords || !Copy(g_raw, reinterpret_cast<void*>(buf + 4ull * begin), 4ull * (end - begin))) { Count(g_take, {Bad::Shape, end - begin}); return; }
    if (!g_shape[4].exchange(1)) for (int i = 0; i < 4; ++i) g_shape[i] = Peek<uint32_t>(cmds + 8 + 4ull * i);
    g_rigs[0] = Peek<uint32_t>(rig + 0x34); g_rigs[1] = HierarchyOf(rig);
    const Why w = MakePortable(g_raw, end - begin, g_made, [](uint64_t at, uint32_t& of) { of = Peek<uint32_t>(at + 0x50); return Peek<uint64_t>(at + 0x18); },
                               [](uint32_t number) { const uintptr_t e = MaskEntry(number); return e ? Peek<uint64_t>(e + 8) : 0ull; });
    Count(g_take, w);
    if (w.bad != Bad::None) return;   // the one before goes on being used for a moment
    Spin pub(g_pubBusy); if (!pub.held) return;
    g_pub.n = g_made.n; std::memcpy(g_pub.d, g_made.d, 4ull * g_made.n); g_pubHead = {static_cast<uint32_t>(NowMs()), g_rigs[0].load()}; g_pubNew = true;
}
bool Mask(uint64_t name, uintptr_t rig, MaskParts& out) {
    const uint32_t id = Peek<uint32_t>(rig + 0x34);
    for (auto& r : g_masks) {
        const uint64_t have = r.name.load(std::memory_order_acquire);
        if (!have) { r.rig = id; r.state = 0; r.name.store(name, std::memory_order_release); return false; }   // the script tick asks the game for it
        if (have != name || r.rig != id) continue;
        if (r.state.load(std::memory_order_acquire) != 1) return false;
        const uintptr_t e = MaskEntry(r.number);
        if (!e || Peek<uint64_t>(e + 8) != name || Peek<uint32_t>(e) != id) { r.state = 0; return false; }
        out.number = r.number;
        return DeriveMask(rig, r.number, &out.factors, &out.counts);
    }
    return false;
}
// The pose received, with her own clips and masks. False, and counted, when it cannot be shown on her.
bool Ready(const List& in, uint32_t rigSent, uintptr_t table, uintptr_t rig, uint32_t hier, bool count) {
    if (rigSent != g_rigs[2]) { if (count) Count(g_give, {Bad::Shape, rigSent}); return false; }   // another body: its clips are not for this one
    Left left;
    const Why w = Rebuild(in, g_out, [&](uint64_t name, uint32_t of) -> uint64_t {
        if (const uintptr_t exact = ExactClip(of, name)) return exact;
        const uintptr_t at = FindClip(table, name), data = at ? Peek<uintptr_t>(at + 0x38) : 0;
        const uint32_t h = data ? Peek<uint32_t>(data + 4) : 0;
        if (at && Peek<uint64_t>(at + 0x18) == name && data && h == hier) return at;   // what the game itself compares
        g_missRig = of; g_missing = !at ? 1 : !data ? 2 : h != hier ? 3 : 4;
        return 0;
    }, [&](uint64_t name, MaskParts& m) { return Mask(name, rig, m); }, &left);
    if (count) { if (left.clips) { ++g_leftClips; g_leftName = left.name; } Count(g_give, w); }
    return w.bad == Bad::None && !g_broke;
}
// 0: she keeps what the game made for her, with or without something mixed in; else where the list in its place is.
uintptr_t Give(uintptr_t control, uintptr_t ctx, uintptr_t cmds, uint32_t begin) {
    Spin busy(g_giveBusy, 1); if (!busy.held) return 0;
    const double now = static_cast<double>(NowMs());
    const uint32_t end = Peek<uint32_t>(cmds + 12), room = Peek<uint32_t>(cmds + 8);
    const uintptr_t buf = Peek<uintptr_t>(cmds), rig = Peek<uintptr_t>(ctx), table = TableOf(control); const uint32_t hier = HierarchyOf(rig);
    g_rigs[2] = Peek<uint32_t>(rig + 0x34); g_rigs[3] = hier;
    if (!buf || end <= begin || !table || !hier || room < end || room > 0x1000000) { Count(g_give, {Bad::Shape, 1}); return 0; }
    bool some = false; uint32_t rigSent = 0;
    { Spin track(g_trackBusy); some = track.held && g_track.At(now, g_in); rigSent = g_track.Rig(); }
    if (!some) ++g_empty;
    const bool there = some && Ready(g_in, rigSent, table, rig, hier, true);
    if (there) { g_last.n = g_in.n; std::memcpy(g_last.d, g_in.d, 4ull * g_in.n); g_lastRig = rigSent; g_good = std::min(g_good + 1, 100); } else g_good = 0;
    const float weight = g_fade.Go(now, there && g_good > 3);
    if (weight <= 0.f) { ++g_hers; return 0; }
    if (!there && (!g_last.n || !Ready(g_last, g_lastRig, table, rig, hier, false))) { g_fade.weight = 0; ++g_hers; return 0; }   // on the way out, the last one there was
    const uint32_t own = end - begin;
    if (weight < 1.f) {   // on the way: hers stays as the game made it, the other's goes behind it
        uint32_t slots = 0;
        Join how = own <= kMaxDwords && Copy(g_own, reinterpret_cast<void*>(buf + 4ull * begin), 4ull * own) ? Merge(g_own, own, g_out, weight, g_more, slots) : Join::Own;
        if (how == Join::Done && end - 2 + g_more.n > room) how = Join::Room;
        if (how == Join::Done) {
            auto* to = reinterpret_cast<uint32_t*>(buf); const uint32_t last = end - 2 + g_more.n;
            // What goes past her list first, then what joins it: if the first cannot be written, hers is still whole.
            if (!Copy(to + end, g_more.d + 2, 4ull * (g_more.n - 2)) || !Copy(to + begin + 1, &slots, 4) || !Copy(to + end - 2, g_more.d, 8) || !Copy(reinterpret_cast<void*>(cmds + 12), &last, 4)) { g_broke = true; return 0; }
            if (slots > g_slots) g_slots = slots;
            ++g_mixed; return 0;
        }
        ++g_cut[static_cast<int>(how)]; g_cutSlots = own > 1 && own <= kMaxDwords ? g_own[1] << 16 | (g_out.d[1] & 0xFFFF) : 0;
        if (weight < 0.5f) return 0;   // cannot be mixed: from one to the other at the middle
    }
    // All of it: in place of hers (v8.25, seen to work).
    if (begin + g_out.n > room) { Count(g_give, {Bad::Shape, 2}); return 0; }
    auto* to = reinterpret_cast<uint32_t*>(buf) + begin;
    if (g_out.n > own && !Copy(to + own, g_out.d + own, 4ull * (g_out.n - own))) { g_broke = true; return 0; }
    Copy(to, g_out.d, 4ull * (g_out.n < own ? g_out.n : own));
    const uint32_t last = begin + g_out.n, zero = 0; const uint64_t none = 0;
    Copy(reinterpret_cast<void*>(cmds + 12), &last, 4); Copy(reinterpret_cast<void*>(cmds + 16), &none, 8); Copy(reinterpret_cast<void*>(cmds + 24), &zero, 4);
    ++g_full;
    return buf + 4ull * (begin + 1ull);
}
// ---- our own animations. Behind the list the game made: keep its result (Capture), take ours (Restore), mix. So ours begins from
// the pose the game had one frame before, and the face, the fingers and what she carries stay the game's. The two steps and the
// four fields they read are as Twelve Weeks found them (winmm/src/net/anim/anim-rx.cpp).
struct Sub { void* joints; void* floats; void* masks; uint32_t id; uint32_t pad; };
constexpr int kRing = 4, kFloatBytes = 4 * 4096 + 64, kMaskBytes = 16 * 1032;
struct Kept { alignas(16) bodypose::Row rows[bodypose::kMaxRows + 2]; alignas(16) uint8_t floats[kFloatBytes]; alignas(16) uint8_t masks[kMaskBytes]; Sub sub; };
struct Own {
    std::atomic<unsigned long long> until{0}; std::atomic_flag busy = ATOMIC_FLAG_INIT; bool ready = false, refused = false; uintptr_t rigAt = 0;
    bodypose::Rig rig; bodypose::Order order; bodypose::Actor actor; int floats = 0, masks = 0; bodypose::Grab grab; double grabAt = 0; std::atomic<unsigned> grabbed{0};
    Kept kept[kRing], ours[kRing]; unsigned turn = 0; bool has[kRing] = {}; double hadAt = 0;
    std::atomic<unsigned> shown{0}, waited{0}, unfit{0}, noRoom{0}; std::atomic<unsigned long long> shownAt{0}; std::atomic<uint64_t> mask{0}, mask2{0}; std::atomic<int> odd{0}, oddAt{-1}, still{0}; bodypose::Row good[bodypose::kMaxRows], oddRow; std::atomic<bool> oddNew{false}; std::atomic<float> hips{0};
};
Own g_mine[2]; std::atomic<bool> g_ownBroke{false}, g_ownAny{false};
bool Sound(const bodypose::Row& r) {
    float l = 0; for (float v : r.q) l += v * v;
    if (!(l > 0.95f && l < 1.05f)) return false;
    for (int k = 0; k < 3; ++k) if (!(r.p[k] > -500 && r.p[k] < 500) || !(r.scale[k] > -100 && r.scale[k] < 100)) return false;
    return true;
}
// The game keeps only the joints a pose has (Capture) and leaves the others as they were, so what it writes into begins as the
// rest pose, as in Twelve Weeks. v8.32 left it empty and took every pose for broken (log e95e8cfc).
void Seed(Own& o, const std::vector<uint8_t>& floats) {
    for (auto* set : {o.kept, o.ours}) for (int i = 0; i < kRing; ++i) {
        std::memcpy(set[i].rows, o.rig.rest, sizeof(bodypose::Row) * o.rig.n); std::memset(set[i].masks, 0, sizeof set[i].masks); std::memset(set[i].floats, 0, sizeof set[i].floats);
        if (!floats.empty()) std::memcpy(set[i].floats, floats.data(), std::min(floats.size(), sizeof set[i].floats));
    }
    std::memcpy(o.good, o.rig.rest, sizeof(bodypose::Row) * o.rig.n); for (bool& h : o.has) h = false;
}
void ShowOwn(Own& o, uintptr_t ctx, uintptr_t cmds, uint32_t begin) {
    Spin busy(o.busy, 200); if (!busy.held || !o.ready || o.refused) return;
    const uintptr_t rig = Peek<uintptr_t>(ctx), buf = Peek<uintptr_t>(cmds); const uint32_t room = Peek<uint32_t>(cmds + 8), end = Peek<uint32_t>(cmds + 12);
    if (HierarchyOf(rig) != o.rig.id || !buf || end < begin + 4 || room < end || room > 0x1000000) { ++o.unfit; return; }
    uint32_t head[2], last[2];
    if (!Copy(head, reinterpret_cast<void*>(buf + 4ull * begin), 8) || !Copy(last, reinterpret_cast<void*>(buf + 4ull * (end - 2)), 8) || head[0] != (2u << 16 | animlist::Header) || last[0] != (2u << 16 | End) || !head[1] || head[1] > 80) { ++o.unfit; return; }
    const double now = static_cast<double>(NowMs());
    bodypose::Pose pose; float weight = 0; const bool on = o.actor.Go(now, o.order, pose, weight);
    const float into = static_cast<float>(now - o.grabAt) / 1000.f; const bool grab = !on && o.grab.kind != bodypose::Grab::None && into < o.grab.Length();
    if (!on && !grab && o.order.what == bodypose::Order::None) return;
    if (grab) weight = bodypose::GrabShown(o.grab, into);
    if (end + 14 > room) { ++o.noRoom; return; }
    if (now - o.hadAt > 200) for (bool& h : o.has) h = false;
    o.hadAt = now;
    const unsigned k = o.turn++ % kRing, before = (k + kRing - 1) % kRing;
    uint32_t add[16]; unsigned n = 0; const uint32_t slot = head[1];
    const auto step = [&](uint32_t kind, uint32_t at, const Sub* s) { add[n] = 4u << 16 | kind; add[n + 1] = at; Put64(add + n + 2, reinterpret_cast<uint64_t>(s)); n += 4; };
    Kept& to = o.kept[k]; to.sub = {to.rows, to.floats, to.masks, o.rig.id, 0};
    step(Capture, 0, &to.sub);
    Kept& from = o.kept[before]; Kept& mine = o.ours[k];
    o.has[k] = true;
    if ((on || grab) && o.has[before]) {
        std::memcpy(mine.rows, from.rows, sizeof(bodypose::Row) * o.rig.n); std::memcpy(mine.floats, from.floats, o.floats); std::memcpy(mine.masks, from.masks, o.masks);
        // The face comes out of the mixing with turns that are not of length 1: made so. v8.33 took those for broken and gave them
        // the rest pose, some 70 joints that changed from frame to frame (log 2f74458d). What makes no sense at all (it still happens, log
        // 93a32ffb) keeps what it had when it last did: nothing of the face jumps to its rest pose and back.
        for (int i = 0; i < o.rig.n; ++i) { float* q = mine.rows[i].q; const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); if (l > 0.05f && l < 20) for (int k = 0; k < 4; ++k) q[k] /= l; }
        int odd = 0, oddAt = -1, still = 0;
        for (int i = 0; i < o.rig.n; ++i) { if (!Sound(mine.rows[i])) { if (!odd++) { oddAt = i; if (!o.oddNew) { o.oddRow = from.rows[i]; o.oddNew = true; } } mine.rows[i] = o.good[i]; } else { o.good[i] = mine.rows[i]; still += !std::memcmp(&mine.rows[i], &o.rig.rest[i], sizeof mine.rows[i]); } }
        o.odd = odd; o.oddAt = oddAt; o.still = still;
        if (grab) bodypose::SolveGrab(o.rig, o.grab, into, mine.rows); else bodypose::Solve(o.rig, pose, mine.rows);
        bool some = false; for (int i = 0; i < o.masks; ++i) some |= mine.masks[i] != 0;
        if (!some) std::memset(mine.masks, 0xFF, o.masks);   // it may come out empty (Twelve Weeks): then all of ours counts
        bool whole = true; for (int i = 0; i < o.rig.n; ++i) whole &= Sound(mine.rows[i]);
        if (whole) {
            mine.sub = {mine.rows, mine.floats, mine.masks, o.rig.id, 0}; uint64_t m[2]; std::memcpy(m, from.masks, 16); o.mask = m[0]; o.mask2 = m[1]; o.hips = pose.hips.y * o.rig.size;
            step(Restore, slot, &mine.sub);
            add[n] = 6u << 16 | Blend; add[n + 1] = 0; add[n + 2] = slot; add[n + 3] = 0; add[n + 4] = 1; std::memcpy(add + n + 5, &weight, 4); n += 6;
        } else ++o.waited;
    } else ++o.waited;
    const bool showing = n > 4; std::memcpy(add + n, last, 8); n += 2;
    const uint32_t stop = end - 2 + n, slots = slot + 1; auto* at = reinterpret_cast<uint32_t*>(buf);
    // What lies past the game's list first: if that cannot be written, its list is still whole.
    if (!Copy(at + end, add + 2, 4ull * (n - 2)) || !Copy(at + begin + 1, &slots, 4) || !Copy(at + end - 2, add, 8) || !Copy(reinterpret_cast<void*>(cmds + 12), &stop, 4)) { g_ownBroke = true; return; }
    if (showing) { ++(grab ? o.grabbed : o.shown); o.shownAt = GetTickCount64(); }
}
uintptr_t HookedMake(uintptr_t control, uintptr_t ctx, uintptr_t cmds) {
    int role = 0;
    if (!g_broke.load(std::memory_order_relaxed) && control) {
        const auto now = GetTickCount64();
        role = (now < g_takeUntil.load(std::memory_order_relaxed) && control == ControlOf(g_from) ? 1 : 0) | (now < g_giveUntil.load(std::memory_order_relaxed) && control == ControlOf(1) ? 2 : 0);
    }
    int own = -1;
    if (g_ownAny.load(std::memory_order_relaxed) && !g_ownBroke.load(std::memory_order_relaxed) && control) {
        const auto now = GetTickCount64();
        for (int i = 0; i < 2 && own < 0; ++i) if (now < g_mine[i].until.load(std::memory_order_relaxed) && control == ControlOf(i)) own = i;
    }
    const uint32_t begin = role || own >= 0 ? Peek<uint32_t>(cmds + 12) : 0;
    const uintptr_t r = reinterpret_cast<MakeFn>(g_tramp)(control, ctx, cmds);
    if (role & 1) Take(ctx, cmds, begin);
    uintptr_t given = 0;
    if (role & 2) given = Give(control, ctx, cmds, begin);
    if (own >= 0) ShowOwn(g_mine[own], ctx, cmds, begin);
    return given ? given : r;
}
bool Install() {
    const auto image = MainModule(); g_base = image.base;
    for (const auto& p : kPrints) {
        uint8_t b[40]; uint64_t h = 0xCBF29CE484222325ull;
        if (p.rva + 40 > image.size || !SafeRead(g_base + p.rva, b, sizeof b)) return false;
        for (unsigned i = 0; i < p.n; ++i) h = (h ^ b[i]) * 0x100000001B3ull;
        if (h != p.fnv) { Log("animcopy: '%s' at +0x%llx is not the known function, not used", p.name, static_cast<unsigned long long>(p.rva)); return false; }
    }
    uint8_t head[40]; const uintptr_t target = g_base + kMake;
    if (!SafeRead(target, head, sizeof head)) return false;
    const size_t whole = WholeInstructions(head, sizeof head, 12);
    uint8_t* tramp = whole ? TrampolineSlot(target) : nullptr;
    if (!tramp) {
        std::string hex; char t[4]; for (uint8_t x : head) { snprintf(t, sizeof t, "%02x", x); hex += t; }
        Log("animcopy: the function begins in a way not known, not used: %s", hex.c_str()); return false;
    }
    std::memcpy(tramp, head, whole);
    uint8_t back[14] = {0xFF, 0x25}; const uintptr_t on = target + whole; std::memcpy(back + 6, &on, 8); std::memcpy(tramp + whole, back, sizeof back);
    FlushInstructionCache(GetCurrentProcess(), tramp, whole + sizeof back);
    uint8_t jump[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; const auto mine = reinterpret_cast<uintptr_t>(&HookedMake); std::memcpy(jump + 2, &mine, 8);
    std::memcpy(g_saved, head, sizeof g_saved); g_tramp = tramp;
    if (!WriteCodeSafely(reinterpret_cast<void*>(target), jump, sizeof jump)) return false;
    g_target = target;
    return true;
}
bool InstallOnce() {
    static bool tried = false;
    if (!std::exchange(tried, true)) Log("animcopy: %s (based on Twelve Weeks by Kellie, github.com/kelliex3/Twelve-Weeks)", Install() ? "ready" : "not available");
    return g_target != 0;
}
// The joints of this body: names, parents and rest pose, where Twelve Weeks reads them in the game's files (tools/part1/p1_skel.py,
// tools/features/skw.py); in memory they lie the same way. false with a word when anything does not fit.
uint64_t NameHash(const char* s) { uint64_t h = 0xCBF29CE484222325ull; for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 0x100000001B3ull; return h; }
bool ReadRig(uintptr_t rig, bodypose::Rig& g, int& floats, int& masks, std::string& what) {
    using namespace bodypose;
    const uintptr_t h = Peek<uintptr_t>(rig + 0x50), names = Peek<uintptr_t>(rig + 0x68); const uint32_t all = Peek<uint32_t>(rig + 0x44);
    g.id = h ? Peek<uint32_t>(h + 4) : 0; g.n = h ? Peek<uint16_t>(h + 0x12) : 0; const int nf = Peek<uint16_t>(h + 0x14), nv = Peek<uint16_t>(h + 0x18);
    char t[160]; snprintf(t, sizeof t, "hierarchy %08x, joints %u, moving %d, floats %d, groups %d", g.id, all, g.n, nf, nv); what = t;
    if (!g.id || g.n < kJoints - 8 || g.n > kMaxRows || all < uint32_t(g.n) || all > 4096 || nf > 4096 || nv < 1 || nv > 1024 || !names) return false;
    floats = 4 * nf; masks = 16 * (nv + 2);
    const uint32_t rest = Peek<uint32_t>(h + 0x20), tree = Peek<uint32_t>(h + 0x3C);
    if (!rest || !tree || rest > 0x1000000 || tree > 0x1000000 || !Copy(g.rest, reinterpret_cast<void*>(h + rest), sizeof(Row) * g.n)) { what += ", no rest pose"; return false; }
    const uintptr_t ho = h + tree + 20, ps = ho + 4 + Peek<uint32_t>(ho) - 24;
    std::vector<int> parent(all), row(all, -1);
    for (uint32_t i = 0; i < all; ++i) { parent[i] = Peek<int32_t>(ps + 16ull * i + 4); if (parent[i] < -1 || parent[i] >= int(all)) { what += ", parents out of range"; return false; } }
    for (auto& a : g.at) a = -1;
    struct Other { int joint; const char* name; int row = -1; } others[] = {{FingerL, "l_indexa"}, {FingerL, "l_middleb"}, {ThumbL, "l_thumbb"}, {BallL, "l_toe"}, {FingerR, "r_indexa"}, {FingerR, "r_middleb"}, {ThumbR, "r_thumbb"}, {BallR, "r_toe"}};   // as good for telling how a hand or a foot lies
    std::memset(g.finger, -1, sizeof g.finger); constexpr const char* digits[5] = {"index", "middle", "ring", "pinky", "thumb"};
    int next = 0; std::string found;
    for (uint32_t i = 0; i < all && next < g.n; ++i) {   // the moving ones: those under the first joint, in their order
        int up = int(i), guard = 0; while (parent[up] >= 0 && guard++ < 64) up = parent[up];
        if (up != 0) continue;
        row[i] = next;
        char name[48] = {}; const uintptr_t s = Peek<uintptr_t>(names + 16ull * i + 8); if (s) Copy(name, reinterpret_cast<void*>(s), sizeof name - 1);
        for (int j = 0; j < kJoints; ++j) if (!std::strcmp(name, kNames[j]) || Peek<uint64_t>(names + 16ull * i) == NameHash(kNames[j])) { g.at[j] = int16_t(next); snprintf(t, sizeof t, " %s=%u", name, i); found += t; }
        if ((name[0] == 'l' || name[0] == 'r') && name[1] == '_') for (int f = 0; f < 5; ++f) { const size_t n = std::strlen(digits[f]); if (!std::strncmp(name + 2, digits[f], n) && name[n + 2] >= 'a' && name[n + 2] <= 'c' && !name[n + 3]) g.finger[name[0] == 'r'][f][name[n + 2] - 'a'] = int16_t(next); }
        for (auto& x : others) if (!std::strcmp(name, x.name)) x.row = next;
        if (i < 6) { snprintf(t, sizeof t, " (%u '%s' under %d)", i, name, parent[i]); found += t; }
        ++next;
    }
    for (uint32_t i = 0; i < all; ++i) if (row[i] >= 0) g.parent[row[i]] = int16_t(parent[i] < 0 ? -1 : row[parent[i]]);
    what += ", in order " + std::to_string(next) + ":" + found;
    for (const auto& x : others) if (g.at[x.joint] < 0 && x.row >= 0) g.at[x.joint] = int16_t(x.row);
    if (next != g.n) { what += ", the count does not fit"; return false; }
    if (const char* w = g.Finish()) { what += std::string(", refused: ") + w; return false; }
    snprintf(t, sizeof t, "; hips joint %d, size %.3f, looks %s, fingers %s", g.hips, g.size, g.turned ? "back" : "ahead", g.fingers[0] && g.fingers[1] ? "yes" : "no"); what += t;
    return true;
}
} // namespace

bool OwnPoseShown(unsigned index) { return index < 2 && GetTickCount64() - g_mine[index].shownAt < 150; }
bool OwnPoseTick(unsigned index, uintptr_t players, uintptr_t proc, const bodypose::Order& order) {
    if (index > 1 || !players || g_ownBroke || !InstallOnce()) { static bool told = false; if (g_ownBroke && !std::exchange(told, true)) Log("ownpose: an error inside, not used again"); return false; }
    Own& o = g_mine[index]; const uintptr_t data = proc ? Peek<uintptr_t>(proc + 0x1C0) : 0, rig = data ? Peek<uintptr_t>(data + 0x28) : 0;
    if (!rig) return false;
    if ((!o.ready && !o.refused) || rig != o.rigAt || (o.ready && HierarchyOf(rig) != o.rig.id)) {
        static bodypose::Rig read; int floats = 0, masks = 0; std::string what; const bool ok = ReadRig(rig, read, floats, masks, what);
        Log("ownpose: body %u: %s: %s", index, ok ? "fits" : "does NOT fit", what.c_str());
        if (!ok) for (const auto& [name, at, size] : {std::tuple<const char*, uintptr_t, int>{"body", rig, 144}, {"joints", Peek<uintptr_t>(rig + 0x50), 80}, {"names", Peek<uintptr_t>(rig + 0x68), 64}}) {
            std::string hex; char t[4]; for (int i = 0; i < size; ++i) { snprintf(t, sizeof t, "%02x", Peek<uint8_t>(at + i)); hex += t; if (i % 8 == 7) hex += ' '; }
            Log("ownpose: %s: %s", name, hex.c_str());
        }
        Spin busy(o.busy, 200000); if (!busy.held) return false;
        o.rig = read; o.floats = floats; o.masks = masks; o.ready = ok; o.refused = !ok; o.rigAt = rig;
        if (ok) {
            const uintptr_t h = Peek<uintptr_t>(rig + 0x50); const uint32_t at = Peek<uint32_t>(h + 0x24); std::vector<uint8_t> rest(floats);
            if (!at || at > 0x1000000 || !floats || !Copy(rest.data(), reinterpret_cast<void*>(h + at), floats)) rest.clear();
            Seed(o, rest);
        }
    }
    if (o.refused) return false;
    { Spin busy(o.busy, 200000); if (busy.held) o.order = order; }
    g_players = players; g_ownAny = true; if (const auto till = GetTickCount64() + 300; o.until < till) o.until = till;   // a hand on its way may need longer
    static unsigned long long rowAt[2] = {}; const auto now = GetTickCount64();
    if (now - rowAt[index] >= 1000 && o.actor.On()) {
        rowAt[index] = now; static int rows = 0;
        if (rows++ < 400) Log("ownpose: body %u does %d: shown in %u frames, waited %u, list unfit %u, no room %u; hips meant at %.2f m, crawl %.2f m/s, partner %.0f deg %.2f m, mask %016llx %016llx, joints as at rest %d, odd %d (first %d)", index, static_cast<int>(order.what), o.shown.exchange(0), o.waited.exchange(0),
            o.unfit.exchange(0), o.noRoom.exchange(0), o.hips.load(), order.speed, order.turn, order.away, static_cast<unsigned long long>(o.mask.load()), static_cast<unsigned long long>(o.mask2.load()), o.still.load(), o.odd.load(), o.oddAt.load());
        static int raw = 0;
        if (o.oddNew && raw < 24) {   // one of those joints as the game gave it: what is wrong with it
            ++raw; const auto r = o.oddRow; Log("ownpose: body %u an odd joint: scale %g %g %g %g turn %g %g %g %g place %g %g %g %g", index, r.scale[0], r.scale[1], r.scale[2], r.scale[3], r.q[0], r.q[1], r.q[2], r.q[3], r.p[0], r.p[1], r.p[2], r.p[3]); o.oddNew = false;
        }
    }
    return true;
}
bool OwnGrab(unsigned index, uintptr_t players, uintptr_t proc, const bodypose::Grab& what) {
    if (index > 1) return false;
    Own& o = g_mine[index]; bodypose::Order now;   // what it is asked to do besides, if anything
    if (GetTickCount64() < o.until) { Spin busy(o.busy, 200000); if (!busy.held) return false; now = o.order; }
    if (!OwnPoseTick(index, players, proc, now)) return false;
    Spin busy(o.busy, 200000); if (!busy.held) return false;
    o.grab = what; o.grabAt = static_cast<double>(NowMs()); o.grabbed = 0; o.until = GetTickCount64() + static_cast<unsigned long long>(what.Length() * 1000) + 300;
    return true;
}
unsigned OwnGrabFrames(unsigned index) { return index < 2 ? g_mine[index].grabbed.load() : 0; }
std::vector<std::vector<uint8_t>> AnimCopyPackets() {
    PoseHead head; static std::vector<uint8_t> pose; static uint8_t number = 0;
    {
        Spin pub(g_pubBusy); if (!pub.held || !g_pubNew) return {};
        g_pubNew = false; head = g_pubHead; g_sent.n = g_pub.n; std::memcpy(g_sent.d, g_pub.d, 4ull * g_pub.n);
    }
    if (!Pack(g_sent, head, pose)) { ++g_tooLong; return {}; }
    ++g_packed; g_packedBytes += static_cast<unsigned>(pose.size());
    return Split(pose, ++number);
}
void AnimCopyReceive(const std::vector<uint8_t>& packed) {
    static PoseJoin join; PoseHead head;
    if (!packed.empty() && packed[0] != kPoseWire) { ++g_unread; return; }
    if (!join.Add(packed)) return;
    if (!Unpack(join.Whole().data(), join.Whole().size(), head, g_got)) { ++g_unread; return; }
    Spin track(g_trackBusy, 100000); if (!track.held) return;
    g_track.Add(static_cast<double>(NowMs()), head, g_got); ++g_received;
}
void AnimCopyTick(bool take, bool give, uintptr_t players, unsigned from, uintptr_t toProc) {
    static bool told = false; static unsigned long long rowAt = 0;
    const auto now = GetTickCount64();
    if ((!take && !give) || !players || g_broke) {
        g_takeUntil = g_giveUntil = 0;
        if (g_broke && !std::exchange(told, true)) Log("animcopy: an error inside, not used again");
        return;
    }
    if (!InstallOnce()) return;
    g_players = players; g_from = from; g_takeUntil = take ? now + 300 : 0; g_giveUntil = give ? now + 300 : 0;
    // The masks she needs, asked of the game here: it takes locks and memory, which the jobs must not.
    const uintptr_t data = toProc ? Peek<uintptr_t>(toProc + 0x1C0) : 0, rig = data ? Peek<uintptr_t>(data + 0x28) : 0; const uint32_t id = rig ? Peek<uint32_t>(rig + 0x34) : 0;
    for (auto& r : g_masks) {
        const uint64_t name = r.name.load(std::memory_order_acquire); if (!name) break;
        if (r.state != 0 || !id || r.rig != id || g_broke) continue;
        r.number = LoginMask(name, data);
        r.state.store(r.number == ~0u ? 2 : 1, std::memory_order_release);
        Log("animcopy: mask %016llx is number %d on her", static_cast<unsigned long long>(name), static_cast<int>(r.number));
    }
    if (now - rowAt >= 2000) {
        rowAt = now; static int rows = 0; if (rows++ > 600) return;
        const auto row = [](Tally& t) {
            char b[260]; snprintf(b, sizeof b, "%u of %u whole; refused: shape %u (%llx), kind %u (%llx), clip %u (%016llx), mask %u (%016llx)", t.whole.exchange(0), t.frames.exchange(0),
                t.bad[1].exchange(0), static_cast<unsigned long long>(t.last[1]), t.bad[2].exchange(0), static_cast<unsigned long long>(t.last[2]), t.bad[3].exchange(0), static_cast<unsigned long long>(t.last[3]),
                t.bad[4].exchange(0), static_cast<unsigned long long>(t.last[4])); return std::string(b);
        };
        const std::string a = row(g_take), b = row(g_give);
        Log("animcopy: taken %s", a.c_str()); Log("animcopy: given %s; rigs %08x/%08x -> %08x/%08x; list head %x %x %x %x; last refused why %d, rig %08x", b.c_str(), g_rigs[0].load(), g_rigs[1].load(), g_rigs[2].load(), g_rigs[3].load(),
            g_shape[0].load(), g_shape[1].load(), g_shape[2].load(), g_shape[3].load(), g_missing.load(), g_missRig.load());
        Log("animcopy: shown: hers %u, both mixed %u, the other's %u, could not be mixed: hers %u, the other's %u, slots %u, room %u (%u and %u); most slots %u", g_hers.exchange(0), g_mixed.exchange(0), g_full.exchange(0),
            g_cut[1].exchange(0), g_cut[2].exchange(0), g_cut[3].exchange(0), g_cut[4].exchange(0), g_cutSlots.load() >> 16, g_cutSlots.load() & 0xFFFF, g_slots.exchange(0));
        const unsigned sent = g_packed.exchange(0), bytes = g_packedBytes.exchange(0);
        Log("animcopy: packets made %u of %u bytes, too long %u, received %u, unreadable %u; frames with nothing to show %u, with a clip left out %u (%016llx)", sent, sent ? bytes / sent : 0, g_tooLong.exchange(0),
            g_received.exchange(0), g_unread.exchange(0), g_empty.exchange(0), g_leftClips.exchange(0), static_cast<unsigned long long>(g_leftName.load()));
    }
}
uintptr_t JointTurnAt(uintptr_t proc, int bone) {
    static uintptr_t rigAt = 0; static bodypose::Rig read; static bool ok = false;
    const uintptr_t data = proc ? Peek<uintptr_t>(proc + 0x1C0) : 0, rig = data ? Peek<uintptr_t>(data + 0x28) : 0, rows = data ? Peek<uintptr_t>(data + 0xE0) : 0; if (!rig || !rows) return 0;
    if (rig != rigAt) { rigAt = rig; int floats = 0, masks = 0; std::string what; ok = ReadRig(rig, read, floats, masks, what); }
    const int row = ok ? read.at[bone] : -1; return row >= 0 && row < read.n ? rows + 48ull * row + 16 : 0;
}
void AnimCopyRemove() {
    g_takeUntil = g_giveUntil = 0; g_ownAny = false;
    if (g_target) { WriteCodeSafely(reinterpret_cast<void*>(g_target), g_saved, sizeof g_saved); g_target = 0; }
}
} // namespace coop
