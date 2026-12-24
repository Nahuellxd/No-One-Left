#include "core/throwref.h"
#include <cassert>
#include <cstring>
#include <map>
#include <utility>

int main() {
    using namespace coop;
    using State = ThrowRefState;
    using Player = ThrowRefPlayer;
    constexpr uintptr_t self=0x20000, slot0=0x30000, node=0x40000, process=0x80000;
    std::map<std::pair<uintptr_t,size_t>,uint64_t> cells;
    auto set=[&](uintptr_t address, auto value) { cells[{address,sizeof(value)}]=value; };
    auto get=[&](uintptr_t address,void* buf,size_t size) {
        const auto it=cells.find({address,size});
        if (it==cells.end()) return false;
        std::memcpy(buf,&it->second,size);
        return true;
    };
    auto sample=[&] { return SampleThrowRef(self,slot0,get); };
    assert(sample().state == State::Unreadable);
    assert(SampleThrowRef(UINTPTR_MAX-6,slot0,get).state == State::Unreadable);
    set(self+0x20,uintptr_t(0)); set(self+0x28,uint32_t(0));
    assert(sample().state == State::Empty);
    set(self+0x20,node); set(self+0x28,uint32_t(123)); set(node+8,process);
    set(process+0x94,uint32_t(321));
    assert(sample().state == State::Stale);
    set(process+0x94,uint32_t(123)); set(process+0x48,uint64_t(456));
    const auto unknown=sample();
    assert(unknown.state==State::Valid && unknown.player==Player::Unknown && unknown.id==123 && unknown.type==456);
    set(slot0,node); set(slot0+8,uint32_t(123));
    const auto same=sample();
    assert(same.player==Player::Same && SameThrowRef(unknown,same));
    set(slot0,node+0x10); set(slot0+8,uint32_t(5)); set(node+0x18,process+0x1000);
    set(process+0x1000+0x94,uint32_t(5));
    assert(sample().player==Player::Different);
    set(self+0x28,uint32_t(888)); set(process+0x94,uint32_t(888));
    const auto changed=sample();
    assert(ThrowRefsComparable(same,changed) && !SameThrowRef(same,changed));
    assert(!ThrowRefsComparable({},changed));
    int guardReads=0;
    auto racing=[&](uintptr_t address,void* buf,size_t size) {
        if (address==process+0x94 && ++guardReads==2) set(process+0x94,uint32_t(77));
        return get(address,buf,size);
    };
    const auto raced=SampleThrowRef(self,slot0,racing);
    assert(raced.state==State::Changed && raced.id==0 && raced.process==0);
}
