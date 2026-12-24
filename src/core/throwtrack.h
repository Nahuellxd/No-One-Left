#pragma once
#include "core/throwref.h"
#include <array>
#include <cmath>
#include <cstring>

namespace coop {
// +0x130 is the position field Q2 already reads on player/NPC processes.
// It is a candidate only on the emitted process: a readable XYZ is not a hit.
inline constexpr size_t kTrackPositionOffset=0x130;
struct TrackPoint { float x=0,y=0,z=0; };
static_assert(sizeof(TrackPoint)==12);
struct TrackLease {
    uintptr_t node=0, process=0;
    uint32_t id=0;
    uint64_t type=0;
    explicit operator bool() const { return node && process && id && type; }
};
enum class TrackRead { Ok, Unreadable, Stale, MovingRead, InvalidPoint };
template<class ReadCode>
TrackRead TrackValidate(const TrackLease& l,ReadCode& read) {
    if (!l) return TrackRead::Stale;
    uintptr_t process=0,node=0;
    uint32_t id=0;
    uint64_t type=0;
    if (!ReadThrowField(l.node,8,process,read)) return TrackRead::Unreadable;
    if (process!=l.process) return TrackRead::Stale;
    if (!ReadThrowField(process,0x80,node,read) || !ReadThrowField(process,0x94,id,read) ||
        !ReadThrowField(process,0x48,type,read)) return TrackRead::Unreadable;
    if (node!=l.node || id!=l.id || type!=l.type) return TrackRead::Stale;
    return TrackRead::Ok;
}
inline bool TrackPlausible(TrackPoint p) {
    auto good=[](float v) { return std::isfinite(v) && std::abs(v)<=1.0e6f; };
    return good(p.x)&&good(p.y)&&good(p.z);
}
// The game moves processes in memory. The node stays and points at the new place: the lease follows it there when the
// process found is the same one (node, id and type).
template<class ReadCode>
void TrackFollow(TrackLease& l,ReadCode& read) {
    uintptr_t process=0;
    if (!l || !ReadThrowField(l.node,8,process,read) || !process || process==l.process) return;
    TrackLease moved=l; moved.process=process;
    if (TrackValidate(moved,read)==TrackRead::Ok) l=moved;
}
template<class ReadCode>
TrackRead ReadTrackPoint(const TrackLease& l,TrackPoint& dst,ReadCode read) {
    auto valid=TrackValidate(l,read);
    if (valid!=TrackRead::Ok) return valid;
    TrackPoint a,b;
    if (!ReadThrowField(l.process,kTrackPositionOffset,a,read) ||
        !ReadThrowField(l.process,kTrackPositionOffset,b,read)) return TrackRead::Unreadable;
    valid=TrackValidate(l,read);
    if (valid!=TrackRead::Ok) return valid;
    if (std::memcmp(&a,&b,sizeof(a))!=0) return TrackRead::MovingRead;
    if (!TrackPlausible(a)) return TrackRead::InvalidPoint;
    dst=a;
    return TrackRead::Ok;
}
enum class TrackResult { Point, Expired, Stale, Unreadable, InvalidPoint, Capacity, Stopped, NoLease };
struct TrackSample {
    unsigned event=0, points=0, skipped=0;
    uint64_t age=0;
    TrackPoint p{};
    TrackResult result{};
};
class TrackWindow {
    struct Slot {
        TrackLease lease{};
        unsigned event=0, points=0, skipped=0;
        uint64_t born=0,next=0;
    };
    std::array<Slot,4> slots_{};
public:
    static constexpr uint64_t kEvery=33,kLimit=2500;
    template<class Sink>
    void Arm(unsigned event,uint64_t born,const TrackLease& lease,Sink sink) {
        if (!lease) { sink(TrackSample{event,0,0,0,{},TrackResult::NoLease}); return; }
        for (auto& s:slots_) if (!s.event) {
            s={lease,event,0,0,born,born};
            return;
        }
        sink(TrackSample{event,0,0,0,{},TrackResult::Capacity});
    }
    template<class ReadCode,class Sink>
    void Poll(uint64_t now,ReadCode read,Sink sink) {
        for (auto& s:slots_) {
            if (!s.event || now<s.next) continue;
            const auto age=now-s.born;
            if (age>=kLimit) {
                sink(TrackSample{s.event,s.points,s.skipped,age,{},TrackResult::Expired});
                s={};
                continue;
            }
            s.next=now+kEvery;
            TrackPoint p{};
            TrackFollow(s.lease,read);
            const auto status=ReadTrackPoint(s.lease,p,read);
            switch (status) {
            case TrackRead::Ok:
                sink(TrackSample{s.event,++s.points,s.skipped,age,p,TrackResult::Point}); break;
            case TrackRead::MovingRead:
                ++s.skipped; break;
            default: {
                const auto reason=status==TrackRead::Stale ? TrackResult::Stale :
                    status==TrackRead::InvalidPoint ? TrackResult::InvalidPoint : TrackResult::Unreadable;
                sink(TrackSample{s.event,s.points,s.skipped,age,{},reason});
                s={};
                break;
            }
            }
        }
    }
    template<class Sink>
    void Stop(uint64_t now,Sink sink) {
        for (auto& s:slots_) if (s.event) {
            sink(TrackSample{s.event,s.points,s.skipped,now>=s.born ? now-s.born : 0,{},TrackResult::Stopped});
            s={};
        }
    }
};
} // namespace coop
