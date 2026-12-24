// How soon the other player is there and moves (2026-12-23). In both v4 logs the partner's clone stood still for 30 s
// after her spawn on the host and 45 s on the partner's PC (a fixed wait for a look at her body), and the spawn itself
// waited 20 s more because the outfit files the mod had asked for counted as "the level is still loading".
// The 20 s after a real level load or a new story task stay: spawns inside one crashed both PCs (11-02).
// Game-free, unit-tested (tests/start_test.cpp).
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace coop {

// Did this change of the loaded packages consist only of files the mod itself asked for?
inline bool OnlyOurs(const std::vector<std::string>& changed, const std::vector<std::string>& ours) {
    return !changed.empty() && std::all_of(changed.begin(), changed.end(), [&](const std::string& n) { return std::find(ours.begin(), ours.end(), n) != ours.end(); });
}

struct SpawnQuiet {
    uint64_t level = ~0ull, task = ~0ull, ours = ~0ull;   // ms since the last change of each
    static constexpr uint64_t kOursMs = 1500;             // our own files have just landed
    bool Ok(uint64_t quietMs, bool waitTask) const { return level >= quietMs && (!waitTask || task >= quietMs) && ours >= kOursMs; }
};

// Stages of dllmain's clone set-up that matter here: 0 done, 3 placed beside us and being checked, 4 her look was put
// on again (partner's PC only). sinceStage: ms in it.
struct CloneStart {
    bool fast = true;                                  // [clone] FastStart; false: the old waits
    bool MayMove(bool host, int stage, uint64_t sinceStage) const {
        return stage == 0 || (fast && ((host && stage == 3 && sinceStage >= 2000) || (!host && stage == 4 && sinceStage >= 1500)));
    }
    // Partner's PC: put the host's full look on her, once its files are there; without an answer about them after 10 s.
    bool Dress(uint64_t sinceStage, bool filesReady) const { return fast ? (filesReady ? sinceStage >= 2000 : sinceStage >= 10000) : sinceStage >= 30000; }
    uint64_t CheckMs() const { return fast ? 3000 : 15000; }   // from then to showing all her parts
};

} // namespace coop
