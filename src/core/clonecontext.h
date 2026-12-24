#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace coop {
// A table entry may outlive its player. Never clear it ourselves. Only
// recognize a retired handle we have previously observed alive in this run.
struct CloneSlot {
    uintptr_t node = 0, process = 0;
    uint32_t id = 0, processId = 0;
    bool readable = false;
    bool operator==(const CloneSlot&) const = default;
    bool Live() const { return readable && node && process && id && id == processId; }
    bool Empty() const { return readable && !node; }
};

// Who she is, whatever her address is now: what lasts longer than a tick compares this, not the raw slot.
inline CloneSlot SameBody(CloneSlot s) { if (s.Live()) s.process = s.node; return s; }

// The game moves processes in memory all the time (at least 6 times for her in 2.5 minutes, live 2026-12-22 20:19); for
// an instant her slot then has no process, or one with id 0. Only a slot that stays like that is a clone that left.
struct ClonePresence {
    CloneSlot live{};
    uint64_t missingSince = 0;
    static constexpr uint64_t kLeaveMs = 500;
    bool Update(const CloneSlot& s, uint64_t now) {
        if (s.Live()) { live = s; missingSince = 0; return true; }
        if (!live.Live()) return false;
        if (s.readable && (s.node != live.node || s.id != live.id)) { live = {}; missingSince = 0; return false; }   // empty or someone else
        if (!missingSince) missingSince = now;
        if (now - missingSince < kLeaveMs) return true;
        live = {}; missingSince = 0;
        return false;
    }
};

struct SlotRecovery {
    CloneSlot live{}, candidate{};
    uint64_t since = 0;
    bool Available(CloneSlot s, uint64_t now) {
        if (s.Live()) live = s;
        if (!s.readable || s.Empty() || s.Live() || !live.Live() ||
            s.node != live.node || s.id != live.id) {
            since = 0;
            return s.Empty();
        }
        if (!since || s != candidate) { candidate = s; since = now; }
        return now - since >= 5000;
    }
};

// Wait for a playable task. The opening section uses normal player and package checks.
inline bool DeferWatchtowerSetup(const std::string& world, const std::string& task) {
    return world == "world-watchtower" && (task.empty() || task == "menu");
}

inline bool PartnerLookReady(bool present, uint64_t now, uint64_t level, uint64_t task) {
    auto quiet = [now](uint64_t t) { return !t || (now >= t && now - t >= 5000); };
    return present && quiet(level) && quiet(task);
}

// The worker selects a look, the game fiber completes one check at a time.
// Store readiness in bit 0 so retiring a look and clearing readiness are atomic.
class ClonePackages {
    std::atomic<uint64_t> state_{0};
public:
    void Reset() { state_.store((state_.load() | 1ull) + 1); }
    uint64_t Ticket() const { return state_.load() & ~1ull; }
    bool Ready() const { return (state_.load() & 1) != 0; }
    void Complete(uint64_t ticket, bool loaded) {
        auto old = state_.load();
        if ((old & ~1ull) == ticket)
            state_.compare_exchange_strong(old, ticket | uint64_t(loaded));
    }
};

// A failed preload belongs to one connection and level. A process pointer
// change alone is normal and must never restart the spawn sequence.
struct CloneContext {
    std::string chapter;
    uint64_t level = 0;
    bool linked = false;
    bool Update(bool connected, const std::string& pack, uint64_t changeAt) {
        if (linked == connected && chapter == pack && level == changeAt) return false;
        linked = connected;
        chapter = pack;
        level = changeAt;
        return true;
    }
    bool Supports(bool host, bool dinaChapter, const std::string& look) const {
        return linked && !chapter.empty() && chapter != "world-game-start" &&
            (host ? dinaChapter && look == "dina-player" : look == "ellie-seattle");
    }
};
}
