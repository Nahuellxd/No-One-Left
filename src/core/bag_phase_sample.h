// Based on 03-bag-phase-sample.patch, extended so base (AnimStateOf) also
// distinguishes not-sampled / unavailable / zero-unconfirmed / id-observed.
#pragma once
#include "baggraph.h"
#include <cstdint>
#include <optional>

namespace coop {
// A successful nonzero result is a sampled engine ID, not a clip binding.
// A reported zero is ambiguous: the producer may have returned zero-filled storage.
// Unavailable means the actor/controller/layer/buffer could not be read or faulted.
struct BagG1 {
    enum Kind { Unavailable, ZeroUncertain, Id };
    Kind kind = Unavailable;
    uint64_t id = 0;
    static constexpr BagG1 Returned(uint64_t value) { return {value ? Id : ZeroUncertain, value}; }
    const char* status() const {
        return kind == Unavailable ? "unavailable" :
               kind == ZeroUncertain ? "zero-unconfirmed" : "id-observed";
    }
};

enum class BagShotRow { Before, Intro, Hold, Close, End };
enum class BagShotEnd { None, CycleEnded, TimedOut, NewCycle, Interrupted };

struct BagShotSample {
    uint64_t at = 0;
    BagG1 g1{};
    std::optional<BagG1> base; // nullopt = not sampled this tick; otherwise 3-state quality
};

class BagPhaseShot {
    bool active_ = false, clock_ = false, entered_ = false, leaving_ = false;
    uint64_t first_ = 0, last_ = 0, left_ = 0;
    unsigned seen_ = 0;
    std::optional<BagShotSample> before_;

    template<class Sink> void Row(BagShotRow k, const BagShotSample& sample, Sink& sink) {
        auto bit = 1u << static_cast<unsigned>(k);
        if (!(seen_ & bit)) { seen_ |= bit; sink(k, sample, BagShotEnd::None, seen_); }
    }
    template<class Sink> void End(BagShotEnd reason, Sink& sink) {
        if (!active_) return;
        active_ = false;
        sink(BagShotRow::End, BagShotSample{}, reason, seen_);
    }

public:
    bool active() const { return active_; }
    void Arm() { if (!active_) { *this = BagPhaseShot{}; active_ = true; } }
    template<class Sink> void Interrupt(Sink sink) { End(BagShotEnd::Interrupted, sink); }

    template<class Sink>
    void Observe(const BagShotSample& s, bool inventory, std::optional<BagGraphPhase> phase, Sink sink) {
        if (!active_) return;
        if (!clock_) { first_ = last_ = s.at; clock_ = true; }
        if (s.at < last_ || s.at - first_ > 30000) { End(BagShotEnd::TimedOut, sink); return; }
        last_ = s.at;
        if (!entered_) {
            if (!inventory) { before_ = s; return; } // last closed sample, not necessarily idle
            if (!before_) return; // armed inside an open inventory: wait for a full later cycle
            entered_ = true;
            Row(BagShotRow::Before, *before_, sink);
        }
        if (leaving_ && inventory) { End(BagShotEnd::NewCycle, sink); return; }
        if (!inventory && !leaving_) { leaving_ = true; left_ = s.at; }
        if (inventory && phase == BagGraphPhase::Opening) Row(BagShotRow::Intro, s, sink);
        if (inventory && phase == BagGraphPhase::Loop) Row(BagShotRow::Hold, s, sink);
        if (leaving_ && phase == BagGraphPhase::Closing) {
            Row(BagShotRow::Close, s, sink);
            End(BagShotEnd::CycleEnded, sink);
            return;
        }
        if (leaving_ && s.at - left_ >= 700) End(BagShotEnd::CycleEnded, sink);
    }
};

} // namespace coop
