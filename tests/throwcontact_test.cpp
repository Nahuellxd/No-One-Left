#include "core/throwcontact.h"
#include <cassert>
#include <map>
#include <utility>
#include <vector>

int main() {
    using namespace coop;
    constexpr uintptr_t node=0x30000, proc=0x40000, slot=0x51000;
    const TrackLease lease{node,proc,7,123};
    std::map<std::pair<uintptr_t,size_t>,std::array<uint8_t,16>> mem;
    auto write=[&](uintptr_t a,auto v) { std::memcpy(mem[{a,sizeof(v)}].data(),&v,sizeof(v)); };
    auto read=[&](uintptr_t a,void* b,size_t n) {
        auto i=mem.find({a,n}); if (i==mem.end()) return false;
        std::memcpy(b,i->second.data(),n); return true;
    };
    auto wire=[](uint64_t n,uint32_t id) {
        std::array<uint8_t,12> b{}; std::memcpy(b.data(),&n,8); std::memcpy(b.data()+8,&id,4); return b;
    };
    write(slot,wire(node,7));
    write(node+8,proc); write(proc+0x80,node); write(proc+0x94,uint32_t(7)); write(proc+0x48,uint64_t(123));
    write(proc+kTrackPositionOffset,TrackPoint{3,2,1});
    const auto key=ReadContactKey(slot,read);
    assert(key.Matches(lease) && !ReadContactKey(0,read).Matches(lease));
    const ContactKey wrongNode{node+16,7},wrongId{node,8};
    ContactWindow c;
    std::vector<ContactRecord> rows;
    auto take=[&](ContactRecord r) { rows.push_back(r); };
    assert(c.Arm(lease,100) && c.Until()==2600);
    c.Observe(99,42,1,key,{},read);
    c.Observe(101,42,1,wrongNode,wrongId,read);
    c.Observe(102,42,1,key,{},read);
    c.Observe(103,43,3,{},key,read);
    c.Observe(104,44,4,key,key,read);
    c.Observe(2600,44,4,key,key,read);
    c.Drain(take); c.Drain(take);
    assert(rows.size()==3 && rows[0].role==1 && rows[1].role==2 && rows[2].role==3);
    assert(rows[0].check==TrackRead::Ok && rows[0].sinceEmit==2 && rows[0].position.x==3);
    write(proc+0x94,uint32_t(100));
    c.Observe(110,42,1,key,{},read);
    c.Drain(take); assert(rows.size()==4 && rows.back().check==TrackRead::Stale);
    for (size_t i=0;i<ContactWindow::kCapacity;++i) c.Observe(120,42,1,key,{},read);
    c.Drain(take); assert(rows.size()==ContactWindow::kCapacity && c.Dropped()==4);
    assert(c.Arm(lease,2600) && c.Leases()==2);
    for (unsigned i=2;i<=ContactWindow::kLeaseCapacity;++i)
        c.Arm(TrackLease{node+16ull*i,proc,uint32_t(100+i),123},2600);
    assert(c.MissedLeases()==1);
    c.Reset(); assert(!c.Reserved() && !c.Leases() && !c.Dropped() && !c.Until());
}
