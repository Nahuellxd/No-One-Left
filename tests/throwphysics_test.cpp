#include "core/throwphysics.h"
#include <cassert>
#include <cstring>
#include <map>
#include <utility>
int main() {
    using namespace coop;
    constexpr uintptr_t base=0x140000000ULL, code=base+0x1000, data=base+0x8000, proc=0x20000ULL;
    constexpr PhysImage im{base,code,data,0xc000,0x6000,0x2000};
    std::map<std::pair<uintptr_t,size_t>,std::array<uint8_t,32>> mem;
    auto put=[&](uintptr_t a,auto v){ std::memcpy(mem[{a,sizeof(v)}].data(),&v,sizeof(v)); };
    auto get=[&](uintptr_t a,void* out,size_t n){
        auto it=mem.find({a,n}); if(it==mem.end())return false;
        std::memcpy(out,it->second.data(),n); return true;
    };
    put(proc,data+0x100); put(data+0x100,code+10); put(data+0x108,code+20); put(data+0x110,data+10);
    assert(PhysVtable(im,proc,get)==0x8100 && !PhysVtable(im,0,get));
    const auto t=PhysReadTable(im,0x8100,get);
    assert(t.size==2 && t.slots[0]==0x100a && t.slots[1]==0x1014 && !PhysSharedAt(t,2));
    assert(PhysReadTable(im,0x1000,get).size==0);
    constexpr PhysImage wrong{base,base,data,0xc000,0xc000,0x2000};
    assert(PhysVtable(wrong,proc,get)==0);
    assert(im.Data(data+0x1ff8,8) && !im.Data(data+0x1ff8,9));
    put(data+0xf8,data+0x30);
    const std::array<uint32_t,6> col{1,0,0,0x8200,0x8240,0x8030};
    put(data+0x30,col);
    const char name[]=".?AVExample@@";
    for (unsigned i=0;i<sizeof name;++i) put(data+0x210+i,name[i]);
    assert(std::strcmp(PhysTypeName(im,0x8100,get).data(),name)==0);
    put(data+0x211,char(10));
    assert(!PhysTypeName(im,0x8100,get)[0]);
    const std::array<uint8_t,8> cues{0x30,0x01,0,0,0x50,0x15,0,0};
    assert(PhysScore(cues)==7);
    assert(PhysScore(std::array<uint8_t,2>{0x30,0x01})==0);
}
