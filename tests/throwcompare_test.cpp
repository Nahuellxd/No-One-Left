#include "core/throwcompare.h"
#include "core/throwcontact.h"
#include <cassert>
#include <map>
#include <thread>
#include <vector>

int main() {
    using namespace coop;
    constexpr uintptr_t node=0x30000, proc=0x40000;
    const TrackLease lease{node,proc,7,123};
    std::map<std::pair<uintptr_t,size_t>,std::array<uint8_t,16>> mem;
    const auto write=[&](uintptr_t a,auto v) { std::memcpy(mem[{a,sizeof(v)}].data(),&v,sizeof(v)); };
    auto read=[&](uintptr_t a,void* b,size_t n) {
        auto i=mem.find({a,n}); if (i==mem.end()) return false;
        std::memcpy(b,i->second.data(),n); return true;
    };
    write(node+8,proc); write(proc+0x80,node); write(proc+0x94,uint32_t(7)); write(proc+0x48,uint64_t(123));
    write(proc+0xe10,uint8_t(0));write(proc+0x1520,uint8_t(0x40));write(proc+0x1550,TrackPoint{2,3,4});
    auto s=ReadThrowCompareSource(lease,read);
    assert(s.source==CompareSource::LaunchStored && s.hasPreset && s.preset.z==4);
    write(proc+0xe10,uint8_t(1));
    s=ReadThrowCompareSource(lease,read);
    assert(s.source==CompareSource::Component && s.hasPreset);
    assert(ThrowCompareSource(0,0)==CompareSource::None);
    ContactWindow window; uint64_t age=0; TrackLease out;
    assert(window.Arm(lease,100));
    assert(!window.FindProcess(proc,99,out,age,read));
    assert(!window.FindProcess(proc+1,150,out,age,read));
    assert(window.FindProcess(proc,150,out,age,read) && age==50 && out.id==7);
    assert(!window.FindProcess(proc,2600,out,age,read));
    assert(window.Arm(lease,122) && !window.FindProcess(proc,150,out,age,read));
    write(proc+0x94,uint32_t(9));
    assert(ReadThrowCompareSource(lease,read).source==CompareSource::Unknown);
    assert(!window.FindProcess(proc,150,out,age,read));
    ThrowCompareQueue queue;
    std::vector<std::thread> workers;
    for (unsigned j=0;j<4;++j) workers.emplace_back([&,j]{
        for (unsigned i=0;i<48;++i) queue.Add({j+1,i});
    });
    for (auto& w:workers) w.join();
    unsigned n=0; queue.Drain([&](const auto& row) {++n;assert(row.id>=1&&row.id<=4&&row.age<48);});
    queue.Drain([&](const auto&) {assert(false);});
    assert(n==128 && queue.Reserved()==128 && queue.Dropped()==64);
    queue.Skip(); assert(queue.Skipped()==1); queue.Reset(); assert(!queue.Reserved()&&!queue.Dropped()&&!queue.Skipped());
}
