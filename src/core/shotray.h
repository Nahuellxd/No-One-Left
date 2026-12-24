// The line each bullet flies (2026-12-23). The clone fired along the partner's aim but from her own eyes, with her own
// recoil and her own random spread, so her bullet met the wall somewhere else. The game works out a bullet's start and
// direction in one place (exe 687DF976 +0x117E2A0, recoil and spread included); the shooter's PC sends that result and
// her bullet flies exactly the same line. Game-free, unit-tested (tests/shotray_test.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>
#include "protocol.h"

namespace coop {

constexpr uint64_t kSamePullMs = 15;   // lines this close belong to one pull of the trigger (a shotgun's pellets)

// Sender. Note() comes from the game's own fire code, Assign() from the poll that sees the round leave the clip.
class ShotRayLog {
public:
    void Note(uint64_t now, const Vec3& from, const Vec3& dir) {
        if (!ShotRayValid({0, from, dir})) return;
        std::lock_guard lk(mu_);
        if (pulls_.empty() || now - pulls_.back().at > kSamePullMs) {
            Pull p; p.at = now;
            if (owed_ && now - owedAt_ < 200) { p.seq = owedSeq_; p.named = true; p.namedAt = now; }   // the clip was seen first
            owed_ = false;
            pulls_.push_back(p);
        }
        auto& r = pulls_.back().rays;
        if (r.size() < kShotRaysWire) r.push_back({pulls_.back().seq, from, dir});
        while (pulls_.size() > 12) pulls_.pop_front();
    }
    // fireSeq: the counter after these shots.
    void Assign(uint64_t now, uint8_t fireSeq, int shots) {
        if (shots <= 0) return;
        std::lock_guard lk(mu_);
        int named = 0;
        for (auto p = pulls_.rbegin(); p != pulls_.rend() && named < shots; ++p) {
            if (p->named || now - p->at > 500) break;
            p->named = true; p->namedAt = now; p->seq = static_cast<uint8_t>(fireSeq - named);
            for (auto& r : p->rays) r.seq = p->seq;
            ++named;
        }
        owed_ = !named; owedSeq_ = fireSeq; owedAt_ = now;
    }
    // What goes with each state: the newest shots of the last while, several times over, so a lost packet costs nothing.
    std::vector<ShotRay> Wire(uint64_t now) const {
        std::lock_guard lk(mu_);
        std::vector<ShotRay> out;
        for (auto p = pulls_.rbegin(); p != pulls_.rend(); ++p) {
            if (!p->named) continue;
            if (now - p->namedAt > 600 || out.size() + p->rays.size() > kShotRaysWire) break;
            out.insert(out.end(), p->rays.begin(), p->rays.end());
        }
        return out;
    }
private:
    struct Pull { uint64_t at = 0, namedAt = 0; uint8_t seq = 0; bool named = false; std::vector<ShotRay> rays; };
    mutable std::mutex mu_;
    std::deque<Pull> pulls_;
    bool owed_ = false; uint8_t owedSeq_ = 0; uint64_t owedAt_ = 0;
};

// Receiver. Add() for each state, Arm() when her trigger is pressed for one of the partner's shots, Take() from the
// game's fire code when her bullet leaves.
class ShotRayBook {
public:
    void Add(uint64_t now, const std::vector<ShotRay>& rays) {
        std::lock_guard lk(mu_);
        while (!shots_.empty() && now - shots_.front().at > 3000) shots_.pop_front();
        for (size_t i = 0; i < rays.size();) {
            size_t n = i; while (n < rays.size() && rays[n].seq == rays[i].seq) ++n;
            auto known = std::find_if(shots_.begin(), shots_.end(), [&](const Shot& s) { return s.seq == rays[i].seq; });
            if (known == shots_.end()) shots_.push_back({now, rays[i].seq, {rays.begin() + i, rays.begin() + n}});
            else if (known->rays.size() < n - i) known->rays.assign(rays.begin() + i, rays.begin() + n);
            i = n;
        }
        while (shots_.size() > 24) shots_.pop_front();
    }
    void Arm(uint64_t now, uint8_t seq) { std::lock_guard lk(mu_); armed_.push_back({now, seq}); if (armed_.size() > 4) armed_.pop_front(); }
    std::optional<ShotRay> Take(uint64_t now) {
        std::lock_guard lk(mu_);
        if (pullAt_ && now - pullAt_ <= kSamePullMs) ++pellet_;
        else {
            while (!armed_.empty() && now - armed_.front().at > 700) armed_.pop_front();   // that shot never left her gun
            pullAt_ = now; pellet_ = 0; have_ = !armed_.empty();
            if (have_) { seq_ = armed_.front().seq; armed_.pop_front(); }
        }
        if (!have_) return std::nullopt;
        for (const auto& s : shots_) if (s.seq == seq_ && !s.rays.empty()) return s.rays[pellet_ % s.rays.size()];
        return std::nullopt;
    }
    void Reset() { std::lock_guard lk(mu_); shots_.clear(); armed_.clear(); pullAt_ = 0; have_ = false; }
private:
    struct Shot { uint64_t at; uint8_t seq; std::vector<ShotRay> rays; };
    struct Armed { uint64_t at; uint8_t seq; };
    std::mutex mu_;
    std::deque<Shot> shots_; std::deque<Armed> armed_;
    uint64_t pullAt_ = 0; size_t pellet_ = 0; uint8_t seq_ = 0; bool have_ = false;
};

} // namespace coop
