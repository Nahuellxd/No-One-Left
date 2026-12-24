#include "core/enemy_report_outbox.h"
#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>
using namespace coop;

int main() {
    Session host, client;
    EnemyReportOutbox out;
    std::vector<EnemyDamage> received;
    std::vector<Welcome> approvals;
    Session::Callbacks hc;
    hc.onEnemyDamage = [&](uint8_t, const EnemyDamage& d) { received.push_back(d); };
    host.setCallbacks(std::move(hc));
    Session::Callbacks cc;
    cc.onWelcome = [&](const Welcome& w) { approvals.push_back(w); };
    client.setCallbacks(std::move(cc));
    auto pump = [&](auto ready) {
        for (int i = 0; i < 2000; ++i) {
            host.Poll();
            client.Poll();
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    assert(host.StartHost("origin-outbox", 48971, 2, false));
    assert(client.StartClient("127.0.0.1", 48971, Hello{}));
    const auto unknown = client.CaptureDamageOrigin();
    assert(!unknown);
    out.Push(unknown, {42, 90.f});
    assert(out.Flush(client) == 0);
    assert(pump([&] { return approvals.size() == 1; }));
    const auto old = client.CaptureDamageOrigin();
    assert(old);

    out.Push(old, {42, 1.f});
    assert(out.Flush(client) == 1);
    assert(pump([&] { return received.size() == 1; }));

    out.Push(old, {42, 91.f}); // already queued before reconnect
    auto delayed = [&out, old] { // alternatively, game-thread work itself is delayed
        out.Push(old, {43, 92.f});
        out.Push(old, {44, 0.f, kReportSpawned});
        out.Push(old, {45, 0.f, kReportAlert});
    };
    client.Stop();
    assert(pump([&] { return host.peerCount() == 0; }));
    assert(client.StartClient("127.0.0.1", 48971, Hello{}));
    assert(pump([&] { return approvals.size() == 2; }));
    assert(approvals[0].sessionId == approvals[1].sessionId &&
           approvals[0].slot == approvals[1].slot);
    const auto now = client.CaptureDamageOrigin();
    assert(now);

    std::thread producer(delayed);
    producer.join();
    out.Push(unknown, {42, 93.f});
    out.Push(now, {46, 2.f});
    out.Push(now, {47, 0.f, kReportSpawned});
    out.Push(now, {48, 0.f, kReportAlert});
    assert(out.Flush(client) == 3);
    assert(pump([&] { return received.size() >= 4; }));
    assert(received.size() == 4);
    assert(received[0].sid == 42 && received[0].amount == 1.f);
    assert(received[1].sid == 46 && received[1].amount == 2.f);
    assert(received[2].sid == 47 && received[2].flags == kReportSpawned);
    assert(received[3].sid == 48 && received[3].flags == kReportAlert);
    assert(out.Flush(client) == 0);

    host.Stop();
    assert(pump([&] { return !client.CaptureDamageOrigin(); }));
    out.Push(now, {42, 94.f});
    assert(out.Flush(client) == 0);
    std::cout << "PASS ordinary client hit, spawn, alert; old buffered and delayed producer, unknown, host leave rejected; SID and slot reused\n";
}
