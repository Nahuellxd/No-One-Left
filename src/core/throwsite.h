#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace coop {
// Read only game .text, never values passed as arguments or returned from a hook.
inline constexpr size_t kThrowContinuation = 32;
enum class ThrowSiteState { Outside, Unreadable, Unverified, Direct };
struct ThrowSite {
    ThrowSiteState state{};
    uint32_t resumeRva = 0;
    std::array<uint8_t, kThrowContinuation> continuation{};
};
template<class ReadCode>
ThrowSite InspectThrowSite(uintptr_t base, size_t imageSize, uintptr_t text, size_t textSize,
                           uintptr_t resume, uintptr_t target, ReadCode read) {
    ThrowSite site;
    // MainModule falls back to the whole image if it finds no .text. Reject that fallback.
    if (!base || text <= base || text - base >= imageSize ||
        textSize > imageSize - (text - base) || resume < text ||
        resume - text >= textSize || resume - base > std::numeric_limits<uint32_t>::max())
        return site;
    site.resumeRva = static_cast<uint32_t>(resume - base);
    site.state = ThrowSiteState::Unverified;
    if (resume - text < 5 || textSize - (resume - text) < kThrowContinuation) return site;
    std::array<uint8_t, 5 + kThrowContinuation> bytes{};
    if (!read(resume - 5, bytes.data(), bytes.size())) {
        site.state = ThrowSiteState::Unreadable;
        return site;
    }
    if (bytes[0] != 0xe8 || target < text || target - text >= textSize) return site;
    uint32_t raw = 0;
    for (unsigned i = 0; i < 4; ++i) raw |= uint32_t(bytes[i + 1]) << (8 * i);
    // Compare in image-relative coordinates, avoiding absolute address wraparound.
    if (target - base > std::numeric_limits<uint32_t>::max()) return site;
    const int64_t delta = raw < 0x80000000u ? int64_t(raw) : int64_t(raw) - 0x100000000LL;
    if (int64_t(site.resumeRva) + delta != int64_t(target - base)) return site;
    site.state = ThrowSiteState::Direct;
    for (size_t i = 0; i < kThrowContinuation; ++i) site.continuation[i] = bytes[i + 5];
    return site;
}
} // namespace coop
