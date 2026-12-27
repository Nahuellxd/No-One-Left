// A character's pose for one frame on its way to the other PC: packed small enough for one packet, and shown a moment late and
// evened out, like the partner's place (core/glide.h, the same 100 ms). Works on core/animlist.h's lists, whose idea and layout
// come from Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE); this packing is our own:
// every packet can be read alone, so a lost one costs nothing. Game-free (tests/animwire_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "core/animlist.h"
#include "core/protocol.h"

namespace coop::animlist {

constexpr uint8_t kPoseWire = 2;                // 2: shorter numbers, and in parts when one packet does not hold it (log de3c81ce: one in five)
constexpr size_t kPosePart = kMaxPacket - 40;   // with the packet's own header
constexpr unsigned kPoseParts = 4;
constexpr uint32_t kExact = 0x40, kMode = 0x80; // with the kind of step: its number, its mode are written in full

struct PoseHead { uint32_t clock = 0, rig = 0; };   // the sender's ms counter when the pose was made, and whose body it is for

// A moment in frames to 1/256, a weight to 1/32768; what does not fit there goes in full.
inline bool Short(uint32_t bits, bool clip, uint16_t& to) {
    float f; std::memcpy(&f, &bits, 4); if (!(f >= 0.f && f <= (clip ? 255.9f : 1.f))) return false;
    to = uint16_t(f * (clip ? 256.f : 32768.f) + 0.5f); return true;
}
inline uint32_t Long(uint16_t v, bool clip) { const float f = v / (clip ? 256.f : 32768.f); uint32_t b; std::memcpy(&b, &f, 4); return b; }

// False: not a list of ours, or too long; nothing is sent then.
inline bool Pack(const List& in, const PoseHead& head, std::vector<uint8_t>& out) {
    out.clear();
    if (!Valid(in.d, in.n)) return false;
    std::vector<uint32_t> rigs; std::vector<std::pair<uint64_t, uint8_t>> names; Writer steps; bool fits = true;
    const auto named = [&](uint64_t name, uint32_t rig) -> uint8_t {
        const auto r = std::find(rigs.begin(), rigs.end(), rig); const size_t ri = size_t(r - rigs.begin()); if (r == rigs.end()) rigs.push_back(rig);
        const std::pair<uint64_t, uint8_t> want{name, uint8_t(ri)};
        const auto n = std::find(names.begin(), names.end(), want); const size_t ni = size_t(n - names.begin()); if (n == names.end()) names.push_back(want);
        fits &= ri < 255 && ni < 255; return uint8_t(ni);
    };
    for (uint32_t i = 0; i < in.n; i += SizeOf(in.d[i])) {
        const uint32_t* c = in.d + i; const uint32_t kind = KindOf(c[0]), sz = SizeOf(c[0]);
        const bool number = kind == Clip || kind == Blend || kind == Mask, mode = (kind == Blend && c[4] != 1) || (kind == Mask && c[4] > 255); uint16_t small = 0;
        const bool brief = number && Short(c[5], kind == Clip, small);
        steps.u8(uint8_t(kind | (number && !brief ? kExact : 0) | (mode ? kMode : 0)));
        const auto tail = [&] { if (mode) steps.u32(c[4]); else if (kind == Mask) steps.u8(uint8_t(c[4])); if (brief) steps.u16(small); else steps.u32(c[5]); };
        switch (kind) {
        case Clip: steps.u8(named(Get64(c + 2), c[1])); steps.u8(uint8_t(c[4])); tail(); break;
        case Blend: for (int k = 1; k < 4; ++k) steps.u8(uint8_t(c[k])); tail(); break;
        case Mask: for (int k = 1; k < 4; ++k) steps.u8(uint8_t(c[k])); tail(); steps.u8(named(Get64(c + 10), 0)); break;
        case Kind::Header: case Flip: case Mirror: case Empty: steps.u8(uint8_t(c[1])); break;
        case Plugin: steps.u8(uint8_t(c[6])); steps.u8(uint8_t(c[7])); break;
        default: if (sz > 64) return false; steps.u8(uint8_t(sz)); for (uint32_t k = 1; k < sz; ++k) steps.u32(c[k]);
        }
    }
    if (!fits) return false;
    Writer w; w.u8(kPoseWire); w.u32(head.clock); w.u32(head.rig);
    w.u8(uint8_t(rigs.size())); for (uint32_t r : rigs) w.u32(r);
    w.u8(uint8_t(names.size())); for (const auto& n : names) { w.u64(n.first); w.u8(n.second); }
    w.raw(steps.data().data(), steps.data().size());
    if (w.data().size() > kPosePart * kPoseParts) return false;
    out = w.data();
    return true;
}

inline bool Unpack(const uint8_t* at, size_t size, PoseHead& head, List& out) {
    out.n = 0;
    Reader r(at, size); if (r.u8() != kPoseWire) return false;
    head.clock = r.u32(); head.rig = r.u32();
    uint32_t rigs[256]; std::pair<uint64_t, uint32_t> names[256];
    const unsigned nr = r.u8(); for (unsigned i = 0; i < nr; ++i) rigs[i] = r.u32();
    const unsigned nn = r.u8(); for (unsigned i = 0; i < nn; ++i) { const uint64_t name = r.u64(); const unsigned of = r.u8(); if (of >= nr || !name) return false; names[i] = {name, rigs[of]}; }
    uint32_t o = 0;
    while (r.ok() && r.remaining()) {
        uint32_t c[64] = {}; const uint32_t first = r.u8(), kind = first & 0x3F; uint32_t sz = 0;
        const auto tail = [&] {
            c[4] = first & kMode ? r.u32() : kind == Mask ? r.u8() : kind == Blend ? 1 : c[4];
            c[5] = first & kExact ? r.u32() : Long(r.u16(), kind == Clip);
        };
        switch (kind) {
        case Clip: { sz = 6; const unsigned n = r.u8(); if (n >= nn || first & kMode) return false; c[1] = names[n].second; Put64(c + 2, names[n].first); c[4] = r.u8(); tail(); break; }
        case Blend: sz = 6; for (int k = 1; k < 4; ++k) c[k] = r.u8(); tail(); break;
        case Mask: { sz = 12; for (int k = 1; k < 4; ++k) c[k] = r.u8(); tail(); const unsigned n = r.u8(); if (n >= nn) return false; Put64(c + 10, names[n].first); break; }
        case Kind::Header: case Flip: case Mirror: case Empty: sz = 2; c[1] = r.u8(); break;
        case Plugin: sz = 10; Put64(c + 2, kLegFix); c[6] = r.u8(); c[7] = r.u8(); break;
        case End: case Kind0F: sz = r.u8(); if (sz < 2 || sz > 64) return false; for (uint32_t k = 1; k < sz; ++k) c[k] = r.u32(); break;
        default: return false;
        }
        if (!r.ok() || o + sz > kMaxDwords) return false;
        c[0] = sz << 16 | kind; std::memcpy(out.d + o, c, sz * 4ull); o += sz;
    }
    if (!r.ok() || !Valid(out.d, o)) return false;
    // Numbers from outside: none that is not a number, or absurd, may get into a pose.
    for (uint32_t i = 0; i < o; i += SizeOf(out.d[i])) if (const uint32_t k = KindOf(out.d[i]); k == Clip || k == Blend || k == Mask) {
        float f; std::memcpy(&f, out.d + i + 5, 4); if (!std::isfinite(f) || std::fabs(f) > (k == Clip ? 1e6f : 16.f)) return false;
    }
    out.n = o;
    return true;
}

// One pose in as many packets as it needs, each with its number and which part it is.
inline std::vector<std::vector<uint8_t>> Split(const std::vector<uint8_t>& pose, uint8_t number) {
    std::vector<std::vector<uint8_t>> v; const size_t parts = (pose.size() + kPosePart - 1) / kPosePart;
    if (!parts || parts > kPoseParts) return v;
    for (size_t i = 0; i < parts; ++i) {
        v.push_back({kPoseWire, number, uint8_t(i << 4 | parts)});
        v.back().insert(v.back().end(), pose.begin() + long(i * kPosePart), pose.begin() + long(std::min(pose.size(), (i + 1) * kPosePart)));
    }
    return v;
}
class PoseJoin {
public:
    // True when the pose of this packet is whole; then it is in Whole(). One whose part got lost is given up for the next.
    bool Add(const std::vector<uint8_t>& p) {
        if (p.size() < 4 || p[0] != kPoseWire || p.size() > kPosePart + 3) return false;
        const unsigned i = p[2] >> 4, n = p[2] & 15; if (!n || n > kPoseParts || i >= n) return false;
        if (p[1] != number_ || n != parts_) { number_ = p[1]; parts_ = n; have_ = 0; }
        part_[i].assign(p.begin() + 3, p.end()); have_ |= 1u << i;
        if (have_ != (1u << n) - 1) return false;
        whole_.clear(); for (unsigned k = 0; k < n; ++k) whole_.insert(whole_.end(), part_[k].begin(), part_[k].end());
        have_ = 0; return true;
    }
    const std::vector<uint8_t>& Whole() const { return whole_; }
private:
    std::vector<uint8_t> part_[kPoseParts], whole_; unsigned number_ = 256, parts_ = 0, have_ = 0;
};

// The pose between two: with the same steps in both only the moments of the clips and the weights differ, and those go evenly from
// one to the other. With other steps, the first until the second's time has come.
inline void Between(const List& a, const List& b, float k, List& out) {
    const List& from = k >= 1.f ? b : a;
    out.n = from.n; std::memcpy(out.d, from.d, from.n * 4ull);
    if (k <= 0.f || k >= 1.f || a.n != b.n) return;
    for (uint32_t i = 0; i < a.n; i += SizeOf(a.d[i])) {
        const uint32_t kind = KindOf(a.d[i]), sz = SizeOf(a.d[i]); const bool number = kind == Clip || kind == Blend || kind == Mask;
        for (uint32_t j = 0; j < sz; ++j) if (a.d[i + j] != b.d[i + j] && !(number && j == 5)) return;
    }
    for (uint32_t i = 0; i < a.n; i += SizeOf(a.d[i])) {
        const uint32_t kind = KindOf(a.d[i]); if (kind != Clip && kind != Blend && kind != Mask) continue;
        float x, y; std::memcpy(&x, a.d + i + 5, 4); std::memcpy(&y, b.d + i + 5, 4);
        const float f = kind == Clip && std::fabs(y - x) > 8.f ? (k < 0.5f ? x : y) : x + (y - x) * k;   // it began again: not backwards through all of it
        std::memcpy(out.d + i + 5, &f, 4);
    }
}

class PoseTrack {
public:
    double delayMs = 100, holdMs = 250;
    void Reset() { n_ = 0; haveOffset_ = false; }
    void Add(double now, const PoseHead& head, const List& list) {
        if (n_ && head.rig != rig_) Reset();
        double at = head.clock;
        if (n_) {
            const int32_t step = int32_t(head.clock - uint32_t(int64_t(Last().at)));
            if (step <= 0 && step > -3000) return;                 // repeated or overtaken
            at = Last().at + step;
            if (step < 0 || step > 1500) Reset();
        }
        const double off = now - at;
        if (!haveOffset_ || off < offset_) offset_ = off; else offset_ = std::min(off, offset_ + 0.002 * (now - offsetAt_));
        offsetAt_ = now; haveOffset_ = true; rig_ = head.rig;
        Row& r = rows_[(first_ + n_) % kRows]; if (n_ == kRows) first_ = (first_ + 1) % kRows; else ++n_;
        r.at = at; r.list.n = list.n; std::memcpy(r.list.d, list.d, list.n * 4ull);
    }
    // False when there is nothing (left) to show: the character then goes on with its own.
    bool At(double now, List& out) const {
        if (!n_) return false;
        const double t = now - offset_ - delayMs;
        if (t < Row_(0).at || t > Last().at + holdMs) return false;
        unsigned i = n_ - 1; while (i && Row_(i).at > t) --i;
        if (i + 1 >= n_) { out.n = Last().list.n; std::memcpy(out.d, Last().list.d, out.n * 4ull); return true; }
        const Row& a = Row_(i); const Row& b = Row_(i + 1);
        Between(a.list, b.list, b.at - a.at > 200 ? 0.f : float((t - a.at) / (b.at - a.at)), out);
        return true;
    }
    uint32_t Rig() const { return n_ ? rig_ : 0; }
private:
    static constexpr unsigned kRows = 12;
    struct Row { double at = 0; List list; };
    const Row& Row_(unsigned i) const { return rows_[(first_ + i) % kRows]; }
    const Row& Last() const { return Row_(n_ - 1); }
    Row rows_[kRows]; unsigned first_ = 0, n_ = 0; uint32_t rig_ = 0;
    double offset_ = 0, offsetAt_ = 0; bool haveOffset_ = false;
};

} // namespace coop::animlist
