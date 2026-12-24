#pragma once
#include "core/throwtrack.h"
#include "core/throwphysics.h"
#include <array>
#include <cstdint>

namespace coop {
inline constexpr uint32_t kThrowEmitDispatch = 0x15734d0;
inline constexpr uint32_t kThrowEmitResume = 0xd21cd5;
inline constexpr uint64_t kThrowEmitSid = 0xc2f7fb66d732410bULL;
// Existing Event::Send signature used by the bridge. Steal no RIP-relative bytes.
inline constexpr std::array<uint8_t,18> kThrowEmitEntry{
    0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x81,0xec,0x90,0x01,0x00,0x00
};
inline constexpr std::array<uint8_t,18> kThrowEmitCall{
    0x4c,0x8d,0x4d,0x40,0x48,0x8d,0x55,0xb0,0x48,0x8d,0x4d,0x70,0xe8,0xfb,0x17,0x85,0x00,0x44
};
inline constexpr std::array<uint8_t,30> kThrowEmitArgs{
    0x48,0x8b,0x83,0x80,0,0,0,0x48,0x89,0x45,0x40,0x8b,0x83,0x94,0,0,
    0,0x89,0x45,0x48,0x49,0xb8,0x0b,0x41,0x32,0xd7,0x66,0xfb,0xf7,0xc2
};
enum class EmitMatch { Unknown, Same, Different };
struct EmitRecord {
    ThrowRef ref{};
    EmitMatch held{};
    TrackLease lease{};
    TrackPoint atEmit{};
    TrackRead launchRead=TrackRead::Unreadable;
    uint64_t at=0;
    PhysIdentity phys{};
};
struct EmitWindow {
    std::array<EmitRecord,3> rows{};
    unsigned count=0, dropped=0;
    void Push(EmitRecord row) {
        if (count==rows.size()) { ++dropped; return; }
        row.ref.process=0;
        rows[count++]=row;
    }
};
inline constexpr bool IsThrowEmit(uintptr_t expectedResume, uintptr_t resume, uint64_t sid) {
    return expectedResume && resume==expectedResume && sid==kThrowEmitSid;
}
template<class ReadCode>
EmitRecord InspectThrowEmit(uintptr_t handle, uintptr_t playerHandle, const ThrowRef& held, ReadCode read) {
    EmitRecord out;
    out.ref=ReadThrowProcess(handle,true,read);
    if (out.ref.state!=ThrowRefState::Valid) return out;
    if (held.state==ThrowRefState::Valid)
        out.held=SameThrowRef(out.ref,held) ? EmitMatch::Same : EmitMatch::Different;
    const auto player=ReadThrowProcess(playerHandle,false,read);
    if (player.state==ThrowRefState::Valid)
        out.ref.player=SameThrowRef(out.ref,player) ? ThrowRefPlayer::Same : ThrowRefPlayer::Different;
    if (out.ref.player==ThrowRefPlayer::Different && out.held==EmitMatch::Different) {
        uintptr_t node=0;
        if (ReadThrowField(handle,0,node,read)) {
            const TrackLease candidate{node,out.ref.process,out.ref.id,out.ref.type};
            if (TrackValidate(candidate,read)==TrackRead::Ok) {
                out.lease=candidate;
                out.launchRead=ReadTrackPoint(candidate,out.atEmit,read);
            }
        }
    }
    // The comparison snapshot strips the raw pointer; the bounded sampler retains a validated lease.
    out.ref.process=0;
    return out;
}
} // namespace coop
