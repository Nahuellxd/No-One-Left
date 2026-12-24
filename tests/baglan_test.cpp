// Reconstructed from 02-dina-identity-mod.patch contract.
// Covers: UDP callbacks, clone swap, same-address rebind (new id/generation),
// late UDP frames dropped by session tick gate, address-only Poll(uintptr_t)
// rejected, timeout on live same actor, and Bye.
#include "core/bagreceiver.h"
#include "core/session.h"
#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

using namespace coop;
using P = BagGraphPhase;

struct Mock : BagPlayback {
    CloneSlot actor{};
    bool done = false;
    std::vector<P> phases;
    std::vector<CloneSlot> stopped;
    std::vector<BagStance> poses;
    unsigned queries = 0;

    void Stop() override {
        assert(actor.Live());
        stopped.push_back(actor);
    }
    void Target(CloneSlot next) override {
        if (actor != next) done = false;
        actor = next;
    }
    bool IntroFinished() override {
        ++queries;
        return done;
    }
    bool Replace(P p, BagStance stance) override {
        assert(actor.Live());
        poses.push_back(stance);
        phases.push_back(p);
        done = false;
        return true;
    }
};

CloneSlot Actor(uintptr_t address, uint32_t generation) {
    return {address + 100, address, generation, generation, true};
}

struct End {
    Session net;
    BagReceiver rx;
    Mock b;
    PlayerTickOrder order;
    unsigned left = 0, seen = 0;
    uint64_t now = 100;

    void setup(uint8_t expectSlot) {
        Session::Callbacks cb;
        cb.onPlayerState = [this, expectSlot](uint8_t slot, const PlayerState& s) {
            if (slot != expectSlot || !order.Accept(s.tick)) return;
            ++seen;
            rx.Push(s.state, s.stance, now);
        };
        cb.onPeerLeft = [this](uint8_t) {
            ++left;
            rx.Enable(false);
        };
        net.setCallbacks(std::move(cb));
    }

    void poll(uintptr_t clone = 22, uint32_t generation = 1) {
        rx.Poll(Actor(clone, generation), now, b);
    }
};

// No engine calls. Exercise poll ordering independently of UDP arrival times.
void queuedEdgesAndReplacement() {
    BagReceiver rx;
    Mock b;
    const auto first = Actor(77, 1), replacement = Actor(77, 2);
    constexpr auto inv = kInventoryState;
    rx.Poll(first, 100, b);
    rx.Push(0, 0, 100); // unknown is not a closed baseline
    rx.Push(inv, 1, 100);
    rx.Poll(first, 100, b);
    assert(b.phases.empty());
    rx.Push(1, 0, 110);
    rx.Push(inv, 1, 110);
    rx.Poll(first, 110, b);
    rx.Push(0, 0, 120); // nor is it an exit from an active cycle
    rx.Poll(first, 120, b);
    assert(b.phases == std::vector<P>{P::Opening});

    b.done = true; // pending intro completion must not precede a queued close
    auto q = b.queries;
    rx.Push(1, 0, 130);
    rx.Poll(first, 130, b);
    assert((b.phases == std::vector<P>{P::Opening, P::Closing}));
    assert(b.queries == q && b.poses.back() == BagStance::Crouched);

    rx.Push(inv, 2, 140);
    rx.Poll(first, 140, b);
    b.done = true;
    rx.Poll(first, 150, b); // completion without a new packet
    q = b.queries;
    rx.Poll(first, 160, b);
    assert((b.phases == std::vector<P>{P::Opening, P::Closing, P::Opening, P::Loop}));
    assert(b.queries == q && b.poses.back() == BagStance::Prone);

    rx.Push(1, 0, 170);
    rx.Push(inv, 2, 170);
    rx.Poll(first, 170, b); // reopen in same packet batch
    assert(b.phases.size() == 6 && b.phases[4] == P::Closing && b.phases[5] == P::Opening);
    b.done = true;
    q = b.queries;
    rx.Push(1, 0, 180);
    rx.Push(inv, 1, 180);
    rx.Poll(replacement, 180, b); // retire before inspecting old completion or queue
    assert(b.actor == replacement && b.queries == q && b.phases.size() == 6 && b.stopped.empty());
}

int main() {
    queuedEdgesAndReplacement();
    End h, c;
    h.setup(1);
    c.setup(0);
    assert(h.net.StartHost("baglan", 48961, 2, false));
    assert(c.net.StartClient("127.0.0.1", 48961, Hello{}));

    auto pump = [&](auto ready) {
        for (int i = 0; i < 2000; ++i) {
            h.net.Poll();
            c.net.Poll();
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    assert(pump([&] { return h.net.peerCount() == 1 && c.net.connected(); }));

    const uint64_t inv = kInventoryState;
    auto send = [&](End& from, uint32_t tick, uint64_t state, uint8_t stance = 0) {
        End& to = (&from == &h) ? c : h;
        const auto before = to.seen;
        PlayerState s;
        s.tick = tick;
        s.state = state;
        s.stance = stance;
        from.net.SendPlayerState(s);
        pump([&] { return to.seen > before; });
    };

    h.poll();
    c.poll();
    for (End* a : {&h, &c}) {
        End& r = (a == &h) ? c : h;
        send(*a, 10, 1);
        send(*a, 11, inv, 0);
        r.poll();
        assert(r.b.phases.size() == 1 && r.b.phases.back() == P::Opening && r.b.poses.back() == BagStance::Standing);
        r.b.done = true;
        r.poll();
        assert(r.b.phases.size() == 2 && r.b.phases.back() == P::Loop);
        send(*a, 12, 1);
        r.poll();
        assert(r.b.phases.size() == 3 && r.b.phases.back() == P::Closing);
        // Reopening directly with new stance.
        send(*a, 13, inv, 2);
        r.poll();
        assert(r.b.phases.size() == 4 && r.b.phases.back() == P::Opening && r.b.poses.back() == BagStance::Prone);
    }

    // Same-address rebind: same address and node, different id/generation.
    // Queued samples for the old actor must be dropped without calling Stop() on either.
    send(c, 14, 1);
    send(c, 15, 0);
    h.poll(22, 2);
    assert(h.b.actor == Actor(22, 2) && h.b.stopped.empty() && h.b.phases.size() == 4);
    send(c, 16, inv);
    h.poll(22, 2);
    assert(h.b.phases.size() == 4); // no new opening edge after Reset/clear
    send(c, 17, 1);
    send(c, 18, inv, 1);
    h.poll(22, 2);
    assert(h.b.phases.size() == 5 && h.b.phases.back() == P::Opening && h.b.poses.back() == BagStance::Crouched);

    // Late UDP frames rejected by session tick gate.
    const auto seen = h.seen;
    const auto stale = h.net.staleStatesDropped();
    send(c, 14, 1);
    send(c, 15, 0);
    h.poll(22, 2);
    assert(h.seen == seen && h.net.staleStatesDropped() == stale + 2);
    assert(h.b.phases.size() == 5 && h.b.stopped.empty());
    send(c, 19, 1);
    h.poll(22, 2);
    assert(h.b.phases.size() == 6 && h.b.phases.back() == P::Closing && h.b.poses.back() == BagStance::Crouched);

    // Different address drops queued data; address-only Poll(uintptr_t) never binds.
    send(c, 20, 0);
    send(c, 21, inv, 2);
    h.poll(23, 3);
    assert(h.b.actor == Actor(23, 3) && h.b.phases.size() == 6 && h.b.stopped.empty());
    send(c, 22, 1);
    send(c, 23, inv);
    h.poll(23, 3);
    assert(h.b.phases.size() == 7 && h.b.phases.back() == P::Opening);
    h.rx.Poll(uintptr_t{23}, h.now, h.b);
    assert(!h.b.actor.Live() && h.b.stopped.empty());
    h.poll(23, 3);
    assert(h.b.actor == Actor(23, 3) && h.b.phases.size() == 7);
    send(c, 24, inv);
    h.poll(23, 3);
    assert(h.b.phases.size() == 7);
    send(c, 25, 1);
    send(c, 26, inv);
    h.poll(23, 3);
    assert(h.b.phases.size() == 8);

    // Timeout on the same live actor stops only that actor.
    c.now += 1001;
    c.poll();
    c.poll();
    assert(c.b.stopped == std::vector<CloneSlot>{Actor(22, 1)});

    // Bye resets receiver and stops still-live actor.
    c.net.Stop();
    assert(pump([&] { return h.left == 1; }));
    h.poll(23, 3);
    h.poll(23, 3);
    assert(h.left == 1 && h.b.stopped == std::vector<CloneSlot>{Actor(23, 3)});
    assert(h.b.phases.size() == 8);
    std::cout << "PASS UDP host callbacks=" << h.seen << " client callbacks=" << c.seen
              << " same-address rebind, late frames, current generation, timeout, Bye\n";
}
