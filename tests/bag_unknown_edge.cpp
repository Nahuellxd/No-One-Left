// Recreated regression from the documented 2026-12-20 behavior. Not original bytes.
#include "core/bagvisual.h"
#include <iostream>
#include <vector>
using namespace coop;
struct Playback final : BagPlayback {
    struct Call { BagGraphPhase phase; BagStance stance; };
    std::vector<Call> calls;
    int stops = 0;
    void Stop() override { ++stops; }
    bool Replace(BagGraphPhase phase, BagStance stance) override {
        calls.push_back({phase, stance});
        return true;
    }
    bool IntroFinished() override { return true; }
    void Target(CloneSlot) override {}
};
int main() {
    Playback b;
    BagVisual v;
    constexpr uint64_t closed = 1;
    v.Bind(1,b);
    v.Update(kInventoryState,BagStance::Standing,b); // no observed closed baseline
    if (!b.calls.empty()) return 10;
    v.Update(closed,BagStance::Standing,b);
    v.Update(kInventoryState,BagStance::Unknown,b);
    if (!b.calls.empty()) return 1;
    v.Update(kInventoryState,BagStance::Crouched,b);
    v.Advance(b);
    v.Update(0,BagStance::Crouched,b); // zero is not a closing edge
    v.Update(kInventoryState,BagStance::Crouched,b);
    if (!b.calls.empty()) return 2;
    v.Update(closed,BagStance::Crouched,b);
    if (!b.calls.empty()) return 3;
    v.Update(kInventoryState,BagStance::Crouched,b);
    v.Advance(b);
    v.Update(closed,BagStance::Prone,b);
    if (b.calls.size()!=3 || b.calls[0].phase!=BagGraphPhase::Opening ||
        b.calls[1].phase!=BagGraphPhase::Loop || b.calls[2].phase!=BagGraphPhase::Closing ||
        b.calls[2].stance!=BagStance::Crouched) return 4;
    // A previous close playback may be active; an unknown open must not replay it.
    v.Update(kInventoryState,BagStance::Unknown,b);
    v.Update(kInventoryState,BagStance::Standing,b);
    v.Advance(b);
    v.Update(closed,BagStance::Standing,b);
    if (b.calls.size()!=3) return 5;
    v.Bind(0,b); v.Bind(2,b);
    v.Update(kInventoryState,BagStance::Standing,b);
    if (b.calls.size()!=3) return 6;
    v.Update(closed,BagStance::Standing,b);
    v.Update(kInventoryState,BagStance::Standing,b);
    if (b.calls.size()!=4 || b.calls.back().phase!=BagGraphPhase::Opening) return 7;
    std::cout << "PASS bag_unknown_edge: ignore unknown, no late activation, valid reopen\n";
}
