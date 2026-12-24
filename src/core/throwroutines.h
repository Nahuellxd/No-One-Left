#pragma once
#include "core/throwphysics.h"

namespace coop {
struct ThrowRoutine {
    const char* label;
    uint32_t seed;
    uint16_t cap;
};
// Fixed offline-analysis seeds. A seed is a call target or decoded branch target,
// not evidence of an executed path or an impact.
inline constexpr std::array<ThrowRoutine, 10> kThrowRoutines{{
    {"flight_entry",   0x11ce420, 1536},
    {"flight_branch",  0x11ce4aa, 1536},
    {"flight_tail_a",  0x11ce80b, 1536},
    {"flight_tail_b",  0x11ce84a, 1536},
    {"flight_helper",  0x11bc100, 2048},
    {"flight_follow",  0x1dc9470, 1024},
    {"component",      0x11bcee0, 1024},
    {"component_tail", 0x11bd018, 1024},
    {"release_helper", 0x11ba290, 1024},
    {"spawn_helper",   0xd27cd0,  3072}
}};
inline constexpr size_t kThrowRoutineMax=3072;
// Fixed contiguous code samples, based on verified direct calls from ThrowRoutines.
inline constexpr std::array<ThrowRoutine,3> kThrowCandidates{{
    {"result",     0x11c49a0, 3072},
    {"descriptor", 0x14cfc30, 1536},
    {"dispatcher", 0x1573150, 1536},
}};
inline constexpr std::array<ThrowRoutine,3> kThrowSources{{
    {"component_get",    0x11c3ea0, 768},
    {"component_adjust", 0x11c3ee0, 1536},
    {"physics_helper",   0x11c82e0, 3072},
}};
inline size_t ThrowCandidateSize(const PhysImage& im,const ThrowRoutine& spec) {
    if (!spec.seed || !spec.cap || spec.cap>kThrowRoutineMax ||
        im.base>UINTPTR_MAX-spec.seed) return 0;
    const auto at=im.base+spec.seed;
    if (size_t(spec.cap-1)>UINTPTR_MAX-at || !im.Code(at,spec.cap)) return 0;
    return spec.cap;
}

inline size_t ThrowRoutineSize(const PhysImage& im, const ThrowRoutine& spec, uint32_t begin,uint32_t end) {
    if (!begin || begin>spec.seed || spec.seed>=end || end>im.imageSize ||
        begin>=im.imageSize || im.base>UINTPTR_MAX-end || !spec.cap || spec.cap>kThrowRoutineMax) return 0;
    if (!im.Code(im.base+begin,end-begin)) return 0;
    const size_t len=end-begin;
    const size_t n=len<spec.cap ? len : spec.cap;
    // Don't log a misleading region that omits the very instruction being investigated.
    return spec.seed-begin<n ? n : 0;
}
} // namespace coop
