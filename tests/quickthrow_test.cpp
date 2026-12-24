#include "core/quickthrow.h"
#include <cassert>
#include <cstdio>
#include <string_view>

namespace {
constexpr uint64_t item = 44;
constexpr coop::ThrowView view{1.2f, -.2f};

struct Case {
    coop::QuickThrowTrial q;
    coop::CombatReading own{};
    uint32_t raw[3]{};
    uint32_t count = 0;
    bool left = false;
    Case() { own.weapon = item; }
    auto tick(unsigned long long t, uint64_t clone = item, bool quiet = true, bool normal = false) {
        return q.Update(t, own, clone, quiet, normal, view, raw, count, left);
    }
    void learn() {
        own.aimingThrowable = true;
        assert(std::string_view(tick(100).reason) == "learned_exact_throwable");
        own.aimingThrowable = false;
        assert(!tick(300).weapon);
    }
};
}

int main() {
    {
        Case f;
        f.learn();
        f.left = true;
        assert(!f.tick(1000).weapon);
        ++f.raw[2];
        assert(!f.tick(1100).weapon);
        f.left = false;
        f.own.weapon = 0;  // Afterwards, source returning to empty hand doesn't erase verified intent.
        const auto cue = f.tick(1330);
        assert(cue.weapon == item && cue.view.yaw == view.yaw);
        assert(!f.tick(1350).weapon);
        f.own.weapon = item;
        f.left = true;
        ++f.raw[2];
        assert(!f.tick(1500).weapon);
        assert(!f.tick(1900).weapon);  // Cooldown, no repeated dispatch.
    }
    {
        Case f;
        f.learn();
        f.own.weapon = 0;
        ++f.raw[2];
        auto d = f.tick(1000);
        assert(!d.weapon && std::string_view(d.reason) == "raw_launch_without_eligible_click");
        assert(!f.tick(1400).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        f.raw[2] += 2;
        assert(std::string_view(f.tick(1100).reason) == "overlap_or_unexpected_launch_count");
        assert(!f.tick(1330).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        f.tick(1100);
        ++f.count;
        assert(!f.tick(1150, item, true, true).weapon);  // Owner-attributed normal path.
        assert(!f.tick(1330).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        f.tick(1100);
        f.own.state = coop::kInventoryState;
        assert(!f.tick(1330).weapon);
        f.own.state = 0;
        assert(!f.tick(1360).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        f.tick(1100);
        assert(!f.tick(1330, item+1).weapon); // Wrong clone item.
        f.q.Reset();  // Focus/solo context exit disarms and forgets learned ID.
        assert(!f.tick(1340).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        f.tick(1100);
        f.own.weapon = item+1;  // A different item is never overridden.
        assert(!f.tick(1330).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        assert(!f.tick(1601).weapon); // Raw arrived past its corroboration window.
        assert(!f.tick(1790).weapon);
    }
    {
        coop::QuickThrowClick click;
        assert(!click.Update(true));  // Held at focus/F7 activation.
        assert(!click.Update(true));
        assert(!click.Update(false)); // Observed release arms.
        assert(click.Update(true));
        assert(!click.Update(true));
        assert(!click.Update(false));
        assert(click.Update(true));   // A fresh press after release.
        assert(!click.Update(false)); // Arm, then leave the eligible context.
        assert(!click.Update(std::nullopt));
        assert(!click.Update(true));  // Returning while held may not arm.
        assert(!click.Update(false));
        assert(click.Update(true));
    }
    {
        Case f;
        f.learn();
        f.left = true;
        assert(!f.tick(1000).weapon);
        assert(!f.tick(1500).weapon);
        auto d = f.tick(1601);
        assert(!d.weapon && std::string_view(d.reason) == "no_timely_single_launch");
        ++f.raw[2];
        assert(!f.tick(1680).weapon); // Held button alone never rearms.
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        f.left = false;
        f.tick(1100);
        f.left = true;
        ++f.raw[2];
        auto d = f.tick(1200);
        assert(!d.weapon && std::string_view(d.reason) == "second_click_cancelled_candidate");
        assert(!f.tick(1550).weapon);
    }
    {
        Case f;
        f.learn();
        f.left = true;
        f.tick(1000);
        ++f.raw[2];
        assert(!f.tick(1600).weapon); // 600 ms is inclusive.
        assert(!f.tick(1749).weapon);
        assert(f.tick(1750).weapon == item);
    }
    {
        coop::CombatReplay replay;
        coop::CombatWire p;
        p.weapon = item;
        coop::CombatReading clone;
        clone.weapon = item;
        assert(!replay.Update(500, p, clone, true).throwPressed);
        assert(replay.RequestSoloThrow(1000, p, item, view));
        assert(!replay.RequestSoloThrow(1000, p, item, view));
        auto a = replay.Update(1000, p, clone, true);
        assert(a.aim && !a.throwPressed);  // Ordinary safe replay aims internally first.
        clone.aimingThrowable = true;
        a = replay.Update(1050, p, clone, true);
        assert(a.throwPressed && a.view.yaw == view.yaw && p.throwSeq == 0);
        assert(!replay.Update(1150, p, clone, true).throwPressed);
        ++p.throwSeq;
        assert(replay.IgnoreSoloWireEcho(p));
        assert(!replay.Update(1200, p, clone, true).throwPressed);
        ++p.throwSeq;
        p.flags = coop::kCombatAimThrow;
        assert(!replay.RequestSoloThrow(1300, p, item, view)); // Ordinary aimed event wins.
        assert(replay.Update(1300, p, clone, true, view).throwPressed);
        assert(!replay.Update(1450, p, clone, true).throwPressed);
    }
    std::puts("PASS: Q2 click edges, single corroborating launch, bounded window, context reset and aimed priority");
}
