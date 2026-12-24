#pragma once
#include <cstdint>

namespace coop {
// A lobby connection or a clock packet is not evidence of a playable peer.
inline bool FreshPeerPosition(uint64_t now, uint64_t sample) {
    return sample && now >= sample && now - sample < 1000;
}

// Accessed only from the serialized game-fiber queue. A process address can
// change without replacing the player, so bind to the handle node and ID.
struct LookGuard {
    uintptr_t node = 0;
    uint32_t id = 0;
    uint64_t task = 0, started = 0, next = 0, accepted = 0, applied = 0;
    unsigned stable = 0;
    enum class Step { Wait, Request, Show, Reset, Cancel };
    bool Matches(uintptr_t current, uint32_t player, uint64_t epoch) const {
        return node && id && node == current && id == player && task == epoch;
    }
    Step Poll(uint64_t now, bool ready, uint64_t current) {
        if (now < started || now - started >= 60000) return Step::Cancel;
        if (now < next) return Step::Wait;
        if (!accepted) {
            next = now + 1000;
            stable = ready && current ? stable + 1 : 0;
            return stable >= 3 ? Step::Request : Step::Wait;
        }
        if (now - accepted > 10000) return Step::Cancel;
        if (applied) return ready && current == applied ? Step::Reset : Step::Cancel;
        if (!ready || !current) return Step::Wait;
        next = now + 500;
        applied = current;
        return Step::Show;
    }
    void Accepted(uint64_t now) { accepted = now; next = now + 1500; }
};
}
