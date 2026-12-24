#include "core/bag_phase_sample.h"
#include <cassert>
#include <iostream>
#include <vector>

using namespace coop;

int main() {
    struct R { BagShotRow k; BagShotSample s; BagShotEnd e; unsigned seen; };
    std::vector<R> rows;
    auto sink = [&](BagShotRow k, const BagShotSample& s, BagShotEnd e, unsigned seen) {
        rows.push_back({k, s, e, seen});
    };
    BagPhaseShot c;
    auto tick = [&](uint64_t t, bool inv, BagG1 g, std::optional<BagG1> b, std::optional<BagGraphPhase> edge) {
        c.Observe({t, g, b}, inv, edge, sink);
    };
    const auto id = BagG1::Returned(123), zero = BagG1::Returned(0), unavail = BagG1{};
    tick(0, false, {}, {}, {});
    assert(rows.empty());

    c.Arm();
    tick(5, false, unavail, {}, {});
    tick(10, true, id, BagG1::Returned(11), BagGraphPhase::Opening);
    for (unsigned i = 11; i < 100; ++i)
        tick(i, true, id, BagG1::Returned(11), BagGraphPhase::Opening);
    tick(110, true, id, BagG1::Returned(12), BagGraphPhase::Loop); // same ID retained, not change-only
    tick(115, false, zero, unavail, BagGraphPhase::Closing);
    for (unsigned i = 116; i < 200; ++i)
        tick(i, true, id, BagG1::Returned(11), BagGraphPhase::Opening);

    assert(rows.size() == 5);
    assert(rows[0].s.g1.kind == BagG1::Unavailable && !rows[0].s.base);
    assert(rows[1].s.g1.kind == BagG1::Id && rows[1].s.g1.id == 123);
    assert(rows[1].s.base && rows[1].s.base->kind == BagG1::Id && rows[1].s.base->id == 11);
    assert(rows[2].s.g1.id == 123 && rows[2].s.base && rows[2].s.base->id == 12);
    assert(rows[3].s.g1.kind == BagG1::ZeroUncertain && rows[3].k == BagShotRow::Close);
    assert(rows[3].s.base && rows[3].s.base->kind == BagG1::Unavailable);
    assert(rows[4].seen == 15 && !c.active());

    rows.clear();
    c.Arm();
    tick(0, true, id, {}, {});
    tick(10, false, {}, {}, {});
    tick(20, true, zero, BagG1::Returned(11), BagGraphPhase::Opening);
    tick(30, false, {}, {}, {});
    tick(40, true, id, {}, BagGraphPhase::Loop);
    assert(rows.size() == 3 && rows.back().e == BagShotEnd::NewCycle && rows.back().seen == 3);

    rows.clear();
    c.Arm();
    tick(0, false, {}, {}, {});
    tick(30001, false, {}, {}, {});
    assert(rows.size() == 1 && rows[0].e == BagShotEnd::TimedOut);

    rows.clear();
    c.Arm();
    c.Interrupt(sink);
    c.Interrupt(sink);
    assert(rows.size() == 1 && rows[0].e == BagShotEnd::Interrupted);
    std::cout << "PASS bag_phase_sample 3-state g1/base, retention, new-cycle, timeout, interrupt\n";
}
