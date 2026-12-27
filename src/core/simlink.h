// A connection like the one to a friend, for playing alone ("dina red"): what the clone is fed with is packed into the same
// bytes, waits as long as it would take over a VPN, a bit more or less each time, and now and then does not arrive. So she looks
// like the friend would, and what only breaks on a bad line breaks here. Game-free (tests/simlink_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace coop {

struct LinkSpec { unsigned delayMs = 0, jitterMs = 0; float lostPct = 0; unsigned stallEveryMs = 0, stallMs = 0; };
// Not measured on the user's own VPN (no log has it): a usual home-to-home line, and a bad one.
constexpr LinkSpec kLinkNormal{60, 20, 2.f, 20000, 200}, kLinkBad{120, 50, 8.f, 8000, 400};

class SimLink {
public:
    struct Packet { uint8_t kind = 0; std::vector<uint8_t> bytes; };
    void Start(const LinkSpec& s, uint32_t seed = 1) { spec_ = s; on_ = true; seed_ = seed | 1; fly_.clear(); sent_ = lost_ = late_ = given_ = 0; sum_ = 0; most_ = 0; begun_ = newest_ = 0; lostLast_ = false; }
    void Stop() { on_ = false; fly_.clear(); }
    bool On() const { return on_; }

    void Send(uint64_t now, uint8_t kind, std::vector<uint8_t> bytes) {
        if (!on_) return;
        if (!begun_) begun_ = now;
        ++sent_;
        // Losses come in little runs on a real line: right after one the next is likelier to go too.
        const float pct = lostLast_ ? std::min(60.f, spec_.lostPct * 5) : spec_.lostPct * 0.9f;
        lostLast_ = Roll() * 100.f < pct;
        if (lostLast_) { ++lost_; return; }
        uint64_t due = now + spec_.delayMs + uint64_t(Roll() * 2 * float(spec_.jitterMs) + 0.5f) - spec_.jitterMs;
        // Now and then nothing comes for a moment, then all of it at once.
        if (spec_.stallEveryMs) {
            const uint64_t t = now - begun_, in = t % spec_.stallEveryMs;
            if (t >= spec_.stallEveryMs && in < spec_.stallMs) due = std::max(due, now + (spec_.stallMs - in) + spec_.delayMs);
        }
        fly_.push_back({due, now, n_++, {kind, std::move(bytes)}});
    }
    // What has arrived by now, in the order it arrives in: not always the one it left in.
    std::vector<Packet> Take(uint64_t now) {
        std::vector<Fly> in;
        for (auto it = fly_.begin(); it != fly_.end();) if (it->due <= now) { in.push_back(std::move(*it)); it = fly_.erase(it); } else ++it;
        std::sort(in.begin(), in.end(), [](const Fly& a, const Fly& b) { return a.due != b.due ? a.due < b.due : a.n < b.n; });
        std::vector<Packet> out;
        for (auto& f : in) {
            ++given_; sum_ += double(now - f.sent); most_ = std::max(most_, now - f.sent);
            late_ += f.n < newest_;
            newest_ = std::max(newest_, f.n);
            out.push_back(std::move(f.p));
        }
        return out;
    }
    std::string Report() {   // since the last one
        char b[160]; std::snprintf(b, sizeof b, "%llu packets, %llu lost (%.1f %%), %llu out of order, on their way %.0f ms on average, %llu at most", (unsigned long long)sent_, (unsigned long long)lost_,
            sent_ ? 100.0 * double(lost_) / double(sent_) : 0.0, (unsigned long long)late_, given_ ? sum_ / double(given_) : 0.0, (unsigned long long)most_);
        sent_ = lost_ = late_ = given_ = 0; sum_ = 0; most_ = 0;
        return b;
    }

private:
    struct Fly { uint64_t due, sent, n; Packet p; };
    float Roll() { seed_ = seed_ * 1664525u + 1013904223u; return float(seed_ >> 8) / 16777216.f; }
    LinkSpec spec_;
    bool on_ = false, lostLast_ = false;
    uint32_t seed_ = 1;
    std::vector<Fly> fly_;
    uint64_t n_ = 1, newest_ = 0, begun_ = 0, sent_ = 0, lost_ = 0, late_ = 0, given_ = 0, most_ = 0;
    double sum_ = 0;
};

} // namespace coop
