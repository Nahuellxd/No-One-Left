#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <limits>

namespace coop {
inline constexpr uint32_t kThrowRefBuild = 0x687df976;
inline constexpr uint32_t kThrowRefLaunch = 0xd21570;
inline constexpr uint32_t kThrowRefResume = 0xd20a45;
inline constexpr uint32_t kThrowRefValidation = 0xd215bd;
// Original launch bytes after the hook's 12-byte write, from ThrowPath.
// Exact initial handle loads, nonzero checks and Process::id comparison.
inline constexpr std::array<uint8_t, 60> kThrowRefValidationCode{
    0x48,0x8b,0xf2,0x48,0x8b,0xf9,0x4c,0x8b,0x6a,0x08,0x4c,0x8b,0x71,0x20,0x4d,0x85,
    0xf6,0x0f,0x84,0xba,0x0f,0x00,0x00,0x8b,0x41,0x28,0x85,0xc0,0x0f,0x84,0xaf,0x0f,
    0x00,0x00,0x4d,0x8b,0x76,0x08,0x4d,0x85,0xf6,0x0f,0x84,0xa2,0x0f,0x00,0x00,0x41,
    0x39,0x86,0x94,0x00,0x00,0x00,0x0f,0x85,0x95,0x0f,0x00,0x00
};
inline constexpr std::array<uint8_t, 32> kThrowRefCallerCode{
    0x48,0x8d,0x9e,0x50,0x03,0,0,0xf7,0x43,0x34,0,0,8,0,0x0f,0x84,
    0xfa,0,0,0,0x48,0x8b,0xcb,0xe8,0x0f,0x32,0xf8,0,0x84,0xc0,0x0f,0x84
};

enum class ThrowRefState { Skipped, Unreadable, Empty, Stale, Changed, Valid };
enum class ThrowRefPlayer { Unknown, Same, Different };
struct ThrowRef {
    ThrowRefState state{};
    ThrowRefPlayer player{};
    uint32_t id = 0;
    uint64_t type = 0;
    uintptr_t process = 0; // transient; stripped before a snapshot is buffered
};
template<class T, class ReadCode>
bool ReadThrowField(uintptr_t base, size_t off, T& out, ReadCode& read) {
    constexpr auto hi = std::numeric_limits<uintptr_t>::max();
    if (base < 0x10000 || base > hi - off || base + off > hi - (sizeof(T)-1)) return false;
    return read(base + off, &out, sizeof(T));
}
template<class ReadCode>
ThrowRef ReadThrowProcess(uintptr_t slot, bool readType, ReadCode& read) {
    using State = ThrowRefState;
    uintptr_t node=0, process=0, node2=0, process2=0;
    uint32_t id=0, found=0, id2=0, found2=0;
    uint64_t type=0;
    if (!ReadThrowField(slot,0,node,read) || !ReadThrowField(slot,8,id,read))
        return {State::Unreadable};
    if (!node || !id) return {State::Empty};
    if (!ReadThrowField(node,8,process,read)) return {State::Unreadable};
    if (!process) return {State::Empty};
    if (!ReadThrowField(process,0x94,found,read)) return {State::Unreadable};
    if (id != found) return {State::Stale};
    if (readType && !ReadThrowField(process,0x48,type,read)) return {State::Unreadable};
    // Reject snapshots that change while the chain is being read.
    if (!ReadThrowField(slot,0,node2,read) || !ReadThrowField(slot,8,id2,read) ||
        !ReadThrowField(node,8,process2,read) || !ReadThrowField(process,0x94,found2,read))
        return {State::Unreadable};
    if (node != node2 || id != id2 || process != process2 || found != found2) return {State::Changed};
    return {State::Valid,ThrowRefPlayer::Unknown,id,type,process};
}
template<class ReadCode>
ThrowRef SampleThrowRef(uintptr_t launchSelf, uintptr_t playerHandle, ReadCode read) {
    if (launchSelf > std::numeric_limits<uintptr_t>::max()-0x20 || launchSelf < 0x10000)
        return {ThrowRefState::Unreadable};
    auto ref=ReadThrowProcess(launchSelf+0x20,true,read);
    if (ref.state != ThrowRefState::Valid) return ref;
    const auto player=ReadThrowProcess(playerHandle,false,read);
    if (player.state == ThrowRefState::Valid)
        ref.player=ref.process == player.process && ref.id == player.id ? ThrowRefPlayer::Same : ThrowRefPlayer::Different;
    return ref;
}
inline bool ThrowRefsComparable(const ThrowRef& a, const ThrowRef& b) {
    return a.state == ThrowRefState::Valid && b.state == ThrowRefState::Valid;
}
inline bool SameThrowRef(const ThrowRef& a, const ThrowRef& b) {
    return ThrowRefsComparable(a,b) && a.process == b.process && a.id == b.id;
}
} // namespace coop
