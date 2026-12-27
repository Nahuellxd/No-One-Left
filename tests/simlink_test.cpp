// The pretended connection: how late, how much is lost, in what order, and that a state and a pose survive the trip.
#undef NDEBUG
#include "core/simlink.h"
#include "core/protocol.h"
#include <cassert>
#include <cstdio>
using namespace coop;
int main() {
    for (const auto& spec : {kLinkNormal, kLinkBad}) {
        SimLink l; l.Start(spec, 7); uint64_t sent = 0, got = 0, last = 0, before = 0, gap = 0; std::vector<uint64_t> late; PlayerTickOrder order; unsigned taken = 0;
        for (uint64_t t = 1000; t < 1000 + 300000; t += 16) {
            if (t % 32 < 16) { PlayerState s; s.tick = uint32_t(++sent); s.pos = {float(t % 1000), 1, 2}; s.stance = 2; Writer w; Write(w, s); Writer c; c.u64(t); auto b = c.data(); b.insert(b.end(), w.data().begin(), w.data().end()); l.Send(t, 0, b); }
            for (auto& p : l.Take(t)) { Reader r(p.bytes.data(), p.bytes.size()); const uint64_t at = r.u64(); PlayerState s; assert(Read(r, s) && s.stance == 2); late.push_back(t - at); ++got; before += s.tick < last; last = std::max<uint64_t>(last, s.tick); taken += order.Accept(s.tick); }
        }
        double sum = 0; for (auto v : late) sum += double(v); const double mean = sum / double(late.size()), lost = 100.0 * double(sent - got) / double(sent);
        std::printf("asked %u+-%u ms %.0f %%: %.0f ms, %.1f %% lost, %llu late ones; %s\n", spec.delayMs, spec.jitterMs, spec.lostPct, mean, lost, (unsigned long long)before, l.Report().c_str());
        assert(mean > spec.delayMs && mean < spec.delayMs + 45 && lost > spec.lostPct * .6 && lost < spec.lostPct * 2 && before && taken == got - before);
        (void)gap;
    }
    SimLink off; off.Send(1, 0, {1}); assert(off.Take(1000).empty() && !off.On());
    SimLink l; l.Start({50, 0, 0, 0, 0}); l.Send(100, 2, {9}); assert(l.Take(149).empty()); auto a = l.Take(150); assert(a.size() == 1 && a[0].kind == 2 && a[0].bytes[0] == 9); l.Send(200, 1, {}); l.Stop(); assert(l.Take(999).empty());
    std::puts("simlink: PASS");
}
