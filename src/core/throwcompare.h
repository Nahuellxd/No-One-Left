#pragma once
#include "core/throwtrack.h"
#include <atomic>

namespace coop {
inline constexpr std::array<uint8_t,12> kThrowCompareEntry{
    0x48,0x89,0x5c,0x24,0x20,0x55,0x56,0x57,0x48,0x83,0xec,0x60
};
inline constexpr std::array<uint8_t,9> kThrowCompareCall{
    0xe8,0xdf,0x62,0xff,0xff,0x84,0xc0,0x0f,0x84
};
inline constexpr uint32_t kThrowCompareRva=0x11c49a0, kThrowCompareResume=0x11ce6c1;
enum class CompareSource { Unknown, Component, LaunchStored, None };
inline CompareSource ThrowCompareSource(uint8_t e10,uint8_t flags) {
    return e10 ? CompareSource::Component : (flags&0x40) ? CompareSource::LaunchStored : CompareSource::None;
}
struct ThrowCompareState { CompareSource source{}; TrackPoint preset{}; bool hasPreset=false; };
template<class ReadCode>
ThrowCompareState ReadThrowCompareSource(const TrackLease& lease,ReadCode read) {
    uint8_t first=0,flags=0; TrackPoint preset{};
    if (TrackValidate(lease,read)!=TrackRead::Ok ||
        !ReadThrowField(lease.process,0xe10,first,read) ||
        !ReadThrowField(lease.process,0x1520,flags,read)) return {};
    ThrowCompareState s{ThrowCompareSource(first,flags)};
    s.hasPreset=(flags&0x40) && ReadThrowField(lease.process,0x1550,preset,read) && TrackPlausible(preset);
    if (s.hasPreset) s.preset=preset;
    return TrackValidate(lease,read)==TrackRead::Ok ? s : ThrowCompareState{};
}
struct ThrowCompareRow {
    uint32_t id=0;
    uint64_t age=0;
    CompareSource source=CompareSource::Unknown;
    bool accepted=false,hasCandidate=false,hasPreset=false,hasScalar=false,aliveAfter=false;
    TrackPoint candidate{},preset{};
    float scalar=0;
};
class ThrowCompareQueue {
    struct Slot { ThrowCompareRow row{}; std::atomic<bool> ready{false}; bool consumed=false; };
    std::array<Slot,128> rows_{};
    std::atomic<unsigned> size_{0}, dropped_{0}, skipped_{0};
public:
    void Reset() {
        size_=0; dropped_=0; skipped_=0;
        for (auto& s:rows_) {s.ready=false;s.consumed=false;}
    }
    void Skip() { ++skipped_; }
    unsigned Skipped() const {return skipped_.load();}
    unsigned Dropped() const {return dropped_.load();}
    unsigned Reserved() const {return size_.load();}
    void Add(const ThrowCompareRow& row) {
        auto i=size_.load(std::memory_order_relaxed);
        while (i<rows_.size() && !size_.compare_exchange_weak(i,i+1,std::memory_order_relaxed)) {}
        if (i==rows_.size()) {++dropped_;return;}
        rows_[i].row=row;
        rows_[i].ready.store(true,std::memory_order_release);
    }
    template<class Sink>
    void Drain(Sink sink) {
        const auto n=size_.load(std::memory_order_relaxed);
        for (unsigned i=0;i<n;++i) if (!rows_[i].consumed && rows_[i].ready.load(std::memory_order_acquire)) {
            rows_[i].consumed=true; sink(rows_[i].row);
        }
    }
};
}
