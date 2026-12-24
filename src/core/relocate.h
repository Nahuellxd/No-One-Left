// Finds a script native of a patched exe from its rva in the April 2025 exe.
//
// The mod's fixed rvas belong to one build of tlou-ii.exe. A later patch moved code a little:
// every function listed so far shifted by 0x3330..0x3C60 bytes, and the shift only grows with the
// address (code was inserted, none removed). The exe also registers every script native at
// start-up, so the list of valid native entry points of the running exe is known. An old rva
// is relocated to the registered native that sits at old + delta, where delta lies between the
// deltas of the nearest functions whose new place is known (anchors). Several or no candidates
// means "unknown": the caller then does not use the native at all.
//
// Pure logic (no Windows calls) so tests can run it with simulated exes.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace coop {

struct RvaAnchor {
    uint32_t oldRva = 0, newRva = 0;
    int64_t delta() const { return static_cast<int64_t>(newRva) - static_cast<int64_t>(oldRva); }
};

// Sorts by old rva and keeps the longest run whose delta never drops by more than `slack`.
// One wrong anchor (a mistaken name) would otherwise skew the bracket for its neighbours.
inline std::vector<RvaAnchor> MonotoneAnchors(std::vector<RvaAnchor> a, int64_t slack = 0x20) {
    std::sort(a.begin(), a.end(), [](const RvaAnchor& x, const RvaAnchor& y) { return x.oldRva < y.oldRva; });
    a.erase(std::unique(a.begin(), a.end(), [](const RvaAnchor& x, const RvaAnchor& y) { return x.oldRva == y.oldRva; }), a.end());
    const size_t n = a.size();
    if (n < 2) return a;
    std::vector<size_t> len(n, 1), prev(n, n);
    size_t best = 0;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < i; ++j)
            if (a[j].delta() <= a[i].delta() + slack && len[j] + 1 > len[i]) { len[i] = len[j] + 1; prev[i] = j; }
        if (len[i] > len[best]) best = i;
    }
    std::vector<RvaAnchor> out;
    for (size_t i = best; i != n; i = prev[i]) out.push_back(a[i]);
    std::reverse(out.begin(), out.end());
    return out;
}

struct NativeMatch { uint32_t newRva = 0; int candidates = 0; int64_t delta = 0; };

// `starts` = sorted entry points of every registered native of the running exe.
// Returns the match only if it is unambiguous; `candidates` is filled either way for the log.
inline std::optional<NativeMatch> ResolveNative(uint32_t oldRva, const std::vector<RvaAnchor>& anchors,
                                                const std::vector<uint32_t>& starts, int64_t slack = 0x20,
                                                int* candidatesOut = nullptr) {
    if (candidatesOut) *candidatesOut = 0;
    if (anchors.empty() || starts.empty()) return std::nullopt;
    // nearest anchor at or below, and at or above, the old rva
    const RvaAnchor* below = nullptr; const RvaAnchor* above = nullptr;
    for (const auto& an : anchors) {
        if (an.oldRva <= oldRva) below = &an;
        if (an.oldRva >= oldRva && !above) above = &an;
    }
    int64_t dBelow = below ? below->delta() : above->delta();
    int64_t dAbove = above ? above->delta() : below->delta();
    int64_t lo = std::min(dBelow, dAbove) - slack, hi = std::max(dBelow, dAbove) + slack;
    const int64_t from = static_cast<int64_t>(oldRva) + lo, to = static_cast<int64_t>(oldRva) + hi;
    std::vector<uint32_t> cand;
    auto it = std::lower_bound(starts.begin(), starts.end(), static_cast<uint32_t>(std::max<int64_t>(from, 0)));
    for (; it != starts.end() && static_cast<int64_t>(*it) <= to; ++it) cand.push_back(*it);
    if (candidatesOut) *candidatesOut = static_cast<int>(cand.size());
    if (cand.empty()) return std::nullopt;
    if (cand.size() > 1) {
        // Several natives in the window: take the one at exactly the nearest anchor's delta, if only one is.
        int exact = 0; uint32_t pick = 0;
        for (uint32_t c : cand) {
            int64_t d = static_cast<int64_t>(c) - static_cast<int64_t>(oldRva);
            if (d == dBelow || d == dAbove) { ++exact; pick = c; }
        }
        if (exact != 1) return std::nullopt;
        return NativeMatch{pick, static_cast<int>(cand.size()), static_cast<int64_t>(pick) - static_cast<int64_t>(oldRva)};
    }
    return NativeMatch{cand[0], 1, static_cast<int64_t>(cand[0]) - static_cast<int64_t>(oldRva)};
}

// Resolves every old rva in `oldRvas` in ascending order. An rva that is itself an anchor keeps its anchor
// address. A unique match (one native in the window) becomes an anchor for the rvas after it, which narrows
// their windows: with only the named natives as anchors a window spans the whole gap between two of them.
// `matches[i]` belongs to the i-th rva of the SORTED, de-duplicated list returned in `sortedRvas`.
struct ResolveAllResult {
    std::vector<uint32_t> sortedRvas;
    std::vector<std::optional<NativeMatch>> matches;
    std::vector<int> candidates;
};
inline ResolveAllResult ResolveAll(std::vector<uint32_t> oldRvas, std::vector<RvaAnchor> anchors,
                                   const std::vector<uint32_t>& starts, int64_t slack = 0x20) {
    ResolveAllResult out;
    std::sort(oldRvas.begin(), oldRvas.end());
    oldRvas.erase(std::unique(oldRvas.begin(), oldRvas.end()), oldRvas.end());
    out.sortedRvas = oldRvas;
    for (uint32_t r : oldRvas) {
        const RvaAnchor* self = nullptr;
        for (const auto& a : anchors) if (a.oldRva == r) { self = &a; break; }
        if (self) { out.matches.push_back(NativeMatch{self->newRva, 1, self->delta()}); out.candidates.push_back(1); continue; }
        int c = 0;
        auto m = ResolveNative(r, anchors, starts, slack, &c);
        out.candidates.push_back(c);
        out.matches.push_back(m);
        if (m && m->candidates == 1) {
            anchors.push_back({r, m->newRva});
            anchors = MonotoneAnchors(anchors, slack);
        }
    }
    return out;
}

}  // namespace coop
