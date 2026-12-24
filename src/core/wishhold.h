// Bodies wearing files the level did not ask for. When our player crosses into another region the game empties its whole
// list of wanted files and writes it again without ours; the loader then unloads them, and whoever wears them is gone.
// The clone was kept from that since short run 14, but only by the name of Dina's skeleton and only on the host. First run
// on two PCs (2026-12-23): on the partner's PC our OWN player wears Dina, nobody kept it, and one step over a region limit
// took 13 files from under it: no player, frozen game. So: every name, for both bodies, on both PCs.
#pragma once
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace coop {
constexpr size_t kWishMost = 64;
// LoadRegistry: wish lists at +0 and +168, each {u32 count, .., entry** at +8}; entry +8 = name id.
// Bit i set: sids[i] is in neither list. Plain reads: the caller guards them.
inline uint64_t MissingWishes(uintptr_t reg, const uint64_t* sids, size_t n) {
    if (!reg || !n || n > kWishMost) return 0;
    uint64_t missing = n == 64 ? ~0ull : (1ull << n) - 1;
    for (unsigned list : {0u, 168u}) {
        const auto count = *reinterpret_cast<const uint32_t*>(reg + list);
        const auto arr = *reinterpret_cast<const uintptr_t*>(reg + list + 8);
        for (uint32_t i = 0; arr && missing && i < count && i < 4096; ++i) {
            const auto e = *reinterpret_cast<const uintptr_t*>(arr + 8ull * i);
            if (!e) continue;
            const auto sid = *reinterpret_cast<const uint64_t*>(e + 8);
            for (size_t k = 0; k < n; ++k) if (sids[k] == sid) missing &= ~(1ull << k);
        }
    }
    return missing;
}

// When our own player's files are kept: from asking for the look until that body is gone or wears something else.
struct OwnLookHold {
    enum class Act { None, Hold, Release };
    uint64_t look = 0, goneSince = 0;
    // changing: the look is still being asked for, so the body does not wear it yet. current 0 = not readable.
    Act Poll(uint64_t now, bool live, uint64_t current, bool changing, bool holding) {
        if (!look) return Act::None;
        if (!live) {   // absent for an instant while the game moves it in memory; for longer, a load took it
            if (!goneSince) goneSince = now;
            return holding && now - goneSince >= 500 ? Act::Release : Act::None;
        }
        goneSince = 0;
        if (current == look) return holding ? Act::None : Act::Hold;
        return holding && !changing && current ? Act::Release : Act::None;
    }
};
} // namespace coop
