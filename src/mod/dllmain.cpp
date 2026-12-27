#include "core/remembered.h"
#include "core/hostmirror.h"
#include "core/solopartner.h"
#include "core/solotour.h"
#include "core/downed.h"
#include "core/simlink.h"
// coop.dll: the co-op runtime. version.dll (loader.cpp) loads a shadow copy of it
// and calls CoopStart/CoopStop, so a rebuilt coop.dll hot-reloads in the running game.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "core/clonecontext.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <share.h>
#include <urlmon.h>
#include <wininet.h>
#include <cstdio>
#include <xinput.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <random>
#include <string>
#include <sstream>
#include <thread>

#include "core/config.h"
#include "core/roster.h"
#include "core/session.h"
#include "core/relay.h"
#include "core/pickups.h"
#include "core/teleport.h"
#include "core/faceforce.h"
#include "core/sections.h"
#include "mod/fiber_hook.h"
#include "mod/game_bridge.h"
#include "mod/anim_copy.h"
#include "mod/log.h"
#include "mod/main_thread.h"
#include "mod/input_inject.h"
#include "mod/overlay.h"
#include "mod/sigscan.h"

using namespace coop;

namespace {

std::atomic<bool> g_run{false};
bool g_reloaded = false;
// Heap-allocated and never destroyed: a joinable std::thread destroyed during process
// exit calls std::terminate (seen as a second crash dump after a game crash).
std::thread* g_thread = nullptr;
HMODULE g_self = nullptr;

std::wstring ModDir() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);   // game folder
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// ---- findhash <script name> (read-only) ------------------------------------------------
// Script natives are registered by the FNV-1a id of their name, so that id sits next to the
// native's address in the exe: in a data table (a function pointer among the neighbouring
// qwords), or in a startup thunk (a `lea reg,[rip+fn]` shortly before the 64-bit immediate).
// Reading those neighbours finds a native on ANY game build, without the fixed rvas of the
// April 2025 exe. The command only logs what it finds.
bool ScanForQword(uintptr_t from, uintptr_t to, uint64_t value, std::vector<uintptr_t>& hits, size_t maxHits) {
    __try {
        for (uintptr_t p = from; p + 8 <= to && hits.size() < maxHits; ++p)
            if (*reinterpret_cast<const uint64_t*>(p) == value) hits.push_back(p);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}

void FindNameHash(const std::string& name) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : name) { h ^= c; h *= 0x100000001b3ull; }
    const ModuleRange m = MainModule();
    if (!m.base || !m.size) { Log("findhash: main module not found"); return; }
    const uintptr_t lo = m.base, hi = m.base + m.size;
    auto where = [&](uint64_t v) -> std::string {
        char b[64] = {};
        if (v >= m.text && v < m.text + m.textSize) snprintf(b, sizeof(b), "code +0x%llx", static_cast<unsigned long long>(v - m.base));
        else if (v >= lo && v < hi) snprintf(b, sizeof(b), "image +0x%llx", static_cast<unsigned long long>(v - m.base));
        return b;
    };
    std::vector<uintptr_t> hits;
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    for (uintptr_t a = lo; a < hi && hits.size() < 12;) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi))) break;
        const uintptr_t rb = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t re = rb + mbi.RegionSize;
        if (re <= a) break;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & readable) && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            ScanForQword((std::max)(a, rb), (std::min)(re, hi), h, hits, 12);
        a = re;
    }
    Log("findhash %s: id %016llx, %zu hit(s) in the exe image", name.c_str(), static_cast<unsigned long long>(h), hits.size());
    for (uintptr_t at : hits) {
        const bool code = at >= m.text && at < m.text + m.textSize;
        Log("  hit +0x%llx (%s)", static_cast<unsigned long long>(at - m.base), code ? "in code" : "in data");
        if (code) {
            uint8_t buf[72] = {};   // 64 bytes before the hit, then the hit's first 8
            if (!SafeRead(at - 64, buf, sizeof(buf))) { Log("    (unreadable)"); continue; }
            for (int o = 0; o < 72; o += 16) {
                char hex[64] = {}; int n = 0;
                for (int k = 0; k < 16 && o + k < 72; ++k) n += snprintf(hex + n, sizeof(hex) - n, "%02x ", buf[o + k]);
                Log("    bytes hit%+d: %s", o - 64, hex);
            }
            for (int i = 0; i + 7 <= 64; ++i) {   // lea reg,[rip+disp32] (REX.W 8D, mod=00 rm=101)
                if ((buf[i] == 0x48 || buf[i] == 0x4C) && buf[i + 1] == 0x8D && (buf[i + 2] & 0xC7) == 0x05) {
                    int32_t d = 0; std::memcpy(&d, buf + i + 3, 4);
                    const uintptr_t tgt = (at - 64) + i + 7 + static_cast<intptr_t>(d);
                    Log("    lea at hit%+d -> %s", i - 64, where(tgt).c_str());
                }
            }
        } else {
            for (int k = -6; k <= 6; ++k) {
                uint64_t v = 0;
                if (!SafeRead(at + k * 8, &v, 8)) continue;
                std::string w = where(v);
                Log("    [%+d] %016llx %s%s", k, static_cast<unsigned long long>(v), w.c_str(), k == 0 ? "   <-- the id" : "");
            }
        }
    }
}

// Is something listening on host:port? Answers within timeoutMs: a plain connect() to an address that does not
// answer waits ~21 s (Windows' default SYN retries), and the caller is the thread that sends the heartbeats.
bool TcpPortOpen(const std::string& host, unsigned short port, int timeoutMs) {
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    bool ok = false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        u_long nonBlocking = 1; ioctlsocket(s, FIONBIO, &nonBlocking);
        sockaddr_in a = {}; a.sin_family = AF_INET; a.sin_port = htons(port);
        if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) == 1) {
            connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));   // WSAEWOULDBLOCK is expected
            fd_set w; FD_ZERO(&w); FD_SET(s, &w);
            timeval tv; tv.tv_sec = timeoutMs / 1000; tv.tv_usec = (timeoutMs % 1000) * 1000;
            if (select(static_cast<int>(s) + 1, nullptr, &w, nullptr, &tv) == 1) {
                int err = 0; int len = sizeof(err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0) ok = true;
            }
        }
        closesocket(s);
    }
    WSACleanup();
    return ok;
}

// "findhash <script name>". Handled here, not as one more `else if` in the command chain below:
// MSVC stops at 128 nested blocks (error C1061) and that chain is already at the limit.
bool HandleFindHash(const std::string& line) {
    if (line == "relocall") { RelocReport(); return true; }
    if (line == "findinvoke") { FindNativeInvoke(); return true; }
    if (line.rfind("hasnative ", 0) == 0) {   // hasnative name [name ...]: is each script native registered, and where
        std::istringstream in(line.substr(10));
        std::vector<std::string> names; std::string w;
        while (in >> w) names.push_back(w);
        LogNativesByName(names);
        return true;
    }   // log only: where NativeObject::Invoke would be
    if (line.rfind("findhash ", 0) != 0) return false;
    FindNameHash(Trim(line.substr(9)));
    return true;
}

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

int ParseKey(const std::string& name) {
    auto n = Lower(Trim(name));
    if (n.empty()) return 'T';
    if (n.size() == 1 && std::isalnum(static_cast<unsigned char>(n[0]))) return std::toupper(n[0]);
    if (n[0] == 'f' && n.size() <= 3) { int f = std::atoi(n.c_str() + 1); if (f >= 1 && f <= 12) return VK_F1 + f - 1; }
    if (n == "space") return VK_SPACE;
    if (n == "tab") return VK_TAB;
    try { return std::stoi(n, nullptr, 0); } catch (...) { return 'T'; }
}

WORD ParsePad(const std::string& name) {
    auto n = Lower(Trim(name));
    if (n == "back") return XINPUT_GAMEPAD_BACK;
    if (n == "lb") return XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (n == "rb") return XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (n == "ls") return XINPUT_GAMEPAD_LEFT_THUMB;
    if (n == "rs") return XINPUT_GAMEPAD_RIGHT_THUMB;
    return 0;
}

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
XInputGetStateFn LoadXInput() {
    HMODULE m = LoadLibraryW(L"xinput1_4.dll");
    if (!m) m = LoadLibraryW(L"xinput9_1_0.dll");
    return m ? reinterpret_cast<XInputGetStateFn>(GetProcAddress(m, "XInputGetState")) : nullptr;
}

std::wstring KeyLabel(const std::string& key) { return Wide(Trim(key).empty() ? "T" : Trim(key)); }

// Which input stacks the game has loaded: tells us where synthetic input can enter.
void LogInputModules() {
    const wchar_t* names[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll", L"GameInput.dll",
                              L"dinput8.dll", L"hid.dll", L"steam_api64.dll", L"libScePad.dll", L"PlayStationSdk.dll"};
    for (auto* n : names) Log("module %ls: %s", n, GetModuleHandleW(n) ? "loaded" : "-");
    RAWINPUTDEVICE devs[16]; UINT count = 16;
    UINT got = GetRegisteredRawInputDevices(devs, &count, sizeof(RAWINPUTDEVICE));
    for (UINT i = 0; i < got && i < 16; ++i)
        Log("raw input: usagePage 0x%X usage 0x%X flags 0x%X", devs[i].usUsagePage, devs[i].usUsage, devs[i].dwFlags);
}

// Self-puppet survives hot reloads and restarts through a marker file: without it, every
// redeploy dropped the mode and the companion wandered off with her AI back.
void SetSelfPuppetMarker(const std::wstring& dir, bool on) {
    std::wstring path = dir + L"tlou2-coop\\selfpuppet.on";
    if (on) { if (FILE* f = _wfopen(path.c_str(), L"wb")) fclose(f); }
    else DeleteFileW(path.c_str());
}

// Simple "<name> on|off" switches (one table instead of one else-if each: the command chain hit the compiler's
// nesting limit, C1061, 10-20).
static bool HandleToggle(const std::string& line, GameBridge& b) {
    struct T { const char* name; bool GameBridge::* flag; };
    static const T kToggles[] = {
        {"camanswer", &GameBridge::cloneCameraAnswer_}, {"aimcamera", &GameBridge::cloneAimCamera_}, {"traversal", &GameBridge::cloneTraversal_},
        {"standturn", &GameBridge::cloneStandTurn_}, {"animlog", &GameBridge::cloneAnimLog_},
        {"facetrace", &GameBridge::faceTrace_}, {"gesturesync", &GameBridge::cloneGestureSync_},
        {"gesturelog", &GameBridge::gestureLog_}, {"lookanswer", &GameBridge::cloneLookAnswer_},
        {"catchup", &GameBridge::cloneCatchUp_}, {"combatsync", &GameBridge::cloneCombat_},
        {"combatlog", &GameBridge::combatLog_}, {"weaponactions", &GameBridge::cloneWeaponActions_},
        {"strafeforce", &GameBridge::cloneStrafeForce_}, {"strafewrite", &GameBridge::cloneStrafeWrite_}, {"aimhold", &GameBridge::cloneAimHold_}, {"aimturn", &GameBridge::cloneAimTurn_}, {"aimstick", &GameBridge::cloneAimStick_},
    };
    if (line == "bagphaseonce") {
        if (b.gestureLog_) b.bagPhaseOnceRequested_.store(true);
        else Log("bagphaseonce: existing gesturelog must first be on; no sampling was enabled");
        return true;
    }
    if (line == "bagvisual on" || line == "bagvisual off") { b.SetBagVisual(line == "bagvisual on"); return true; }
    if (line == "prueba") {   // everything one short solo run can settle (docs/AVANCE-2026-12-22-mochila-golpes-lanzables.md)
        Log("prueba: begin, coop.dll built %s %s", __DATE__, __TIME__);
        b.logPadBits_ = true;                            // which button opens our own bag
        FaultWatchStart();
        ThrowProbe(true);
        b.StartFieldCheck();
        b.SetBagVisual(true);
        b.cloneAimCamera_ = b.aimDiag_ = true;
        OverlayNotify(L"Prueba en marcha. Cerrá la consola (F8) y seguí los pasos.");
        return true;
    }
    if (line == "nativecode") { LogNativeCode(b.PlayerProcess(0)); return true; }
    if (line == "facepartner") { b.QueueFacePartner(); return true; }
    if (line == "collisiontest") { b.StartCollisionTest(); return true; }
    if (line == "clonerespawn") { b.QueueKillClone(); b.cloneRespawnReq_ = true; Log("clonerespawn: player 1 removed, spawning her again (debug)"); return true; }
    for (const auto& t : kToggles) {
        std::string n = t.name;
        if (line == n + " on" || line == n + " off") { b.*(t.flag) = line == n + " on"; Log("%s: %s", t.name, b.*(t.flag) ? "on" : "off"); return true; }
    }
    return false;
}

// Combat rules (core/combat.h), [combat] in coop.ini and the "combat" command.
static CombatRules g_combatRules;
static bool HandleCombatCommand(const std::string& line) {
    if (line != "combat" && line.rfind("combat ", 0) != 0) return false;
    struct R { const char* name; bool CombatRules::* flag; };
    static const R kRules[] = {{"friendlyfire", &CombatRules::friendlyFire}, {"clonetakes", &CombatRules::cloneTakesDamage}, {"clonedeals", &CombatRules::cloneDealsDamage},
        {"showhits", &CombatRules::mirrorEnemyHits}, {"flames", &CombatRules::friendlyFlames}};
    for (const auto& r : kRules) {
        std::string n = std::string("combat ") + r.name;
        if (line == n + " on" || line == n + " off") { g_combatRules.*(r.flag) = line == n + " on"; SetCombatRules(g_combatRules); }
    }
    if (line == "combat log all") SetAttackLogAll(true);
    if (line == "combat log players") SetAttackLogAll(false);
    uint32_t c[6]; AttackCounts(c);
    Log("combat: the other player's hits shown on enemies %s (%u), their fire burns us %s, clone burnt %u", g_combatRules.mirrorEnemyHits ? "on" : "off", c[4], g_combatRules.friendlyFlames ? "on" : "off", c[5]);
    Log("combat: friendly fire %s, clone takes damage %s, clone deals damage %s; attacks allowed %u, dropped: clone hit %u, friendly fire %u, clone's hits %u",
        g_combatRules.friendlyFire ? "on" : "off", g_combatRules.cloneTakesDamage ? "on" : "off", g_combatRules.cloneDealsDamage ? "on" : "off", c[0], c[1], c[2], c[3]);
    return true;
}

// The player's name and the host's address, kept beside the game instead of in the mod's folder (core/remembered.h).
std::string SlurpFile(const std::wstring& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) { char b[4096]; size_t n; while (text.size() < 65536 && (n = fread(b, 1, sizeof b, f)) > 0) text.append(b, n); fclose(f); }
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    return text;
}
const wchar_t* kPlayerDataFile = L"tlou2-coop-mis-datos.ini";
void SavePlayerData(const std::wstring& dir, const PlayerData& d) {
    const std::string text = PlayerDataText(d);
    if (SlurpFile(dir + kPlayerDataFile) == text) return;
    bool ok = false;
    if (FILE* f = _wfopen((dir + kPlayerDataFile).c_str(), L"wb")) { ok = fwrite(text.data(), 1, text.size(), f) == text.size(); fclose(f); }
    Log("settings: name and host address %s in tlou2-coop-mis-datos.ini", ok ? "remembered" : "could NOT be written");
}
PlayerData LoadPlayerData(const std::wstring& dir, Ini& cfg) {
    const bool client = Lower(cfg.get("session", "Mode", "host")) == "client";
    std::vector<OldFolder> old;
    WIN32_FIND_DATAW fd;
    if (HANDLE h = FindFirstFileW((dir + L"tlou2-coop*").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !_wcsicmp(fd.cFileName, L"tlou2-coop") || old.size() >= 32) continue;
            const std::wstring ini = dir + fd.cFileName + L"\\coop.ini";
            WIN32_FILE_ATTRIBUTE_DATA a{};
            if (!GetFileAttributesExW(ini.c_str(), GetFileExInfoStandard, &a)) continue;
            Ini o; o.LoadText(SlurpFile(ini));
            old.push_back({o.get("session", "Mode", "host"), o.get("session", "PlayerName"), o.get("session", "HostAddress"),
                           (static_cast<uint64_t>(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    const PlayerData saved = ParsePlayerData(SlurpFile(dir + kPlayerDataFile));
    PlayerData d = ChoosePlayerData(client, {cfg.get("session", "PlayerName"), cfg.get("session", "HostAddress")}, saved, old);
    cfg.set("session", "playername", d.name);
    if (client) cfg.set("session", "hostaddress", d.host);
    return d;
}

void CoopMain() {
    const std::wstring dir = ModDir();
    Ini cfg, rosterIni, offsets;
    cfg.LoadFile(Narrow(dir + L"tlou2-coop\\coop.ini"));
    const std::string shippedHost = cfg.get("session", "HostAddress");
    PlayerData mine = LoadPlayerData(dir, cfg);
    rosterIni.LoadFile(Narrow(dir + L"tlou2-coop\\roster.ini"));
    offsets.LoadFile(Narrow(dir + L"tlou2-coop\\offsets.ini"));
    LogOpen(dir + Wide(cfg.get("debug", "LogFile", "tlou2-coop.log")));
    LogCapture(Lower(cfg.get("session", "Mode", "host")) == "client" && cfg.getBool("debug", "SendLogToHost", true));
    Log("TLOU2 Co-op starting. Mode=%s, build %s %s", cfg.get("session", "Mode", "host").c_str(), __DATE__, __TIME__);

    SavePlayerData(dir, mine);
    if (Lower(cfg.get("session", "Mode", "host")) == "client")
        Log("settings: host address %s", mine.host.empty() ? "not known yet, looking for the host" : shippedHost.empty() ? "remembered from before" : "from coop.ini");
    Roster roster; roster.Load(rosterIni);
    // Look package lists, generated by tools/looks.py from characters.bin.
    Ini looksIni;
    looksIni.LoadFile(Narrow(dir + L"tlou2-coop\\looks.ini"));
    auto lookPackages = [&looksIni](const std::string& look) {
        std::vector<std::string> out;
        std::string sec = "look." + look;
        if (!looksIni.section(sec)) return out;
        out.push_back(looksIni.get(sec, "skel"));
        for (const char* key : {"parts", "deps"})
            for (auto& p : SplitList(looksIni.get(sec, key))) out.push_back(p);
        return out;
    };
    // Look parts that are state variants (hood up/down, bandages, the backpack gas can): only these are
    // mirrored from the other PC's own player onto the clone. Mesh ids are the FNV-1a of the part names
    // (clonebody ids resolved against looks.ini, 11:40). Head, body, hair, backpack stay visible.
    std::set<uint64_t> variantIds;
    {
        std::set<uint64_t>& ids = variantIds;
        auto Fnv1a64 = [](const std::string& t) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char ch : t) { h ^= ch; h *= 0x100000001b3ull; } return h; };
        for (const auto& sec : looksIni.sections()) {
            if (sec.rfind("look.", 0) != 0) continue;
            for (const auto& part : SplitList(looksIni.get(sec, "parts")))
                if (part.find("hood") != std::string::npos || part.find("bandage") != std::string::npos ||
                    part.find("gas-can") != std::string::npos || part.find("nocloth") != std::string::npos)
                    ids.insert(Fnv1a64(part));
        }
    }
    Log("roster: %zu characters, %zu chapters", roster.Playable().size(), roster.chapterCount());

    TeleportConfig tc;
    tc.holdSeconds = cfg.getFloat("teleport", "HoldSeconds", 1.5f);
    tc.farDistance = cfg.getFloat("teleport", "FarDistance", 35.f);
    tc.cooldownSeconds = cfg.getFloat("teleport", "CooldownSeconds", 5.f);
    tc.blockInCombat = cfg.getBool("teleport", "BlockInCombat", false);
    tc.transitionForceSeconds = cfg.getFloat("teleport", "TransitionForceSeconds", 0.f);
    const int holdKey = ParseKey(cfg.get("teleport", "HoldKey", "T"));
    const WORD holdPad = ParsePad(cfg.get("teleport", "HoldPad", "back"));
    const bool pressMode = cfg.getBool("accessibility", "PressInsteadOfHold", false);
    const std::wstring keyLabel = KeyLabel(cfg.get("teleport", "HoldKey", "T"));
    auto xinput = LoadXInput();

    OverlayOptions oo;
    oo.speak = cfg.getBool("accessibility", "SpeakPrompts", false);
    oo.sounds = cfg.getBool("accessibility", "SoundCues", false);
    OverlayStart(oo);

    // Let the engine finish booting before scanning memory.
    for (int i = 0; i < (g_reloaded ? 0 : 100) && g_run; ++i) Sleep(100);
    GameBridge bridge;
    bridge.SetVariantMeshIds(variantIds);   // look variant meshes mirrored from the other PC (hood etc.)
    bridge.Init(offsets);
    if (cfg.getBool("debug", "InputInject", true)) InputInjectInstall();

    Session session;
    std::mt19937 rng{std::random_device{}()};
    const bool isHost = Lower(cfg.get("session", "Mode", "host")) != "client";
    const uint16_t port = static_cast<uint16_t>(cfg.getInt("session", "Port", kDefaultPort));
    CharacterId wanted = CharacterFromName(cfg.get("character", "Character", "random"));
    CharacterId myCharacter = isHost ? CharacterId::Ellie : CharacterId::None;
    const bool rcIdentity = cfg.getBool("clone", "StrictIdentity", true);
    auto chapterPartner = [&](const std::string& pack) {
        const auto* rule = roster.chapter(pack);
        if (rule && !rule->companions.empty() && rule->companions.front() != CharacterId::Ellie) return rule->companions.front();
        return CharacterId::Dina;
    };
    // Remote body: an NPC wearing the other player's look, driven by their positions.
    // [body] Auto = client (the partner's PC shows the host this way), always, or off.
    std::string bodyAuto = Lower(cfg.get("body", "Auto", "client"));
    const bool directDina = rcIdentity || cfg.getBool("clone", "ExperimentalDirectDina", false);
    const bool dinaIsolation = directDina && cfg.getBool("clone", "DinaIsolation", true);
    bool dinaAttempted = false, dinaSeen = false, dinaBaseline = false;
    ULONGLONG dinaStarted = 0, dinaReport = 0;
    Log("P2.3: direct Dina experiment %s", directDina ? "on" : "off");
    const bool diagnosticSpawnLookOnly = cfg.getBool("clone", "DiagnosticSpawnLookOnly", false);
    if (diagnosticSpawnLookOnly) Log("diagnostic: clone spawn look only (no automatic redress)");
    const bool cloneOnAtStart = cfg.getBool("clone", "Enabled", true);   // clone mode: no NPC stand-in bodies
    std::string bodyLook = cfg.get("body", "HostLook", "ellie-seattle");
    ULONGLONG bodyCheckAt = 0;
    // M6: enemy health/death follows the host ([sync] Enemies).
    bool syncEnemies = cfg.getBool("sync", "Enemies", true);
    ULONGLONG enemySnapAt = 0;
    ULONGLONG enemyJumpAt = 0;   // our last section jump; a jump that failed must not mark a later task change
    // M7 (log-only for now): checkpoint writes/restarts and pause are sent to the other side,
    // which only logs them and shows a note. Acting on them (partner restart, game-clock
    // pause) waits for an in-game test with the user.
    uint32_t cpWritesSeen = 0, cpRestartsSeen = 0;
    // [sync] Checkpoints: the partner restarts when the host does; a partner's death makes the
    // host restart both. [sync] Pause: either side pausing freezes the other's game clock.
    const bool syncCheckpoints = cfg.getBool("sync", "Checkpoints", true);
    const bool syncPause = cfg.getBool("sync", "Pause", true);
    uint32_t restartsToIgnore = 0;      // restarts we caused ourselves: don't report them back
    ULONGLONG ownRestartAt = 0;         // partner: when it last restarted (death or ours)
    bool remotePauseApplied = false;    // our clock is paused because the other side paused
    int pausedSeen = -1;
    ULONGLONG pauseCheckAt = 0;
    bridge.bodyFile_ = dir + L"tlou2-coop\\body.txt";
    // [clone] Buttons: hex mask of the partner's held buttons the clone gets. Measured on PC B
    // (padbits, 2026-10-18): A 0x20 (jump), B 0x80 (crouch), LB 0x100 (sprint). Only movement
    // buttons belong here; item/weapon buttons crashed the game with two players.
    // Spawning player 1 starts the game's HUD2 for her; a level load in flight made its widget lookup read null
    // (PC B 09:37:35 crash). Wait this long after the last level package change, and while the partner is in another section.
    const unsigned cloneSpawnQuietMs = static_cast<unsigned>(std::max(0.f, cfg.getFloat("clone", "SpawnQuietSeconds", 20.f)) * 1000.f);
    const bool cloneSpawnWaitTask = cfg.getBool("clone", "SpawnWaitTask", true);   // also wait SpawnQuietSeconds after the last story task change
    bridge.cloneStanceSync_ = cfg.getBool("clone", "StanceSync", true);
    bridge.cloneCatchUp_ = cfg.getBool("clone", "CatchUp", true);
    bridge.cloneSmooth_ = cfg.getBool("clone", "Smooth", true);   // core/glide.h
    bridge.track_.delayMs = static_cast<unsigned>(std::clamp(cfg.getFloat("clone", "SmoothDelay", 100.f), 0.f, 400.f));
    bridge.snapRule_.farMetres = std::clamp(cfg.getFloat("clone", "SmoothFar", 25.f), 25.f, 100.f);   // at least 25: a coop.ini kept from v4 still says 8
    bridge.cloneSprint_ = cfg.getBool("clone", "Sprint", true);   // core/sprintfollow.h
    bridge.cloneDoors_ = cfg.getBool("clone", "Doors", true);     // core/doorsync.h
    SetExactShots(cfg.getBool("clone", "ExactShots", true));      // core/shotray.h
    const unsigned sendEveryMs = static_cast<unsigned>(std::clamp(cfg.getFloat("network", "StateEveryMs", 30.f), 15.f, 200.f));
    bridge.cloneCatchUpSprint_ = cfg.getBool("clone", "CatchUpSprint", false);
    bridge.cloneStandTurn_ = cfg.getBool("clone", "StandTurn", true);
    bridge.cloneTraversal_ = cfg.getBool("clone", "Traversal", false);
    bridge.cloneCameraAnswer_ = cfg.getBool("clone", "CameraAnswer", false);
    bridge.cloneKickJumpProbes_ = cfg.getBool("clone", "KickJumpProbes", true);
    bridge.cloneFaceLead_ = cfg.getFloat("clone", "FaceLead", 0.15f);
    bridge.cloneGestureSync_ = cfg.getBool("clone", "GestureSync", true);
    if (cfg.getBool("clone", "BagVisual", true)) bridge.SetBagVisual(true);   // core/bagmotion.h
    bridge.cloneAimCamera_ = cfg.getBool("clone", "AimCamera", true);   // her aim pose follows theirs up and down (AimLocatorFor)
    if (cfg.getBool("debug", "FaultWatch", false)) FaultWatchStart();   // note faults in the log; `prueba` turns it on too
    bridge.cloneCombat_ = cfg.getBool("clone", "Combat", true);   // core/combatsync.h: the partner's aim, shots, reloads, throws on the clone
    { auto f = cfg.get("clone", "CombatFire", "auto"), m = cfg.get("clone", "CombatAim", "auto");
      bridge.combatFireMode_ = f == "pad" ? 1 : f == "engine" ? 2 : 0; bridge.combatAimMode_ = m == "write" ? 1 : m == "pad" ? 2 : 0; }
    bridge.cloneWeaponActions_ = cfg.getBool("clone", "WeaponActions", true);
    g_combatRules.friendlyFire = cfg.getBool("combat", "FriendlyFire", false);
    g_combatRules.cloneTakesDamage = cfg.getBool("combat", "CloneTakesDamage", false);
    g_combatRules.cloneDealsDamage = cfg.getBool("combat", "CloneDealsDamage", false);
    g_combatRules.mirrorEnemyHits = cfg.getBool("combat", "ShowPartnerHits", true);
    g_combatRules.friendlyFlames = cfg.getBool("combat", "FriendlyFlames", true);
    SetCombatRules(g_combatRules);
    bridge.enemyPlaces_ = cfg.getBool("sync", "EnemyPositions", true);
    {   // [clone] FaceForce = stored | globals (on, true) | off (false, no): core/faceforce.h
        auto ffm = ParseFaceForce(cfg.get("clone", "FaceForce", "stored"));
        bridge.cloneFaceForce_ = ffm.force; bridge.cloneFaceStored_ = ffm.stored;
    }
    bridge.cloneStandTurnStep_ = cfg.getFloat("clone", "StandTurnStep", 0.f);
    bridge.cloneStandTurnMs_ = static_cast<unsigned>(cfg.getInt("clone", "StandTurnMs", 80));
    bridge.cloneStandTurnToBody_ = Lower(cfg.get("clone", "StandTurnTo", "body")) == "body";
    bridge.cloneLookAnswer_ = cfg.getBool("clone", "LookAnswer", false);
    bridge.cloneThetaFromMotion_ = cfg.getBool("clone", "ThetaFromMotion", true);
    bridge.cloneFaceSync_ = cfg.getBool("clone", "FaceSync", false);
    bridge.cloneAimSign_ = cfg.getFloat("clone", "AimSign", 1.f);
    bridge.cloneAimOverride_ = cfg.getBool("clone", "AimOverride", true);
    bridge.cloneAimTurn_ = cfg.getBool("clone", "AimTurn", false);
    bridge.cloneAimHold_ = cfg.getBool("clone", "AimHold", true);
    bridge.cloneFarMetres_ = cfg.getFloat("clone", "FarMetres", 150.f);
    bridge.cloneStrafeWrite_ = cfg.getBool("clone", "StrafeWrite", true);
    bridge.cloneAimStick_ = cfg.getBool("clone", "AimStick", false);
    bridge.aimStickSign_ = bridge.cloneAimSign_;
    bridge.cloneAimOrder_ = cfg.getInt("clone", "AimOrder", 0);
    bridge.cloneAimYawSign_ = cfg.getFloat("clone", "AimYawSign", 1.f);
    bridge.cloneAimPitchSign_ = cfg.getFloat("clone", "AimPitchSign", -1.f);
    try { bridge.cloneButtonMask_ = std::stoull(cfg.get("clone", "Buttons", "1F0"), nullptr, 16); } catch (...) { bridge.cloneButtonMask_ = 0x1F0; }
    // Partner's own setup on joining ([character] AutoLook): wear their character's look,
    // and hide the story companion when they are playing that companion. Applied in the loop.
    const bool autoLook = cfg.getBool("character", "AutoLook", true);
    std::string pendingLook;
    bool pendingCompanionOff = false;

    std::map<uint8_t, PlayerState> remote;
    std::map<uint8_t, PlayerTickOrder> stateOrder;
    std::optional<Objective> objective;
    TeleportController teleporter(tc);
    TransitionGate gate(tc);

    // Section sync (core/sections.h): the partner's story section and this PC's saved exploration.
    Section partnerSection, mySection;
    const auto storyMode = Lower(cfg.get("sync", "StoryDina", "log"));
    ULONGLONG nextStory = 0;
    ExploredLog explored;
    {   // chapter story order = roster.ini's [chapter.*] order
        std::vector<std::string> order;
        std::ifstream rf((dir + L"tlou2-coop\\roster.ini").c_str());
        for (std::string line; std::getline(rf, line);) if (line.rfind("[chapter.", 0) == 0 && line.find(']') != std::string::npos) order.push_back(Lower(line.substr(9, line.find(']') - 9)));
        explored.SetChapterOrder(order);
        explored.Load(Narrow(dir + L"tlou2-coop\\explored.txt"));
        Log("section: %zu sections explored on this PC, %zu chapters in story order", explored.size(), order.size());
    }
    SectionPrompt sectionPrompt;
    // Our mesh mask (hood up/down) goes out again at once when the partner (re)joins: a restarted PC dressed
    // its new clone with every mesh showing and waited up to 30 s for the periodic send (owner 10-21: hood up).
    bool resendMask = false;
    const int sectionKey = ParseKey(cfg.get("sync", "SectionKey", "F9"));
    const bool sectionSync = cfg.getBool("sync", "SectionSync", true);
    bool sectionCmdPress = false;
    SectionPrompt::State prevSectionState = SectionPrompt::State::Hidden;
    bool sectionKeyPrev = false;
    unsigned long long lastSectionSend = 0;
    bool sectionJumped = false;          // our jump respawns our player: dress her again once the new task is in
    unsigned long long selfRedressAt = 0;
    Session::Callbacks cb;
    HostMirror mirror;
    bool mirrorKey = false;
    bool throwIdActive = false;
    unsigned throwIdMark = 0;
    ULONGLONG throwIdStarted = 0;
    std::string throwIdTask;
    auto stopThrowId = [&](const char* why) {
        if (!throwIdActive) return;
        throwIdActive = false;
        ThrowIdDrain(true);
        Log("throwid: stopped reason=%s", why);
        OverlayThrowFeedback(ThrowMode::Off,L"Captura detenida. El resultado queda en tlou2-coop.log.");
    };
    bool flightActive=false, probeActive=false;
    ULONGLONG probeRetry=0, probeSeen=0;
    uint64_t flightSection=0;
    ULONGLONG nextFlightSend=0;
    uint32_t flightShown=0,flightSent=0;
    FlightInbox flightInbox;
    ULONGLONG lastBag=0;
    ThrowImpactFinder partnerImpact;   // partner's throw from its flight samples; the clone's is measured here
    ThrowImpactPair impactPair;
    const auto impactGap=[](const char* whose,const ThrowImpact& i,std::optional<float> gap) {
        Log("throwsync: %s first contact %.3f,%.3f,%.3f at %u ms (paths meet within %.2f m)",whose,i.p.x,i.p.y,i.p.z,i.atMs,i.error);
        if (gap) Log("throwsync: RESULT the two landed %.2f m apart",*gap);
    };
    auto sectionForFlight=[&] { return FlightSection(bridge.CurrentChapterWorld(),bridge.CurrentTask()); };
    auto stopFlight=[&](const char* why) {
        if (!flightActive) return;
        flightActive=false;
        ThrowIdDrain(true);
        flightSection=0;
        OverlaySetFlight(L"");
        Log("flightsync: off (%s)",why);
        OverlayThrowFeedback(ThrowMode::Off,L"FlightSync apagado.");
    };
    const auto throwMode=[&]{
        return throwIdActive?ThrowMode::Capture:flightActive?ThrowMode::Flight:ThrowMode::Off;
    };
    auto handleThrowAction=[&](ThrowAction a,ULONGLONG now) {
        if (!ThrowActionEnabled(throwMode(),a)) return;
        if (const auto* label=ThrowActionMark(a)) {
            ThrowIdDrain(false);
            Log("throwid: mark=%u label=%s at_ms=%llu",++throwIdMark,label,(unsigned long long)GetTickCount64());
            const wchar_t* visual=a==ThrowAction::Wall?L"Pared marcada.":a==ThrowAction::Open?L"Espacio abierto marcado.":L"Marca registrada.";
            OverlayThrowFeedback(ThrowMode::Capture,visual);
            return;
        }
        switch(a) {
        case ThrowAction::Start: {
            const auto task=bridge.CurrentTask();
            if (!isHost || session.peerCount() || mirror.enabled || task.empty() || !bridge.HasPlayer(0)) {
                Log("throwid: refused; load story as host, no peers or mirror, then try again");
                OverlayThrowFeedback(ThrowMode::Off,L"Entrá a Historia como host solo y apagá F7.");
            } else if (!ThrowIdBegin()) {
                Log("throwid: unavailable; ThrowMotion needs verified 687DF976 launch, update and motion signatures");
                OverlayThrowFeedback(ThrowMode::Off,L"Captura no disponible en esta versión. Revisá el log.");
            } else {
                throwIdActive=true;
                throwIdTask=task;
                throwIdMark=0;
                throwIdStarted=now;
                Log("throwid: begin probe=ThrowMotion task='%s'; 5 min max; native motion fields; contact unverified",task.c_str());
                OverlayThrowFeedback(ThrowMode::Capture,L"Captura activa. Marcá el tipo de tiro antes de lanzar.");
            }
            break;
        }
        case ThrowAction::Finish:
            stopThrowId("command");
            ThrowRoutineReport(ThrowReport::Step);
            OverlayThrowFeedback(ThrowMode::Off,L"Prueba finalizada. Compartí tlou2-coop.log.");
            break;
        case ThrowAction::FlightOn: {
            const auto section=sectionForFlight();
            if (!session.connected() || session.peerCount()!=1 || mirror.enabled || !section ||
                !bridge.HasPlayer(0) || bridge.IsPaused().value_or(true)) {
                Log("flightsync: refused; connect two PCs in the same loaded Story section; disable F7 and throwid capture");
                OverlayThrowFeedback(ThrowMode::Off,L"FlightSync requiere dos PC conectadas en Historia y sin pausa.");
            } else if (!ThrowIdBegin(true)) {
                Log("flightsync: refused; unsupported launch or event signatures");
                OverlayThrowFeedback(ThrowMode::Off,L"FlightSync no disponible en esta versión. Revisá el log.");
            } else {
                partnerImpact={};impactPair.Reset();flightActive=true;flightSection=section;nextFlightSend=0;flightShown=0;flightSent=0;
                Log("flightsync: on; remote HUD only, no impact or game object replay");
                OverlaySetFlight(L"FlightSync activo | esperando lanzamiento remoto");
                OverlayThrowFeedback(ThrowMode::Flight,L"FlightSync activo. Solo muestra el vuelo, no el choque.");
            }
            break;
        }
        case ThrowAction::FlightOff: stopFlight("command"); break;
        case ThrowAction::Path: case ThrowAction::Candidate:
            if (!isHost || session.peerCount() || mirror.enabled) {
                Log("throwpath: refused; use solo host with mirror and throwid capture off");
                OverlayThrowFeedback(ThrowMode::Off,L"El informe requiere Historia como host solo y sin F7.");
            } else {
                ThrowRoutineReport(a==ThrowAction::Candidate?ThrowReport::Candidate:ThrowReport::Path);
                OverlayThrowFeedback(ThrowMode::Off,L"Revisá el resultado del informe en tlou2-coop.log.");
            }
            break;
        default:break;
        }
    };
    ULONGLONG pendingPanelFlightUntil=0;
    std::string mirrorStatus;
    auto reportMirror = [&](std::string msg) {
        if (mirrorStatus == msg) return;
        mirrorStatus = msg;
        Log("mirror: %s (task '%s')", msg.c_str(), bridge.CurrentTask().c_str());
        OverlayNotify(Wide("Espejo - " + msg));
        if (FILE* f = _wfopen((dir + L"tlou2-coop\\espejo-estado.txt").c_str(), L"wb")) {
            fprintf(f, "%s\r\nTarea: %s\r\n", msg.c_str(), bridge.CurrentTask().c_str());
            fclose(f);
        }
    };
    auto feedClone = [&](const PlayerState& s, bool validSpot) {
        bridge.SetPartnerDoor(s.state, s.door);
        bridge.SetCloneMove(s.moveX, s.moveZ, s.padHeld, validSpot ? &s.pos : nullptr, s.yaw, (s.flags & kMoving) != 0, s.stance, s.aimYaw, s.aimPitch, s.flags, s.state, s.clock);
        PartnerShotRays().Add(GetTickCount64(), s.shotRays);
        bridge.SetCloneWeapon(s.weapon, s.throws, s.state, (s.combat.flags & kCombatAimThrow) != 0);
        bridge.SetCloneGesture(s.gesture, (s.flags & kHealing) != 0);
        SetCloneBurning((s.flags & kBurning) != 0);
        bridge.OnBagPeerState(s.state, s.stance);
        bridge.SetCloneCombat(s.combat, s.releaseView.value_or(ThrowView{s.aimYaw, s.aimPitch}), s.throwFrom);
        bridge.SetCloneFoe(s.meleeFoe, s.state);
        if (s.throwLanding) SetPartnerLanding(*s.throwLanding);
    };
    // Knocked down instead of dead (core/downed.h). Only with a partner whose version knows it too, or alone with "dina derribo".
    const bool downedOn = cfg.getBool("sync", "Downed", true);
    const int reviveKey = ParseKey(cfg.get("sync", "ReviveKey", "E"));
    Downed downed; SoloDown soloDown; DownTrace downTrace; bool downDied = false;
    DownWire downHeard; ULONGLONG downHeardAt = 0, downSentAt = 0; bool downUi = false; float downTop = -1e9f, downY = 0; ULONGLONG downYAt = 0, downDropAt = 0;

    cb.onDown = [&](uint8_t, const std::vector<uint8_t>& packed) {
        Reader r(packed.data(), packed.size()); DownWire w;
        if (!downedOn || !Read(r, w)) return;
        if (!downHeardAt) Log("downed: the other PC knows it too: a deadly blow knocks down");
        if (w.state != downHeard.state) Log("downed: the partner is %s (#%u)", w.state == DownWire::Down ? "down" : w.state == DownWire::Dead ? "bled out" : "up", w.epoch);
        downHeard = w; downHeardAt = GetTickCount64();
    };
    // Broken glass is the same on both PCs (core/glass.h); "dina vidrio" tries it without a second PC.
    // The hand that takes something is seen on the other PC (core/reach.h); "dina objeto" tries it without a second PC.
    bridge.deathWatch_ = cfg.getBool("debug", "death_watch", false); bridge.reachOn_ = cfg.getBool("sync", "PickupAnimation", true); bridge.useKey_ = reviveKey;
    bool soloReach = false; Opened soloOpen; ULONGLONG soloOpenAt = 0; bool soloTwin = false; std::deque<std::pair<ULONGLONG, Reach>> soloReaches;
    const bool glassOn = cfg.getBool("sync", "Glass", true) && bridge.InstallGlass();
    GlassBook glass; SoloGlass soloGlass; unsigned glassLoads = 0; ULONGLONG glassSeenAt = 0; int glassAwaited = 0, glassGood = 0;
    const auto glassWorld = [&] { const auto w = bridge.CurrentWorldPack(); uint32_t h = 2166136261u; for (unsigned char c : w) h = (h ^ c) * 16777619u; return h; };
    const auto sendGlass = [&](const GlassWire& g) { WorldEvent e; e.eventId = kWorldGlass; e.args = GlassPack(g); session.SendWorldEvent(e); };
    const auto takeGlass = [&](const std::vector<uint8_t>& packed) {
        GlassWire g; if (!GlassUnpack(packed, g)) { Log("glass: a message that cannot be read, %zu bytes", packed.size()); return; }
        if (g.world != glassWorld()) { Log("glass: the partner is in another part of the story, %zu left aside", g.breaks.size()); return; }   // asked for again after our load
        if (g.ask) { glass.TellAll(); Log("glass: the partner asks what is broken: %zu panes", glass.Broken()); }
        for (const auto& b : g.breaks) glass.Theirs(GetTickCount64(), b);
    };
    // Alone, what she is fed with over a pretended connection (core/simlink.h; "dina red").
    enum : uint8_t { kLinkState = 0, kLinkPose = 1, kLinkDown = 2 };
    SimLink link; PlayerTickOrder linkOrder; ULONGLONG linkSentAt = 0, linkSaidAt = 0; bool linkFed = false;
    // The partner without a second PC (core/solopartner.h): the mirror's body, fed by a script instead of by our own player.
    SoloPartner solo;
    SoloReport soloReport;
    std::vector<int> soloQueue;            // asked for, starts when she is there
    bool soloMark = false;                 // F7 while it runs
    std::vector<EnemyState> soloFoes; uint32_t soloEpoch = 0; ULONGLONG soloFoesAt = 0;
    PlayerState soloLast;
    const std::wstring soloFile = dir + L"tlou2-coop\\prueba-dina.txt";
    auto saveSolo = [&] {
        if (FILE* f = _wfopen(soloFile.c_str(), L"wb")) {
            fprintf(f, "Prueba con la Dina de prueba, coop.dll %s %s\r\n%s", __DATE__, __TIME__, soloReport.Text().c_str());
            fclose(f);
        }
    };
    // The long test (core/solotour.h): "dina larga".
    unsigned long long poseIn = 0;   // when the other PC's last pose came
    bool swapAsked = false, copyAsked = false;   // "dina cambio": one Dina at a time (core/storyswap.h)
    SoloTour tour; bool tourHolds = false;   // tourHolds: the mirror goes off, the test only waits
    auto endTour = [&](const char* reason) {
        const auto lines = tour.Summary();
        Log("dinalarga: over (%s), coop.dll built %s %s", reason, __DATE__, __TIME__);
        for (const auto& l : lines) Log("dinalarga: total: %s", l.c_str());
        if (FILE* f = _wfopen((dir + L"tlou2-coop\\prueba-larga.txt").c_str(), L"wb")) {
            fprintf(f, "Prueba larga, coop.dll %s %s\r\n", __DATE__, __TIME__);
            for (const auto& l : lines) fprintf(f, "%s\r\n", l.c_str());
            fclose(f);
        }
        tour.Stop();
    };
    auto stopSolo = [&](const char* reason) {
        soloQueue.clear();
        if (tour.On() && !tourHolds) endTour(reason);
        if (!solo.On()) return;
        const char* key = SoloPartner::About(std::max(solo.Current(), 0)).key;
        if (solo.Acting()) { soloReport.Erase(key); saveSolo(); }   // stopped by us, not by the move: it is tried again
        Log("dinaprueba: stopped at '%s' (%s)", key, reason);
        solo.Stop();
    };
    auto stopMirror = [&](const char* reason) {
        stopSolo(reason);
        if (!mirror.enabled && !mirror.deadline) return;
        bool active = mirror.enabled;
        mirror.Stop();
        reportMirror(std::string("Apagado - ") + reason);
        if (!active) return;
        bridge.mirrorActive_ = false;
        bridge.quickThrowSolo_ = false;
        bridge.peerPositionAt_ = 0;
        bridge.ResetCloneSource();
        Log("mirror: off (%s)", reason);
    };
    cb.onPeerJoined = [&](uint8_t slot, const Hello& h) {
        stopFlight("peer changed");
        flightInbox.Reset();
        bridge.EnableBagReceiver(true);
        bridge.NewEnemyPeers();
        stopThrowId("real player joined");
        stopMirror("real player joined");
        Log("player %u joined: %s", slot, h.playerName.c_str());
        resendMask = true; lastSectionSend = 0;
        soloGlass.Stop(); glass.TellAll();
        OverlayNotify(Wide(h.playerName) + L" joined");
        OverlayCue(2);
        if (objective) session.SendObjective(*objective);
    };
    cb.onPeerLeft = [&](uint8_t slot) {
        stopFlight("peer left");
        flightInbox.Reset();
        Log("player %u left", slot);
        remote.erase(slot);
        bridge.peerPositionAt_ = 0;
        bridge.EnableBagReceiver(false);
        if (isHost) bridge.NewEnemyPeers();
        else bridge.NewEnemyScene("the host left", false);
        bridge.CancelLookSwap();
        stateOrder.erase(slot);
        partnerSection = {};
        bridge.ReleasePuppet();
        gate.ForgetPlayer(slot);
        OverlayNotify(slot == 0 ? L"Host left the session" : L"Your partner left");
        OverlayCue(3);
    };
    // The partner's setup depends on the chapter, so it waits for one: joining from the title
    // screen picked a random character (tommy) and no look (2026-10-17). Re-run when the chapter changes.
    uint8_t mySlot = 0;
    std::string setupPack;
    // keep: dress the same character again (a section jump respawned our player as Ellie, owner 10-21 07:3x).
    auto setupPartner = [&](const std::string& pack, bool keep = false) {
        setupPack = pack;
        if (!keep || myCharacter == CharacterId::None) {
            myCharacter = rcIdentity ? chapterPartner(pack) : roster.AssignForSlot(pack, mySlot, wanted, rng);
            session.SendCharacterSelect(myCharacter);
        }
        Log("partner setup: slot %u, character %s (chapter '%s')%s", mySlot, CharacterName(myCharacter), pack.c_str(), keep ? ", dressed again after a section jump" : "");
        if (autoLook) {
            const ChapterRule* rule = roster.chapter(pack);
            bool companion = rule && mySlot >= 1 && mySlot <= rule->companions.size();
            const CharacterInfo* info = roster.character(myCharacter);
            pendingLook = info ? info->LookFor(Lower(pack)) : std::string();
            pendingCompanionOff = companion && !rcIdentity;
            // The host's character speaks from the body that stands in for the host.
            bridge.hostSpeakers_ = {"player"};
            if (rule && rule->protagonist != CharacterId::None) bridge.hostSpeakers_.push_back(CharacterName(rule->protagonist));
            Log("autolook: look '%s'%s", pendingLook.c_str(), pendingCompanionOff ? ", story companion off" : "");
        }
        OverlayNotify(L"You are " + Wide(CharacterName(myCharacter)));
    };
    auto inChapter = [](const std::string& pack) { return !pack.empty() && pack != "world-game-start"; };
    cb.onWelcome = [&](const Welcome& w) {
        flightInbox.Reset();
        stateOrder.clear();
        remote.clear();
        bridge.peerPositionAt_ = 0;
        bridge.EnableBagReceiver(true);
        bridge.ForgetHostEnemyEpoch();
        bridge.NewEnemyScene("joined", false);
        mySlot = w.slot;
        resendMask = true; lastSectionSend = 0;
        auto pack = bridge.CurrentWorldPack();
        Log("joined as slot %u (chapter '%s')", w.slot, pack.c_str());
        OverlayNotify(L"Connected to the host");
        if (inChapter(pack)) setupPartner(pack);
        else Log("partner setup: waiting for a chapter to load");
    };
    std::FILE* partnerLog = nullptr;
    cb.onLogText = [&](uint8_t, const std::string& text) {
        if (!partnerLog) partnerLog = _wfsopen((dir + L"tlou2-coop.partner.log").c_str(), L"a", _SH_DENYNO);
        if (partnerLog) { std::fputs(text.c_str(), partnerLog); std::fflush(partnerLog); }
    };
    // A rejection is usually passing ("Session is full" while the host still counts our old self
    // after a reload, 2026-10-18 10:31): try again in 5 s instead of giving up for good.
    ULONGLONG rejoinAt = 0;
    cb.onRejected = [&](const std::string& why) { Log("rejected: %s (trying again in 5 s)", why.c_str()); OverlayNotify(L"Could not join: " + Wide(why)); rejoinAt = GetTickCount64() + 5000; };
    cb.onPlayerState = [&](uint8_t slot, const PlayerState& s) {
        if (!stateOrder[slot].Accept(s.tick)) return;
        auto previous = remote.find(slot);
        const Vec3* reference = previous != remote.end() ? &previous->second.pos : nullptr;
        bool validSpot = WorldSpotUsable(s.pos, reference) && std::isfinite(s.yaw);
        if (validSpot) {
            remote[slot] = s;
            if (slot == (isHost ? 1 : 0)) bridge.peerPositionAt_ = GetTickCount64();
            if (isHost) gate.ReportPosition(slot, s.pos);
        } else if (previous != remote.end()) {
            // Keep the last world transform, but retain current action/state data.
            Vec3 pos = previous->second.pos;
            float yaw = previous->second.yaw;
            previous->second = s;
            previous->second.pos = pos;
            previous->second.yaw = yaw;
        }
        if (!validSpot) {
            static ULONGLONG lastRejectedSpot = 0;
            auto t = GetTickCount64();
            if (t - lastRejectedSpot >= 2000) { lastRejectedSpot = t; Log("worldspot: rejected peer %u transform (%g %g %g); retaining last world spot", slot, s.pos.x, s.pos.y, s.pos.z); }
        }
        if (!cloneOnAtStart && !bridge.cloneDrive_ && (bodyAuto == "always" || (bodyAuto == "client" && !isHost && slot == 0)) && GetTickCount64() - bodyCheckAt > 3000) {
            bodyCheckAt = GetTickCount64();
            bridge.QueueAutoBody(bodyLook);
        }
        feedClone(s, validSpot);
        if (!isHost && slot == 0 && bridge.storyActive_ && s.storyDina && validSpot && !(s.flags & 12) &&
            WorldSpotUsable(*s.storyDina, &s.pos) && Distance(s.pos, *s.storyDina) <= 25)
            bridge.QueueStoryDina(s.storyDina, storyMode == "correct");

        if (validSpot && !cloneOnAtStart && !bridge.cloneDrive_) bridge.DrivePuppet(slot, s);   // clone mode never puppets the story companion
    };
    cb.onPose = [&](uint8_t, const std::vector<uint8_t>& packed) { if (session.peerCount() == 1) { poseIn = GetTickCount64(); AnimCopyReceive(packed); } };
    cb.onFlightSample=[&](uint8_t slot,const FlightWire& f) {
        if (!flightActive || slot!=(isHost?1:0) || session.peerCount()!=1 || bridge.IsPaused().value_or(true) ||
            sectionForFlight()!=flightSection || !flightInbox.Push(f,flightSection)) return;
        wchar_t hud[240]{};
        swprintf(hud,sizeof(hud)/sizeof(*hud),
            L"Lanzamiento remoto #%u | muestra %u (%u ms)\nXYZ: %.2f  %.2f  %.2f | impacto no verificado",
            f.launch,unsigned(f.sample),unsigned(f.age),f.p.x,f.p.y,f.p.z);
        OverlaySetFlight(hud);
        if (flightShown!=f.launch) {
            flightShown=f.launch;
            Log("flightsync: rx launch=%u first_sample=%u start=%.3f,%.3f,%.3f impact=unverified",
                f.launch,unsigned(f.sample),f.start.x,f.start.y,f.start.z);
        }
        if (partnerImpact.Launch()!=f.launch) { partnerImpact.Start(f.launch); if (f.sample) partnerImpact.Add(0,f.start); }
        if (auto hit=partnerImpact.Add(f.age,f.p)) impactGap("partner",*hit,impactPair.Partner(GetTickCount64(),*hit));
        Log("flightsync: rx sample launch=%u seq=%u age_ms=%u xyz=%.3f,%.3f,%.3f",
            f.launch,unsigned(f.sample),unsigned(f.age),f.p.x,f.p.y,f.p.z);
    };
    cb.onObjective = [&](const Objective& o) { objective = o; };
    cb.onTeleportRequest = [&](uint8_t slot) {
        auto self = bridge.ReadLocalPlayer(0);
        if (!self) { Log("teleport request from %u ignored: host position unknown", slot); return; }
        auto t = ComputeTeleportTarget(self->pos, self->yaw, objective ? &*objective : nullptr, slot, tc);
        session.SendTeleportTo(slot, t);
        gate.MarkTeleported(slot);
        Log("teleporting player %u to %.1f %.1f %.1f", slot, t.pos.x, t.pos.y, t.pos.z);
    };
    cb.onTeleportTo = [&](const TeleportTo& t) {
        bool ok = bridge.TeleportLocalPlayer(t);
        Log("teleport to %.1f %.1f %.1f: %s", t.pos.x, t.pos.y, t.pos.z, ok ? "done" : "not mapped yet");
        OverlayCue(1);
    };
    CharacterId partnerChar = CharacterId::None;
    cb.onCharacterSelect = [&](uint8_t slot, CharacterId c) { Log("player %u is %s", slot, CharacterName(c)); partnerChar = c; };
    cb.onEnemyStates = [&](const std::vector<EnemyState>& v, uint32_t epoch) {
        if (!syncEnemies) return;
        if (isHost) bridge.ApplyPartnerPlaces(v, epoch);
        else bridge.ApplyEnemyStates(v, epoch, session.CaptureDamageOrigin());
    };
    cb.onEnemyDamage = [&](uint8_t, const EnemyDamage& d) { if (syncEnemies) bridge.ApplyEnemyDamage(d); };
    PickupPolicy pickupPolicy;   // [sync] Pickups = log (default) | shared | perplayer | mixed
    pickupPolicy.rule = PickupPolicy::Parse(Lower(cfg.get("sync", "Pickups", "log")));
    {   // classes from config/pickups.ini (real names from the level data); defaults match it
        Ini pk; if (pk.LoadFile(Narrow(dir + L"tlou2-coop\\pickups.ini"))) {
            if (auto v = PickupPolicy::Split(pk.get("pickups", "AlwaysShared", "")); !v.empty()) pickupPolicy.alwaysShared = v;
            if (auto v = PickupPolicy::Split(pk.get("pickups", "PerPlayer", "")); !v.empty()) pickupPolicy.perPlayer = v;
        }
    }
    cb.onWorldEvent = [&](uint8_t, const WorldEvent& e) {
        uint64_t sid = 0; std::string name;
        if (e.eventId == kWorldSection) {
            Section s;
            if (SectionFromArgs(e.args, s) && !s.sameAs(partnerSection)) Log("section: partner is in '%s' / '%s' (find %016llx %016llx)", s.world.c_str(), s.task.c_str(), static_cast<unsigned long long>(s.findA), static_cast<unsigned long long>(s.findB));
            if (SectionFromArgs(e.args, s)) partnerSection = s;
            return;
        }
        if (Reach r; e.eventId == kWorldReach) { if (bridge.reachOn_ && ReadReach(e.args, r)) bridge.QueueReach(r); return; }
        if (Opened o; e.eventId == kWorldOpen) { if (bridge.reachOn_ && ReadOpened(e.args, o)) bridge.QueueOpened(o); return; }
        if (e.eventId == kWorldGlass) { if (glassOn) takeGlass(e.args); return; }
        if (e.eventId == kWorldMeshMask && e.args.size() >= 5) {
            uint32_t mask; std::memcpy(&mask, e.args.data() + 1, 4);
            bridge.remoteMask_ = mask; bridge.remoteMaskCount_ = e.args[0];
            bridge.QueueApplyMeshMask(1, mask, e.args[0]);
            return;
        }
        if (e.eventId == kWorldPickupTaken && ReadPickupArgs(e.args, sid, name)) {
            Log("pickup: '%s' is a %s", name.c_str(), pickupPolicy.Class(name));
            bridge.QueuePickupCheck(sid, name, pickupPolicy.Despawn(name));
        }
    };
    cb.onCheckpointWritten = [&](const CheckpointEvent& e) { Log("m7: host wrote checkpoint #%u (task '%s')", e.seq, e.task.c_str()); };
    cb.onCheckpointRestart = [&](uint8_t slot, const RestartEvent& e) {
        bool hostRestarted = e.reason == RestartReason::HostRestarted;
        Log("m7: slot %u %s (#%u)", slot, hostRestarted ? "host restarted from its checkpoint" : "partner died, asks for a restart", e.seq);
        OverlayNotify(hostRestarted ? L"Host restarted from the checkpoint" : L"Your partner died - restarting");
        if (!syncCheckpoints) return;
        if (!isHost && hostRestarted) {
            // Our own death restart a moment ago already put us back at the checkpoint.
            if (GetTickCount64() - ownRestartAt < 8000) { Log("m7: already restarted %llu ms ago, skipped", GetTickCount64() - ownRestartAt); return; }
            ++restartsToIgnore;
            bridge.QueueRestartFromCheckpoint();
        } else if (isHost && !hostRestarted) {
            bridge.QueueRestartFromCheckpoint();   // reported to the partner by the restart hook
        }
    };
    cb.onPaused = [&](uint8_t slot, const PauseEvent& e) {
        Log("m7: slot %u %s", slot, e.paused ? "paused" : "resumed");
        OverlayNotify(e.paused ? L"Partner paused" : L"Partner resumed");
        if (!syncPause || static_cast<bool>(e.paused) == remotePauseApplied) return;
        // pause-game-clock left characters moving (seen on screen 2026-10-16), so open the
        // real pause menu with the virtual pad's Start instead, and close it the same way.
        // Only when it changes something: not if we're already paused (a menu, a load), and
        // on resume only if the menu we opened is still open.
        auto localPaused = bridge.IsPaused();
        if (e.paused) {
            if (localPaused && *localPaused) { Log("m7: already paused here, nothing to open"); return; }
            remotePauseApplied = true;
            InputScriptAdd("press start");
            Log("m7: opened the pause menu for the partner");
        } else {
            remotePauseApplied = false;
            if (localPaused && *localPaused) { InputScriptAdd("press b"); Log("m7: closed the pause menu (B)"); }   // Start does not close it (clip 16:10)
        }
    };
    session.setCallbacks(cb);

    // The address that answered is the one to remember; found by itself when the remembered one does not (below).
    uint16_t joinPort = port;
    const std::string sessionName = cfg.get("session", "SessionName", "TLOU2 Co-op");
    auto findHost = [&](uint32_t ms) -> std::optional<FoundHost> {   // one PC may answer from two cards: any of them will do
        for (auto& h : Session::Discover(ms)) if (h.info.sessionName == sessionName) return h;
        return std::nullopt;
    };
    std::string updateHost;   // partner: the host's address, for the coop.dll auto-update
    // M8 relay (off unless RelayAddress / RelaySecret are set): play across networks through coop_relay.exe.
    std::string relayAddr = cfg.get("session", "RelayAddress", ""), relaySecret = cfg.get("session", "RelaySecret", "");
    uint16_t relayPort = static_cast<uint16_t>(cfg.getInt("session", "RelayPort", kRelayDefaultPort));
    if (isHost && !relayAddr.empty()) {
        if (relaySecret.size() < 8) Log("relay: RelaySecret must be 8+ characters; not hosting through %s", relayAddr.c_str());
        else if (!session.StartHostViaRelay(cfg.get("session", "SessionName", "TLOU2 Co-op"), relayAddr, relayPort,
                                            static_cast<uint8_t>(cfg.getInt("session", "MaxPlayers", 2)), relaySecret))
            Log("relay: could not start hosting through %s:%u", relayAddr.c_str(), relayPort);
        else { Log("hosting through relay %s:%u", relayAddr.c_str(), relayPort); OverlayNotify(L"Co-op session open through the relay."); }
    } else if (isHost) {
        if (!session.StartHost(cfg.get("session", "SessionName", "TLOU2 Co-op"), port,
                               static_cast<uint8_t>(cfg.getInt("session", "MaxPlayers", 2)))) {
            Log("could not open UDP port %u", port);
            OverlayNotify(L"Co-op: could not open the network port");
        } else {
            Log("hosting on UDP %u", port);
            OverlayNotify(L"Co-op session open. Waiting for a partner.");
        }
    } else {
        std::string addr = cfg.get("session", "HostAddress");
        updateHost = addr;
        uint16_t hostPort = port;
        if (!relaySecret.empty()) {   // join through the relay
            session.SetRelaySecret(relaySecret);
            if (!relayAddr.empty()) addr = relayAddr;
            hostPort = relayPort;
            Log("relay: joining through %s:%u", addr.c_str(), hostPort);
        }
        while (addr.empty() && g_run) {
            OverlaySetStatus(L"Searching LAN for a host...");
            if (auto h = findHost(1500)) { addr = h->address; hostPort = h->info.gamePort; Log("found host %s (%s)", addr.c_str(), h->info.sessionName.c_str()); }
        }
        Hello hello; hello.playerName = cfg.get("session", "PlayerName", "Player"); hello.wanted = wanted;
        updateHost = addr; joinPort = hostPort;
        if (!session.StartClient(addr, hostPort, hello)) Log("could not start client to %s", addr.c_str());
        else Log("joining host %s:%u", addr.c_str(), hostPort);
    }
    ULONGLONG lastJoinWait = GetTickCount64();
    bool selfMovingLogged = false;
    CloneContext context;
    bool localPresent = false;
    SlotRecovery recovery;
    CloneSlot slotSnapshot;
    ClonePresence clonePresence;
    unsigned long long spawnAskedAt = 0, spawnDoneAt = 0;   // clone stage 2
    bool slotAvailable = false;
    bool lastPresent = false, lastReady = false, lastLoaded = false;
    ULONGLONG observedSince = 0, nextPackageCheck = 0;
    std::string cloneLook; int cloneStage = 0; ULONGLONG cloneAt = 0, cloneWaitStart = 0;
    const bool cloneEnabled = cfg.getBool("clone", "Enabled", true);   // on unless a coop.ini says otherwise (user, 2026-10-18)
    // Clone start (core/clonestart.h).
    CloneStart cloneStart; cloneStart.fast = cfg.getBool("clone", "FastStart", true);
    ULONGLONG stageAt = 0, localSince = 0, preloadAt = 0, peerInAt = 0; int stageSeen = 0;
    ULONGLONG lastCloneCheck = 0, player0Since = 0; uint64_t lastApLogged = 0; bool lastScriptedLogged = false;
    // Action-pack types that should not take the companion's place from the clone (cover-like).
    std::set<uint64_t> ignoredAps;
    const bool useActionPacks = cfg.getBool("clone", "UseActionPacks", false);
    for (auto& t : SplitList(cfg.get("clone", "IgnoreActionPacks", ""))) { try { ignoredAps.insert(std::stoull(t, nullptr, 16)); } catch (...) {} } // Parts of a new look come up hidden and arrive over several seconds; one show call left late parts
    // hidden (torso, then arms, after re-dresses, 2026-10-19). Show her again at these times.
    // Poll every 0.5 s for up to 15 s after a look change: show any hidden mesh, stop once her mesh
    // counts have not changed for 2 s (timed retries can miss a slow load).
    ULONGLONG redressAt = 0, bodyPollUntil = 0, bodyPollAt = 0, bodyStableSince = 0; int bodyLastT = -2, bodyLastV = -2;
    auto scheduleShows = [&](ULONGLONG t) { bodyPollUntil = t + 15000; bodyPollAt = t + 500; bodyStableSince = 0; bodyLastT = bodyLastV = -2; };
    ULONGLONG plotSimUntil = 0; bool cloneSetUp = false, cloneCineShown = false, cloneSpeechSet = false, cloneSpeechCine = false;

    uint32_t tick = 0;
    ULONGLONG last = GetTickCount64(), lastSend = 0, lastStatus = 0, lastDiscover = 0;
    uintptr_t lastPlayerObj = 1;
    ULONGLONG lastPosLog = 0, lastCmdPoll = 0, lastLevelPoll = 0, lastHide = 0, lastStance = 0, lastFiring = 0, lastPackCheck = 0, lastLogSend = 0, lastUpdateCheck = 0;
    const bool autoUpdate = cfg.getBool("session", "AutoUpdateFromHost", false);   // off by default: it needs tools/share.py running on the host
    bool mainHooked = false, testWasDown = false;
    std::string keepLoad;   // package re-requested every 200 ms (want-loads look rebuilt each frame)
    unsigned long long keepLoadLog = 0;
    bool companionOff = GetFileAttributesW((dir + L"tlou2-coop\\companion.off").c_str()) != INVALID_FILE_ATTRIBUTES;
    unsigned long long companionAt = 0;
    bool selfPuppet = GetFileAttributesW((dir + L"tlou2-coop\\selfpuppet.on").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (selfPuppet) Log("selfpuppet: on (restored)");
    const int testKey = cfg.get("debug", "TestTeleportKey", "F10").empty() ? 0 : ParseKey(cfg.get("debug", "TestTeleportKey", "F10"));
    bool prevPressed = false, toggled = false;
    PromptState prevPrompt = PromptState::Hidden;
    unsigned long long faceWatchUntil = 0;   // facewatch report time
    unsigned long long lastGesturePoll = 0, lastClockLog = 0;

    std::string enemyWorld;
    while (g_run) {
        ULONGLONG now = GetTickCount64();
        float dt = static_cast<float>(now - last) / 1000.f;
        last = now;
        ++tick;
        session.Poll();
        if (!isHost && rejoinAt && now >= rejoinAt) {
            rejoinAt = 0;
            Hello again; again.playerName = cfg.get("session", "PlayerName", "Player"); again.wanted = wanted;
            if (session.StartClient(relaySecret.empty() ? updateHost : (relayAddr.empty() ? updateHost : relayAddr), relaySecret.empty() ? joinPort : relayPort, again)) Log("joining host %s:%u again", updateHost.c_str(), joinPort);
        }
        // No answer from the host: say so, so a blocked network shows up in the log (a VPN
        // blocking the LAN looked like nothing at all, 2026-10-17).
        if (!isHost && !session.connected() && now - lastJoinWait > 10000) {
            lastJoinWait = now;
            Log("still no answer from the host at %s (same network? VPN or firewall on the host?)", updateHost.c_str());
            OverlaySetStatus(L"Co-op: no answer from the host yet");
            if (relaySecret.empty()) if (auto h = findHost(400); h && (h->address != updateHost || h->info.gamePort != joinPort)) {
                Log("the host answers from another address, %s: joining there", h->address.c_str());
                updateHost = h->address; joinPort = h->info.gamePort;
                Hello again; again.playerName = cfg.get("session", "PlayerName", "Player"); again.wanted = wanted;
                session.StartClient(updateHost, joinPort, again);
            }
        }
        if (!isHost && relaySecret.empty() && session.connected() && updateHost != mine.host && updateHost != "127.0.0.1") { mine.host = updateHost; SavePlayerData(dir, mine); }
        if (syncEnemies) {
            // The world of the current task: another one has other enemies. Streaming inside a world keeps them.
            if (auto w = bridge.CurrentWorldPack(); !w.empty() && w != enemyWorld) {
                if (!enemyWorld.empty()) bridge.NewEnemyScene("another world", true);
                enemyWorld = w;
            }
            ULONGLONG nowE = GetTickCount64();
            if (isHost && (session.peerCount() > 0 || solo.On()) && nowE - enemySnapAt > 200) { enemySnapAt = nowE; bridge.QueueEnemySnapshot(); }
            if (!isHost && session.connected() && nowE - enemySnapAt > 2000) {
                enemySnapAt = nowE;
                bridge.QueueEnemySnapshot(true, session.CaptureDamageOrigin());
            }
            uint32_t enemyEpoch = 0;
            if (auto v = bridge.TakeEnemyOut(enemyEpoch); !v.empty()) {
                if (solo.On()) { soloFoes = std::move(v); soloEpoch = enemyEpoch; soloFoesAt = nowE; }
                else session.SendEnemyStates(v, enemyEpoch);
            } else if (nowE - soloFoesAt > 1500) soloFoes.clear();
            if (!isHost) {
                uint32_t placesEpoch = 0;
                if (auto p = bridge.TakePlacesOut(placesEpoch); !p.empty()) session.SendEnemyStates(p, placesEpoch);
                bridge.FlushEnemyReports(session);
            }
        }
        for (const auto& p : TakePickedUp()) {
            Log("pickup: '%s' taken here%s", p.name[0] ? p.name : "?", session.connected() ? ", telling the other PC" : "");
            if (!p.name[0] || !session.connected()) continue;
            const std::string name = p.name; WorldEvent we; we.eventId = kWorldPickupTaken; we.args = PickupArgs(CombatFnv(p.name), name);
            session.SendWorldEvent(we);
        }
        for (const auto& r : bridge.TakeReaches()) {   // our hand takes something: the other PC shows it (core/reach.h)
            if (session.connected() && session.peerCount()) { WorldEvent we; we.eventId = kWorldReach; we.args = ReachArgs(r); session.SendWorldEvent(we); }   // a host counts as connected when alone (log 8911e77c)
            else if (soloReach) { soloReaches.push_back({now + 1500, r}); OverlayNotify(L"Agarraste algo: mira a Dina, ahora lo hace ella"); }
        }
        for (const auto& o : bridge.TakeOpened()) {
            if (o.twin && (!soloReach || session.peerCount())) continue;   // for the test alone
            if (session.connected() && session.peerCount()) { WorldEvent we; we.eventId = kWorldOpen; we.args = OpenedArgs(o); session.SendWorldEvent(we); }
            else if (soloReach) { soloOpen = o; soloOpenAt = now; soloTwin = o.twin; OverlayNotify(o.twin ? L"Alejate dos pasos: Dina abre este, que sigue cerrado" : L"Abriste un contenedor: alejate dos pasos y mira. Dina lo abre de nuevo"); }
        }
        if (const int a = bridge.openAsk_; a > 1) {
            bridge.openAsk_ = 0;
            if (a > 2) OverlayNotify(a == 3 ? L"No hay ningun contenedor al lado tuyo" : L"Ese ya esta abierto. Proba con uno cerrado");
        }
        if (const int d = bridge.openDone_.exchange(0); d && soloReach) OverlayNotify(d == 1 ? L"Dina lo abrio: tambien quedo abierto para vos. Agarra lo que haya" : L"Dina lo abrio, pero para el juego sigue cerrado para vos");
        if (soloOpenAt && now - soloOpenAt > 3000) {   // once our own player is out of the way
            const auto me = bridge.ReadLocalPlayer(0); const bool away = me && Distance(me->pos, soloOpen.pos) > 1.3f;
            if (away || now - soloOpenAt > 20000) {
                Opened o; const bool go = away && mirror.enabled && !soloDown.HerDown() && ReadOpened(OpenedArgs(soloOpen), o); soloOpenAt = 0;
                Log("open: solo: %s", go ? "now the clone" : !away ? "our player stayed in the way" : "there is no clone to do it"); if (go) bridge.QueueOpened(o, !soloTwin);
            }
        }
        if (soloReach && session.peerCount()) { soloReach = false; Log("reach: solo test off, a real partner is here"); }
        while (!soloReaches.empty() && now >= soloReaches.front().first) {
            Reach r; if (mirror.enabled && !soloDown.HerDown() && ReadReach(ReachArgs(soloReaches.front().second), r)) bridge.QueueReach(r); else Log("reach: solo: there is no clone to do it");
            soloReaches.pop_front();
        }
        {   // attack hook records (friendly fire): logged twice a second
            static ULONGLONG atkAt = 0;
            if (now - atkAt > 500) { atkAt = now; uint32_t lost = 0; if (auto recs = TakeAttackRecords(&lost); !recs.empty() || lost) bridge.QueueLogAttacks(std::move(recs), lost); }
        }
        // Our own player's visible-mesh set (hood up/down and the like): tell the other PC when it changes.
        static ULONGLONG maskAt = 0; static uint32_t lastMask = ~0u; static int lastCount = -2;
        if (cloneEnabled && session.connected() && (now - maskAt > 1000 || resendMask)) {
            maskAt = now;
            int cnt = -1; uint32_t mk = bridge.ReadMeshMask(0, &cnt);
            if (cnt > 0 && (mk != lastMask || cnt != lastCount || resendMask || now % 30000 < 1000)) {
                resendMask = false;
                lastMask = mk; lastCount = cnt;
                WorldEvent we; we.eventId = kWorldMeshMask; we.args.resize(5); we.args[0] = static_cast<uint8_t>(cnt); std::memcpy(we.args.data() + 1, &mk, 4);
                session.SendWorldEvent(we);
            }
        }
        if (uint32_t w = CheckpointWrites(); w != cpWritesSeen) {
            cpWritesSeen = w;
            Log("checkpoint: written (#%u, task '%s')", w, bridge.CurrentTask().c_str());
            if (isHost && session.peerCount() > 0) session.SendCheckpointWritten({w, bridge.CurrentTask()});
        }
        if (uint32_t r = CheckpointRestarts(); r != cpRestartsSeen) {
            cpRestartsSeen = r;
            bridge.NewEnemyScene("restart", true);
            downed.Reset();
            Log("checkpoint: restart (#%u)", r);
            if (!isHost) ownRestartAt = GetTickCount64();
            if (restartsToIgnore) { --restartsToIgnore; Log("m7: restart #%u was asked for by the host, not reported back", r); }
            else if (session.connected()) session.SendCheckpointRestart({r, isHost ? RestartReason::HostRestarted : RestartReason::PartnerDied});
        }
        {   // a load that does not end says so, and what is still there
            static unsigned loads = 0; static ULONGLONG since = 0, told = 0; static bool left = false;
            if (const unsigned n = LoadRequests(); n != loads) { loads = n; since = told = LoadMode() == 10 ? 0 : now; left = false; }   // in the main menu nothing ends
            if (since) {
                const bool here = bridge.HasPlayer(0); left |= !here;
                if ((left && here) || (!left && now - since > 10000)) { if (left) Log("load: over after %.1f s", double(now - since) / 1000); since = 0; }
                else if (now - told > 15000 && now - since < 200000) { told = now; Log("load: NOT over after %.0f s; %s", double(now - since) / 1000, bridge.LoadState().c_str()); }
            }
        }
        if (glassOn) {
            if (const unsigned n = LoadRequests() + CheckpointRestarts(); n != glassLoads) { glassLoads = n; glass.Clear(now); soloGlass.Loaded(); unsigned lost; GlassTake(lost); }
            const auto me = bridge.HasPlayer(0) ? bridge.ReadLocalPlayer(0) : std::nullopt;
            const bool linked = session.connected() && (!isHost || session.peerCount() > 0);
            if (!me) { glass.Away(); soloGlass.Away(); }
            static ULONGLONG worldAt = 0; static uint32_t world = 0; bool moved = false;   // on to another part of the story without a load
            if (me && now - worldAt >= 1000) { worldAt = now; const uint32_t w = glassWorld(); moved = w != world; world = w; }
            if (me && (glass.Here(now) || moved) && linked) sendGlass({true, glassWorld(), {}});
            unsigned lost = 0; std::vector<GlassSeen> seen = GlassTake(lost), tell;
            if (lost) Log("glass: %u breaks at once were too many to keep", lost);
            for (const auto& s : seen) if (glass.Ours(now, s.b, s.fresh)) { tell.push_back(s); soloGlass.Broke(s.b, s.at); }
            for (int i = 0; i < 4; ++i) { auto out = glass.Out(); if (out.empty()) break; if (linked) sendGlass({false, glassWorld(), std::move(out)}); }
            if (me && soloGlass.On() && !linked) {
                std::vector<GlassBreak> give; const auto say = soloGlass.Tick(now, me->pos, give); const Vec3 at = soloGlass.Place();
                if (say == SoloGlass::Say::Noted) { Log("glass: solo: noted, the restart comes next"); OverlayNotify(L"Vidrio anotado. Ahora reinicia el punto de control desde el menu de pausa"); }
                if (say == SoloGlass::Say::GoThere) { Log("glass: solo: too far from %.1f %.1f %.1f", at.x, at.y, at.z); OverlayNotify(L"Volve cerca del vidrio que rompiste (sin romperlo)"); }
                if (say == SoloGlass::Say::Soon) { Log("glass: solo: near it, in 5 s"); OverlayNotify(L"Mira el vidrio: en 5 segundos se rompe solo, como si lo rompiera tu amigo"); }
                if (say == SoloGlass::Say::Now) {
                    glassAwaited = int(give.size()); glassGood = 0; Log("glass: solo: %d breaks come from the partner now", glassAwaited);
                    for (size_t i = 0; i < give.size(); i += kGlassPerPacket) takeGlass(GlassPack({false, glassWorld(), {give.begin() + i, give.begin() + std::min(give.size(), i + kGlassPerPacket)}}));
                }
            }
            auto due = me && !bridge.IsPaused().value_or(false) && !bridge.InCinematic() ? glass.Due(now) : std::vector<GlassBreak>{};
            if (!tell.empty() || !due.empty()) bridge.QueueGlass(std::move(tell), std::move(due));
            for (const auto& [b, did] : bridge.TakeGlassTried()) {
                glass.Tried(b, did != GlassDid::NotHere && did != GlassDid::Failed);
                if (glassAwaited > 0) {
                    glassGood += did == GlassDid::Broke || did == GlassDid::Quiet;
                    if (did != GlassDid::NotHere && --glassAwaited == 0) { Log("glass: solo: over, %d broke", glassGood); OverlayNotify(glassGood ? L"El juego rompio el vidrio. Lo viste y lo oiste? Manda el log" : L"El vidrio no se rompio. Manda el log"); }
                }
            }
            if (now - glassSeenAt >= 30000) { glassSeenAt = now; if (GlassKnown()) Log("glass: %u things that can break seen, %zu broken, %zu of the partner's waiting", GlassKnown(), glass.Broken(), glass.Waiting()); }
        }
        if (GetTickCount64() - pauseCheckAt > 250) {
            pauseCheckAt = GetTickCount64();
            if (auto p = bridge.IsPaused(); p && static_cast<int>(*p) != pausedSeen) {
                bool first = pausedSeen < 0;
                pausedSeen = *p ? 1 : 0;
                if (!first) Log("m7: local game %s", *p ? "paused" : "resumed");
                // A pause we applied for the other side is not ours to report (it would bounce).
                if (!first && session.connected() && !remotePauseApplied) session.SendPaused({static_cast<uint8_t>(pausedSeen)});
            }
        }

        auto self = bridge.ReadLocalPlayer(tick);
        {   // co-op pop-ups only once a player is loaded in a chapter (not on the logos or the title screen)
            std::string w = Lower(bridge.CurrentChapterWorld());
            OverlaySetInGame(self.has_value() && !w.empty() && w != "world-game-start");
        }
        // `prueba`: both throws measured here, ours and hers, and how far apart they land.
        if (bridge.HasPlayer(0) && bridge.HasPlayer(1)) probeSeen=now;
        if (probeActive && (flightActive || throwIdActive || now-probeSeen>2000)) {
            ThrowIdDrain(true); probeActive=false; Log("throwprobe: off, a player is gone");
        }
        if (ThrowProbing() && !probeActive && !flightActive && !throwIdActive && now>=probeRetry && bridge.HasPlayer(0) && bridge.HasPlayer(1) && !bridge.IsPaused().value_or(true)) {
            probeRetry=now+5000; impactPair.Reset();
            probeActive=ThrowIdBegin(true); Log("throwprobe: %s",probeActive?"on":"NOT available");
        }
        if (probeActive) {
            ThrowIdDrain(false);
            while (auto hit=TakeOwnImpact()) impactGap("own",*hit,impactPair.Partner(GetTickCount64(),*hit));
            while (auto hit=TakeCloneImpact()) impactGap("clone",*hit,impactPair.Clone(GetTickCount64(),*hit));
        }
        if (flightActive) {
            if (!session.connected() || session.peerCount()!=1 || mirror.enabled || sectionForFlight()!=flightSection)
                stopFlight("session or story section changed");
            else if (self && !(self->flags&8) && !bridge.IsPaused().value_or(true)) {
                ThrowIdDrain(false);
                while (auto hit=TakeCloneImpact()) impactGap("clone",*hit,impactPair.Clone(GetTickCount64(),*hit));
                if (now>=nextFlightSend) {
                    nextFlightSend=now+50;
                    // Use a fresh clock after sampling. Limit attribution to a nearby local release.
                    const auto sample=ThrowFlightSample(flightSection,GetTickCount64());
                    if (sample && Distance(self->pos,{sample->start.x,sample->start.y,sample->start.z})<=5.f) {
                        session.SendFlightSample(*sample);
                        if (flightSent!=sample->launch) {
                            flightSent=sample->launch;
                            Log("flightsync: tx launch=%u start=%.3f,%.3f,%.3f impact=unverified",
                                sample->launch,sample->start.x,sample->start.y,sample->start.z);
                        }
                    }
                }
            } else {
                // Do not leave queued throws across pause/loading or a respawn.
                stopFlight("player paused, dead or unavailable");
            }
        }
        if (self) {
            self->character = myCharacter;
            if (bool mv = (self->flags & kMoving) != 0; mv != selfMovingLogged) { selfMovingLogged = mv; Log("self: %s (stick world %.2f %.2f)", mv ? "moving" : "stopped", self->moveX, self->moveZ); }
            if (now - lastSend >= sendEveryMs) {
                if (isHost && bridge.storyActive_ && !(self->flags & 12)) self->storyDina = bridge.TakeStoryDina();
                session.SendPlayerState(*self);
                lastSend = now;
                if (bridge.copyOn_.load()) for (const auto& part : AnimCopyPackets()) {
                    if (!bridge.copyLoop_.load()) session.SendPose(part);
                    else if (soloDown.HerDown() || downed.IsDown()) {}   // the test has her do something else than we do
                    else if (link.On()) link.Send(now, kLinkPose, part);
                    else AnimCopyReceive(part);
                }
            }
            if (isHost) gate.ReportPosition(0, self->pos);
        }

        if (isHost) {
            auto o = bridge.CurrentObjective();
            if (o && (!objective || o->id != objective->id || o->isTransition != objective->isTransition)) {
                objective = o;
                session.SendObjective(*o);
                if (o->isTransition && session.peerCount()) {
                    gate.Begin(*o);
                    Log("transition held until everyone arrives");
                }
            }
            // Holding the engine's level load needs a hook (see docs/ROADMAP.md, M4).
            if (gate.active() && gate.Ready(dt)) Log("transition released");
        }

        // Hold-to-teleport input (keyboard when focused, or controller).
        bool pressed = false;
        if (bridge.GameWindowFocused() && (GetAsyncKeyState(holdKey) & 0x8000)) pressed = true;
        if (xinput && holdPad) {
            XINPUT_STATE xs{};
            if (xinput(0, &xs) == ERROR_SUCCESS && (xs.Gamepad.wButtons & holdPad)) pressed = true;
        }
        if (pressMode) { if (pressed && !prevPressed) toggled = !toggled; prevPressed = pressed; pressed = toggled; }

        // No teleport prompt while a cinematic plays: it owns the characters. None while the partner is in another
        // section either: their spot is in a level we don't have (the F9 section jump is the way there).
        if (downUi) {}   // the prompt line is taken: down, or helping
        else if (self && session.connected() && !bridge.InCinematic() && !bridge.cloneApart_.load()) {
            TeleportController::Inputs in;
            in.dt = dt;
            in.selfPos = self->pos;
            in.holdPressed = pressed;
            in.inCombat = bridge.InCombat();
            in.dead = self->flags & 8;
            in.objective = (!isHost && objective) ? &*objective : nullptr;
            auto anchor = remote.find(isHost ? 1 : 0);
            if (anchor != remote.end()) { in.anchorPos = anchor->second.pos; in.anchorValid = true; }

            if (teleporter.Update(in)) {
                toggled = false;
                if (isHost && anchor != remote.end()) {
                    bridge.TeleportLocalPlayer(ComputeTeleportTarget(anchor->second.pos, anchor->second.yaw, nullptr, 0, tc));
                } else {
                    session.SendTeleportRequest();
                }
                OverlayCue(1);
            }
            auto st = teleporter.state();
            const std::wstring verb = pressMode ? L"Press " : L"Hold ";
            if (st == PromptState::Available) OverlaySetPrompt(verb + keyLabel + L" to teleport to your partner", -1);
            else if (st == PromptState::Charging) OverlaySetPrompt(verb + keyLabel + L" to teleport to your partner", teleporter.progress());
            else if (st == PromptState::Blocked) OverlaySetPrompt(std::wstring(L"Teleport unavailable: ") + Wide(teleporter.reason()), -1);
            else OverlayClearPrompt();
            if (st == PromptState::Available && prevPrompt == PromptState::Hidden) OverlayCue(0);
            prevPrompt = st;
        } else {
            OverlayClearPrompt();
        }

        // Section sync (core/sections.h): track and save this PC's story section, send it, and offer the partner's.
        if (sectionSync) {
            Section cur{Lower(bridge.CurrentChapterWorld()), bridge.CurrentTask()};
            if (cur.world == "world-game-start") cur = {};   // the title screen is no section to offer or record
            if (!cur.valid()) mySection = {};
            else if (!cur.sameAs(mySection)) {
                mySection = cur;
                SectionFindIds(mySection);   // from the names; the live read below confirms them
                if (explored.Visit(cur)) explored.Save(Narrow(dir + L"tlou2-coop\\explored.txt"));
                bridge.QueueReadSectionIds();
                lastSectionSend = 0;
                if (sectionJumped) { sectionJumped = false; selfRedressAt = now + 3000; if (now - enemyJumpAt < 60000) bridge.NewEnemyScene("section jump", true); }
                // A new task can respawn the story companion with her AI on; the passive set-up ran only once
                // (QueueCompanionHidden), so the 2 s re-hide now redoes it.
                bridge.companionLogged_ = false;
            }
            {   // the ids arrive from a script call once read
                std::lock_guard lk(bridge.sectionMu_);
                if (bridge.sectionIdsTask_ == mySection.task && (bridge.sectionFindA_ || bridge.sectionFindB_) && (mySection.findA != bridge.sectionFindA_ || mySection.findB != bridge.sectionFindB_)) {
                    Log("section: live ids differ from the name hashes; using the live ones");
                    mySection.findA = bridge.sectionFindA_; mySection.findB = bridge.sectionFindB_; lastSectionSend = 0;
                }
            }
            bool linked = session.connected() && (!isHost || session.peerCount() > 0);
            if (linked && mySection.valid() && now - lastSectionSend >= 10000) {
                lastSectionSend = now;
                WorldEvent we; we.eventId = kWorldSection; we.args = SectionArgs(mySection);
                session.SendWorldEvent(we);
            }
            if (!linked) partnerSection = {};
            bool keyDown = sectionKey && bridge.GameWindowFocused() && (GetAsyncKeyState(sectionKey) & 0x8000);
            bool press = (keyDown && !sectionKeyPrev) || sectionCmdPress;
            sectionKeyPrev = keyDown; sectionCmdPress = false;
            SectionWhere where = explored.Classify(mySection, partnerSection);
            bool apart = !mirror.enabled && ((partnerSection.valid() && mySection.valid() && !partnerSection.sameAs(mySection)) || bridge.PartnerFar());
            bridge.storyActive_ = (storyMode == "log" || storyMode == "correct") && rcIdentity &&
                !dinaIsolation && linked && !apart && bridge.cloneDrive_ && mySection.sameAs(partnerSection) &&
                mySection.world == "world-watchtower" && mySection.task == "wat-explore-capitol-hill";
            if (isHost && bridge.storyActive_ && now >= nextStory) {
                nextStory = now + 500;
                bridge.QueueStoryDina(std::nullopt, false);
            }
            if (apart != bridge.cloneApart_.load()) {
                bridge.cloneApart_ = apart;
                Log("section: %s", apart ? "partner in another section: their clone hidden and not driven here" : "same section again: clone back");
                if (bridge.cloneDrive_) bridge.QueuePlayerShow(1, !apart);
            }
            if (sectionPrompt.Update(now, mySection, partnerSection, where, press)) {
                Section t = sectionPrompt.target();
                if (partnerSection.sameAs(t) && (partnerSection.findA || partnerSection.findB)) { t.findA = partnerSection.findA; t.findB = partnerSection.findB; }
                if (!t.findA && !t.findB) SectionFindIds(t);
                if (t.findA || t.findB) {
                    Log("section: going to the partner's section '%s' / '%s' (%s)", t.world.c_str(), t.task.c_str(), where == SectionWhere::Explored ? "explored before" : "unexplored, confirmed");
                    OverlayNotify(L"Going to your partner's section");
                    bridge.QueueJumpToSection(t.findA, t.findB);
                    sectionJumped = true; enemyJumpAt = GetTickCount64(); bridge.NewEnemyScene("section jump asked", true);
                } else {
                    Log("section: can't go to '%s' / '%s': its task ids did not come with it", t.world.c_str(), t.task.c_str());
                    OverlayNotify(L"Can't go to your partner's section yet (its task is unknown)");
                }
            }
            auto ss = sectionPrompt.state();
            const std::wstring sk = Wide(cfg.get("sync", "SectionKey", "F9"));
            const std::wstring offer = L"Your partner is in a different section of the game. Press " + sk + L" to go to their section.";
            const std::wstring confirm = L"This area is beyond anywhere you've explored before. Do you still wish to continue? Press " + sk + L" again.";
            if (ss != prevSectionState) {
                if (ss == SectionPrompt::State::Offer) { OverlayNotify(offer); Log("section: offering '%s' / '%s' (%s)", sectionPrompt.target().world.c_str(), sectionPrompt.target().task.c_str(), where == SectionWhere::Explored ? "explored" : "unexplored"); }
                if (ss == SectionPrompt::State::Confirm) { OverlayNotify(confirm); Log("section: asked to confirm an unexplored section"); }
                prevSectionState = ss;
            }
            if (downUi) {}
            else if (ss == SectionPrompt::State::Offer) OverlaySetPrompt(offer, -1);
            else if (ss == SectionPrompt::State::Confirm) OverlaySetPrompt(confirm, -1);
        }

        if (!mainHooked) mainHooked = MainThreadInit();

        // Command file: lets a developer drive tests without touching the game window.
        bool cmdTeleport = false;
        for (auto a:OverlayTakeThrowActions()) {
            if (a==ThrowAction::FlightOn && throwMode()==ThrowMode::Off)
                pendingPanelFlightUntil=now+2200; // wait for focus/game to resume after closing the panel
            else {
                if (a==ThrowAction::Start || a==ThrowAction::FlightOff) pendingPanelFlightUntil=0;
                handleThrowAction(a,now);
            }
        }
        if (pendingPanelFlightUntil) {
            if (throwMode()!=ThrowMode::Off) pendingPanelFlightUntil=0;
            else if (now>=pendingPanelFlightUntil ||
                     (bridge.GameWindowFocused() && !bridge.IsPaused().value_or(true))) {
                pendingPanelFlightUntil=0;
                handleThrowAction(ThrowAction::FlightOn,now);
            }
        }
        const bool f7 = bridge.GameWindowFocused() && (GetAsyncKeyState(VK_F7) & 0x8000);
        const bool toggleMirror = f7 && !mirrorKey;
        mirrorKey = f7;
        if (toggleMirror || now - lastCmdPoll >= 500) {
            lastCmdPoll = now;
            std::wstring cmdPath = dir + L"tlou2-coop\\cmd.txt";
            std::string text;
            if (toggleMirror && (solo.On() || tour.On())) soloMark = !tour.Held();
            else if (toggleMirror) text = mirror.enabled || mirror.deadline ? "espejo off\n" : "espejo on\n";
            for (const auto& command : OverlayTakeCommands()) { text += command; text += "\n"; }
            if (GetFileAttributesW(cmdPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (FILE* f = _wfopen(cmdPath.c_str(), L"rb")) {
                    static char b[16384]; size_t n = fread(b, 1, sizeof(b) - 1, f); fclose(f); text.append(b, n);
                    DeleteFileW(cmdPath.c_str());
                }
            }
            if (!text.empty()) {
                // One command per line (or ';'). Input lines queue up and play in order.
                for (char& c : text) if (c == ';' || c == '\r') c = '\n';
                for (auto& raw : SplitList(text, '\n')) {
                    std::string line = Lower(Trim(raw));
                    if (line.empty()) continue;
                    Log("command: %s", line.c_str());
                    try {
                    if (line == "soltar") {   // our camera stayed behind
                        if (mirror.enabled || mirror.deadline) stopMirror("command");
                        bridge.FreeOwnView();
                        OverlayNotify(L"Se le pidio al juego que suelte la camara");
                        continue;
                    }
                    if (line == "mirror off" || line == "espejo off") {
                        stopMirror("command");
                        continue;
                    }
                    if (line == "mirror" || line == "mirror on" || line == "espejo" || line == "espejo on") {
                        if (!mirror.enabled) {
                            mirror.Request(now);
                            reportMirror("Orden recibida");
                        }
                        continue;
                    }
                    if (line == "dina" || line.rfind("dina ", 0) == 0) {
                        const std::string what = Trim(line.substr(4));
                        std::vector<int> steps;
                        if (what == "saltar") { soloMark = solo.On(); continue; }
                        if (what == "parar") { stopMirror("command"); soloGlass.Stop(); soloReach = false; soloOpenAt = 0; soloReaches.clear(); soloDown.Stop(); downed.Reset(); if (link.On()) { link.Stop(); Log("simlink: off"); } continue; }
                        if (what == "cambio" || what == "cambio on" || what == "cambio off") {
                            swapAsked = what == "cambio" ? !swapAsked : what == "cambio on";
                            Log("storyswap: %s", swapAsked ? "asked for" : "off");
                            OverlayNotify(swapAsked ? L"Una sola Dina: activado. Funciona mientras la Dina clon esta en marcha" : L"Una sola Dina: apagado. Se ven las dos");
                            continue;
                        }
                        if (what == "red" || what == "red mala" || what == "red off") {
                            if (what == "red off") link.Stop(); else { link.Start(what == "red" ? kLinkNormal : kLinkBad, uint32_t(now)); linkOrder = {}; linkSaidAt = now; linkFed = false; }
                            const LinkSpec& s = what == "red" ? kLinkNormal : kLinkBad;
                            if (link.On()) Log("simlink: on: %u ms, %u more or less, %.0f %% lost, nothing for %u ms every %u s", s.delayMs, s.jitterMs, s.lostPct, s.stallMs, s.stallEveryMs / 1000); else Log("simlink: off");
                            OverlayNotify(!link.On() ? L"Conexion simulada: apagada" : what == "red" ? L"Conexion simulada: activada, como una VPN normal. Para apagarla: dina red off" : L"Conexion simulada: activada, una VPN mala. Para apagarla: dina red off");
                            continue;
                        }
                        if (what == "vidrio" || what == "vidrio off") {
                            if (what == "vidrio off") { soloGlass.Stop(); Log("glass: solo: off"); OverlayNotify(L"Prueba de vidrios: apagada"); continue; }
                            if (!glassOn) { OverlayNotify(L"Los vidrios estan apagados ([sync] Glass) o el juego es otra version"); continue; }
                            if (session.peerCount()) { OverlayNotify(L"La prueba es sin nadie conectado"); continue; }
                            soloGlass.Start(); glassAwaited = 0; Log("glass: solo: asked for, coop.dll built %s %s", __DATE__, __TIME__);
                            OverlayNotify(L"Prueba de vidrios: rompe un vidrio (disparo, golpe o ladrillo)");
                            continue;
                        }
                        if (what == "derribo" || what == "derribo off" || what == "derribo ya") {
                            if (what == "derribo off") { soloDown.Stop(); downed.Reset(); Log("downed: solo test off"); OverlayNotify(L"Prueba de derribo: apagada"); continue; }
                            if (!downedOn) { OverlayNotify(L"El derribo esta apagado en coop.ini ([sync] Downed)"); continue; }
                            if (!HostMirror::Allowed(isHost, session.peerCount(), rcIdentity, dinaIsolation, cloneEnabled)) { OverlayNotify(L"La prueba es para el anfitrion y sin nadie conectado"); continue; }
                            const bool ready = what == "derribo ya"; soloDown.Start(now, ready); downed.Reset(); downHeardAt = 0;
                            if (!mirror.enabled) mirror.Request(now);
                            Log("downed: solo test asked for%s, coop.dll built %s %s", ready ? ", ready for a fight" : "", __DATE__, __TIME__);
                            OverlayNotify(ready ? L"Derribo listo: si te derriban, Dina te levanta. Para apagarlo: dina derribo off" : L"Prueba de derribo: primero cae Dina, despues vos");
                            continue;
                        }
                        if (what == "cajon" || what == "taquilla") {
                            if (!soloReach) { OverlayNotify(L"Primero escribi: dina objeto"); continue; }
                            Log("open: solo: a closed one asked for"); bridge.openAsk_ = 1; continue;
                        }
                        if (what == "objeto" || what == "objeto off") {
                            soloReaches.clear(); soloOpenAt = 0;
                            if (what == "objeto off") { soloReach = false; Log("reach: solo test off"); OverlayNotify(L"Prueba de objetos: apagada"); continue; }
                            if (!bridge.reachOn_) { OverlayNotify(L"La animacion de agarrar esta apagada en coop.ini ([sync] PickupAnimation)"); continue; }
                            if (!HostMirror::Allowed(isHost, session.peerCount(), rcIdentity, dinaIsolation, cloneEnabled)) { OverlayNotify(L"La prueba es para el anfitrion y sin nadie conectado"); continue; }
                            soloReach = true; if (!mirror.enabled) mirror.Request(now);
                            Log("reach: solo test asked for, coop.dll built %s %s", __DATE__, __TIME__);
                            OverlayNotify(L"Prueba de objetos: agarra algo del suelo o abri un cajon y mira a Dina");
                            continue;
                        }
                        if (what == "copia" || what == "copia on" || what == "copia off") {
                            copyAsked = what != "copia off";   // twice is still on: log 1d0a119c
                            Log("animcopy: %s", copyAsked ? "asked for" : "off");
                            OverlayNotify(copyAsked ? L"Copia de animacion: activada. Para apagarla: dina copia off" : L"Copia de animacion: apagada");
                            continue;
                        }
                        if (what == "ayuda" || what == "ayuda on" || what == "ayuda off") {
                            const bool on = what == "ayuda" ? !bridge.helpOn_.load() : what == "ayuda on";
                            bridge.helpOn_ = on; if (on) swapAsked = true;   // it is a part of the swap
                            Log("scenehelp: %s", on ? "asked for (with the swap)" : "off");
                            OverlayNotify(on ? L"La Dina clon hace las ayudas: activado (con una sola Dina)" : L"Las ayudas para trepar las hace la Dina de la historia");
                            continue;
                        }
                        if (tour.On()) { OverlayNotify(L"La prueba larga ya esta en marcha. \"dina parar\" la termina"); continue; }
                        if (solo.On()) { OverlayNotify(L"La prueba ya esta en marcha. F7 salta el paso, \"dina parar\" la termina"); continue; }
                        if (bridge.ReadSoloClone().faults) {   // no more moves with an enemy until then, and the game is going to stop by itself
                            Log("dinaprueba: not started, the game had an error inside");
                            OverlayNotify(L"Hubo un error interno. Reinicia el juego antes de seguir la prueba"); continue;
                        }
                        const std::string before = SlurpFile(soloFile);
                        soloReport.Read(before);
                        const bool otherBuild = before.find(std::string(__DATE__) + " " + __TIME__) == std::string::npos;
                        if (const auto cut = soloReport.Cut(); !cut.empty()) { Log("dinaprueba: last time it ended in the middle of '%s'", cut.c_str()); if (otherBuild) soloReport.ForgetFailures(); saveSolo(); }
                        else if (otherBuild) soloReport.ForgetFailures();
                        if (what == "todo") soloReport.rows.clear();
                        if (what.empty() || what == "todo") { steps = soloReport.Left(); if (steps.empty()) { soloReport.rows.clear(); steps = soloReport.Left(); } }
                        else if (what == "larga") {}
                        else if (what == "pelea") { for (int i = SoloPartner::Stealth; i < SoloPartner::kSteps; ++i) steps.push_back(i); }
                        else if (const int one = SoloPartner::Find(what); one >= 0) steps.push_back(one);
                        else {
                            std::string all; for (int i = 0; i < SoloPartner::kSteps; ++i) all += std::string(" ") + SoloPartner::About(i).key;
                            Log("dinaprueba: unknown '%s'; dina, dina todo, dina larga, dina pelea, dina cambio, dina ayuda, dina copia, dina red, dina derribo, dina derribo ya, dina vidrio, dina objeto, dina saltar, dina parar, or one of:%s", what.c_str(), all.c_str());
                            OverlayNotify(L"Pasos:" + Wide(all));
                            continue;
                        }
                        if (!HostMirror::Allowed(isHost, session.peerCount(), rcIdentity, dinaIsolation, cloneEnabled)) {
                            Log("dinaprueba: refused (host %d, peers %u, strict %d, isolation %d, clone %d)", isHost, unsigned(session.peerCount()), rcIdentity, dinaIsolation, cloneEnabled);
                            OverlayNotify(L"La prueba es para el anfitrion y sin nadie conectado");
                            continue;
                        }
                        if (what == "larga") { tour.Start(now); tour.Hold(""); soloMark = false; Log("dinalarga: asked for, begins when she is there"); }
                        soloQueue = steps;
                        FaultWatchStart();
                        if (!mirror.enabled) { mirror.Request(now); reportMirror("Orden recibida"); }
                        continue;
                    }
                    // Independent dispatch avoids adding depth to the MSVC-limited chains.
                    if (line == "dinamove on" || line == "dinamove off") {
                        if (line == "dinamove off") { bridge.dinaMotion_ = false; SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); Log("P2.11: motion off"); }
                        else if (dinaIsolation && dinaBaseline && dinaStarted && bridge.HasPlayer(1) && bridge.clonePackages_.Ready() && !bridge.cloneApart_.load()) {
                            bridge.dinaMotion_ = true; Log("P2.11: world-stick + raw left stick motion on (no combat)");
                        } else Log("P2.11: motion refused; wait for baseline and live Dina packages");
                        continue;
                    }
                    if (const auto action=ParseThrowAction(line)) {
                        handleThrowAction(*action,now);
                        continue;
                    }
                    if (line == "quickthrow on" || line == "quickthrow off") {
                        bridge.quickThrowEnabled_ = line == "quickthrow on";
                        Log("quickthrow: %s (experimental solo mirror only)", bridge.quickThrowEnabled_.load() ? "on" : "off");
                        continue;
                    }
                    if (line == "spawninfo") { bridge.QueueSpawnInfoReport(); continue; }
                    if (line == "characterinfo 0" || line == "characterinfo 1") {
                        bridge.QueueCharacterInfo(line.back() == '1' ? 1u : 0u); continue;
                    }
                    const bool handled = [&]() -> bool {
                    if (HandleToggle(line, bridge) || HandleCombatCommand(line) || HandleFindHash(line)) {}   // "<switch> on|off" for the simple clone switches
                    else if (line == "teleport") cmdTeleport = true;
                    else if (line == "modules") LogInputModules();
                    else if (line == "inputstats") InputLogStats();
                    else if (line == "fiberstats") FiberLogStats();
                    else if (line == "buddy") bridge.QueueBuddyReport();
                    else if (line == "levels") bridge.DumpLevels();
                    else if (line == "tasks") bridge.DumpTasks();
                    else if (line == "spawnlist") bridge.QueueSpawnListDump();
                    else if (line.rfind("native ", 0) == 0) bridge.QueueNativeCall(line.substr(7));
                    else if (line == "scriptctx") bridge.QueueScriptContextReport();
                    else if (line == "links") bridge.QueuePlayerLinks();
                    else if (line == "hideplayer") bridge.QueuePlayerVisible(false);
                    // Reverse puppet: this PC's story companion follows the (hidden) local
                    // player, so the partner sees the companion where they move.
                    else if (line == "selfpuppet on") { selfPuppet = true; bridge.QueuePlayerVisible(false); SetSelfPuppetMarker(dir, true); Log("selfpuppet: on"); }
                    else if (line == "selfpuppet off") { selfPuppet = false; bridge.ReleasePuppet(); bridge.QueuePlayerVisible(true); SetSelfPuppetMarker(dir, false); Log("selfpuppet: off"); }
                    else if (line == "showplayer") bridge.QueuePlayerVisible(true);
                    else if (line == "showall") bridge.QueueShowAllAttachables();
                    else if (line == "attachowners") bridge.QueueAttachOwners();
                    else if (line == "showcompanion") bridge.QueueShowCompanion();
                    else if (line.rfind("openfiles", 0) == 0) {
                        // Read-only: which files this process has open (e.g. mounted .psarc archives).
                        std::string flt = line.size() > 10 ? Trim(line.substr(10)) : std::string();
                        int n = 0;
                        for (uintptr_t hv = 4; hv < 0x20000; hv += 4) {
                            HANDLE fh = reinterpret_cast<HANDLE>(hv);
                            if (GetFileType(fh) != FILE_TYPE_DISK) continue;
                            wchar_t wp[1024];
                            DWORD len = GetFinalPathNameByHandleW(fh, wp, 1024, 0);
                            if (!len || len >= 1024) continue;
                            char p[2048]; WideCharToMultiByte(CP_UTF8, 0, wp, -1, p, sizeof(p), nullptr, nullptr);
                            std::string s = p, low = s;
                            for (auto& ch : low) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                            if (!flt.empty() && low.find(flt) == std::string::npos) continue;
                            Log("openfile %llx %s", static_cast<unsigned long long>(hv), s.c_str()); ++n;
                        }
                        Log("openfiles: %d matching '%s'", n, flt.c_str());
                    }
                    else if (line.rfind("keepload ", 0) == 0) { keepLoad = Trim(line.substr(9)); Log("keepload: %s", keepLoad.c_str()); }
                    else if (line == "keepload") { keepLoad.clear(); Log("keepload: off"); }
                    else if (line.rfind("copymem ", 0) == 0) {   // copymem <hex dst> <hex src> <bytes>: research only
                        std::istringstream ss(line.substr(8)); std::string d, s; size_t n = 0; ss >> d >> s >> n;
                        uintptr_t dst = std::stoull(d, nullptr, 16), src = std::stoull(s, nullptr, 16);
                        n = std::min<size_t>(n, 64);
                        uint8_t buf[64]; SIZE_T got = 0, put = 0;
                        bool ok = n && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(src), buf, n, &got) && got == n &&
                                  WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(dst), buf, n, &put) && put == n;
                        Log("copymem %llx <- %llx (%zu bytes): %s", static_cast<unsigned long long>(dst), static_cast<unsigned long long>(src), n, ok ? "ok" : "FAILED");
                    }
                    else if (line.rfind("poke32 ", 0) == 0) {   // poke32 <hex addr> <value>: research only
                        std::istringstream ss(line.substr(7)); std::string a, v; ss >> a >> v;
                        uintptr_t addr = std::stoull(a, nullptr, 16); uint32_t val = static_cast<uint32_t>(std::stoul(v, nullptr, 0));
                        SIZE_T n = 0;
                        bool ok = WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(addr), &val, 4, &n) && n == 4;
                        Log("poke32 %llx = %u: %s", static_cast<unsigned long long>(addr), val, ok ? "ok" : "FAILED");
                    }
                    else if (line.rfind("peek ", 0) == 0) {   // peek <hex addr> [bytes]: read-only memory dump
                        std::istringstream ss(line.substr(5)); std::string a; size_t n = 64; ss >> a >> n;
                        uintptr_t addr = std::stoull(a, nullptr, 16); n = std::min<size_t>(n, 512);
                        std::vector<uint8_t> buf(n);
                        SIZE_T got = 0;
                        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(addr), buf.data(), n, &got)) { Log("peek %llx: unreadable", static_cast<unsigned long long>(addr)); }
                        for (size_t o = 0; o < got; o += 16) {
                            char hex[64] = {}; int p = 0;
                            for (size_t k = 0; k < 16 && o + k < got; ++k) p += snprintf(hex + p, sizeof(hex) - p, "%02x ", buf[o + k]);
                            Log("peek %llx: %s", static_cast<unsigned long long>(addr + o), hex);
                        }
                    }
                    else if (line.rfind("enginelog", 0) == 0) {   // enginelog off | all | <text filter>
                        std::string a = line.size() > 10 ? Trim(line.substr(10)) : std::string();
                        if (a.empty() || a == "off") SetEngineLog(0, ""); else if (a == "all") SetEngineLog(2, ""); else SetEngineLog(1, a);
                        Log("enginelog: %s", a.empty() ? "off" : a.c_str());
                    }
                    else if (line == "mounts") {
                        // Dearchiver mount list (head at rva 0x36A8658), as the game's own dump (sub_141271220)
                        // prints it: node+0 next, +64 file handle id, +184 char* mount point, +256 u16 order.
                        // Archive name: sub_14220DA60(*rva 0x383ED70, fh) -> entry; name at +104 (inline or pointer).
                        uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                        SIZE_T got = 0; uintptr_t node = 0;
                        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + 0x36A8658), &node, 8, &got);
                        int n = 0;
                        for (; node && n < 200; ++n) {
                            uint8_t m[272] = {};
                            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(node), m, sizeof(m), &got)) break;
                            uintptr_t mp = *reinterpret_cast<uintptr_t*>(m + 184);
                            char point[128] = {};
                            if (mp) ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(mp), point, 127, &got);
                            Log("mount %d: at '%s' order %u fh %u", n, point, *reinterpret_cast<uint16_t*>(m + 256), *reinterpret_cast<uint32_t*>(m + 64));
                            node = *reinterpret_cast<uintptr_t*>(m);
                        }
                        Log("mounts: %d (dearchiver list)", n);
                        // GameLoading's mounted archives (game-loading.cpp): count at rva 0x9363E60, 16-byte
                        // entries at rva 0x9363E70 = {mount object*, flags}; object+8 = inline archive path.
                        uint64_t cnt = 0;
                        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + 0x9363E60), &cnt, 8, &got);
                        for (uint64_t k = 0; k < cnt && k < 100; ++k) {
                            uintptr_t obj = 0;
                            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + 0x9363E70 + 16 * k), &obj, 8, &got);
                            char path[200] = {};
                            if (obj) ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(obj + 8), path, 199, &got);
                            const char* tail = std::strstr(path, "main/");
                            Log("archive %llu: %s", static_cast<unsigned long long>(k), obj ? (tail ? tail + 5 : path) : "(empty)");
                        }
                    }
                    else if (line.rfind("findwant ", 0) == 0) {
                        // LoadRegistry (*rva 0x3603788): want lists at +0 and +168, each {u32 count; ...; WantLoadInfo** at +8}.
                        // WantLoadInfo: +8 sid, +32 u16 type, +34 flags. Read-only.
                        std::string nm = Trim(line.substr(9));
                        uint64_t sid = 0xcbf29ce484222325ull; for (unsigned char ch : nm) { sid ^= ch; sid *= 0x100000001b3ull; }
                        uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                        uintptr_t reg = 0; SIZE_T got = 0;
                        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + 0x3603788), &reg, 8, &got);
                        int hits = 0;
                        for (int li = 0; li < 2 && reg; ++li) {
                            uintptr_t lst = reg + (li == 0 ? 168 : 0);
                            uint32_t cnt = 0; uintptr_t arr = 0;
                            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(lst), &cnt, 4, &got);
                            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(lst + 8), &arr, 8, &got);
                            for (uint32_t k = 0; k < cnt && k < 4096; ++k) {
                                uintptr_t e = 0; uint8_t w[40] = {};
                                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(arr + 8 * k), &e, 8, &got) || !e) continue;
                                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(e), w, 40, &got)) continue;
                                if (*reinterpret_cast<uint64_t*>(w + 8) != sid) continue;
                                ++hits;
                                Log("findwant: '%s' in list %s entry %llx type %u flags %02x def %llx", nm.c_str(), li == 0 ? "+168" : "+0",
                                    static_cast<unsigned long long>(e), *reinterpret_cast<uint16_t*>(w + 32), w[34],
                                    static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(w + 16)));
                            }
                            Log("findwant: list %s has %u wants", li == 0 ? "+168" : "+0", cnt);
                        }
                        if (!hits) Log("findwant: '%s' not wanted", nm.c_str());
                    }
                    else if (line == "companion off" || line == "companion on") {
                        companionOff = line == "companion off";
                        std::wstring mk = dir + L"tlou2-coop\\companion.off";
                        if (companionOff) { if (HANDLE fh = CreateFileW(mk.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); fh != INVALID_HANDLE_VALUE) CloseHandle(fh); }
                        else DeleteFileW(mk.c_str());
                        if (companionOff && selfPuppet) { selfPuppet = false; bridge.ReleasePuppet(); SetSelfPuppetMarker(dir, false); Log("selfpuppet: off (companion off)"); }
                        bridge.QueueCompanionHidden(companionOff);
                    }
                    else if (line == "voxnames") bridge.QueueVoxNames();
                    else if (line.rfind("rehome ", 0) == 0) {   // rehome <spawner> <level name>
                        std::istringstream ss(line.substr(7)); std::string sp, lv; ss >> sp >> lv;
                        if (!sp.empty() && !lv.empty()) bridge.QueueRehome(sp, lv);
                    }
                    else if (line.rfind("treeof", 0) == 0) bridge.QueueTreeOf(line.size() > 7 ? Trim(line.substr(7)) : std::string());
                    else if (line.rfind("reparent ", 0) == 0) {   // reparent <spawner> [mgr offset, default 448]
                        std::istringstream ss(line.substr(9)); std::string sp; int off = 448; ss >> sp >> off;
                        bridge.QueueTreeOf(sp, off);
                    }
                    else if (line.rfind("body ", 0) == 0) {   // body <spawner> <look>
                        std::istringstream ss(line.substr(5)); std::string sp, lk; ss >> sp >> lk;
                        if (!sp.empty() && !lk.empty()) bridge.QueueRemoteBody(sp, lk);
                    }
                    else if (line.rfind("npcstate ", 0) == 0) {   // npcstate <npc> [faction to set]
                        std::istringstream ss(line.substr(9)); std::string sp; int f = -1; ss >> sp >> f;
                        if (!sp.empty()) bridge.QueueNpcState(sp, f);
                    }
                    else if (line.rfind("spawnlook ", 0) == 0) {   // spawnlook <spawner> <look>
                        std::istringstream ss(line.substr(10)); std::string sp, lk; ss >> sp >> lk;
                        if (!sp.empty() && !lk.empty()) bridge.QueueSpawnWithLook(sp, lk);
                    }
                    else if (line == "lookstate") bridge.QueueLookState();
                    else if (line == "players") bridge.QueuePlayerTable();
                    else if (line == "activecount") bridge.ActiveCount();
                    else if (line.rfind("trace ", 0) == 0) {   // trace <name>|off: natives the scripts call on <name>
                        std::string who = Trim(line.substr(6));
                        auto fnvt = [](const std::string& t) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char ch : t) { h ^= ch; h *= 0x100000001b3ull; } return h; };
                        NativeTraceStart(who == "off" ? 0 : fnvt(who));
                        Log("trace: %s", who == "off" ? "off" : ("natives called on '" + who + "'").c_str());
                    }
                    else if (line == "tracedump") {
                        HMODULE exe = GetModuleHandleW(nullptr);
                        auto rows = NativeTraceDump();
                        std::string outs;
                        for (auto& [o, n] : rows) { char b[64]; snprintf(b, sizeof(b), " obj+%llx:%u", static_cast<unsigned long long>(o - reinterpret_cast<uintptr_t>(exe)), n); outs += b; }
                        Log("tracedump: %zu natives%s", rows.size(), outs.c_str());
                    }
                    else return false;
                    return true;
                    }();
                    if (!handled) {
                    if (line == "padmirror on" || line == "padmirror off") {
                        bridge.padMirror_ = line == "padmirror on";
                        uintptr_t s2 = bridge.JoypadSlot(2), s3 = bridge.JoypadSlot(3);
                        Log("padmirror: %s (slot 2 %p, slot 3 %p)", bridge.padMirror_ ? "on" : "off", reinterpret_cast<void*>(s2), reinterpret_cast<void*>(s3));
                    }
                    else if (line.rfind("dumpslot ", 0) == 0) {   // dumpslot <slot> <name>: raw joypad slot to tlou2-coop\<name>.bin
                        std::istringstream ds(line.substr(9)); int sl = 2; std::string nm; ds >> sl >> nm;
                        uintptr_t a = bridge.JoypadSlot(sl);
                        static uint8_t buf[0x2570]; SIZE_T n = 0;
                        if (a && !nm.empty() && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), buf, sizeof(buf), &n)) {
                            if (FILE* f = _wfopen((dir + L"tlou2-coop\\" + Wide(nm) + L".bin").c_str(), L"wb")) { fwrite(buf, 1, n, f); fclose(f); }
                            Log("dumpslot: slot %d -> %s.bin (%zu bytes)", sl, nm.c_str(), static_cast<size_t>(n));
                        }
                    }
                    else if (line == "padbits on" || line == "padbits off") { bridge.logPadBits_ = line == "padbits on"; Log("padbits: %s", bridge.logPadBits_ ? "on" : "off"); }
                    else if (line.rfind("combattest ", 0) == 0) {   // combattest <kind> [n|hex id] [ms]
                        std::istringstream ct(line.substr(11)); std::string kind, arg; unsigned ms = 3000; ct >> kind >> arg >> ms;
                        uint64_t v = 0; try { v = arg.empty() ? 0 : std::stoull(arg, nullptr, (kind == "draw" || kind == "grenade") ? 16 : 10); } catch (...) {}
                        bridge.CombatTest(kind, v, ms); Log("combattest: %s %llx for %u ms", kind.c_str(), static_cast<unsigned long long>(v), ms);
                    }
                    else if (line == "combatfire auto" || line == "combatfire pad" || line == "combatfire engine") { bridge.combatFireMode_ = line == "combatfire pad" ? 1 : line == "combatfire engine" ? 2 : 0; Log("%s", line.c_str()); }
                    else if (line == "combataim auto" || line == "combataim write" || line == "combataim pad") { bridge.combatAimMode_ = line == "combataim write" ? 1 : line == "combataim pad" ? 2 : 0; Log("%s", line.c_str()); }
                    else if (line.rfind("clonebuttons ", 0) == 0) { bridge.cloneButtonMask_ = std::stoull(Trim(line.substr(13)), nullptr, 16); Log("clonebuttons: mask %016llx", static_cast<unsigned long long>(bridge.cloneButtonMask_)); }
                    else if (line == "clonedrive on" || line == "clonedrive off") { bridge.cloneDrive_ = line == "clonedrive on"; if (!bridge.cloneDrive_) { SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); } Log("clonedrive: %s", bridge.cloneDrive_ ? "on (the other player's stick drives player 1)" : "off"); }
                    else if (line.rfind("clone ", 0) == 0) {   // clone <look>: spawn player 1 beside us wearing <look>
                        cloneLook = Trim(line.substr(6)); cloneStage = 1; cloneAt = GetTickCount64();
                    }
                    else if (line.rfind("standdem ", 0) == 0) { bridge.standDemeanor_ = std::atoi(line.c_str() + 9); Log("standdem: %d", bridge.standDemeanor_); }
                    else if (line.rfind("playerlook ", 0) == 0) {   // playerlook <index> <look>
                        std::istringstream pl(line.substr(11)); unsigned idx = 1; std::string lk; pl >> idx >> lk;
                        if (!lk.empty()) { bridge.QueuePlayerLook(idx, lk); if (idx == 1) scheduleShows(GetTickCount64()); }
                    }
                    // redress: the fresh-spawn dressing on the existing clone. A look equal to the current one
                    // is ignored by the game (sub_140DBB490 compares with Player+384), so go through Ellie first.
                    else if (line == "redress") { bridge.QueuePlayerLook(1, "ellie-seattle"); redressAt = GetTickCount64() + 2500; Log("redress: Ellie first, then '%s'", cloneLook.c_str()); }
                    else if (line.rfind("playerjoy ", 0) == 0) {   // playerjoy <index> <joypad>
                        std::istringstream pj(line.substr(10)); unsigned idx = 1; int jp = 0; pj >> idx >> jp;
                        bridge.QueuePlayerJoypad(idx, jp);
                    }
                    else if (line.rfind("giveweapon", 0) == 0) {   // giveweapon [index] [name|-] [ammo]
                        std::istringstream gs(line.substr(10)); unsigned gi = 1; std::string gn; int ga = 30; gs >> gi >> gn >> ga;
                        if (gn == "-") gn.clear();
                        bridge.QueueGiveWeapon(gi, gn, ga);
                    }
                    else if (line.rfind("weaponinfo", 0) == 0) bridge.QueueWeaponInfo(1);
                    else if (line.rfind("meshdump ", 0) == 0) {   // meshdump <player index> <name>: draw-control entries to tlou2-coop\<name>.bin
                        std::istringstream md(line.substr(9)); unsigned mi = 1; std::string nm; md >> mi >> nm;
                        auto bytes = bridge.MeshEntries(mi);
                        if (!nm.empty() && !bytes.empty()) if (FILE* f = _wfopen((dir + L"tlou2-coop\\" + Wide(nm) + L".bin").c_str(), L"wb")) { fwrite(bytes.data(), 1, bytes.size(), f); fclose(f); }
                        Log("meshdump: player %u, %zu bytes -> %s.bin", mi, bytes.size(), nm.c_str());
                    }
                    else if (line.rfind("props", 0) == 0) bridge.QueuePlayerProps(line.size() > 6 ? static_cast<unsigned>(std::atoi(line.c_str() + 6)) : 1u);
                    else if (line.rfind("clonebody", 0) == 0) bridge.QueueCloneBody(line.size() > 10 ? static_cast<unsigned>(std::atoi(line.c_str() + 10)) : 1u);
                    else if (line.rfind("playershow ", 0) == 0) bridge.QueuePlayerShow(static_cast<unsigned>(std::atoi(line.c_str() + 11)));
                    else if (line.rfind("playertp ", 0) == 0) bridge.QueuePlayerBeside(static_cast<unsigned>(std::atoi(line.c_str() + 9)), 2.f);
                    else if (line.rfind("spawnplayer ", 0) == 0) {   // spawnplayer <index> <art>
                        std::istringstream sp(line.substr(12)); unsigned idx = 1; std::string art; sp >> idx >> art;
                        if (idx >= 1 && idx < 4 && !art.empty()) bridge.QueueSpawnPlayer(idx, art); else Log("spawnplayer: needs an index 1-3 and an art group");
                    }
                    else if (line.rfind("speakermap", 0) == 0) {   // speakermap <from> <to> | speakermap clear
                        std::istringstream ss(line.substr(10)); std::string a, b; ss >> a >> b;
                        auto fnv = [](const std::string& s) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char ch : s) { h ^= ch; h *= 0x100000001b3ull; } return h; };
                        if (a == "clear" || a.empty()) { ClearSpeakerMap(); Log("speakermap: cleared"); }
                        else if (!b.empty()) { SetSpeakerMap(fnv(a), fnv(b)); Log("speakermap: %s -> %s", a.c_str(), b.c_str()); }
                    }
                    else if (line == "dialoglog on" || line == "dialoglog off") { SetDialogLog(line == "dialoglog on"); Log("%s", line.c_str()); }
                    else if (line.rfind("look ", 0) == 0) { std::string lk = Trim(line.substr(5)); bridge.StartLookSwap(lk, lookPackages(lk)); }
                    else if (line.rfind("unwant ", 0) == 0) {   // unwant <name> [times]
                        std::istringstream ss(line.substr(7)); std::string nm; int times = 1; ss >> nm >> times;
                        bridge.QueueUnwant(nm, std::clamp(times, 1, 2000));
                    }
                    else if (line.rfind("loadactor ", 0) == 0) bridge.QueueLoadActor(Trim(line.substr(10)));
                    else if (line.rfind("loadpkg ", 0) == 0) bridge.QueueLoadPackage(Trim(line.substr(8)), true);
                    else if (line.rfind("pkgloaded ", 0) == 0) bridge.QueueLoadPackage(Trim(line.substr(10)), false);
                    else if (line.rfind("selfoffset ", 0) == 0) { bridge.SetSelfOffset(std::stof(line.substr(11))); Log("selfoffset: %s m", line.substr(11).c_str()); }
                    else if (line.rfind("selfdirlead ", 0) == 0) { bridge.selfDirLead_ = std::stof(line.substr(12)); Log("selfdirlead: %s m", line.substr(12).c_str()); }
                    else if (line.rfind("selfspeed ", 0) == 0) {   // selfspeed <walk m/s> <run m/s> <gain>
                        std::istringstream ss(line.substr(10)); ss >> bridge.selfWalkSpeed_ >> bridge.selfRunSpeed_ >> bridge.selfSpeedGain_;
                        Log("selfspeed: walk %.2f run %.2f gain %.2f", bridge.selfWalkSpeed_, bridge.selfRunSpeed_, bridge.selfSpeedGain_);
                    }
                    else if (line.rfind("selfstyle ", 0) == 0) { bridge.selfStyle_ = std::stoi(line.substr(10)); Log("selfstyle: %d", bridge.selfStyle_); }
                    else if (line.rfind("remotescale ", 0) == 0) { bridge.remoteScale_ = std::stof(line.substr(12)); Log("remotescale: %.2f", bridge.remoteScale_); }
                    else if (line == "remotecatch on" || line == "remotecatch off") { bridge.remoteCatch_ = line == "remotecatch on"; Log("remotecatch: %s", line.substr(12).c_str()); }
                    else if (line == "remotesnap on" || line == "remotesnap off") { bridge.remoteSnap_ = line == "remotesnap on"; Log("remotesnap: %s", line.substr(11).c_str()); }
                    else if (line.rfind("bodyauto ", 0) == 0) { bodyAuto = Lower(Trim(line.substr(9))); Log("bodyauto: %s", bodyAuto.c_str()); }
                    else if (line.rfind("bodylook ", 0) == 0) { bodyLook = Trim(line.substr(9)); Log("bodylook: %s", bodyLook.c_str()); }
                    else if (line == "pickbody") bridge.RunPickBody();
                    else if (line == "remotedir on" || line == "remotedir off") { bridge.remoteDir_ = line == "remotedir on"; Log("remotedir: %s", line.substr(10).c_str()); }
                    else if (line == "selfdir on" || line == "selfdir off") { bridge.SetSelfDir(line == "selfdir on"); Log("selfdir: %s", line.substr(8).c_str()); }
                    else if (line.rfind("selfnudge ", 0) == 0) { bridge.SetSelfNudge(std::stof(line.substr(10))); Log("selfnudge: %s", line.substr(10).c_str()); }
                    else if (line.rfind("selflead ", 0) == 0) { bridge.SetSelfLead(std::stof(line.substr(9))); Log("selflead: %s m", line.substr(9).c_str()); }
                    else if (line == "nofade on" || line == "nofade off") { bridge.SetNoCameraFade(line == "nofade on"); Log("nofade: %s", line.substr(7).c_str()); }
                    else if (line == "demeanors") bridge.QueueDemeanorNames();
                    else if (line.rfind("npcarg ", 0) == 0) bridge.QueueResolveNpcArg(Trim(line.substr(7)));
                    else if (line.rfind("moveto ", 0) == 0 || line.rfind("movetox ", 0) == 0) {
                        bool owned = line.rfind("moveto ", 0) == 0;   // movetox: no script owner
                        std::istringstream ms(line.substr(owned ? 7 : 8)); std::string name; float m = 6.f; int motion = 1, goal = 0;
                        ms >> name >> m >> motion >> goal;
                        bridge.QueueMoveTo(name, m, motion, goal, owned);
                    }
                    else if (line == "release") bridge.ReleasePuppet();
                    // relay <addr> <port> <secret> | relay off: switch this run between the relay and LAN
                    // without touching coop.ini (a reload goes back to the ini's settings).
                    else if (line == "leaks") {   // per-reload growth audit (2026-10-19): live counts that must stay flat
                        DWORD pid = GetCurrentProcessId(), handles = 0; GetProcessHandleCount(GetCurrentProcess(), &handles);
                        int threads = 0, coopMods = 0;
                        if (HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); sn != INVALID_HANDLE_VALUE) {
                            THREADENTRY32 te{}; te.dwSize = sizeof(te);
                            for (BOOL ok = Thread32First(sn, &te); ok; ok = Thread32Next(sn, &te)) if (te.th32OwnerProcessID == pid) ++threads;
                            CloseHandle(sn);
                        }
                        if (HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid); sn != INVALID_HANDLE_VALUE) {
                            MODULEENTRY32W me{}; me.dwSize = sizeof(me);
                            for (BOOL ok = Module32FirstW(sn, &me); ok; ok = Module32NextW(sn, &me)) if (wcsstr(me.szModule, L"coop")) ++coopMods;
                            CloseHandle(sn);
                        }
                        size_t rwx = 0, rwxBytes = 0;
                        MEMORY_BASIC_INFORMATION mb{};
                        for (uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &mb, sizeof(mb)) == sizeof(mb); a = reinterpret_cast<uintptr_t>(mb.BaseAddress) + mb.RegionSize) {
                            if (mb.State == MEM_COMMIT && mb.Type == MEM_PRIVATE && mb.Protect == PAGE_EXECUTE_READWRITE) { ++rwx; rwxBytes += mb.RegionSize; }
                            if (mb.RegionSize == 0) break;
                        }
                        PROCESS_MEMORY_COUNTERS_EX pm{}; GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm));
                        int players = 0; for (unsigned i = 0; i < 4; ++i) if (bridge.HasPlayer(i)) ++players;
                        Log("leaks: threads %d, handles %lu, private %llu MB, RWX private regions %zu (%zu KB), trampoline slots %zu, coop modules %d, players %d, level packages %zu",
                            threads, handles, static_cast<unsigned long long>(pm.PrivateUsage >> 20), rwx, rwxBytes >> 10, TrampolineSlotsUsed(), coopMods, players, bridge.LoadedLevelCount());
                    }
                    else if (line.rfind("clonetheta ", 0) == 0) { bridge.cloneTheta_ = std::stof(line.substr(11)); Log("clonetheta: set to %.2f", bridge.cloneTheta_); }
                    else if (line == "worldstick on" || line == "worldstick off") { bridge.cloneWorldStick_ = line == "worldstick on"; if (!bridge.cloneWorldStick_) SetCloneWorldStick(false, 0, 0); Log("worldstick: %s", bridge.cloneWorldStick_ ? "on" : "off"); }
                    else if (line == "facesync on" || line == "facesync off") { bridge.cloneFaceSync_ = line == "facesync on"; Log("facesync: %s", bridge.cloneFaceSync_ ? "on" : "off"); }
                    else if (line == "standturnto body" || line == "standturnto camera") { bridge.cloneStandTurnToBody_ = line == "standturnto body"; Log("standturnto: %s", bridge.cloneStandTurnToBody_ ? "body" : "camera"); }
                    else if (line.rfind("standturnms ", 0) == 0) { bridge.cloneStandTurnMs_ = static_cast<unsigned>(atoi(line.c_str() + 12)); Log("standturnms: %u", bridge.cloneStandTurnMs_); }
                    else if (line.rfind("standturnstep ", 0) == 0) { bridge.cloneStandTurnStep_ = static_cast<float>(atof(line.c_str() + 14)); Log("standturnstep: %.2f rad", bridge.cloneStandTurnStep_); }
                    else if (line.rfind("jumptrace ", 0) == 0) { bridge.jumpTraceUntil_ = GetTickCount64() + 1000ull * static_cast<unsigned>(atoi(line.c_str() + 10)); Log("jumptrace: on"); }
                    else if (line == "facediff") { RequestFaceDiff(3); Log("facediff: next 3 forced updates"); }
                    else if (line == "faceptrs") Log("faceptrs:%s", FacePtrs().c_str());
                    else if (line == "joinpartner") { sectionCmdPress = true; Log("section: joinpartner (same as pressing the section key)"); }
                    else if (line == "sectionids") bridge.QueueReadSectionIds();
                    else if (line.rfind("gotosection ", 0) == 0) {   // gotosection <chapter without world-> <task>: test jump
                        std::istringstream gs(line.substr(12)); std::string ch, tk; gs >> ch >> tk;
                        auto fnv = [](const std::string& t) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char c : t) { h ^= c; h *= 0x100000001b3ull; } return h; };
                        if (!ch.empty() && !tk.empty()) { Log("section: gotosection '%s' / '%s'", ch.c_str(), tk.c_str()); bridge.QueueJumpToSection(fnv(ch), fnv(tk)); sectionJumped = true; enemyJumpAt = GetTickCount64(); bridge.NewEnemyScene("section jump asked", true); }
                    }
                    else if (line.rfind("facelead ", 0) == 0) { bridge.cloneFaceLead_ = static_cast<float>(atof(line.c_str() + 9)); Log("facelead: %.2f s", bridge.cloneFaceLead_); }
                    else if (line.rfind("gesturedirect ", 0) == 0) bridge.QueueGestureDirect(1, std::stoull(line.substr(14), nullptr, 16));   // gesturedirect <0xid>: on player 1
                    else if (line.rfind("gestureev ", 0) == 0) {   // gestureev <0xid> [layer] [simple]: event straight to player 1
                        std::istringstream gs(line.substr(10)); std::string g, mode; int layer = 1; gs >> g >> layer >> mode;
                        bridge.QueueGestureEvent(1, std::stoull(g, nullptr, 16), layer, mode == "simple");
                    }
                    else if (line.rfind("gesture ", 0) == 0) {   // gesture <name|0xid> [player|player-2]: play an idle gesture (research)
                        std::istringstream gs(line.substr(8)); std::string g, who = "player-2"; gs >> g >> who;
                        uint64_t id = 0xcbf29ce484222325ull;
                        if (g.rfind("0x", 0) == 0) id = std::stoull(g, nullptr, 16); else for (unsigned char ch : g) { id ^= ch; id *= 0x100000001b3ull; }
                        bridge.QueuePlayGesture(who, id);
                    }
                    else if (line.rfind("facewatch", 0) == 0) {   // facewatch [ms] [ctl|glob]: who reads the clone's forced facing
                        std::istringstream fw(line.substr(9)); unsigned ms = 3000; std::string what; fw >> ms >> what;
                        auto slots = FaceWatchSlots(what != "glob", what != "ctl");
                        std::string err;
                        if (slots.empty()) Log("facewatch: nothing to watch (faceforce hook off or the clone's controller not seen yet)");
                        else if (HwWatchArm(slots, err)) { faceWatchUntil = GetTickCount64() + std::clamp(ms, 200u, 20000u); Log("facewatch: armed for %u ms on %s (%zu addresses)", ms, err.c_str(), slots.size()); }
                        else Log("facewatch: not armed: %s", err.c_str());
                    }
                    else if (line == "faceforce on" || line == "faceforce off" || line == "faceforce stored") {
                        bridge.cloneFaceForce_ = line != "faceforce off"; bridge.cloneFaceStored_ = line == "faceforce stored";
                        Log("faceforce: %s", bridge.cloneFaceStored_ ? "stored (her controller's stored facing, no globals)" : bridge.cloneFaceForce_ ? "on (force globals)" : "off");
                    }
                    else if (line.rfind("relay ", 0) == 0) {
                        std::istringstream rs(line.substr(6)); std::string a; rs >> a;
                        Hello h2; h2.playerName = cfg.get("session", "PlayerName", "Player"); h2.wanted = wanted;
                        if (a == "off") {
                            relayAddr.clear(); relaySecret.clear();
                            session.SetRelaySecret("");
                            bool ok = isHost ? session.StartHost(cfg.get("session", "SessionName", "TLOU2 Co-op"), port, static_cast<uint8_t>(cfg.getInt("session", "MaxPlayers", 2)))
                                             : session.StartClient(updateHost, port, h2);
                            Log("relay: off, back to LAN: %s", ok ? "ok" : "FAILED");
                        } else {
                            unsigned rp = kRelayDefaultPort; std::string sec; rs >> rp >> sec;
                            if (sec.size() < 8) Log("relay: secret must be 8+ characters");
                            else {
                                relayAddr = a; relayPort = static_cast<uint16_t>(rp); relaySecret = sec;
                                bool ok;
                                if (isHost) ok = session.StartHostViaRelay(cfg.get("session", "SessionName", "TLOU2 Co-op"), relayAddr, relayPort, static_cast<uint8_t>(cfg.getInt("session", "MaxPlayers", 2)), relaySecret);
                                else { session.SetRelaySecret(relaySecret); ok = session.StartClient(relayAddr, relayPort, h2); }
                                Log("relay: %s through %s:%u: %s", isHost ? "hosting" : "joining", relayAddr.c_str(), relayPort, ok ? "ok" : "FAILED");
                            }
                        }
                    }
                    else if (line.rfind("plotsim ", 0) == 0) { plotSimUntil = GetTickCount64() + 1000ull * std::stoul(Trim(line.substr(8))); Log("plotsim: test plot moment for %s s", Trim(line.substr(8)).c_str()); }
                    else if (line.rfind("dropbody ", 0) == 0) bridge.DropRemoteBody(Trim(line.substr(9)));
                    else if (line.rfind("puppet ", 0) == 0) {
                        std::string target = Trim(line.substr(7));
                        bridge.SetPuppetSpawner(target == "buddy" ? std::string() : target);
                        Log("puppet: now driving %s", target.c_str());
                    }
                    else if (line.rfind("spawned ", 0) == 0) {
                        std::istringstream ps(line.substr(8)); std::string name, mode; ps >> name >> mode;
                        if (mode == "far") bridge.QueueSpawned(name, true, 8.f);
                        else bridge.QueueSpawned(name, mode == "here");
                    }
                    else if (line.rfind("proc ", 0) == 0) {
                        std::istringstream ps(line.substr(5)); std::string addr, mode; ps >> addr >> mode;
                        bridge.QueueProcess(static_cast<uintptr_t>(std::stoull(addr, nullptr, 16)), mode == "here");
                    }
                    else if (line.rfind("spawners", 0) == 0) bridge.DumpSpawners(Trim(line.substr(8)));
                    else if (line == "cine") Log("cinematic: %s", bridge.InCinematic() ? "playing" : "not playing");
                    else if (line == "buddy here" && self) {
                        // 2 m to the player's right.
                        Vec3 p = {self->pos.x + std::cos(self->yaw) * 2.f, self->pos.y + 0.2f, self->pos.z - std::sin(self->yaw) * 2.f};
                        bridge.QueueBuddyTeleport(p, self->yaw);
                    }
                    else if (!InputScriptAdd(line)) Log("command not understood: %s", line.c_str());
                    }
                    } catch (const std::exception& e) { Log("command failed: %s", e.what()); }
                }
            }
        }

        // Solo test: teleport 3 m ahead through the engine. Proves M2 without a partner.
        bool testDown = cmdTeleport || (testKey && bridge.GameWindowFocused() && (GetAsyncKeyState(testKey) & 0x8000));
        if (testDown && !testWasDown && self) {
            TeleportTo t;
            t.yaw = self->yaw;
            t.pos = {self->pos.x + std::sin(self->yaw) * 3.f, self->pos.y + 0.2f, self->pos.z + std::cos(self->yaw) * 3.f};
            Log("test teleport from %.2f %.2f %.2f yaw %.2f", self->pos.x, self->pos.y, self->pos.z, self->yaw);
            bridge.TeleportLocalPlayer(t);
        }
        testWasDown = testDown;

        const bool deferSetup = rcIdentity && !dinaIsolation &&
            DeferWatchtowerSetup(bridge.CurrentWorldPack(), bridge.CurrentTask());
        if (bridge.deferSetup_.exchange(deferSetup) != deferSetup) {
            Log("watchtower: automatic look and spawn %s (task '%s')",
                deferSetup ? "deferred" : "resumed", bridge.CurrentTask().c_str());
            if (deferSetup && (cloneStage == 1 || cloneStage == 7)) cloneStage = 0;
            if (!deferSetup) dinaAttempted = false;
            player0Since = 0;
        }
        if (mirror.deadline) {
            if (!soloQueue.empty() || tour.On()) mirror.deadline = now + 120000;   // the test waits for as long as the scene takes
            const auto pack = bridge.CurrentWorldPack();
            if (!mirror.Waiting(now)) stopMirror("tiempo agotado, pulsa F7 en partida");
            else if (!HostMirror::Allowed(isHost, session.peerCount(), rcIdentity, dinaIsolation, cloneEnabled))
                stopMirror(!isHost ? "requiere host" : session.peerCount() ? "hay otro jugador" :
                    !rcIdentity ? "activa StrictIdentity" : dinaIsolation ? "usa DinaIsolation = false" : "activa Enabled en clone");
            else if (bridge.padMirror_) stopMirror("desactiva padmirror");
            else if (deferSetup) reportMirror("Esperando una tarea jugable en Watchtower");
            else if (!self || !bridge.HasPlayer(0) || !HostMirror::Valid(*self) || pack.empty() || pack == "world-game-start")
                reportMirror("Esperando al jugador local");
            else if (bridge.InCinematic()) reportMirror("Esperando fin de cinematica");
            else if (chapterPartner(pack) != CharacterId::Dina) reportMirror("Carga un capitulo con Dina");
            else if (bridge.HasPlayer(1) && !bridge.CloneIsDina()) reportMirror("Ranura ocupada por otro personaje");
            else if (mirror.Start(*self)) {
                bridge.ResetCloneSource();
                bridge.mirrorActive_ = true;
                reportMirror("Esperando nivel estable");
            }
        }
        if (mirror.enabled) {
            if (session.peerCount() || !self || !bridge.HasPlayer(0) || deferSetup ||
                bridge.InCinematic() || bridge.padMirror_ || !HostMirror::Valid(*self) ||
                chapterPartner(bridge.CurrentWorldPack()) != CharacterId::Dina) {
                // A cutscene, a load, a death: the test goes on afterwards with what is left of it.
                const auto left = solo.On() && !session.peerCount() ? solo.Remaining() : std::vector<int>{};
                if (tour.On() && !session.peerCount()) {
                    const char* why = bridge.InCinematic() ? "una cinematica" : self && (self->flags & 8) ? "una muerte" : !self || !bridge.HasPlayer(0) ? "una carga" : "un cambio de zona";
                    if (!tour.Held()) { tour.Hold(why); Log("dinalarga: on hold: %s (task '%s')", why, bridge.CurrentTask().c_str()); }
                    tourHolds = true;
                }
                stopMirror("session or gameplay changed");
                if (std::exchange(tourHolds, false)) mirror.Request(now);
                if (!left.empty()) {
                    soloQueue = left; mirror.Request(now);
                    Log("dinaprueba: on hold, %zu steps left", left.size());
                    OverlayNotify(L"Prueba en pausa. Sigue sola cuando vuelvas a jugar");
                }
            } else {
                if (tour.Held()) {
                    Log("dinalarga: goes on, %.1f min done, coop.dll built %s %s", tour.Played() / 60000.0, __DATE__, __TIME__);
                    bridge.ResetCloneSource();
                    bridge.mirrorActive_ = false;      // jumps and doors too, as a friend's
                    bridge.NewEnemyPeers();
                    bridge.EnableBagReceiver(true);
                    soloMark = false; soloLast = mirror.Frame(*self);
                    tour.Resume(now);
                }
                if (!soloQueue.empty() && !solo.On()) {
                    Log("dinaprueba: begin, %zu steps, coop.dll built %s %s", soloQueue.size(), __DATE__, __TIME__);
                    bridge.ResetCloneSource();
                    bridge.mirrorActive_ = false;      // jumps and doors too: this one stands where a friend would
                    bridge.NewEnemyPeers();
                    bridge.EnableBagReceiver(true);
                    soloFoes.clear(); soloMark = false;
                    solo.Start(soloQueue, now);
                    soloQueue.clear();
                    soloLast = mirror.Frame(*self);
                }
                auto frame = mirror.Frame(*self);
                std::wstring soloOver;
                if (tour.On()) {
                    if (!bridge.IsPaused().value_or(false)) {
                        SoloIn in; in.now = now; in.own = *self; in.her = bridge.ReadSoloClone(); in.mark = std::exchange(soloMark, false); in.usable = bridge.OwnNear();
                        if (const auto at = bridge.TakeSwapEnd()) tour.GoOnFrom(*at);
                        else if (bridge.SwapScene() || soloDown.HerDown() || downed.IsDown()) tour.Skip();
                        const auto o = tour.Tick(in, bridge.CurrentTask());
                        for (const auto& l : o.log) Log("dinalarga: %s", l.c_str());
                        for (const auto& l : o.say) OverlayNotify(Wide(l));
                        if (o.partner) soloLast = *o.partner;
                        if (o.finished) { endTour("10 minutes"); soloOver = L"Prueba larga terminada. Manda tlou2-coop.log"; }
                    }
                    frame = soloLast;
                }
                if (solo.On()) {
                    if (!bridge.IsPaused().value_or(false)) {
                        SoloIn in; in.now = now; in.own = *self; in.her = bridge.ReadSoloClone(); in.foes = soloFoes; in.mark = std::exchange(soloMark, false);
                        in.usable = bridge.OwnNear();
                        in.ownFoe = self->meleeFoe ? self->meleeFoe->sid : 0;
                        const auto o = solo.Tick(in);
                        for (const auto& [key, text] : o.results) {
                            Log("dinaprueba: %s: %s", key.c_str(), text.c_str());
                            OverlayNotify(Wide(key + ": " + text));
                            soloReport.Set(key, text); saveSolo();
                        }
                        if (!o.began.empty()) { Log("dinaprueba: %s begins", o.began.c_str()); soloReport.Set(o.began, SoloReport::kOpen); saveSolo(); }
                        if (!o.say.empty()) OverlayNotify(Wide(o.say));
                        for (auto d : o.reports) { d.epoch = soloEpoch; bridge.ApplyEnemyDamage(d); }
                        if (o.finished) {
                            int good = 0, bad = 0;
                            for (const auto& r : soloReport.rows) { good += r.second.rfind("OK", 0) == 0; bad += r.second.rfind("OK", 0) != 0 && r.second.rfind("SALTADO", 0) != 0; }
                            Log("dinaprueba: over, %d ok, %d not%s", good, bad, o.restart ? ", stopped early after an error inside the game" : "");
                            soloOver = o.restart ? std::wstring(L"Prueba cortada por un error interno. Reinicia el juego y escribe dina para seguir")
                                                    : L"Prueba terminada: " + std::to_wstring(good) + L" bien, " + std::to_wstring(bad) + L" mal. Manda tlou2-coop.log";
                        } else soloLast = o.partner;
                    }
                    frame = soloLast;
                }
                if (!soloOver.empty()) { stopMirror("prueba terminada"); OverlayNotify(soloOver); }   // after the mirror's own notice
                else if (!WorldSpotUsable(frame.pos, &self->pos)) { if (!tour.On()) stopMirror("invalid target"); }
                else {
                    if (soloDown.On()) {
                        const auto her = bridge.ReadSoloClone();
                        soloDown.OwnLies(downed.IsDown());
                        soloDown.Shape(frame, *self, her.present ? std::optional<Vec3>(her.pos) : std::nullopt);
                    }
                    if (!link.On()) { bridge.peerPositionAt_ = GetTickCount64(); feedClone(frame, true); }
                    else if (now - linkSentAt >= sendEveryMs) { linkSentAt = now; frame.tick = tick; Writer w; Write(w, frame); link.Send(now, kLinkState, w.data()); }
                }
            }
        }
        if (link.On()) {   // what has made it across
            if (session.peerCount()) { link.Stop(); Log("simlink: off, a real partner is here"); }
            for (const auto& p : link.Take(now)) {
                Reader r(p.bytes.data(), p.bytes.size());
                if (p.kind == kLinkPose) { if (mirror.enabled && !soloDown.HerDown() && !downed.IsDown()) AnimCopyReceive(p.bytes); }
                else if (p.kind == kLinkDown) { DownWire w; if (Read(r, w)) { downHeard = w; downHeardAt = now; } }
                else if (PlayerState s; Read(r, s) && linkOrder.Accept(s.tick) && mirror.enabled) { bridge.peerPositionAt_ = now; feedClone(s, true); linkFed = true; }
            }
            if (now - linkSaidAt >= 10000) { linkSaidAt = now; if (std::exchange(linkFed, false)) Log("simlink: %s", link.Report().c_str()); else link.Report(); }
        }
        {   // Down or up (core/downed.h), in every round.
            const bool alone = soloDown.On() && mirror.enabled && !session.peerCount();
            const bool both = downedOn && session.connected() && session.peerCount() == 1;
            if (soloDown.On() && session.peerCount()) { soloDown.Stop(); Log("downed: solo test off, a real partner is here"); }
            const bool paused = bridge.IsPaused().value_or(false), scene = bridge.InCinematic();
            if (!self || scene || (!alone && !both)) downed.Reset();
            const auto her = bridge.ReadSoloClone();
            float away = her.present && self ? Distance(her.pos, self->pos) : 1e9f;
            if (both && self) if (const auto r = remote.find(isHost ? 1 : 0); r != remote.end()) away = std::min(away, Distance(r->second.pos, self->pos));   // her body lags behind where the partner is
            if (alone && self && !paused && !scene) {
                std::string log;
                if (const auto say = soloDown.Tick(now, downed.Wire(), her.present ? std::optional<Vec3>(her.pos) : std::nullopt, away, log); !say.empty()) OverlayNotify(say);
                if (!log.empty()) Log("downed: %s", log.c_str());
                if (!link.On()) { downHeard = soloDown.Wire(); downHeardAt = now; }
                else if (now - downSentAt >= 100) { downSentAt = now; Writer w; Write(w, soloDown.Wire()); link.Send(now, kLinkDown, w.data()); }
            }
            DownIn in; in.now = now; in.usable = self && !paused && !scene && (alone || both);
            in.health = bridge.OwnHealth();
            if (self) {   // a deep fall kills as always
                // By how fast it goes down, not by the state: the blow at the end of a fall comes in a state of its own (log 93a32ffb).
                if (now - downYAt >= 50) { if (now - downYAt < 500 && (downY - self->pos.y) * 1000.f / float(now - downYAt) > 3.f) downDropAt = now; downY = self->pos.y; downYAt = now; }
                if (now - downDropAt > 400 && self->state != tstate::Fall && self->state != tstate::Jump) downTop = self->pos.y; else downTop = std::max(downTop, self->pos.y);
                in.falling = self->pos.y < downTop - 3.f; in.dying = self->state == kStateDeath; in.bound = Bound(self->state);
                if (alone || both) { downTrace.Note(now, in.health, self->state, self->stance); if (in.dying && !downDied) downTrace.Mark(now); downDied = in.dying; }
            }
            if (downHeardAt && now - downHeardAt < 3000) in.partner = downHeard;
            in.partnerNear = alone ? her.present : FreshPeerPosition(now, bridge.peerPositionAt_.load());
            in.distance = away;
            in.held = bridge.GameWindowFocused() && (GetAsyncKeyState(reviveKey) & 0x8000);
            if (xinput) { XINPUT_STATE xs{}; if (xinput(0, &xs) == ERROR_SUCCESS && (xs.Gamepad.wButtons & XINPUT_GAMEPAD_Y)) in.held = true; }
            const auto o = downed.Tick(in);
            if (o.log.rfind("down #", 0) == 0) downTrace.Mark(now);
            if (const auto what = downTrace.Take(now); !what.empty()) Log("downtrace: health, state/stance, from 6 s before to 6 s after:%s", what.c_str());
            if (!o.log.empty()) Log("downed: %s (health %.0f, %.1f m apart)", o.log.c_str(), in.health, away > 1e8f ? -1.f : away);
            GameBridge::DownOrders d; d.guard = o.guard; d.down = o.down; d.helping = o.helping; d.reach = o.reach; d.standing = o.standing; d.die = o.die; d.health = o.health;
            const bool heard = in.partner.has_value() && in.usable;
            d.herGuard = heard; d.herDown = heard && downHeard.state == DownWire::Down && downHeard.epoch != downed.Wire().raised; d.herHelps = heard && downHeard.helping && downed.IsDown();
            d.herDead = heard && downHeard.state == DownWire::Dead; d.done = downed.Wire().progress / 100.f; d.herDone = heard ? downHeard.progress / 100.f : 0.f;
            if (alone && soloDown.TakeKnock()) { d.health = 1; Log("downed: solo: health put at 1, as a deadly blow would"); }
            static ULONGLONG ordered = 0;   // a second more after the end, so that it is all let go
            if (alone || both) ordered = now;
            if (ordered && now - ordered < 1000) bridge.OrderDown(d);
            if (both && now - downSentAt >= 100) { downSentAt = now; Writer w; Write(w, downed.Wire()); session.SendDown(w.data()); }
            const bool ui = !o.text.empty();
            if (ui) OverlaySetPrompt(o.text, o.progress); else if (downUi) OverlayClearPrompt();
            if (const bool fell = o.log.rfind("down #", 0) == 0; fell) OverlayCue(3); else if (o.log.rfind("picked up", 0) == 0 || o.log.rfind("pick up: done", 0) == 0) OverlayCue(1);
            downUi = ui;
        }
        bridge.TickHeldPackages(now);
        const bool peerFresh = FreshPeerPosition(GetTickCount64(), bridge.peerPositionAt_.load());
        if (rcIdentity && !dinaIsolation) {
            if (!peerFresh && (cloneStage == 1 || cloneStage == 7)) {
                Log("clone: stale peer position, cancelling spawn stage %d", cloneStage);
                cloneStage = 0;
                player0Since = 0;
            }
            const bool linked = isHost ? (mirror.enabled || session.peerCount() > 0) : session.connected();
            const auto pack = bridge.CurrentWorldPack();
            if (cloneStage != stageSeen) { stageSeen = cloneStage; stageAt = now; }
            if (!peerFresh) peerInAt = 0; else if (!peerInAt) peerInAt = now;
            // Her outfit files while the partner is still loading: 20 files that used to be asked for only once they
            // were in, with 20 s of waiting after them.
            if (!bridge.HasPlayer(0) || deferSetup) localSince = 0; else if (!localSince) localSince = now;
            if (cloneStart.fast && linked && cloneEnabled && cloneStage == 0 && localSince && now - localSince >= 5000 && !bridge.HasPlayer(1) &&
                !bridge.ClonePackagesHeld() && now - preloadAt >= 15000 && !pack.empty() && pack != "world-game-start" && now - bridge.levelChangeAt_.load() >= 5000 &&
                (!isHost || chapterPartner(pack) == CharacterId::Dina)) {
                preloadAt = now;
                Log("clone: outfit files asked for ahead of time");
                bridge.WantCloneLook(lookPackages(isHost ? "dina-player" : "ellie-seattle"));
                bridge.HoldClonePackages();
            }
            const bool hasLocal = bridge.HasPlayer(0);
            if (hasLocal != localPresent) {
                localPresent = hasLocal;
                Log("local lifecycle: present=%d stage=%d task='%s'", hasLocal, cloneStage, bridge.CurrentTask().c_str());
                if (!hasLocal) { player0Since = 0; bridge.CancelLookSwap(); }
            }
            slotSnapshot = bridge.ReadCloneSlot();
            const bool present = clonePresence.Update(slotSnapshot, now);
            bridge.SampleClone(now, slotSnapshot, present);
            const bool available = recovery.Available(slotSnapshot, now);
            if (available && !slotAvailable && !slotSnapshot.Empty())
                Log("clone: retired slot stable for 5 s, id %u process id %u", slotSnapshot.id, slotSnapshot.processId);
            slotAvailable = available;
            const bool sessionChanged = context.linked != (linked && cloneEnabled) || context.chapter != pack;
            const bool changed = context.Update(linked && cloneEnabled, pack, bridge.levelChangeAt_.load());
            if (changed) {
                dinaAttempted = false;
                player0Since = 0;
                if (sessionChanged && (cloneStage == 1 || cloneStage == 7)) cloneStage = 0;
            }
            const bool ready = (!isHost || bridge.peerPositionAt_.load()) && context.Supports(isHost, chapterPartner(pack) == CharacterId::Dina,
                isHost ? "dina-player" : "ellie-seattle") && cloneStart.MayMove(isHost, cloneStage, now - stageAt) && present && bridge.HasPlayer(0) &&
                (isHost ? bridge.CloneIsDina() : bridge.CloneIsEllie());
            if (present && !lastPresent) observedSince = now;
            // Keep sampling through the 30 s body check and after a disappearance.
            // Package loss is evidence only, never a reason to kill or replace a player.
            if (linked && cloneEnabled && (isHost ? cloneLook == "dina-player" : cloneStage == 3) &&
                !bridge.clonePkgs_.empty() && cloneStage != 7 && now >= nextPackageCheck) {
                bridge.QueueCloneLookCheck();
                nextPackageCheck = now + 1000;
            }
            const bool loaded = bridge.clonePackages_.Ready();
            if (changed || present != lastPresent || ready != lastReady || loaded != lastLoaded) {
                if (present != lastPresent) {
                    if (!present) Log("clone: player 1 absent after %llu ms observed", now - observedSince);
                    bridge.QueuePlayerTable();
                }
                lastLoaded = loaded;
                Log("clone lifecycle: chapter=%s linked=%d stage=%d present=%d held=%d packages=%d drive=%d",
                    pack.c_str(), linked, cloneStage, present, bridge.PlayerSlotHeld(1), int(loaded), ready);
                if (present) bridge.QueueCharacterInfo(1);
                if (ready && !lastReady && peerInAt) Log("clone: she follows %.1f s after the partner was in the game", (now - peerInAt) / 1000.f);
                lastPresent = present;
                lastReady = ready;
            }
            if (bridge.cloneDrive_ && !ready) { SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); }
            bridge.cloneDrive_ = ready;
            if (mirror.enabled) {
                if (ready) {
                    if (mirrorStatus != "Control activo") bridge.QueuePlayerShow(1);
                    reportMirror("Control activo");
                } else if (cloneStage == 3) reportMirror("Verificando cuerpo de Dina");
                else if (cloneStage == 2) reportMirror("Generando a Dina");
                else if (cloneStage == 7) reportMirror("Cargando paquetes de Dina");
                else if (dinaAttempted && !present) stopMirror("fallo de carga o generacion, revisa el log");
                else if (present) reportMirror("Esperando identidad de Dina");
                else if (!slotAvailable) reportMirror("Esperando ranura libre");
                else reportMirror("Esperando nivel estable");
            }
        }
        if (throwIdActive) {
            if (!isHost || session.peerCount() || mirror.enabled || bridge.CurrentTask() != throwIdTask)
                stopThrowId("context changed");
            else if (now - throwIdStarted >= 300000) stopThrowId("timeout");
            else ThrowIdDrain(false);
        }
        bridge.quickThrowSolo_ = isHost && mirror.enabled && !solo.On() && !tour.On() && !session.peerCount() && !dinaIsolation;
        // With the clone alone for now: a friend would have to be moved as well.
        bridge.swapOn_ = swapAsked && isHost && !session.peerCount() && !dinaIsolation && (mirror.enabled || mirror.deadline || tour.On() || solo.On());
        if (bridge.viewStuckNews_.exchange(false)) OverlayNotify(L"Parece que la camara quedo fija. Abri F8 y escribi: soltar");
        {   // With a friend the host asks and the other PC answers with its own while the poses come.
            const bool alone = copyAsked && isHost && !session.peerCount() && (mirror.enabled || mirror.deadline || tour.On() || solo.On());
            const bool both = session.connected() && session.peerCount() == 1 && (isHost ? copyAsked : poseIn && now - poseIn < 1500);
            if (static bool was = false; std::exchange(was, both) != both) Log("animcopy: with the other PC: %s", both ? "on" : "off");
            bridge.copyLoop_ = alone; bridge.copyOn_ = !dinaIsolation && (alone || both);
        }
        if (now - lastFiring >= 33) { lastFiring = now; bridge.PollFiring(); if (!dinaIsolation) bridge.TickCombat(); }   // also samples the camera yaw sent for her facing (was 100 ms)
        if (now - lastBag >= 33) { lastBag = now; bridge.TickBag(); }
        FaultWatchLog();
        if (!dinaIsolation) { bridge.TickPadMirror(); bridge.TickCloneDrive(); }
        else { bridge.cloneDrive_ = false; if (bridge.dinaMotion_.load()) bridge.TickDinaMotion(); }
        // Clone mode ([clone] Enabled): the other player is a real second player (player 1) on
        // this PC, wearing their look and driven by their stick and allowlisted buttons. The
        // story companion is hidden on the host except in cinematics (where the plot shows her);
        // the clone is hidden in cinematics instead. Respawned after a level load removes her.
        if (cloneEnabled && now - lastCloneCheck >= (rcIdentity ? 500u : 2000u)) {
            lastCloneCheck = now;
            bool linked = isHost ? (mirror.enabled || session.peerCount() > 0) : session.connected();
            auto pack = bridge.CurrentWorldPack();
            bool chapter = !pack.empty() && pack != "world-game-start";
            // Wait for our own player: spawning player 1 during a level load (player 0 not there
            // yet) put the clone in slot 1 first, and the game asserted when player 0 spawned
            // (crash 11:17). Our player must have existed for 5 s.
            if (bridge.HasPlayer(0)) { if (!player0Since) player0Since = now; } else player0Since = 0;
            bool settled = player0Since && now - player0Since > 5000;
            // A welcome at the title screen is not a loaded remote player.
            const bool peerLoaded = !rcIdentity || dinaIsolation || peerFresh;
            if (!deferSetup && linked && peerLoaded && chapter && settled && cloneStage == 0 && ((!dinaIsolation && !rcIdentity) || !dinaAttempted)) {
                // A partner that rejoins finds the clone still there (no respawn), so turn the
                // drive back on here too: without it the old NPC puppet took over story Dina (07:02).
                if (!rcIdentity && !dinaIsolation && !bridge.cloneDrive_) { bridge.cloneDrive_ = true; bridge.ReleasePuppet(); Log("clone mode: partner back, clone drive on"); }
                // Once per mod start (an older clone may wear the wrong look), and again whenever a
                // level load has removed her.
                if (!cloneSetUp || !bridge.HasPlayer(1)) {
                    cloneSetUp = true;
                    std::string look = bodyLook;   // partner: the host's look
                    if (isHost) {
                        const CharacterInfo* info = roster.character(partnerChar);
                        look = info ? info->LookFor(Lower(pack)) : std::string();
                    }
                    if (rcIdentity) {
                        const auto* info = roster.character(chapterPartner(pack));
                        look = isHost ? (info ? info->LookFor(Lower(pack)) : std::string()) : "ellie-seattle";
                        if (isHost && look != "dina-player") { Log("RC1: chapter companion '%s' has no validated native spawn; blocked", look.c_str()); }
                    } else look = directDina ? "dina-player" : "ellie-seattle";
                    cloneLook = look; cloneStage = 1; cloneAt = now;
                    // A mod reload finds the clone from the last instance still there: dress that one
                    // instead of spawning another. Every reload spawned a new player 1 and orphaned the
                    // old one, until a state-script pool ran out and the game crashed (08:37, null+0x10
                    // in SsManager::OnSpawnStateScript after a day of reloads).
                    if (bridge.HasPlayer(1)) {
                        cloneStage = 0;
                        const bool compatible = !rcIdentity || (isHost
                            ? chapterPartner(pack) == CharacterId::Dina && bridge.CloneIsDina()
                            : bridge.CloneIsEllie());
                        if (compatible) bridge.QueuePlayerShow(1);
                        Log("clone: occupied slot on reload, compatible=%d, preserving existing body", compatible);
                    }
                    bridge.cloneDrive_ = !rcIdentity && !dinaIsolation;
                    bridge.DropRemoteBody();
                    if (cloneStage == 1) Log("clone mode: requesting the other player as '%s'", look.c_str());
                }
                // Plot moments: a cinematic, or the story companion in a scripted anim or inside an
                // action pack (boost, door, squeeze; "trace dina" showed the level scripts polling
                // npc-is-in-scripted-anim? and npc-get-entered-ap-type on her). Then the story
                // companion does it herself and the clone steps aside; afterwards the clone takes
                // over from where she ended up.
                if (!dinaIsolation && !rcIdentity) {
                if (isHost && partnerChar != CharacterId::None) bridge.QueuePlotState(CharacterName(partnerChar));
                // npc-get-entered-ap-type gives 0 outside an action pack (sub_140636280), else the
                // type's name id. Cover is an action pack too; log every type seen so cover-like ones
                // can be told apart from traversal (boost, door, squeeze) and ignored.
                uint64_t apNow = bridge.plotAp_;
                if (apNow != lastApLogged || bridge.plotScripted_ != lastScriptedLogged) {
                    lastApLogged = apNow; lastScriptedLogged = bridge.plotScripted_;
                    Log("plot: companion scripted anim %d, action pack type %016llx", static_cast<int>(lastScriptedLogged), static_cast<unsigned long long>(apNow));
                }
                // Action packs (enum in the exe: Cover, Traversal, Cinematic, Turret, Perch, Vehicle,
                // Leap, Horse, Pullout, Entry, Positional, Search) are off as a trigger by default:
                // the query returns an id per pack instance rather than its type, so cover cannot be
                // told apart, and the companion's boosts and doors play as scripted anims anyway.
                // plotsim <s>: a test plot moment for that long (the swap without waiting for the story).
                bool plotMove = isHost && (now < plotSimUntil || bridge.plotScripted_ || (useActionPacks && apNow != 0 && !ignoredAps.count(apNow)));
                bool cine = bridge.InCinematic() || plotMove;
                if (cloneCineShown && !cine && isHost) bridge.QueuePlayerToBuddy(1);
                if (isHost && bridge.plotEndReady_.exchange(false)) {
                    TeleportTo t;
                    { std::lock_guard lk(bridge.cloneMu_); t.pos = bridge.plotEndPos_; t.yaw = bridge.plotEndYaw_; }
                    for (auto& [slot, st] : remote) session.SendTeleportTo(slot, t);
                    Log("clone mode: plot moment over, partner sent to the companion's spot %.1f %.1f %.1f", t.pos.x, t.pos.y, t.pos.z);
                }
                // Dialogue: the other player's character speaks from the clone (process user id
                // 'player-2', set at spawn; get-object-health on it read the clone's 100 against
                // the host's 83, 10:55). In cinematics the story characters speak for themselves.
                auto fnv64 = [](const std::string& t) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char ch : t) { h ^= ch; h *= 0x100000001b3ull; } return h; };
                if (bridge.HasPlayer(1) && (cine != cloneSpeechCine || !cloneSpeechSet)) {
                    cloneSpeechSet = true; cloneSpeechCine = cine;
                    std::vector<std::string> who;
                    if (isHost) { if (partnerChar != CharacterId::None) who.push_back(CharacterName(partnerChar)); }
                    else who = bridge.hostSpeakers_;
                    for (const auto& w : who) SetSpeakerMap(fnv64(w), fnv64(cine ? w : std::string("player-2")));
                    Log("clone mode: %zu speaker(s) now play from %s", who.size(), cine ? "themselves (cinematic)" : "the clone");
                }
                if (cine != cloneCineShown) {
                    cloneCineShown = cine;
                    bridge.QueuePlayerShow(1, !cine);
                    if (isHost) bridge.QueueCompanionHidden(!cine && bridge.HasPlayer(1), true);
                    Log("clone mode: %s", cine ? (plotMove ? "companion plot move (scripted anim or action pack), story companion shown, clone hidden" : "cinematic, story companion shown, clone hidden") : "gameplay, clone shown, story companion hidden");
                } else if (isHost && !cine && bridge.HasPlayer(1)) bridge.QueueCompanionHidden(true, true);
                }
            }
            if (!linked && bridge.cloneDrive_) { bridge.cloneDrive_ = false; SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); }
        }
        // clone <look>: want the look's packages, spawn player 1 as Ellie (always loaded), teleport
        // her beside us, apply Ellie's look (builds the body), then the wanted look once its
        // packages are in (the request waits on them by itself), then show her meshes.
        // The look's packages load slowly or not at all while the game is in the background:
        // keep checking and dress her once they are in.
        // P2.3: never automatically request a cross-character redress.
        if (redressAt && now >= redressAt) { redressAt = 0; bridge.QueuePlayerShow(1); scheduleShows(now); }
        if (bodyPollUntil && now >= bodyPollAt) {
            bodyPollAt = now + 500;
            int t = bridge.meshTotal_.load(), v = bridge.meshVisible_.load();
            if (t == bodyLastT && v == bodyLastV && t >= 0) { if (!bodyStableSince) bodyStableSince = now; }
            else { bodyStableSince = 0; bodyLastT = t; bodyLastV = v; }
            if ((bodyStableSince && now - bodyStableSince >= 2000) || now >= bodyPollUntil) {
                Log("clonebody: settled at %d meshes, %d visible%s", t, v, now >= bodyPollUntil ? " (15 s limit)" : "");
                bodyPollUntil = 0;
            } else bridge.QueueCloneMeshPoll();
        }
        if (bridge.cloneRespawnReq_.exchange(false) && !dinaIsolation) {
            if (rcIdentity) {
                // Re-enter normal chapter selection after teardown, never reuse the old look.
                cloneStage = 0;
                dinaAttempted = false;
                player0Since = 0;
            } else { cloneStage = 1; cloneAt = now + 1500; }
        }
        if (rcIdentity && !dinaIsolation && (cloneStage == 1 || cloneStage == 7) &&
            (!context.Supports(isHost, chapterPartner(context.chapter) == CharacterId::Dina, cloneLook) ||
             !bridge.HasPlayer(0) || bridge.HasPlayer(1))) {
            Log("clone: cancelled incompatible or unavailable spawn '%s'", cloneLook.c_str());
            dinaAttempted = context.linked && bridge.HasPlayer(0) && !bridge.HasPlayer(1) &&
                isHost && chapterPartner(context.chapter) != CharacterId::Dina;
            cloneStage = 0;
        }
        // She vanished during the 30 s body check: start over now instead of after it.
        if (cloneStage == 3 && rcIdentity && !dinaIsolation && !bridge.HasPlayer(1) && !clonePresence.live.Live()) cloneAt = now;
        if (cloneStage && now >= cloneAt) {
            // A removed clone's handle stays in player 1's table entry, also after a level load (PC B 10:11, the
            // spawn then works). Spawning 0.5 s after a kill, while she was still being torn down, faulted and
            // froze PC A (08:04:57). So wait 5 s from first seeing the held entry.
            static ULONGLONG heldSince = 0;
            static bool spawnDeferred = false;
            ULONGLONG sinceLevel = bridge.levelChangeAt_ ? now - bridge.levelChangeAt_ : ~0ull;
            ULONGLONG sinceTask = bridge.taskChangeAt_ ? now - bridge.taskChangeAt_ : ~0ull;
            const ULONGLONG sinceOurs = bridge.ourLevelsAt_ ? now - bridge.ourLevelsAt_ : ~0ull;
            const SpawnQuiet quiet{cloneStart.fast ? sinceLevel : std::min(sinceLevel, sinceOurs), sinceTask, sinceOurs};
            // Our own change of clothes first (partner's PC): it used to be over long before the 20 s were.
            const bool dressing = bridge.LookSwapActive() || (!pendingLook.empty() && localSince && now - localSince < 20000);
            const bool busy = cloneStage == 1 && (!quiet.Ok(cloneSpawnQuietMs, cloneSpawnWaitTask) || dressing || bridge.cloneApart_.load());
            if (busy) {
                if (!spawnDeferred) { spawnDeferred = true; Log("clone: spawn deferred (%s)", bridge.cloneApart_.load() ? "the partner is in another section" : dressing ? "our own player is changing clothes" : "a level load or task change is less than the quiet time ago"); }
                cloneAt = now + 500;
            } else if (cloneStage == 1 && spawnDeferred) { spawnDeferred = false; Log("clone: level quiet for %llu ms and same section, spawning", sinceLevel == ~0ull ? 0ull : static_cast<unsigned long long>(sinceLevel)); }
            bool held = !busy && cloneStage == 1 && bridge.PlayerSlotHeld(1);
            if (!held) heldSince = 0; else if (!heldSince) heldSince = now;
            const bool strict = rcIdentity && !dinaIsolation;
            const auto expected = strict ? std::optional<CloneSlot>(slotSnapshot) : std::nullopt;
            if (busy) {}
            else if (held && dinaIsolation) { cloneStage = 0; dinaAttempted = true; Log("P2.9: occupied slot; isolation stopped"); }
            else if (strict && cloneStage == 1 && !slotAvailable) { cloneAt = now + 1000; }
            else if (held && !strict && now - heldSince < 5000) {
                Log("clone: player 1's slot still holds a removed clone; spawning in %llu s", (5000 - (now - heldSince)) / 1000 + 1);
                cloneAt = now + 1000;
            }
            else if (cloneStage == 1) {
                if (rcIdentity && (cloneLook != "dina-player" && (isHost || cloneLook != "ellie-seattle"))) {
                    cloneStage = 0; dinaAttempted = true; // fail closed; no cross-character spawn
                } else {
                bridge.WantCloneLook(lookPackages(cloneLook));
                if (directDina && cloneLook == "dina-player") {
                    bridge.HoldClonePackages();
                    cloneStage = 7; cloneWaitStart = now; cloneAt = now + 200; bridge.QueueCloneLookCheck();
                    Log("P2.3: waiting for Dina player packages before direct spawn");
                } else { bridge.HoldClonePackages(); bridge.QueueSpawnPlayer(1, "ellie-seattle", false, expected); cloneStage = 2; spawnAskedAt = now; spawnDoneAt = 0; cloneAt = now + 30; }   // teleport at once: at the world origin she can fall out of the map
                }
            }
            else if (cloneStage == 7) {
                if (bridge.clonePackages_.Ready() && quiet.Ok(cloneSpawnQuietMs, cloneSpawnWaitTask) && !bridge.cloneApart_.load() && bridge.HasPlayer(0) && !bridge.HasPlayer(1) && (strict ? slotAvailable : !bridge.PlayerSlotHeld(1))) {
                    Log("P2.3: Dina packages report loaded; requesting direct spawn");
                    if (dinaIsolation) { dinaAttempted = true; dinaStarted = now; dinaSeen = false; dinaReport = 0; Log("P2.9: single isolated spawn; drive and combat disabled"); }
                    bridge.WatchCloneSpawn();
                    bridge.QueueSpawnPlayer(1, "dina-player", true, expected); cloneStage = 2; spawnAskedAt = now; spawnDoneAt = 0; cloneAt = now + 30;
                } else if (now - cloneWaitStart > 90000) {
                    Log("direct spawn prerequisites timed out");
                    if (rcIdentity || dinaIsolation) { dinaAttempted = true; cloneStage = 0; Log("RC1: preload timeout; no fallback"); }
                    else { cloneLook = "ellie-seattle"; cloneStage = 1; cloneAt = now + 500; }
                } else { bridge.QueueCloneLookCheck(); cloneAt = now + 300; }
            }
            else if (cloneStage == 2) {
                // The spawn runs on the game's side and arming the watch before it takes ~100 ms: looking for her before
                // it answered gave her up while she was being born, and nobody placed her (2026-12-22 22:58:55).
                if (bridge.spawnPending_) spawnDoneAt = 0; else if (!spawnDoneAt) spawnDoneAt = now;
                const bool pair = bridge.HasPlayer(0) && (bridge.HasPlayer(1) || clonePresence.live.Live());
                if (!pair && now - spawnAskedAt < 10000 && (!spawnDoneAt || now - spawnDoneAt < 1000)) { cloneAt = now + 30; continue; }
                if (strict && (!bridge.HasPlayer(0) || (!bridge.HasPlayer(1) && !clonePresence.live.Live()))) {
                    Log("clone: no live player pair after spawn, skipping placement and appearance checks");
                    bridge.QueuePlayerTable();
                    cloneStage = 0;
                    dinaAttempted = true;
                    player0Since = 0;
                    continue;
                }
                bridge.QueuePlayerBeside(1, 2.f);
                if (cloneLook == "dina-player") { bridge.QueueCloneLookCheck(); bridge.QueueCharacterInfo(1); }
                cloneStage = dinaIsolation ? 0 : 3; cloneAt = now + (!isHost && cloneStart.fast ? 2000 : 30000); stageSeen = cloneStage; stageAt = now;
            }
            else if (cloneStage == 3) {
                if (!bridge.HasPlayer(1) && !clonePresence.live.Live()) { cloneStage = 0; Log("P2.3: clone missing before body check"); }
                else if (diagnosticSpawnLookOnly) {
                    bridge.QueueCloneBody(1); cloneStage = 0;
                    Log("P2.3: diagnostic spawn complete; no appearance swap requested");
                } else if (cloneLook == "dina-player") {
                    Log("P2.3: post-spawn Dina package check: %s", bridge.clonePackages_.Ready() ? "loaded" : "not all loaded");
                    bridge.QueueCharacterInfo(0); bridge.QueueCharacterInfo(1);
                    if (!rcIdentity && bridge.CloneUsesEllieSkeleton()) {
                        Log("P2.3: observed Ellie checkpoint fingerprint matches; preparing recovery");
                        bridge.WantCloneLook(lookPackages("ellie-seattle"));
                        cloneStage = 8; cloneWaitStart = now; cloneAt = now + 1000;
                    } else {
                        cloneStage = 0;
                        Log("P2.3: Ellie checkpoint fingerprint not verified; no appearance swap requested");
                    }
                } else if (bridge.cloneApart_.load() || sinceLevel < cloneSpawnQuietMs) { cloneAt = now + 1000; }
                else if (!cloneStart.Dress(now - stageAt, bridge.clonePackages_.Ready())) { bridge.QueueCloneLookCheck(); cloneAt = now + 300; }
                else {
                    Log("P2.3: rebuilding Ellie after %.1f s (her files %s)", (now - stageAt) / 1000.f, bridge.clonePackages_.Ready() ? "loaded" : "not all loaded");
                    bridge.QueueCloneBody(1); bridge.QueuePlayerLook(1, "ellie-seattle"); cloneStage = 4; cloneAt = now + cloneStart.CheckMs(); stageSeen = 4; stageAt = now;
                }
            }
            else if (cloneStage == 8) {
                if ((!bridge.HasPlayer(1) && !clonePresence.live.Live()) || now - cloneWaitStart > 90000) {
                    cloneStage = 0; Log("P2.3: Ellie recovery cancelled (missing clone or timeout)");
                } else if (bridge.clonePackages_.Ready() && !bridge.cloneApart_.load() && sinceLevel >= cloneSpawnQuietMs && (!cloneSpawnWaitTask || sinceTask >= cloneSpawnQuietMs)) {
                    if (bridge.CloneUsesEllieSkeleton()) {
                        cloneLook = "ellie-seattle";
                        bridge.QueueEllieRecovery();
                        cloneStage = 4; cloneAt = now + 15000;
                        Log("P2.3: guarded Ellie recovery queued");
                    } else { cloneStage = 0; Log("P2.3: skeleton changed; recovery cancelled"); }
                } else { bridge.QueueCloneLookCheck(); cloneAt = now + 1000; }
            }
            else if (cloneStage == 4) {
                if (bridge.HasPlayer(1)) { bridge.QueuePlayerShow(1, !bridge.cloneApart_.load()); bridge.QueueCloneBody(1); if (!isHost && cloneStart.fast && !bridge.cloneApart_.load()) scheduleShows(now); }   // parts that arrive later are shown too
                cloneStage = 0; Log("P2.3: Ellie rebuild check requested");
            }
            else { cloneStage = 0; }

        }
        if (dinaIsolation && dinaStarted) {
            const bool present = bridge.HasPlayer(1);
            const bool linked = isHost ? session.peerCount() > 0 : session.connected();
            if (present && !dinaSeen) { dinaSeen = true; Log("P2.11: entity observed"); }
            if (!linked || (!present && dinaSeen) || (!dinaSeen && now - dinaStarted >= 10000)) {
                bridge.dinaMotion_ = false; SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0);
                Log("P2.11: stopped at %llu ms; present %d held %d linked %d", static_cast<unsigned long long>(now - dinaStarted), int(present), int(bridge.PlayerSlotHeld(1)), int(linked));
                bridge.QueuePlayerTable(); dinaStarted = 0; cloneStage = 0;
            } else {
                if (!dinaBaseline && present && now - dinaStarted >= 60000) {
                    dinaBaseline = true; Log("P2.11: baseline complete; dinamove on available");
                    bridge.QueueCharacterInfo(1); bridge.QueuePlayerTable();
                }
                if (bridge.dinaMotion_.load() && (!bridge.clonePackages_.Ready() || bridge.cloneApart_.load())) {
                    bridge.dinaMotion_ = false; SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); Log("P2.11: motion stopped (packages or section)");
                }
                if (now - dinaReport >= 1000) {
                    dinaReport = now; bridge.QueueCloneLookCheck();
                    Log("P2.11: elapsed %llu ms present %d held %d packages %d motion %d", static_cast<unsigned long long>(now - dinaStarted), int(present), int(bridge.PlayerSlotHeld(1)), int(bridge.clonePackages_.Ready()), int(bridge.dinaMotion_.load()));
                }
            }
        }
        if (!isHost && mySlot && now - lastPackCheck >= 2000) {
            lastPackCheck = now;
            auto pack = bridge.CurrentWorldPack();
            if (!inChapter(pack) && !setupPack.empty()) {
                setupPack.clear();
                pendingLook.clear();
                selfRedressAt = 0;
            }
            if (inChapter(pack) && pack != setupPack) { setupPartner(pack); selfRedressAt = 0; }
            else if (selfRedressAt && now >= selfRedressAt && inChapter(pack)) { selfRedressAt = 0; setupPartner(pack, true); }
        }
        // Partner: take the host's coop.dll from its file drop (tools/share.py, port 8765) when it
        // differs; the loader then hot-reloads it. Saves copying every build to PC B by hand.
        if (!isHost && autoUpdate && !updateHost.empty() && now - lastUpdateCheck >= 15000) {   // also while not connected: a protocol change must not strand the partner
            // Synchronous on this (mod) thread: a LAN fetch of ~0.7 MB is quick, and a detached
            // thread could outlive this DLL once the reload unloads it.
            lastUpdateCheck = now;
            // A unique query each time: the cached first download (an old build) kept coming back
            // and replaced newer copies on PC B (2026-10-18). share.py ignores the query.
            std::wstring url = L"http://" + Wide(updateHost) + L":8765/coop.dll?t=" + std::to_wstring(GetTickCount64());
            std::wstring tmp = dir + L"tlou2-coop\\coop.download.dll", cur = dir + L"tlou2-coop\\coop.dll";
            DeleteUrlCacheEntryW(url.c_str());
            // No file server on the host (the usual case): skip at once. URLDownloadToFileW has no timeout and
            // blocked this thread ~21 s per try, so the host timed the partner out every 10 s (2026-12-12).
            const bool serverUp = TcpPortOpen(updateHost, 8765, 800);
            if (serverUp && URLDownloadToFileW(nullptr, url.c_str(), tmp.c_str(), 0, nullptr) == S_OK) {
                auto slurp = [](const std::wstring& f) { std::string b; if (FILE* h = _wfopen(f.c_str(), L"rb")) { char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof(buf), h)) > 0) b.append(buf, n); fclose(h); } return b; };
                std::string a = slurp(tmp), b = slurp(cur);
                // Written, not copied: CopyFile kept the download's timestamp and the loader, which
                // reloads on a timestamp change, never noticed (PC B, 2026-10-18 07:09).
                if (a.size() > 100000 && a != b) {
                    bool ok = false;
                    if (FILE* h = _wfopen(cur.c_str(), L"wb")) { ok = fwrite(a.data(), 1, a.size(), h) == a.size(); fclose(h); }
                    Log("autoupdate: new coop.dll from the host (%zu bytes): %s", a.size(), ok ? "written, reloading" : "write FAILED");
                }
                DeleteFileW(tmp.c_str());
            }
        }
        // Partner: send this log to the host (tlou2-coop.partner.log there).
        if (!isHost && session.connected() && now - lastLogSend >= 500) {
            lastLogSend = now;
            std::string batch;
            for (auto& ln : LogTakeLines()) {
                if (batch.size() + ln.size() > 900) { session.SendLogText(batch); batch.clear(); }
                batch += ln.substr(0, 250);
            }
            if (!batch.empty()) session.SendLogText(batch);
        }
        if (now - lastStance >= 200) {
            lastStance = now; bridge.PollStance(); bridge.PollLookSwap();
            if (!deferSetup && !pendingLook.empty() && session.connected() && setupPack == bridge.CurrentWorldPack() &&
                PartnerLookReady(bridge.HasPlayer(0), now, bridge.levelChangeAt_.load(), bridge.taskChangeAt_.load())) {
                Log("autolook: player ready after load, requesting '%s'", pendingLook.c_str());
                bridge.StartLookSwap(pendingLook, lookPackages(pendingLook));
                pendingLook.clear();
            }
            if (pendingCompanionOff && !rcIdentity) {
                pendingCompanionOff = false;
                companionOff = true;
                std::wstring mk = dir + L"tlou2-coop\\companion.off";
                if (HANDLE fh = CreateFileW(mk.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); fh != INVALID_HANDLE_VALUE) CloseHandle(fh);
                bridge.QueueCompanionHidden(true);
                // The hidden companion's lines play from the partner's own player instead
                // (dialog facts hook, sub_1403172A0). Her process name is the character name.
                auto fnv = [](const std::string& s) { uint64_t h = 0xcbf29ce484222325ull; for (unsigned char ch : s) { h ^= ch; h *= 0x100000001b3ull; } return h; };
                std::string who = CharacterName(myCharacter);
                SetSpeakerMap(fnv(who), fnv("player"));
                Log("autolook: '%s' dialogue now plays from the player", who.c_str());
            }
            if (!rcIdentity && !dinaIsolation && companionOff && now - companionAt > 2000) { companionAt = now; bridge.QueueCompanionHidden(true); }
            if (!keepLoad.empty()) {
                bool logIt = now - keepLoadLog > 3000;
                if (logIt) keepLoadLog = now;
                bridge.QueueLoadPackage(keepLoad, true, logIt);
            }
        }
        if (selfPuppet && self) {
            bridge.DrivePuppet(0, *self, true);
            // The game re-shows weapons when they are drawn or swapped; re-hide each second.
            if (now - lastHide >= 1000) { lastHide = now; bridge.QueuePlayerVisible(false, true); }
        }

        if (now - lastLevelPoll >= 500) { lastLevelPoll = now; bridge.PollLevels(); bridge.PollTasks(); bridge.PollCinematic(); }
        if (now - lastGesturePoll >= (bridge.gestureLog_ ? 50u : 100u)) { lastGesturePoll = now; bridge.PollGestures(); }   // own gesture for the state, clone sync, gesturelog

        if (faceWatchUntil && now >= faceWatchUntil) {
            faceWatchUntil = 0;
            for (const auto& l : HwWatchReport()) Log("facewatch: %s", l.c_str());
            Log("facewatch: done;%s", FacePtrs().c_str());   // the controllers, to name the rdi values
        }
        if (self && now - lastPosLog >= 5000) {
            lastPosLog = now;
            Log("player pos %.2f %.2f %.2f yaw %.2f", self->pos.x, self->pos.y, self->pos.z, self->yaw);
        }

        if (bridge.needsDiscovery() && now - lastDiscover >= 1000) {
            lastDiscover = now;
            uintptr_t obj = bridge.PlayerObject();
            if (obj != lastPlayerObj) { Log("player object: %p", reinterpret_cast<void*>(obj)); lastPlayerObj = obj; }
            bridge.DiscoverTick();
        }

        // Peer clock (clocksync.h): logged every 30 s so the two PCs' logs can be lined up (10-20: PC B ran 6.45 s behind).
        if (now - lastClockLog >= 30000) {
            lastClockLog = now;
            for (uint8_t sl = 0; sl < 4; ++sl) { int64_t off; uint32_t oneWay; if (session.peerClock(sl, off, oneWay)) Log("net: peer %u clock %+lld ms vs ours (their log time - %lld ms = ours), one-way %u ms", sl, static_cast<long long>(off), static_cast<long long>(off), oneWay); }
        }
        if (now - lastStatus >= 500) {
            lastStatus = now;
            std::wstring s = L"Co-op ";
            if (isHost) s += L"host - " + std::to_wstring(session.peerCount()) + L" partner(s)";
            else if (session.connected()) s += L"client - ping " + std::to_wstring(session.rttMs(0)) + L" ms";
            else s += L"connecting...";
            if (mirror.enabled || mirror.deadline) s += tour.On() ? L" - Prueba larga: " + std::to_wstring(tour.Played() / 60000) + L" de 10 min" : solo.On() && solo.Current() >= 0 ? Wide(std::string(" - Prueba: ") + SoloPartner::About(solo.Current()).title) : Wide(" - Espejo: " + mirrorStatus);
            if (!bridge.features().localPlayer) s += L" - game link not mapped";
            OverlaySetStatus(s);
        }
        Sleep(16);
    }
    session.Stop();
    HwWatchStop();
    if (!selfPuppet) bridge.ReleasePuppet();   // a reload keeps her; the new instance retakes her
    for (int i = 0; i < 20; ++i) Sleep(50);   // let the release run in a script call
    stopFlight("shutdown");
    if (probeActive) { ThrowIdDrain(true); probeActive=false; }
    stopThrowId("shutdown");
    bridge.Shutdown();
    InputInjectRemove();
    MainThreadShutdown();
    OverlayStop();
    Log("TLOU2 Co-op stopped");
    LogClose();
}

} // namespace

extern "C" __declspec(dllexport) void CoopStart(int reloaded) {
    if (g_run) return;
    g_reloaded = reloaded != 0;
    g_run = true;
    g_thread = new std::thread(CoopMain);
}

// Called by the loader (never under the loader lock): stops and joins everything.
extern "C" __declspec(dllexport) void CoopStop() {
    if (!g_run) return;
    g_run = false;
    if (g_thread && g_thread->joinable()) g_thread->join();
    delete g_thread;
    g_thread = nullptr;
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        g_self = mod;
    } else if (reason == DLL_PROCESS_DETACH) {
        g_run = false;
        if (g_thread && g_thread->joinable()) g_thread->detach();   // process exit: never join here
    }
    return TRUE;
}
