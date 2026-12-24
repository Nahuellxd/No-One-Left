#include "core/throwroutines.h"
#include <cassert>

int main() {
    using namespace coop;
    constexpr uintptr_t base=0x140000000ULL;
    constexpr PhysImage im{base,base+0x1000,0,0x6000,0x5000,0};
    constexpr ThrowRoutine r{"test",0x1700,0x300};
    assert(ThrowRoutineSize(im,r,0x1600,0x1900)==0x300);
    assert(ThrowRoutineSize(im,r,0x1600,0x1a00)==0x300);
    assert(ThrowRoutineSize(im,r,0x1600,0x1800)==0x200);
    assert(ThrowRoutineSize(im,r,0x1800,0x1900)==0);
    assert(ThrowRoutineSize(im,r,0x1600,0x1700)==0);
    assert(ThrowRoutineSize(im,r,0x1400,0x1900)==0);
    assert(ThrowRoutineSize(im,r,0x900,0x1900)==0);
    assert(ThrowRoutineSize(im,r,0x1600,0x6001)==0);
    assert(ThrowRoutineSize(im,ThrowRoutine{"test",0x1700,3073},0x1600,0x1900)==0);
    constexpr PhysImage smaller{base,base+0x1000,0,0x6000,0x800,0};
    assert(ThrowRoutineSize(smaller,r,0x1600,0x1900)==0);
    assert(ThrowRoutineSize(im,ThrowRoutine{"test",0x17ff,0x200},0x1600,0x1900)==0x200);
    assert(ThrowCandidateSize(im,r)==0x300);
    assert(ThrowCandidateSize(smaller,r)==0);
    assert(ThrowCandidateSize(im,ThrowRoutine{"test",0x5fff,2})==0);
    assert(ThrowCandidateSize(im,ThrowRoutine{"test",0x5fff,1})==1);
    assert(ThrowCandidateSize(im,ThrowRoutine{"test",0,2})==0);
    assert(ThrowCandidateSize(im,ThrowRoutine{"test",0x1700,0})==0);
    assert(ThrowCandidateSize(im,ThrowRoutine{"test",0x1700,3073})==0);
    constexpr PhysImage high{UINTPTR_MAX-0x100,UINTPTR_MAX-0x80,0,0x101,0x81,0};
    assert(ThrowCandidateSize(high,ThrowRoutine{"test",0x200,2})==0);
    constexpr PhysImage wraps{UINTPTR_MAX-0x100,UINTPTR_MAX-0x80,0,0x102,0x82,0};
    assert(ThrowCandidateSize(wraps,ThrowRoutine{"test",0x100,2})==0);
    size_t sum=0;
    for (const auto& spec:kThrowCandidates) sum+=spec.cap;
    assert(sum==6144);
}
