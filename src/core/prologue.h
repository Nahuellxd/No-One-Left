// How many whole instructions at the start of a function cover the bytes a hook overwrites. Only the kinds a function begins with
// and that mean the same anywhere; anything else (jumps, calls, addresses relative to the code) gives 0: not hooked.
// Game-free (tests/animlist_test.cpp).
#pragma once
#include <cstddef>
#include <cstdint>

namespace coop {
inline size_t WholeInstructions(const uint8_t* p, size_t have, size_t need) {
    size_t at = 0;
    while (at < need) {
        size_t i = at; const auto left = [&](size_t n) { return i + n <= have; };
        if (!left(1)) return 0;
        const bool rex = (p[i] & 0xF0) == 0x40; if (rex) ++i;
        if (!left(1)) return 0;
        const uint8_t op = p[i++];
        if (op >= 0x50 && op <= 0x57) { at = i; continue; }   // push
        size_t tail = 0;
        if (op == 0x0F) {
            if (!left(1)) return 0;
            const uint8_t b = p[i++];
            if (b != 0x28 && b != 0x29 && b != 0x57 && b != 0x10 && b != 0x11) return 0;
        } else if (op == 0x83) tail = 1;
        else if (op == 0x81) tail = 4;
        else if (op != 0x89 && op != 0x8B && op != 0x8D && op != 0x33 && op != 0x31 && op != 0x85 && op != 0x3B) return 0;
        if (!left(1)) return 0;
        const uint8_t m = p[i++], mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            if (mod == 0 && rm == 5) return 0;   // relative to the code
            if (rm == 4) { if (!left(1)) return 0; const uint8_t sib = p[i++]; if (mod == 0 && (sib & 7) == 5) tail += 4; }
            tail += mod == 1 ? 1 : mod == 2 ? 4 : 0;
        }
        if (!left(tail)) return 0;
        at = i + tail;
    }
    return at;
}
} // namespace coop
