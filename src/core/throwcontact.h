#pragma once
#include "core/throwtrack.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

namespace coop {
struct ContactKey {
    uintptr_t node=0;
    uint32_t id=0;
    bool Matches(const TrackLease& l) const { return node && id && node==l.node && id==l.id; }
};
template<class ReadCode>
ContactKey ReadContactKey(uintptr_t address,ReadCode& read) {
    if (!address) return {};
    std::array<uint8_t,12> data{};
    if (!ReadThrowField(address,0,data,read)) return {};
    ContactKey key;
    uint64_t node=0;
    std::memcpy(&node,data.data(),8);
    std::memcpy(&key.id,data.data()+8,4);
    key.node=static_cast<uintptr_t>(node);
    return key;
}

// These exact SID/caller pairs appeared with the same emitted reference in a real log.
inline constexpr bool InspectContactPayload(uint32_t rva,uint64_t sid) {
    return (sid==0x9152e3761ddc65a5ULL && rva==0x1c930c2) ||
           (sid==0x118de5aa8a51b44eULL && (rva==0x1c931ba || rva==0x1c932bc || rva==0x1c933be));
}
struct PayloadArg {
    enum State { Missing, Unreadable, Descriptor, FrameUnreadable, FrameInvalid, FrameRead };
    State state{};
    uint32_t tag=0;
    unsigned shape=0; // 0=null; 1=small word; 2=opaque, no raw words logged
    TrackPoint frame{};
};
using ContactArgs=std::array<uintptr_t,4>;
template<class ReadCode>
PayloadArg ReadPayloadArg(uintptr_t address,ReadCode& read) {
    if (!address) return {};
    // EventArg used by GameBridge::CallTeleport: value u64, pad u32, type u32.
    struct Wire { uint64_t value; uint32_t pad, tag; };
    static_assert(sizeof(Wire)==16);
    Wire raw{};
    if (!ReadThrowField(address,0,raw,read)) return {PayloadArg::Unreadable};
    PayloadArg p{PayloadArg::Descriptor,raw.tag,raw.value==0 ? 0u : raw.value<=0xffff ? 1u : 2u};
    if (raw.tag!=18 || !raw.value) return p;
    // Tag 18 = BoundFrame in the existing bridge. The binding may be local;
    // the embedded locator being readable does not make it a world impact.
    constexpr size_t kLocatorOffset=48;
    TrackPoint frame{};
    if (!ReadThrowField(static_cast<uintptr_t>(raw.value),kLocatorOffset,frame,read))
        p.state=PayloadArg::FrameUnreadable;
    else if (!TrackPlausible(frame)) p.state=PayloadArg::FrameInvalid;
    else { p.state=PayloadArg::FrameRead; p.frame=frame; }
    return p;
}

struct ContactRecord {
    uint32_t id=0,rva=0;
    uint64_t sinceEmit=0,sid=0;
    unsigned role=0, number=0; // role: sender=1, recipient=2, both=3
    TrackRead check=TrackRead::Unreadable;
    TrackPoint position{};
    bool inspect=false;
    std::array<PayloadArg,4> args{};
};
class ContactWindow {
    struct Entry { TrackLease lease{}; uint64_t born=0; std::atomic<bool> ready{false}; };
    struct Row { ContactRecord record{}; std::atomic<bool> ready{false}; bool drained=false; };
    std::array<Entry,96> entries_{};
    std::atomic<unsigned> leases_{0},missedLeases_{0},size_{0},dropped_{0};
    std::atomic<uint64_t> until_{0};
    // Do not increment a saturated index; the array is append-only within a capture.
    static unsigned Reserve(std::atomic<unsigned>& cursor,unsigned cap) {
        unsigned n=cursor.load(std::memory_order_relaxed);
        while (n<cap && !cursor.compare_exchange_weak(n,n+1,std::memory_order_relaxed)) {}
        return n;
    }
    void PublishUntil(uint64_t t) {
        auto last=until_.load(std::memory_order_relaxed);
        while (last<t && !until_.compare_exchange_weak(last,t,std::memory_order_release,std::memory_order_relaxed)) {}
    }
public:
    static_assert(std::atomic<unsigned>::is_always_lock_free && std::atomic<bool>::is_always_lock_free &&
                  std::atomic<uint64_t>::is_always_lock_free);
    static constexpr uint32_t kWindowMs=2500;
    static constexpr size_t kLeaseCapacity=96, kCapacity=192;
    // Worker only; called before the new epoch is published and after old callbacks have stopped.
    void Reset() {
        until_=0; leases_=0; missedLeases_=0; size_=0; dropped_=0;
        for (auto& e:entries_) { e.ready=false; e.lease={}; e.born=0; }
        for (auto& r:rows_) { r.ready=false; r.drained=false; r.record={}; }
    }
    bool Arm(const TrackLease& lease,uint64_t at) {
        if (!lease) return false;
        const auto i=Reserve(leases_,static_cast<unsigned>(entries_.size()));
        if (i==entries_.size()) { ++missedLeases_; return false; }
        auto& e=entries_[i];
        e.lease=lease; e.born=at;
        e.ready.store(true,std::memory_order_release);
        PublishUntil(at+kWindowMs);
        return true;
    }
    // This is read on the game thread during the result call, independent of worker sampling.
    template<class ReadCode>
    bool FindProcess(uintptr_t process,uint64_t at,TrackLease& out,uint64_t& age,ReadCode read) const {
        if (!process || at>=Until()) return false;
        const auto n=leases_.load(std::memory_order_relaxed);
        const Entry* seen=nullptr;
        for (unsigned j=0;j<n;++j) {
            const auto& e=entries_[j];
            if (!e.ready.load(std::memory_order_acquire) || e.lease.process!=process ||
                at<e.born || at-e.born>=kWindowMs || TrackValidate(e.lease,read)!=TrackRead::Ok) continue;
            if (seen) return false;
            seen=&e;
        }
        if (!seen) return false;
        out=seen->lease;age=at-seen->born;
        return true;
    }
    template<class ReadCode>
    void Observe(uint64_t at,uint32_t rva,uint64_t sid,ContactKey from,ContactKey to,
                 ReadCode read,const ContactArgs& args={}) {
        if (!sid || !rva || (!from.id && !to.id) || at>=Until()) return;
        const auto n=leases_.load(std::memory_order_relaxed);
        for (unsigned j=0;j<n;++j) {
            const auto& e=entries_[j];
            if (!e.ready.load(std::memory_order_acquire) || at<e.born || at-e.born>=kWindowMs) continue;
            const unsigned role=(from.Matches(e.lease)?1u:0u)|(to.Matches(e.lease)?2u:0u);
            if (!role) continue;
            const auto index=Reserve(size_,static_cast<unsigned>(rows_.size()));
            if (index==rows_.size()) { ++dropped_; continue; }
            auto& row=rows_[index];
            row.record={e.lease.id,rva,at-e.born,sid,role,index+1};
            row.record.check=ReadTrackPoint(e.lease,row.record.position,read);
            row.record.inspect=InspectContactPayload(rva,sid);
            if (row.record.inspect) for (size_t i=0;i<args.size();++i)
                row.record.args[i]=ReadPayloadArg(args[i],read);
            row.ready.store(true,std::memory_order_release);
        }
    }
    // Single worker; never takes a lock needed by a dispatcher callback.
    template<class Sink>
    void Drain(Sink sink) {
        const auto n=size_.load(std::memory_order_relaxed);
        for (unsigned i=0;i<n;++i) {
            auto& r=rows_[i];
            if (!r.drained && r.ready.load(std::memory_order_acquire)) {
                r.drained=true;
                sink(r.record);
            }
        }
    }
    uint64_t Until() const { return until_.load(std::memory_order_acquire); }
    unsigned Leases() const { return leases_.load(); }
    unsigned MissedLeases() const { return missedLeases_.load(); }
    unsigned Dropped() const { return dropped_.load(); }
    unsigned Reserved() const { return size_.load(); }
private:
    std::array<Row,kCapacity> rows_{};
};
} // namespace coop
