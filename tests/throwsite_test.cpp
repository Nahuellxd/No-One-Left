#include "core/throwsite.h"
#include <cassert>
#include <cstring>

int main() {
    using namespace coop;
    constexpr uintptr_t base = 0x140000000ULL, text = base + 0x1000;
    constexpr size_t imageSize = 0x4000, textSize = 0x2000;
    constexpr uintptr_t resume = text + 0x100;
    std::array<uint8_t, 5 + kThrowContinuation> bytes{};
    unsigned reads = 0;
    bool readable = true;
    auto read = [&](uintptr_t addr, void* out, size_t n) {
        assert(addr == resume - 5 && n == bytes.size());
        ++reads;
        if (readable) std::memcpy(out, bytes.data(), n);
        return readable;
    };
    auto setTarget = [&](uintptr_t target) {
        bytes[0] = 0xe8;
        const auto d = static_cast<uint32_t>(target - resume);
        for (unsigned i = 0; i < 4; ++i) bytes[i + 1] = (d >> (8 * i)) & 0xff;
        for (size_t i = 5; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i);
    };
    auto inspect = [&](uintptr_t target) { return InspectThrowSite(base, imageSize, text, textSize, resume, target, read); };
    for (auto target : {text + 0x80, text + 0x180}) {
        setTarget(target);
        const auto site = inspect(target);
        assert(site.state == ThrowSiteState::Direct && site.resumeRva == 0x1100);
        for (size_t i = 0; i < kThrowContinuation; ++i) assert(site.continuation[i] == bytes[i + 5]);
        assert(inspect(target + 1).state == ThrowSiteState::Unverified);
        bytes[0] = 0xff;
        assert(inspect(target).state == ThrowSiteState::Unverified);
        readable = false;
        assert(inspect(target).state == ThrowSiteState::Unreadable);
        readable = true;
    }
    const unsigned prior = reads;
    assert(InspectThrowSite(base, imageSize, text, textSize, base + 16, text, read).state == ThrowSiteState::Outside);
    assert(InspectThrowSite(base, imageSize, base, imageSize, resume, text, read).state == ThrowSiteState::Outside);
    assert(InspectThrowSite(base, imageSize, text, imageSize, resume, text, read).state == ThrowSiteState::Outside);
    assert(InspectThrowSite(base, imageSize, text, textSize, text + 4, text, read).state == ThrowSiteState::Unverified);
    assert(InspectThrowSite(base, imageSize, text, textSize, text + textSize - 31, text, read).state == ThrowSiteState::Unverified);
    assert(prior == reads);
}
