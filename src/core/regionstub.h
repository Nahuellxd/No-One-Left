#pragma once
#include <array>
#include <cstdint>
#include <cstring>

// Code put after a call inside a game function: calls fn, keeps the call's result, runs the 16 bytes it replaced and goes
// back. The stack is aligned there as at the call before it.
namespace coop {
inline std::array<uint8_t,60> RegionStub(uintptr_t fn,uintptr_t back,const uint8_t (&after)[16]) {
    std::array<uint8_t,60> s{0x48,0x83,0xEC,0x30, 0x48,0x89,0x44,0x24,0x20, 0x48,0xB8,0,0,0,0,0,0,0,0, 0xFF,0xD0,
        0x48,0x8B,0x44,0x24,0x20, 0x48,0x83,0xC4,0x30};
    std::memcpy(s.data()+11,&fn,8); std::memcpy(s.data()+30,after,16);
    const uint8_t jmp[6]={0xFF,0x25,0,0,0,0}; std::memcpy(s.data()+46,jmp,6); std::memcpy(s.data()+52,&back,8);
    return s;
}
} // namespace coop
