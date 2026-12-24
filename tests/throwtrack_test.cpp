#include "core/throwemit.h"
#include <cassert>
#include <cstring>
#include <limits>
#include <map>
#include <utility>
#include <vector>

int main() {
    using namespace coop;
    constexpr uintptr_t node=0x30000, proc=0x40000, localSlot=0x51000,
                        eventSlot=0x52000, player=0x53000, playerNode=0x54000;
    std::map<std::pair<uintptr_t,size_t>,std::array<uint8_t,16>> memory;
    auto write=[&](uintptr_t at,auto v) {
        static_assert(sizeof(v)<=16);
        std::memcpy(memory[{at,sizeof(v)}].data(),&v,sizeof(v));
    };
    auto read=[&](uintptr_t at,void* dst,size_t n) {
        const auto it=memory.find({at,n});
        if (it==memory.end()) return false;
        std::memcpy(dst,it->second.data(),n);
        return true;
    };
    write(eventSlot,node); write(eventSlot+8,uint32_t(7));
    write(node+8,proc); write(proc+0x80,node); write(proc+0x94,uint32_t(7)); write(proc+0x48,uint64_t(123));
    write(localSlot,playerNode); write(localSlot+8,uint32_t(11));
    write(playerNode+8,player); write(player+0x94,uint32_t(11));
    write(proc+kTrackPositionOffset,TrackPoint{2,3,4});
    const ThrowRef held{ThrowRefState::Valid,ThrowRefPlayer::Different,99,9,0x55000};
    const auto emit=InspectThrowEmit(eventSlot,localSlot,held,read);
    assert(emit.lease && !emit.ref.process && emit.launchRead==TrackRead::Ok && emit.atEmit.x==2);
    assert(!InspectThrowEmit(eventSlot,localSlot,{},read).lease);
    assert(!InspectThrowEmit(eventSlot,localSlot,{ThrowRefState::Valid,ThrowRefPlayer::Unknown,7,123,proc},read).lease);
    assert(!InspectThrowEmit(eventSlot,0,held,read).lease);
    TrackWindow w;
    std::vector<TrackSample> samples;
    auto take=[&](TrackSample s){samples.push_back(s);};
    w.Arm(1,100,emit.lease,take);
    w.Poll(99,read,take); assert(samples.empty());
    w.Poll(110,read,take); assert(samples.size()==1 && samples.back().age==10 && samples.back().p.z==4);
    write(proc+kTrackPositionOffset,TrackPoint{8,3,6});
    w.Poll(125,read,take); assert(samples.size()==1);
    w.Poll(143,read,take); assert(samples.size()==2 && samples.back().p.x==8);
    int changed=0;
    auto changing=[&](uintptr_t at,void* dst,size_t n) {
        if (at==proc+kTrackPositionOffset) write(at,TrackPoint{float(++changed),3,5});
        return read(at,dst,n);
    };
    w.Poll(176,changing,take); assert(samples.size()==2);
    write(proc+0x94,uint32_t(8));
    w.Poll(209,read,take);
    assert(samples.size()==3 && samples.back().result==TrackResult::Stale &&
        samples.back().skipped==1 && samples.back().points==2);
    write(proc+0x94,uint32_t(7));
    {   // moved in memory: followed when it is the same process, given up when it is another one
        constexpr uintptr_t moved=0x71000;
        const auto put=[&](uintptr_t p) { write(p+0x80,node); write(p+0x94,uint32_t(7)); write(p+0x48,uint64_t(123)); };
        TrackWindow m; std::vector<TrackSample> got; auto keep=[&](TrackSample s){got.push_back(s);};
        m.Arm(2,100,emit.lease,keep);
        put(moved); write(moved+kTrackPositionOffset,TrackPoint{9,9,9}); write(node+8,moved);
        m.Poll(110,read,keep); assert(got.size()==1 && got.back().result==TrackResult::Point && got.back().p.x==9);
        write(moved+0x94,uint32_t(8)); m.Poll(150,read,keep); assert(got.back().result==TrackResult::Stale);
        write(node+8,proc);
    }
    write(proc+0x48,uint64_t(124));
    TrackPoint point{};
    assert(ReadTrackPoint(emit.lease,point,read)==TrackRead::Stale);
    write(proc+0x48,uint64_t(123)); write(proc+0x80,node+16);
    assert(ReadTrackPoint(emit.lease,point,read)==TrackRead::Stale);
    write(proc+0x80,node);
    write(proc+kTrackPositionOffset,TrackPoint{std::numeric_limits<float>::infinity(),0,0});
    assert(ReadTrackPoint(emit.lease,point,read)==TrackRead::InvalidPoint);
    auto unreadable=[&](uintptr_t at,void* dst,size_t n) {
        return at!=proc+kTrackPositionOffset && read(at,dst,n);
    };
    assert(ReadTrackPoint(emit.lease,point,unreadable)==TrackRead::Unreadable);
    w.Arm(2,100,emit.lease,take);
    w.Poll(2600,unreadable,take); assert(samples.back().result==TrackResult::Expired);
    for (unsigned e=3;e<8;++e) w.Arm(e,3000,emit.lease,take);
    assert(samples.back().result==TrackResult::Capacity);
    w.Stop(3010,take); assert(samples.back().result==TrackResult::Stopped && samples.back().event==6);
    w.Arm(8,4000,{},take); assert(samples.back().result==TrackResult::NoLease);
}
