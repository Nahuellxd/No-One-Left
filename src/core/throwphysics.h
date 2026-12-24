#pragma once
#include "core/throwtrack.h"
#include <array>
#include <span>

namespace coop {
struct PhysImage {
    uintptr_t base=0, text=0, data=0;
    size_t imageSize=0, textSize=0, dataSize=0;
    static bool Has(uintptr_t start,size_t size,uintptr_t at,size_t n) {
        return start && at>=start && at-start<=size && n<=size-(at-start);
    }
    bool Code(uintptr_t at,size_t n=1) const {
        return text>base && Has(base,imageSize,at,n) && Has(text,textSize,at,n);
    }
    bool Data(uintptr_t at,size_t n=1) const {
        return data>base && Has(base,imageSize,at,n) && Has(data,dataSize,at,n);
    }
    uint32_t Rva(uintptr_t p) const {
        return p>base && p-base<=0xffffffffULL ? static_cast<uint32_t>(p-base) : 0;
    }
};
struct PhysIdentity { uint32_t emitted=0,held=0,player=0; };
template<class ReadCode>
uint32_t PhysVtable(const PhysImage& image,uintptr_t proc,ReadCode read) {
    uintptr_t table=0,first=0;
    if (!ReadThrowField(proc,0,table,read) || !image.Data(table,sizeof(uintptr_t)) ||
        !ReadThrowField(table,0,first,read) || !image.Code(first)) return 0;
    return image.Rva(table);
}
// Optional MSVC RTTI, accepted only when the self-relative locator validates.
template<class ReadCode>
std::array<char,72> PhysTypeName(const PhysImage& im,uint32_t table,ReadCode read) {
    std::array<char,72> out{};
    if (table<8 || table>=im.imageSize) return out;
    const auto slot=im.base+table-8;
    uintptr_t col=0;
    struct Locator { uint32_t sign,off,ctor,type,description,self; };
    Locator loc{};
    if (!im.Data(slot,8) || !ReadThrowField(slot,0,col,read) ||
        !im.Data(col,sizeof(loc)) || !ReadThrowField(col,0,loc,read) ||
        loc.sign!=1 || loc.self!=im.Rva(col) || loc.type>=im.imageSize) return out;
    const auto type=im.base+loc.type;
    if (!im.Data(type,16+4)) return out; // conservative: do not follow descriptors outside .rdata
    for (size_t i=0;i<out.size()-1;++i) {
        char ch=0;
        if (!im.Data(type+16+i,1) || !ReadThrowField(type,16+i,ch,read)) return {};
        if (!ch) {
            if (i>=4 && out[0]=='.' && out[1]=='?' && out[2]=='A' && (out[3]=='V' || out[3]=='U')) return out;
            return {};
        }
        if (ch<0x20 || ch>0x7e) return {};
        out[i]=ch;
    }
    return {}; // no truncated RTTI
}
struct PhysTable {
    static constexpr size_t kMax=448;
    std::array<uint32_t,kMax> slots{};
    size_t size=0;
};
template<class ReadCode>
PhysTable PhysReadTable(const PhysImage& image,uint32_t table,ReadCode read) {
    PhysTable out;
    if (!table || table>=image.imageSize) return out;
    const auto start=image.base+table;
    for (size_t i=0;i<out.slots.size();++i) {
        const auto at=start+i*sizeof(uintptr_t);
        uintptr_t fn=0;
        // A bounded prefix only: absence of a sentinel doesn't establish C++ class boundaries.
        if (at<start || !image.Data(at,sizeof(fn)) || !ReadThrowField(at,0,fn,read) ||
            !image.Code(fn)) break;
        out.slots[out.size++]=image.Rva(fn);
    }
    return out;
}
inline uint32_t PhysSharedAt(const PhysTable& t,size_t i) { return i<t.size ? t.slots[i] : 0; }
inline unsigned PhysScore(std::span<const uint8_t> b) {
    // Byte cues only. A match can be data or part of a different instruction.
    unsigned score=0;
    for (size_t i=0;i+4<=b.size();++i) {
        if (b[i+2] || b[i+3]) continue;
        if (b[i]==0x30 && b[i+1]==0x01) score+=4; // candidate position offset
        if (b[i]==0x40 && b[i+1]==0x01) score+=2; // adjacent rotation layout seen on characters
        if ((b[i]==0x20 || b[i]==0x50) && b[i+1]==0x15) score+=3; // fields used by launch body
    }
    return score;
}
} // namespace coop
