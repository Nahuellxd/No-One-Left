// The list of steps that makes a character's pose for one frame, made portable and rebuilt for another character.
// Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE). Adapted from its
// winmm/src/net/anim (anim-internal.hpp, anim-tx.cpp, anim-rx.cpp, anim-codec.cpp), modified 2026-12-26: a frame that cannot be
// carried whole is refused (the character then shows the game's own pose), with no stand-in poses. Game-free
// (tests/animlist_test.cpp).
//
// A step is (size in dwords << 16) | kind. The steps pass poses through numbered slots which the game never checks, so nothing
// that fills a slot may be left out or moved.
#pragma once
#include <cstdint>
#include <cstring>

namespace coop::animlist {

constexpr uint32_t kMaxDwords = 1280, kMaxSlots = 64;
enum Kind : uint32_t { Header = 0x03, End = 0x04, Clip = 0x07, Blend = 0x08, Mask = 0x09, Flip = 0x0A, Mirror = 0x0B, JointPose = 0x0C,
                       Empty = 0x0D, Kind0F = 0x0F, Plugin = 0x19, Retarget = 0x1A, NoteLayer = 0x1B, NoteSub = 0x1C, NoteState = 0x1D,
                       Pose20 = 0x20, Restore = 0x21, Capture = 0x22 };
constexpr uint64_t kLegFix = 0xAE11F3FB9EB0B934ull;   // the feet on the ground: the one plug-in step without addresses
enum class Bad : uint8_t { None, Shape, Kind, Clip, Mask };
struct List { uint32_t d[kMaxDwords]; uint32_t n = 0; };
struct Why { Bad bad = Bad::None; uint64_t what = 0; };   // what: the kind of step, the clip or the mask it failed on

inline uint32_t KindOf(uint32_t d0) { return d0 & 0xFFFF; }
inline uint32_t SizeOf(uint32_t d0) { return d0 >> 16; }
inline uint64_t Get64(const uint32_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
inline void Put64(uint32_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

// Every step known, of its size, with its slots inside the count, one header first, one end last, slot 0 filled.
inline bool Valid(const uint32_t* c, uint32_t n) {
    if (n < 4 || n > kMaxDwords || KindOf(c[0]) != Header) return false;
    const uint32_t count = c[1];
    if (count < 1 || count > kMaxSlots) return false;
    uint32_t headers = 0, ends = 0, i = 0; bool first = false, last = false;
    const auto reads = [&](uint32_t s) { return s < count; };
    const auto fills = [&](uint32_t s) { if (s >= count) return false; first |= s == 0; return true; };
    while (i < n) {
        const uint32_t sz = SizeOf(c[i]);
        if (sz < 1 || sz > n - i) return false;
        last = false;
        switch (KindOf(c[i])) {
        case Header: if (sz != 2 || ++headers != 1 || i) return false; break;
        case End: if (sz != 2 || ++ends != 1) return false; last = true; break;
        case Clip: if (sz != 6 || !fills(c[i + 4])) return false; break;
        case Blend: if (sz != 6 || !reads(c[i + 1]) || !reads(c[i + 2]) || !fills(c[i + 3])) return false; break;
        case Mask: if (sz != 12 || !reads(c[i + 1]) || !reads(c[i + 2]) || !fills(c[i + 3])) return false; break;
        case Flip: case Mirror: case Empty: if (sz != 2 || !fills(c[i + 1])) return false; break;
        case Kind0F: if (sz < 3 || !reads(c[i + 1]) || !reads(c[i + 2])) return false; break;
        case Plugin: if (sz != 10 || Get64(c + i + 2) != kLegFix || Get64(c + i + 8) || !reads(c[i + 6]) || !reads(c[i + 7])) return false; break;
        default: return false;
        }
        i += sz;
    }
    return headers == 1 && ends == 1 && last && first;
}

// What the game wrote -> names in place of addresses. nameOf(address, rig&) gives the clip's name and the rig it was made for
// (a clip is only found by both; goes in the step's second word), maskName(number) the mask's; 0 = unknown.
template <class NameOf, class MaskName>
Why MakePortable(const uint32_t* t, uint32_t n, List& out, NameOf nameOf, MaskName maskName) {
    out.n = 0;
    if (n < 4 || n > kMaxDwords) return {Bad::Shape, n};
    uint32_t o = 0;
    for (uint32_t i = 0; i < n;) {
        const uint32_t sz = SizeOf(t[i]), kind = KindOf(t[i]);
        if (!sz || sz > n - i) return {Bad::Shape, kind};
        uint32_t* to = out.d + o;   // never longer than what was read, so it fits
        switch (kind) {
        case Header: case End: case Blend: case Flip: case Mirror: case Empty: case Kind0F:
            std::memcpy(to, t + i, sz * 4ull); o += sz; break;
        case Clip: {
            if (sz != 6) return {Bad::Shape, kind};
            uint32_t rig = 0; const uint64_t name = nameOf(Get64(t + i + 2), rig);
            if (!name) return {Bad::Clip, 0};
            std::memcpy(to, t + i, 24); to[1] = rig; Put64(to + 2, name); o += 6; break;
        }
        case Mask: {
            if (sz != 12) return {Bad::Shape, kind};
            const uint64_t name = maskName(t[i + 10]);
            if (!name) return {Bad::Mask, t[i + 10]};
            std::memcpy(to, t + i, 48); Put64(to + 6, 0); Put64(to + 8, 0); Put64(to + 10, name); o += 12; break;
        }
        case Plugin:   // works on a filled slot: without it only that effect is missing. The others hold addresses.
            if (sz != 10 || Get64(t + i + 2) != kLegFix) break;
            std::memcpy(to, t + i, 40); to[1] = to[4] = to[5] = 0; Put64(to + 8, 0); o += 10; break;
        case NoteLayer: case NoteSub: case NoteState: case Capture: break;   // notes, and a copy taken for later: they fill nothing
        default: return {Bad::Kind, kind};
        }
        i += sz;
    }
    if (!Valid(out.d, o)) return {Bad::Shape, 0xFFFF};
    out.n = o;
    return {};
}

struct MaskParts { uint64_t counts = 0, factors = 0; uint32_t number = 0; };
// Names -> the other character's own clips and masks. clipOf(name, rig) gives the address, maskOf(name, MaskParts&) false when unknown.
// A clip that is not there (the game streams some in numbered pieces that no table has, log 1d0a119c) leaves its slot with the
// default pose, which no step may then use: what is mixed with it takes nothing from it. When it would have been most of the
// pose, or the other half cannot stand alone, the frame is refused. left: how many clips went that way, and the last one's name.
struct Left { uint32_t clips = 0; uint64_t name = 0; };
template <class ClipOf, class MaskOf>
Why Rebuild(const List& in, List& out, ClipOf clipOf, MaskOf maskOf, Left* left = nullptr) {
    out.n = 0;
    if (!Valid(in.d, in.n)) return {Bad::Shape, in.n};
    uint64_t none = 0; Left lost; uint32_t o = 0;   // none: a bit for each slot without a real pose
    const auto has = [&](uint32_t s) { return !(none >> s & 1); };
    const auto set = [&](uint32_t s, bool ok) { none = ok ? none & ~(1ull << s) : none | 1ull << s; };
    for (uint32_t i = 0; i < in.n; i += SizeOf(in.d[i])) {
        const uint32_t* c = in.d + i; uint32_t* to = out.d + o; const uint32_t kind = KindOf(c[0]); uint32_t sz = SizeOf(c[0]);
        std::memcpy(to, c, sz * 4ull);
        if (kind == Clip) {
            const uint64_t name = Get64(c + 2), at = clipOf(name, c[1]);
            to[1] = 0; set(c[4], at != 0);
            if (at) Put64(to + 2, at);
            else { ++lost.clips; lost.name = name; sz = 2; to[0] = 2u << 16 | Empty; to[1] = c[4]; }
        } else if (kind == Empty) set(c[1], true);
        else if (kind == Blend || kind == Mask) {   // out = first + (second - first) * weight
            const bool a = has(c[1]), b = has(c[2]), plain = kind == Blend && c[4] == 1; float w; std::memcpy(&w, c + 5, 4);
            bool ok = a && b;
            if (a && !b) { ok = !plain || w <= 0.5f; w = 0.f; }
            else if (!a && b) { ok = plain && w >= 0.5f; w = 1.f; }
            if (a != b) std::memcpy(to + 5, &w, 4);
            set(c[3], ok);
            if (kind == Mask) {
                const uint64_t name = Get64(c + 10); MaskParts m;
                if (!maskOf(name, m) || !m.counts || !m.factors) return {Bad::Mask, name};
                Put64(to + 6, m.counts); Put64(to + 8, m.factors); to[10] = m.number; to[11] = 0;
            }
        } else if (kind == Kind0F && (!has(c[1]) || !has(c[2]))) return {Bad::Clip, lost.name};
        o += sz;
    }
    if (left) *left = lost;
    if (!has(0)) return {Bad::Clip, lost.name};
    out.n = o;
    return {};
}

// The slots a step works on: read, and the one it fills. at: where the numbers stand. in place: it changes what it reads.
struct Uses { uint8_t read[2] = {}, reads = 0, write = 0; bool known = true; };
inline Uses UsesOf(uint32_t kind) {
    switch (kind) {
    case Clip: return {{}, 0, 4};
    case Empty: return {{}, 0, 1};
    case Blend: case Mask: return {{1, 2}, 2, 3};
    case Flip: case Mirror: return {{1, 0}, 1, 0};
    case Kind0F: return {{1, 2}, 2, 0};       // no slot but these two, as Twelve Weeks reads it
    case Plugin: return {{6, 7}, 2, 0};
    case Header: case End: case NoteLayer: case NoteSub: case NoteState: return {};
    default: { Uses u; u.known = false; return u; }
    }
}
// Two poses in one: the list the game made for her stays as it is, the other's steps come behind it in slots of their own, and a
// last step mixes them, `weight` of the other. So going from one to the other can take a moment instead of a jump. own: the
// game's list, n dwords, with steps we need not know. more: what goes in place of its last step (its end); slots: the new count.
// The game has room for some 85 slots (Twelve Weeks). Both lists as they are did not fit under 64 (log bb0ddbe2: 3491 of 3491
// frames refused), so the other's are handed out anew: a slot is free again when nothing reads it any more.
enum class Join : uint8_t { Done, Own, Other, Slots, Room, kCount };
constexpr uint32_t kMostSlots = 72;
inline Join Merge(const uint32_t* own, uint32_t n, const List& other, float weight, List& more, uint32_t& slots) {
    more.n = 0; slots = 0;
    if (n < 4 || KindOf(own[0]) != Header || SizeOf(own[0]) != 2 || !own[1] || own[1] > kMostSlots) return Join::Own;
    uint32_t i = 2, used = 1; bool end = false, known = true;
    while (i < n) {
        const uint32_t kind = KindOf(own[i]), sz = SizeOf(own[i]);
        if (!sz || sz > n - i || end || kind == Header) return Join::Own;
        const Uses u = kind == Plugin && (sz != 10 || Get64(own + i + 2) != kLegFix) ? Uses{{}, 0, 0, false} : UsesOf(kind);
        known &= u.known;
        for (unsigned k = 0; k < u.reads; ++k) if (u.read[k] < sz && own[i + u.read[k]] >= used) used = own[i + u.read[k]] + 1;
        if (u.write && u.write < sz && own[i + u.write] >= used) used = own[i + u.write] + 1;
        end = kind == End && sz == 2; i += sz;
    }
    if (!end) return Join::Own;
    const uint32_t mine = known && used < own[1] ? used : own[1];
    if (!Valid(other.d, other.n)) return Join::Other;
    if (other.n + 6 > kMaxDwords) return Join::Room;
    int8_t at[kMaxSlots]; std::memset(at, -1, sizeof at); bool taken[kMaxSlots] = {}; uint32_t most = 0, o = 0;
    const auto later = [&](uint32_t from, uint32_t s) {   // is what is in there now read again?
        for (uint32_t k = from; k < other.n; k += SizeOf(other.d[k])) {
            const Uses u = UsesOf(KindOf(other.d[k]));
            for (unsigned r = 0; r < u.reads; ++r) if (other.d[k + u.read[r]] == s) return true;
            if (u.write && other.d[k + u.write] == s) return false;
        }
        return s == 0;
    };
    const auto drop = [&](uint32_t s) { if (at[s] >= 0) { taken[at[s]] = false; at[s] = -1; } };
    for (i = 0; i < other.n; i += SizeOf(other.d[i])) {
        const uint32_t* c = other.d + i; const uint32_t kind = KindOf(c[0]), sz = SizeOf(c[0]); uint32_t* to = more.d + o;
        if (kind == Header || kind == End) continue;
        std::memcpy(to, c, sz * 4ull); o += sz;
        const Uses u = UsesOf(kind); bool same = false;
        for (unsigned r = 0; r < u.reads; ++r) {
            const uint32_t s = c[u.read[r]]; 
            if (at[s] < 0) {   // nothing was put there: these two kinds then put something there themselves (log 90851d0a: up to a third of the frames on the way)
                if (kind != Kind0F && kind != Plugin) return Join::Other;
                uint32_t f = 0; while (f < kMaxSlots && taken[f]) ++f;
                if (mine + f >= kMostSlots || f >= kMaxSlots) return Join::Slots;
                taken[f] = true; at[s] = int8_t(f); if (f + 1 > most) most = f + 1;
            }
            to[u.read[r]] = mine + uint32_t(at[s]); same |= u.write && c[u.write] == s;
        }
        if (u.write) {
            const uint32_t s = c[u.write];
            if (!same) {   // never the slot of what it reads, unless the game did so itself
                drop(s); uint32_t f = 0; while (f < kMaxSlots && taken[f]) ++f;
                if (mine + f >= kMostSlots || f >= kMaxSlots) return Join::Slots;
                taken[f] = true; at[s] = int8_t(f); if (f + 1 > most) most = f + 1;
            }
            to[u.write] = mine + uint32_t(at[s]);
        }
        for (unsigned r = 0; r < u.reads; ++r) if (!later(i + sz, c[u.read[r]])) drop(c[u.read[r]]);
    }
    if (at[0] < 0) return Join::Other;
    uint32_t* to = more.d + o; to[0] = 6u << 16 | Blend; to[1] = 0; to[2] = mine + uint32_t(at[0]); to[3] = 0; to[4] = 1; std::memcpy(to + 5, &weight, 4); o += 6;
    std::memcpy(more.d + o, own + n - 2, 8); o += 2;
    more.n = o; slots = mine + most > own[1] ? mine + most : own[1];
    return Join::Done;
}

// How much of the other's pose is shown: all of it a moment after it can be, none a moment after it cannot.
struct Fade {
    double ms = 200; float weight = 0; double last = 0;
    float Go(double now, bool there) {
        const float step = float((now - last > 100 || now < last ? 16 : now - last) / ms);
        if (now - last > 500) weight = 0;   // it was off meanwhile
        last = now;
        weight += there ? step : -step; weight = weight < 0 ? 0 : weight > 1 ? 1 : weight;
        return weight * weight * (3 - 2 * weight);
    }
};

} // namespace coop::animlist
