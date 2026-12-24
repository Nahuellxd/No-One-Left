// Mod-owned staging for client reports. No engine or wire identity lives here.
#pragma once
#include "core/session.h"
#include <mutex>
#include <utility>
#include <vector>

namespace coop {
class EnemyReportOutbox {
public:
    // The origin must be captured by the Session owner before submitting the
    // producing work. A delayed job must not query the current connection.
    // scene: the local enemy scene (enemyscene.h) the report was made in.
    void Push(const Session::DamageOrigin& origin, const EnemyDamage& report, uint32_t scene = 0) {
        if (!origin) return;
        std::lock_guard lock(mu_);
        pending_.push_back({origin, report, scene});
    }

    // The Session owner drains, validates and sends. Do not hold mu_ across
    // network calls, and never send directly when validation rejects a report.
    // Reports from another scene than the current one are dropped.
    size_t Flush(Session& session, uint32_t scene = 0) {
        std::vector<Entry> batch;
        {
            std::lock_guard lock(mu_);
            batch.swap(pending_);
        }
        size_t admitted = 0;
        for (const auto& e : batch)
            if (e.scene == scene && session.SendEnemyDamageFrom(e.origin, e.report)) ++admitted;
        return admitted;
    }

private:
    struct Entry { Session::DamageOrigin origin; EnemyDamage report; uint32_t scene; };
    std::mutex mu_;
    std::vector<Entry> pending_;
};
} // namespace coop
