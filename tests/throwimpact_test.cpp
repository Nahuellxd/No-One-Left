#include "core/throwimpact.h"
#include <cassert>
#include <iostream>
#include <algorithm>
#include <random>
#include <vector>
using namespace coop;
struct Ball { FlightXYZ p{0, 1.6f, 0}, v{}; float wall = 1e9f; bool stick = false; FlightXYZ hit{}; int hitMs = -1; };
static std::optional<ThrowImpact> Fly(Ball& b, int step, int ms, float noise = 0, int dropFrom = -1, int dropTo = -1) {
    std::mt19937 g(7); std::uniform_real_distribution<float> n(-noise, noise);
    ThrowImpactFinder f; f.Start(1); std::optional<ThrowImpact> out;
    for (int t = 0; t < ms; ++t) {
        if (t % step == 0 && !(t >= dropFrom && t < dropTo))
            if (auto i = f.Add(t, {b.p.x + n(g), b.p.y + n(g), b.p.z + n(g)})) { assert(!out); out = i; }
        b.v.y -= 9.8f / 1000; b.p.x += b.v.x / 1000; b.p.y += b.v.y / 1000; b.p.z += b.v.z / 1000;
        const bool floor = b.p.y <= 0 && b.v.y < 0, side = b.p.x >= b.wall && b.v.x > 0;
        if (floor || side) {
            if (b.hitMs < 0) { b.hitMs = t; b.hit = b.p; }
            if (b.stick) b.v = {}; else if (floor) { b.v.y *= -.4f; b.v.x *= .7f; b.v.z *= .7f; } else b.v.x *= -.4f;
        }
    }
    return out;
}
static float Off(const ThrowImpact& i, FlightXYZ h) { const float x = i.p.x - h.x, y = i.p.y - h.y, z = i.p.z - h.z; return std::sqrt(x * x + y * y + z * z); }
// The mod's own conditions: a poll every ~33 ms of a position that moves once per frame, aged with a 15.6 ms clock.
struct Real { int flights = 0, found = 0, early = 0; float worst = 0; std::vector<float> off; };
static Real RealClock(float fps, bool air) {
    Real r; std::mt19937 g(11); std::uniform_real_distribution<float> u(0, 1);
    for (int k = 0; k < 400; ++k) {
        Ball b; b.v = {6 + 12 * u(g), 1 + 5 * u(g), 6 * u(g) - 3}; b.wall = k % 2 ? 1e9f : 4 + 4 * u(g); b.stick = k % 4 < 2;
        if (air) b.p.y = 200, b.wall = 1e9f;
        ThrowImpactFinder f; f.Start(1); std::optional<ThrowImpact> out; int outAt = 0;
        const float frame = 1000 / fps, tick0 = 15.6f * u(g); float nextFrame = 0, nextPoll = 0; FlightXYZ shown = b.p;
        for (int t = 0; t < 2400; ++t) {
            if (t >= nextFrame) { shown = b.p; nextFrame += frame * (0.8f + 0.4f * u(g)); }
            if (t >= nextPoll) {
                const int age = int(std::floor((t + tick0) / 15.6f) * 15.6f);
                if (auto i = f.Add(age, shown); i && !out) { out = i; outAt = t; }
                nextPoll = t + 33 + 16 * u(g);
            }
            b.v.y -= 9.8f / 1000; b.p.x += b.v.x / 1000; b.p.y += b.v.y / 1000; b.p.z += b.v.z / 1000;
            const bool floor = b.p.y <= 0 && b.v.y < 0, side = b.p.x >= b.wall && b.v.x > 0;
            if (floor || side) { if (b.hitMs < 0) { b.hitMs = t; b.hit = b.p; }
                if (b.stick) b.v = {}; else if (floor) { b.v.y *= -.4f; b.v.x *= .7f; b.v.z *= .7f; } else b.v.x *= -.4f; }
        }
        ++r.flights; if (!out) continue;
        ++r.found; if (b.hitMs < 0 || outAt < b.hitMs) { ++r.early; continue; }
        r.off.push_back(Off(*out, b.hit)); r.worst = std::max(r.worst, r.off.back());
    }
    std::sort(r.off.begin(), r.off.end());
    return r;
}
int main() {
    for (float fps : {30.f, 60.f, 120.f}) {
        const auto air = RealClock(fps, true), hit = RealClock(fps, false);
        const float med = hit.off.empty() ? 0 : hit.off[hit.off.size() / 2], p95 = hit.off.empty() ? 0 : hit.off[hit.off.size() * 95 / 100];
        std::cout << fps << " fps: invented in the air " << air.found << "/" << air.flights << ", before the contact " << hit.early << ", found " << hit.found << "/" << hit.flights
                  << ", off median " << med << " p95 " << p95 << " worst " << hit.worst << " m\n";
        assert(!air.found && !hit.early && hit.found > hit.flights / 2 && p95 < 0.3f && hit.worst < 0.75f);
    }
    float worst = 0;
    for (int step : {33, 50, 66}) for (float vx : {6.f, 11.f, 16.f}) for (float wall : {1e9f, 5.f}) for (bool stick : {false, true}) {
        Ball b; b.v = {vx, 4, 2}; b.wall = wall; b.stick = stick;
        auto i = Fly(b, step, 2500, 0.005f); assert(i && b.hitMs > 0);
        worst = std::max(worst, Off(*i, b.hit)); assert(std::abs(int(i->atMs) - b.hitMs) <= 100);
    }
    assert(worst < 0.2f);
    { Ball b; b.v = {10, 6, 0}; b.p.y = 100; assert(!Fly(b, 33, 2500, 0.01f)); }                    // still in the air: nothing
    { Ball b; b.v = {}; b.p.y = 0.001f; b.stick = true; assert(!Fly(b, 33, 2500, 0.01f)); }        // never flew
    { ThrowImpactFinder f; f.Start(1); for (int t = 0; t < 2000; t += 33) assert(!f.Add(t, {3, 1, 3})); } // a field that never moves
    { Ball b; b.v = {11, 4, 2}; b.stick = true; auto i = Fly(b, 33, 2500, 0, 800, 1400); assert(!i); }   // the bounce fell in a hole
    { Ball b; b.v = {11, 4, 2}; auto i = Fly(b, 33, 2500, 0, 1000, 1350); assert(b.hitMs > 1000 && b.hitMs < 1350 && !i); } // nor is the next bounce called the first
    ThrowImpactPair pr; assert(!pr.Partner(1000, {{1, 0, 0}})); auto d = pr.Clone(1600, {{1, 0, 2}}); assert(d && std::fabs(*d - 2) < 1e-4f);
    assert(!pr.Clone(2000, {{0, 0, 0}})); assert(!pr.Partner(9000, {{0, 0, 0}}));
    std::cout << "PASS throwimpact: worst error " << worst << " m over 36 flights; no contact invented in air, at rest or in a gap\n";
}
