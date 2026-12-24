#include "core/throwstep.h"
#include <cassert>
#include <cstring>
#include <map>
#include <limits>
#include <thread>
#include <vector>

int main() {
    using namespace coop;
    constexpr uintptr_t node=0x30000,proc=0x40000;
    const TrackLease lease{node,proc,7,123};
    std::map<std::pair<uintptr_t,size_t>,std::array<uint8_t,16>> mem;
    auto write=[&](uintptr_t a,auto v){std::memcpy(mem[{a,sizeof(v)}].data(),&v,sizeof(v));};
    auto read=[&](uintptr_t a,void* dst,size_t n) {
        const auto it=mem.find({a,n}); if(it==mem.end())return false;
        std::memcpy(dst,it->second.data(),n);return true;
    };
    write(node+8,proc); write(proc+0x80,node); write(proc+0x94,uint32_t(7)); write(proc+0x48,uint64_t(123));
    write(proc+0x1520,uint8_t(5));write(proc+0xb30,uint8_t(0));write(proc+0xe10,uint8_t(1));
    write(proc+0x130,TrackPoint{1,2,3});write(proc+0x5a0,TrackPoint{4,5,6});
    write(proc+0x600,TrackPoint{6,2,3});
    write(proc+0x5b0,0.25f);write(proc+0x5b4,1.25f);
    const auto before=ReadThrowStep(lease,read);
    assert(before.valid&&before.hasPoint&&before.hasMotion&&before.flags==5&&before.component==1&&before.motion.y==5);
    write(proc+0xb30,uint8_t(1));write(proc+0x5a0,TrackPoint{7,8,9});
    assert(before.native.hasClock&&before.native.hasTravel&&!before.native.hasVector);
    write(proc+0x600,TrackPoint{9,6,3});write(proc+0x5f0,TrackPoint{7,8,9});
    const auto after=ReadThrowStep(lease,read);
    assert(after.valid&&after.state==1&&after.motion.z==9);
    assert(after.native.hasPos&&after.native.hasVector&&after.native.vector.x==7);
    assert(ThrowMotionPosDelta({7,32,before,after})==5.0f);
    write(proc+0x600,TrackPoint{std::numeric_limits<float>::infinity(),0,0});
    const auto invalid=ReadThrowStep(lease,read);
    assert(invalid.valid&&!invalid.native.hasPos&&invalid.native.pos.x==0);
    assert(ThrowMotionPosDelta({7,32,before,invalid})<0);
    const auto stale=ReadThrowStep(lease,[&](uintptr_t a,void* d,size_t n){
        if(a==proc+0x5b4)write(proc+0x94,uint32_t(9));
        return read(a,d,n);
    });
    assert(!stale.valid&&!stale.native.hasClock&&ThrowMotionPosDelta({7,32,before,stale})<0);
    assert(!ReadThrowStep(lease,read).valid);
    ThrowStepQueue q;
    std::vector<std::thread> writers;
    for (unsigned j=0;j<4;++j) writers.emplace_back([&]{for (unsigned i=0;i<64;++i)q.Add({lease.id,i,before,after});});
    for(auto& w:writers)w.join();
    unsigned count=0;q.Drain([&](const auto& v){assert(v.id==lease.id&&v.age<64&&v.after.state==1);++count;});
    q.Drain([](const auto&){assert(false);});
    assert(count==192&&q.Reserved()==192&&q.Dropped()==64);
    q.Reset();assert(!q.Reserved()&&!q.Dropped());
}
