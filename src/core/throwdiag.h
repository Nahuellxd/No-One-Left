#pragma once
#include <cstdint>

// Pure bookkeeping for human-readable diagnostics. Never used for gameplay.
namespace coop {
struct ThrowDiagCounts {
    uint32_t release = 0;
    uint32_t launch = 0;
    uint32_t slot0 = 0;
    uint32_t slot1 = 0;
    uint32_t context[2][3]{};
};

struct ThrowDiagChange {
    bool reset = false;
    ThrowDiagCounts delta{};

    const char* Raw(bool coverage) const {
        if (reset) return "reset_or_wrap";
        // Independent loads can straddle an increment. Either summary or
        // contextual progress is evidence; absence requires both to be flat.
        const bool release = delta.release || delta.context[0][0] || delta.context[0][1] || delta.context[0][2];
        const bool launch = delta.launch || delta.context[1][0] || delta.context[1][1] || delta.context[1][2];
        if (release && launch) return "release_and_launch_activity";
        if (release) return "release_activity";
        if (launch) return "launch_activity";
        return coverage ? "no_raw_count_change_in_window" : "coverage_unavailable";
    }
    const char* Slots() const {
        if (reset) return "unknown";
        if (delta.slot0 && delta.slot1) return "both";
        if (delta.slot0) return "slot0";
        if (delta.slot1) return "slot1";
        return "none_observed";
    }
};

inline ThrowDiagChange CompareThrowDiagCounts(ThrowDiagCounts before, ThrowDiagCounts after) {
    if (after.release < before.release || after.launch < before.launch ||
        after.slot0 < before.slot0 || after.slot1 < before.slot1) return {true, {}};
    ThrowDiagChange change{false, {after.release - before.release, after.launch - before.launch,
        after.slot0 - before.slot0, after.slot1 - before.slot1}};
    for (int kind = 0; kind < 2; ++kind) {
        for (int ctx = 0; ctx < 3; ++ctx) {
            if (after.context[kind][ctx] < before.context[kind][ctx]) return {true, {}};
            change.delta.context[kind][ctx] = after.context[kind][ctx] - before.context[kind][ctx];
        }
    }
    return change;
}

struct ThrowDiagPress {
    unsigned long long id = 0;
    unsigned long long at = 0;
    int seq = -1; // Unknown for a throw-style press not correlated to a replay event.
    ThrowDiagCounts counts{};
    bool rawCoverage = false;

    bool Active() const { return id != 0; }
    unsigned long long Age(unsigned long long now) const { return now >= at ? now - at : 0; }
    bool InWindow(unsigned long long now) const { return Active() && now >= at && Age(now) <= 1500; }
};

class ThrowDiag {
public:
    ThrowDiagPress Current() const { return pending_; }
    ThrowDiagPress Begin(unsigned long long now, int seq, ThrowDiagCounts counts = {}, bool coverage = false) {
        pending_ = {++next_, now, seq, counts, coverage};
        return pending_;
    }
    ThrowDiagPress Take() {
        const auto before = pending_;
        pending_ = {};
        return before;
    }

private:
    unsigned long long next_ = 0;
    ThrowDiagPress pending_{};
};
} // namespace coop
