// Reconstructed minimal integration test matching 02-dina-identity-mod.patch.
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
    uintptr_t id = 0;
    bool done = false;
    std::vector<P> phases;
    std::vector<uintptr_t> stopped;
    std::vector<BagStance> poses;

    void Stop() override { assert(id); stopped.push_back(id); }
    void Target(CloneSlot t) override { id = t.process; }
    bool IntroFinished() override { return done; }
    bool Replace(P p, BagStance stance) override {
        assert(id);
        poses.push_back(stance);
        phases.push_back(p);
        done = false;
        return true;
    }
};

struct End {
    Session net;
    BagReceiver rx;
    Mock b;
    PlayerTickOrder order;
    uint64_t now = 100;
    unsigned seen = 0;

    void setup(uint8_t expectSlot) {
        Session::Callbacks cb;
        cb.onPlayerState = [this, expectSlot](uint8_t slot, const PlayerState& s) {
            if (slot != expectSlot || !order.Accept(s.tick)) return;
            ++seen;
            rx.Push(s.state, s.stance, now);
        };
        net.setCallbacks(std::move(cb));
    }

    void poll(uintptr_t clone = 22) {
        rx.Poll(CloneSlot{clone + 100, clone, 1, 1, true}, now, b);
    }
};

int main() {
    End h, c;
    h.setup(1);
    c.setup(0);
    assert(h.net.StartHost("bag-integrated", 48962, 2, false));
    assert(c.net.StartClient("127.0.0.1", 48962, Hello{}));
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
    h.poll();
    PlayerState closed;
    closed.tick = 1;
    closed.state = 1;
    closed.stance = 0;
    c.net.SendPlayerState(closed);
    assert(pump([&] { return h.seen == 1; }));
    PlayerState s;
    s.tick = 2;
    s.state = kInventoryState;
    s.stance = 1;
    c.net.SendPlayerState(s);
    assert(pump([&] { return h.seen == 2; }));
    h.poll();
    assert(h.b.phases.size() == 1 && h.b.phases[0] == P::Opening && h.b.poses[0] == BagStance::Crouched);
    std::cout << "PASS integrated CloneSlot opening\n";
}
