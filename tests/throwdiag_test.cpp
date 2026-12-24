#include "core/throwdiag.h"
#include <cassert>
#include <cstdio>
#include <string_view>

int main() {
    coop::ThrowDiag d;
    assert(!d.Current().Active());
    assert(!d.Take().InWindow(200));
    const auto first = d.Begin(1000, 255);
    assert(first.id == 1 && first.seq == 255);
    assert(!first.InWindow(999) && first.Age(999) == 0);
    assert(first.InWindow(1000) && first.InWindow(2500) && !first.InWindow(2501));
    const auto reset = d.Take();
    assert(reset.id == first.id && reset.Age(1200) == 200 && !d.Current().Active());
    const auto wrap = d.Begin(1300, 0);
    assert(wrap.id == 2 && wrap.seq == 0);
    const auto unknown = d.Begin(1400, -1);
    assert(unknown.id == 3 && unknown.seq == -1 && unknown.InWindow(1400));
    assert(d.Take().id == unknown.id && !d.Take().Active());
    using coop::CompareThrowDiagCounts;
    const coop::ThrowDiagCounts before{10, 12, 14, 16};
    const auto tracked = d.Begin(1500, 3, before, true);
    assert(tracked.rawCoverage && tracked.counts.launch == 12);
    auto delta = CompareThrowDiagCounts(before, {10, 13, 14, 16});
    assert(std::string_view(delta.Raw(true)) == "launch_activity");
    assert(std::string_view(delta.Slots()) == "none_observed");
    delta = CompareThrowDiagCounts(before, before);
    assert(std::string_view(delta.Raw(true)) == "no_raw_count_change_in_window");
    assert(std::string_view(delta.Raw(false)) == "coverage_unavailable");
    delta = CompareThrowDiagCounts(before, {11, 13, 14, 17});
    assert(std::string_view(delta.Raw(true)) == "release_and_launch_activity");
    assert(std::string_view(delta.Slots()) == "slot1");
    delta = CompareThrowDiagCounts(before, {10, 12, 15, 16});
    assert(std::string_view(delta.Slots()) == "slot0");
    delta = CompareThrowDiagCounts(before, {11, 15, 17, 17});
    assert(std::string_view(delta.Slots()) == "both");
    delta = CompareThrowDiagCounts(before, {9, 12, 14, 16});
    assert(delta.reset && std::string_view(delta.Raw(true)) == "reset_or_wrap");
    auto contextAfter = before;
    contextAfter.launch += 2;
    contextAfter.context[1][1] = 1;
    contextAfter.context[1][2] = 1;
    delta = CompareThrowDiagCounts(before, contextAfter);
    assert(std::string_view(delta.Slots()) == "none_observed");
    assert(delta.delta.context[1][1] == 1 && delta.delta.context[1][2] == 1);
    assert(delta.delta.context[0][0] == 0 && delta.delta.context[1][0] == 0);
    assert(CompareThrowDiagCounts(contextAfter, before).reset);
    contextAfter.launch = before.launch; // Global/context loads may straddle an increment.
    assert(std::string_view(CompareThrowDiagCounts(before, contextAfter).Raw(true)) == "launch_activity");
    std::puts("PASS: window, slot/global/context deltas, no-event, incomplete coverage and reset");
}
