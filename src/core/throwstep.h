#pragma once
#include "core/throwcompare.h"

namespace coop {
inline constexpr uint32_t kThrowStepRva=0x11ce420;
inline constexpr std::array<uint8_t,12> kThrowStepEntry{0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55};
inline constexpr std::array<uint8_t,16> kThrowStepTailCall{0x48,0x8b,0xcb,0xe8,0x30,0xf3,0xff,0xff,0x48,0x8b,0x4d,0x00,0x48,0x33,0xcc,0xe8};
// Three verified calls from the flight update and the two field writes sampled here.
inline constexpr uint32_t kThrowMotionStart=0x11b61f0;
inline constexpr std::array<uint8_t,12> kThrowMotionEntry{0x48,0x8b,0xc4,0x48,0x89,0x58,0x20,0x55,0x56,0x57,0x41,0x54};
inline constexpr uint32_t kThrowMotionVectorWrite=0x11bcbbe;
inline constexpr std::array<uint8_t,8> kThrowMotionVectorCode{0xc5,0x78,0x11,0x9e,0x00,0x06,0x00,0x00};
inline constexpr uint32_t kThrowMotionDistanceWrite=0x11bcd1f;
inline constexpr std::array<uint8_t,8> kThrowMotionDistanceCode{0xc5,0xfa,0x11,0x86,0xb4,0x05,0x00,0x00};
struct ThrowMotionSnapshot {
    bool hasPos=false,hasVector=false,hasClock=false,hasTravel=false;
    TrackPoint pos{}, vector{};
    float clock=0, travel=0;
};
template<class ReadCode>
ThrowMotionSnapshot ReadThrowMotionFields(uintptr_t process,ReadCode read) {
    ThrowMotionSnapshot s;
    const auto bounded=[](float f){return std::isfinite(f)&&std::abs(f)<=1e6f;};
    s.hasPos=ReadThrowField(process,0x600,s.pos,read)&&TrackPlausible(s.pos);
    s.hasVector=ReadThrowField(process,0x5f0,s.vector,read)&&TrackPlausible(s.vector);
    s.hasClock=ReadThrowField(process,0x5b0,s.clock,read)&&bounded(s.clock);
    s.hasTravel=ReadThrowField(process,0x5b4,s.travel,read)&&bounded(s.travel);
    if (!s.hasPos) s.pos={};
    if (!s.hasVector) s.vector={};
    if (!s.hasClock) s.clock=0;
    if (!s.hasTravel) s.travel=0;
    return s;
}
struct ThrowStepSnapshot {
    bool valid=false, hasPoint=false, hasMotion=false;
    uint8_t flags=0, state=0, component=0;
    TrackPoint point{}, motion{};
    ThrowMotionSnapshot native{};
};
template<class ReadCode>
ThrowStepSnapshot ReadThrowStep(const TrackLease& lease,ReadCode read) {
    ThrowStepSnapshot s;
    if (TrackValidate(lease,read)!=TrackRead::Ok ||
        !ReadThrowField(lease.process,0x1520,s.flags,read) ||
        !ReadThrowField(lease.process,0xb30,s.state,read) ||
        !ReadThrowField(lease.process,0xe10,s.component,read)) return {};
    s.hasPoint=ReadThrowField(lease.process,0x130,s.point,read) && TrackPlausible(s.point);
    s.hasMotion=ReadThrowField(lease.process,0x5a0,s.motion,read) && TrackPlausible(s.motion);
    s.native=ReadThrowMotionFields(lease.process,read);
    if (TrackValidate(lease,read)!=TrackRead::Ok) return {};
    s.valid=true;
    return s;
}
struct ThrowStepRecord {
    uint32_t id=0;
    uint64_t age=0;
    ThrowStepSnapshot before{},after{};
};
// Divergence is diagnostic only: it may be integration or steering, not a hit.
inline float ThrowMotionPosDelta(const ThrowStepRecord& row) {
    if (!row.before.valid || !row.after.valid ||
        !row.before.native.hasPos || !row.after.native.hasPos) return -1;
    const auto a=row.before.native.pos,b=row.after.native.pos;
    return std::hypot(b.x-a.x,b.y-a.y,b.z-a.z);
}
// Fixed per-session queue. Producer has no file I/O or locks; worker drains it after steps.
class ThrowStepQueue {
    struct Slot { ThrowStepRecord value{};std::atomic<bool> ready{false};bool consumed=false; };
    std::array<Slot,192> rows_{};
    std::atomic<unsigned> n_{0},lost_{0};
public:
    void Reset() {
        n_=0;lost_=0;
        for (auto& s:rows_){s.ready=false;s.consumed=false;}
    }
    void Add(const ThrowStepRecord& v) {
        auto i=n_.load(std::memory_order_relaxed);
        while (i<rows_.size() && !n_.compare_exchange_weak(i,i+1,std::memory_order_relaxed)) {}
        if (i==rows_.size()){++lost_;return;}
        rows_[i].value=v;rows_[i].ready.store(true,std::memory_order_release);
    }
    template<class Sink> void Drain(Sink sink) {
        const auto n=n_.load(std::memory_order_relaxed);
        for (unsigned i=0;i<n;++i) {
            auto& s=rows_[i];
            if (!s.consumed && s.ready.load(std::memory_order_acquire)) {s.consumed=true;sink(s.value);}
        }
    }
    unsigned Reserved() const {return n_.load();}
    unsigned Dropped() const {return lost_.load();}
};
}
