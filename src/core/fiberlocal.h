#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

// The game runs its jobs on fibers, and a fiber that waits may go on in another thread. A thread_local set around a
// call into the game is then left behind on the first thread, where the next job reads it, and is missing on the second:
// that gave other jobs an old pointer to the clone as "the player" (crashes of 2026-12-22 20:59 and 21:20). This keeps
// a value per fiber. `who` is the running fiber; only it touches its own value.
namespace coop {
template <class T, size_t N = 32>
class FiberLocal {
public:
    bool Set(uintptr_t who, T value) {
        if (Slot* s = Find(who)) { s->value = value; return true; }
        for (auto& s : slots_) {
            uintptr_t none = 0;
            if (!s.who.compare_exchange_strong(none, who)) continue;
            s.value = value;
            used_.fetch_add(1);
            return true;
        }
        return false;
    }
    void Clear(uintptr_t who) {
        if (Slot* s = Find(who)) { used_.fetch_sub(1); s->who.store(0); }
    }
    T Get(uintptr_t who, T none) const {
        const Slot* s = Find(who);
        return s ? s->value : none;
    }
    size_t Used() const { return used_.load(); }
private:
    struct Slot { std::atomic<uintptr_t> who{0}; T value{}; };
    const Slot* Find(uintptr_t who) const {
        if (!used_.load(std::memory_order_acquire)) return nullptr;
        for (auto& s : slots_) if (s.who.load(std::memory_order_acquire) == who) return &s;
        return nullptr;
    }
    Slot* Find(uintptr_t who) { return const_cast<Slot*>(static_cast<const FiberLocal*>(this)->Find(who)); }
    Slot slots_[N];
    std::atomic<size_t> used_{0};
};
} // namespace coop
