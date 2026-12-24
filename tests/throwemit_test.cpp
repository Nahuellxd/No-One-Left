#include "core/throwemit.h"
#include <cassert>
#include <cstring>
#include <map>
#include <utility>
int main() {
    using namespace coop;
    constexpr uintptr_t caller=0x140d21cd5ULL, target=0x1415734d0ULL;
    constexpr uint32_t displacement=uint32_t(kThrowEmitCall[13]) |
        (uint32_t(kThrowEmitCall[14])<<8) | (uint32_t(kThrowEmitCall[15])<<16) |
        (uint32_t(kThrowEmitCall[16])<<24);
    static_assert(kThrowEmitCall[12]==0xe8 && caller+displacement==target);
    static_assert(kThrowEmitEntry.size()==18 && kThrowEmitEntry[11]==0x48 &&
        kThrowEmitEntry[12]==0x81 && kThrowEmitEntry[13]==0xec && kThrowEmitEntry[17]==0);
    assert(IsThrowEmit(caller,caller,kThrowEmitSid));
    assert(!IsThrowEmit(0,0,kThrowEmitSid));
    assert(!IsThrowEmit(caller,caller+1,kThrowEmitSid));
    assert(!IsThrowEmit(caller,caller,kThrowEmitSid-1));
    constexpr uintptr_t heldSlot=0x20000, playerSlot=0x22000, emitSlot=0x24000;
    constexpr uintptr_t held=0x31000, player=0x32000, projectile=0x33000;
    std::map<std::pair<uintptr_t,size_t>,uint64_t> memory;
    auto write=[&](uintptr_t at,auto v) { memory[{at,sizeof(v)}]=v; };
    auto read=[&](uintptr_t at,void* out,size_t n) {
        const auto it=memory.find({at,n});
        if (it==memory.end()) return false;
        std::memcpy(out,&it->second,n);
        return true;
    };
    auto record=[&](uintptr_t slot,uintptr_t process,uint32_t id) {
        write(slot,process+0x10000); write(slot+8,id);
        write(process+0x10008,process); write(process+0x94,id);
        write(process+0x48,uint64_t(999));
    };
    record(heldSlot,held,1); record(playerSlot,player,2); record(emitSlot,projectile,3);
    const auto before=ReadThrowProcess(heldSlot,true,read);
    auto emit=InspectThrowEmit(emitSlot,playerSlot,before,read);
    assert(emit.ref.state==ThrowRefState::Valid && emit.held==EmitMatch::Different &&
        emit.ref.player==ThrowRefPlayer::Different && emit.ref.id==3 && !emit.ref.process);
    const auto same=InspectThrowEmit(heldSlot,playerSlot,before,read);
    assert(same.held==EmitMatch::Same && same.ref.player==ThrowRefPlayer::Different);
    const auto own=InspectThrowEmit(playerSlot,playerSlot,before,read);
    assert(own.held==EmitMatch::Different && own.ref.player==ThrowRefPlayer::Same);
    assert(InspectThrowEmit(emitSlot,0,{},read).ref.player==ThrowRefPlayer::Unknown);
    write(emitSlot+8,uint32_t(1));
    const auto stale=InspectThrowEmit(emitSlot,playerSlot,before,read);
    assert(stale.ref.state==ThrowRefState::Stale && stale.held==EmitMatch::Unknown);
    EmitWindow window;
    for (int i=0;i<4;++i) window.Push(emit);
    assert(window.count==3 && window.dropped==1);
}
