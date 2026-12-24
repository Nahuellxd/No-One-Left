// The player's own settings (name, the host's address) outlive the mod's folder (2026-12-23): they are kept in
// tlou2-coop-mis-datos.ini beside tlou-ii.exe, so a new version is only a folder to replace.
// What is written in coop.ini always wins; then what was remembered; then the coop.ini of an older folder of the mod
// that is still there ("tlou2-coop-vieja"). Game-free, unit-tested (tests/start_test.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "config.h"

namespace coop {

struct PlayerData { std::string name, host; bool operator==(const PlayerData&) const = default; };
struct OldFolder { std::string mode, name, host; uint64_t written = 0; };

inline bool GenericName(const std::string& n) { const auto l = Lower(n); return l.empty() || l == "player" || l == "ellie" || l == "dina"; }

inline PlayerData ChoosePlayerData(bool client, const PlayerData& typed, const PlayerData& saved, const std::vector<OldFolder>& old) {
    PlayerData r;
    r.name = !GenericName(typed.name) ? typed.name : GenericName(saved.name) ? std::string() : saved.name;
    if (client) r.host = !typed.host.empty() ? typed.host : saved.host;
    const OldFolder *name = nullptr, *host = nullptr;
    for (const auto& o : old) {
        if ((Lower(o.mode) == "client") != client) continue;
        if (!GenericName(o.name) && (!name || o.written > name->written)) name = &o;
        if (!o.host.empty() && (!host || o.written > host->written)) host = &o;
    }
    if (r.name.empty() && name) r.name = name->name;
    if (client && r.host.empty() && host) r.host = host->host;
    if (r.name.empty()) r.name = !typed.name.empty() ? typed.name : client ? "Dina" : "Ellie";
    return r;
}
inline std::string PlayerDataText(const PlayerData& d) {
    auto clean = [](std::string s) { for (auto& c : s) if (static_cast<unsigned char>(c) < 32) c = ' '; return Trim(s); };
    return "; Tus datos para el mod. Se quedan aunque cambies la carpeta tlou2-coop. El mod escribe este archivo solo.\r\n"
           "[session]\r\nPlayerName = " + clean(d.name) + "\r\nHostAddress = " + clean(d.host) + "\r\n";
}
inline PlayerData ParsePlayerData(const std::string& text) {
    Ini i; i.LoadText(text);
    return {i.get("session", "PlayerName"), i.get("session", "HostAddress")};
}

} // namespace coop
