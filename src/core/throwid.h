#pragma once
#include "core/throwemit.h"
#include <array>
#include <cstdint>
#include <cstddef>
namespace coop {
enum class ThrowIdKind { Release, Launch };
// Observations are deliberately opaque. Neither an argument nor a return word is
// evidence of an entity handle. This component never dereferences them.
struct ThrowIdRecord {
    ThrowIdKind kind{};
    int context = -1;
    uint64_t at = 0, self = 0, arg = 0, result = 0;
    unsigned seq = 0;
    uintptr_t resume = 0;
    ThrowRef before{}, after{};
    bool comparable = false, unchanged = false;
    EmitWindow emitted{};
    bool emitScope = false;
};
constexpr uint64_t ThrowIdToken(uint64_t v, uint64_t salt) {
    if (!v) return 0;
    v ^= salt;
    v ^= v >> 30; v *= 0xbf58476d1ce4e5b9ULL;
    v ^= v >> 27; v *= 0x94d049bb133111ebULL;
    v ^= v >> 31;
    return v;
}
constexpr const char* ThrowIdShape(uint64_t v) {
    return v == 0 ? "zero" : v == 1 ? "one" : v <= 0xffff ? "small_word" : "unknown_word";
}
class ThrowIdWindow {
public:
    static constexpr size_t kCap = 96;
    void Begin(uint64_t salt) { salt_ = salt; count_ = emitted_ = 0; dropped_ = 0; }
    void Push(ThrowIdRecord row) {
        if (count_ == rows_.size()) { ++dropped_; return; }
        row.seq = static_cast<unsigned>(count_) + 1;
        rows_[count_++] = row;
    }
    template<class Sink> size_t Drain(Sink sink) {
        size_t start = emitted_;
        while (emitted_ < count_) {
            sink(rows_[emitted_], salt_);
            rows_[emitted_++]={};
        }
        return emitted_ - start;
    }
    unsigned Dropped() const { return dropped_; }
private:
    std::array<ThrowIdRecord, kCap> rows_{};
    uint64_t salt_ = 0;
    size_t count_ = 0, emitted_ = 0;
    unsigned dropped_ = 0;
};
} // namespace coop
