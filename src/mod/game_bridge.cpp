#include "mod/game_bridge.h"
#include "core/clonedrive.h"
#include "core/yawwrap.h"
#include "mod/log.h"
#include "mod/overlay.h"
#include "mod/main_thread.h"
#include "mod/fiber_hook.h"
#include "mod/sigscan.h"
#include "mod/build_map_687DF976.h"
#include "mod/anim_copy.h"
#include "core/downed.h"
#include "mod/glass.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace coop {

static GameBridge* g_updateBridge = nullptr;   // whose clone OnAfterUpdate moves
static uint64_t FrameMs() { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
namespace {
struct Quat { float x, y, z, w; };
float YawFromQuat(const Quat& q) { return std::atan2(2.f * (q.w * q.y + q.x * q.z), 1.f - 2.f * (q.x * q.x + q.y * q.y)); }

struct EventArg { uint64_t value; uint32_t pad; uint32_t type; };
struct ProcessHandle { uint64_t ptr; uint32_t id; uint32_t pad; };
constexpr uint32_t kArgBoundFrame = 18;
using BindingDefaultFn = void*(__fastcall*)(void* out);
using BoundFrameCtorFn = void*(__fastcall*)(void* out, const void* locator, const void* binding);
using EventSendFn = void*(__fastcall*)(void* result, const void* sender, uint64_t eventId, const ProcessHandle* to,
                                       const EventArg*, const EventArg*, const EventArg*, const EventArg*);

// Where the last caught fault happened, for the log.
DWORD g_faultCode = 0;
uintptr_t g_faultAddr = 0;
uintptr_t g_faultRead = 0;
int g_faultStage = 0;

int RecordFault(EXCEPTION_POINTERS* ep) {
    g_faultCode = ep->ExceptionRecord->ExceptionCode;
    g_faultAddr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    g_faultRead = ep->ExceptionRecord->NumberParameters >= 2 ? ep->ExceptionRecord->ExceptionInformation[1] : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}

// Plain C body so __try works; any fault is caught instead of crashing the game.
bool CallTeleport(uintptr_t player, uintptr_t fnSend, uintptr_t fnBind, uintptr_t fnBf, uint64_t sid,
                  const float* locator) {
    g_faultStage = 0;
    __try {
        alignas(16) uint8_t binding[64] = {};
        alignas(16) uint8_t boundFrame[128] = {};
        alignas(16) uint8_t result[64] = {};
        alignas(16) uint8_t sender[16] = {};
        g_faultStage = 1;
        reinterpret_cast<BindingDefaultFn>(fnBind)(binding);
        g_faultStage = 2;
        reinterpret_cast<BoundFrameCtorFn>(fnBf)(boundFrame, locator, binding);
        g_faultStage = 3;
        EventArg args[4] = {};
        args[0].value = reinterpret_cast<uint64_t>(boundFrame);
        args[0].type = kArgBoundFrame;
        ProcessHandle to{};
        to.ptr = *reinterpret_cast<uint64_t*>(player + 0x80);
        to.id = *reinterpret_cast<uint32_t*>(player + 0x94);
        g_faultStage = 4;
        reinterpret_cast<EventSendFn>(fnSend)(result, sender, sid, &to, &args[0], &args[1], &args[2], &args[3]);
        return true;
    } __except (RecordFault(GetExceptionInformation())) {
        return false;
    }
}
} // namespace

uintptr_t GameBridge::resolveFunction(const Ini& ini, const char* key) {
    auto pat = ini.get("engine", key);
    if (pat.empty()) { Log("bridge: [engine] %s not mapped", key); return 0; }
    static const ModuleRange mod = MainModule();
    auto hit = FindPattern(mod, pat);
    if (!hit) { Log("bridge: [engine] %s pattern not found (game updated?)", key); return 0; }
    Log("bridge: [engine] %s at +0x%llx", key, static_cast<unsigned long long>(*hit - mod.base));
    return *hit;
}

namespace { void ReleaseClonePackages(); }
void RemoveCloneForLoad(unsigned mode);   // load request hook callback (defined below)

bool GameBridge::engineTeleport(uintptr_t player, const Vec3& pos, float yaw, uint64_t eventId) {
    alignas(16) float locator[8] = {pos.x, pos.y, pos.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
    if (CallTeleport(player, fnEventSend_, fnBindingDefault_, fnBoundFrameCtor_, eventId ? eventId : teleportEvent_, locator)) return true;
    static const ModuleRange mod = MainModule();
    HMODULE m = nullptr; wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(g_faultAddr), &m)) GetModuleFileNameW(m, name, MAX_PATH);
    const wchar_t* base = wcsrchr(name, L'\\');
    Log("teleport fault: stage %d, code 0x%08lX at %p (%ls+0x%llx), data address %p, thread %lu",
        g_faultStage, g_faultCode, reinterpret_cast<void*>(g_faultAddr), base ? base + 1 : name,
        static_cast<unsigned long long>(g_faultAddr - reinterpret_cast<uintptr_t>(m)), reinterpret_cast<void*>(g_faultRead),
        GetCurrentThreadId());
    return false;
}

namespace { uintptr_t BuildRva(uint32_t rva); uint64_t Fnv1a(const std::string& s); int SafeNative(uintptr_t f, int argc, uint64_t* argv, uint64_t* ret); std::string ProcessName(uintptr_t proc); }
namespace { bool CallNpcTeleport(uintptr_t npc, uint32_t slot, uintptr_t fnBind, uintptr_t fnBf, const float* locator); }
namespace { bool g_buildMap = true; }   // [engine] build_map: translate the fixed rvas with src/mod/build_map_*.h

// Section layout in offsets.ini:
//   pattern     = IDA byte pattern that hits an instruction referencing a global
//   disp_offset = where the rip-relative disp32 sits inside that instruction
//   instr_len   = instruction length
//   hops        = comma list of offsets to dereference after the global
bool GameBridge::resolveChain(const Ini& ini, const char* section, Chain& out) {
    auto pat = ini.get(section, "pattern");
    if (pat.empty()) { Log("bridge: [%s] not mapped yet", section); return false; }
    static const ModuleRange mod = MainModule();
    auto hit = FindPattern(mod, pat);
    if (!hit) { Log("bridge: [%s] pattern not found (game updated?)", section); return false; }
    out.root = ResolveRip(*hit, ini.getInt(section, "disp_offset", 3), ini.getInt(section, "instr_len", 7));
    out.hops.clear();
    for (auto& h : SplitList(ini.get(section, "hops")))
        out.hops.push_back(static_cast<uint32_t>(std::stoul(h, nullptr, 0)));
    Log("bridge: [%s] root=%p (+0x%llx)", section, reinterpret_cast<void*>(out.root),
        static_cast<unsigned long long>(out.root - mod.base));
    return true;
}

uintptr_t GameBridge::follow(const Chain& c) const {
    if (!c.root) return 0;
    auto p = Read<uintptr_t>(c.root);
    if (!p || !*p) return 0;
    uintptr_t cur = *p;
    for (auto h : c.hops) {
        auto n = Read<uintptr_t>(cur + h);
        if (!n || !*n) return 0;
        cur = *n;
    }
    return cur;
}

bool GameBridge::Init(const Ini& ini) {
    // Script natives of another exe build are only used when this is on (default off: the log of a dry run
    // shows first which fixed rvas would resolve). See RelocatedNative in sigscan.cpp.
    SetNativeReloc(ini.getBool("engine", "native_reloc", false));
    g_buildMap = ini.getBool("engine", "build_map", true);
    f_ = {};
    if (resolveChain(ini, "player", player_)) {
        offPos_ = ini.getInt("player", "pos", 0);
        offVel_ = ini.getInt("player", "vel", 0);
        offYaw_ = ini.getInt("player", "yaw", 0);
        offRot_ = ini.getInt("player", "rot", 0);
        offHealth_ = ini.getInt("player", "health", 0);
        f_.localPlayer = offPos_ != 0;
        f_.teleport = f_.localPlayer && ini.getBool("player", "pos_writable", false);
    }
    discoverForced_ = ini.getBool("player", "discover", false);
    {
        static const ModuleRange mod = MainModule();
        auto name = ini.get("engine", "get_any_buddy_fn");
        auto f = name.empty() ? std::nullopt : FindFunctionByString(mod, name);
        fnGetAnyBuddy_ = f ? *f : 0;
        Log("bridge: [engine] GetAnyBuddy %s", f ? "found" : "not found");
        if (f) Log("bridge: [engine] GetAnyBuddy at +0x%llx", static_cast<unsigned long long>(*f - mod.base));
    }
    fnEventSend_ = resolveFunction(ini, "event_send");
    fnBindingDefault_ = resolveFunction(ini, "binding_default");
    fnBoundFrameCtor_ = resolveFunction(ini, "boundframe_ctor");
    teleportEvent_ = std::stoull(ini.get("engine", "teleport_event", "0"), nullptr, 0);
    npcTeleportEvent_ = std::stoull(ini.get("engine", "npc_teleport_event", "0"), nullptr, 0);
    npcTeleportSlot_ = static_cast<uint32_t>(ini.getInt("engine", "npc_teleport_vslot", 0));
    puppetMaxDistance_ = ini.getFloat("engine", "puppet_max_distance", 40.f);
    puppetTeleportDistance_ = ini.getFloat("engine", "puppet_teleport_distance", 15.f);
    engineTeleport_ = player_.root && fnEventSend_ && fnBindingDefault_ && fnBoundFrameCtor_ && teleportEvent_;
    if (engineTeleport_) {
        f_.teleport = true;
        // Engine calls need a game fiber; run them from inside GetPlayer().
        if (ini.getBool("engine", "fiber_hook", true)) FiberHookInstall(resolveFunction(ini, "get_player"), player_.root);
        static const ModuleRange modr = MainModule();
        if (auto tu = FindFunctionByString(modr, ini.get("engine", "task_update_fn", "bool __cdecl GameTaskGraphMgr::Update(void)")))
            PhaseHookInstall(*tu);
        if (ini.getBool("engine", "script_hook", true)) {
            uintptr_t invoke = BuildRva(0x160F950);
            if (!invoke && NativeRelocOn()) invoke = FindNativeInvoke();   // another exe build: via the natives' vtable
            ScriptHookInstall(invoke, BuildRva(0x1D91F80));
        }
        if (ini.getBool("engine", "bump_hook", true)) BumpHookInstall(BuildRva(0xB3C330));
        if (ini.getBool("engine", "dialog_hook", true)) DialogHookInstall(BuildRva(0x316C50));
        if (ini.getBool("engine", "dialog_facts_hook", true))
            DialogFactsHookInstall(BuildRva(0x3172A0), BuildRva(0x12432F0), BuildRva(0x1243A50), BuildRva(0x2B049E0), BuildRva(0x313FB0));
        if (ini.getBool("engine", "vox_hook", true)) VoxRequestHookInstall(BuildRva(0x331A80));
        if (ini.getBool("engine", "checkpoint_hooks", true)) { CheckpointHooksInstall(BuildRva(0x1200770), BuildRva(0x105F4E0)); RestartEncounterHookInstall(BuildRva(0x105F8F0)); }
        if (ini.getBool("engine", "demeanor_hooks", true)) DemeanorHooksInstall(BuildRva(0x1D4A120), BuildRva(0x1D51060));
        // Second-player safety, installed at start: a reload with player 1 alive left the camera
        // assist running for it and the game crashed (07:44).
        if (ini.getBool("engine", "second_player_hooks", true)) { BlowCameraHooksInstall(); BlendHookInstall(); UserIdHookInstall(BuildRva(0x133EC60)); CamAssistHookInstall(BuildRva(0x8215E0)); CamPickHookInstall(BuildRva(0xC5A3B0)); LevelListenerHooksInstall(BuildRva(0x1A4D870), BuildRva(0x1A4E210)); EdgeLogoutHookInstall(BuildRva(0xA83F30), BuildRva(0x1C129D0)); LoadRequestHookInstall(BuildRva(0x1B6F4D0), &RemoveCloneForLoad); ActiveUpdateHookInstall(BuildRva(0xAD61E0)); CommandGroupHooksInstall(BuildRva(0x15B6C90), BuildRva(0x15B6D70)); PickupHookInstall(BuildRva(0x88FBF0)); CloneAimHooksInstall(BuildRva(0xC6E800), BuildRva(0xC6F020)); FireRayHookInstall(); g_updateBridge = this; SetAfterUpdate(&GameBridge::AfterUpdate); SetBeforeUpdate(&GameBridge::BeforeUpdate); SetFrameTask(&GameBridge::HidePrompts); SetOwnPlayerSource([]() -> uintptr_t { return g_updateBridge ? g_updateBridge->PlayerProcess(0) : 0; }); }
        // Friendly fire and the clone's hits (core/combat.h): every attack judged by its two ends.
        static GameBridge* self = nullptr;
        self = this;
        SetAttackHandlers([](uint64_t info, uint64_t target, const char* name, bool clone, bool posted, uint32_t kind, AttackPassFn pass) {
                              return self->OnEnemyAttack(info, target, name, clone, posted, kind, pass); },
                          [](uint64_t player, uint64_t event, uint64_t info, CloneBurnPassFn pass) { self->OnCloneBurn(player, event, info, pass); });
        if (ini.getBool("engine", "attack_hooks", true)) AttackHooksInstall(BuildRva(0x3921E0), BuildRva(0x392070), BuildRva(0xB7AF30), BuildRva(0x133D360));
        if (ini.getBool("engine", "throw_hooks", true)) throwHooks_ = ThrowHooksInstall(BuildRva(0xB8D9A0), BuildRva(0xD1E150));
        if (ini.getBool("engine", "print_hook", true)) PrintHookInstall(BuildRva(0x156B280), BuildRva(0x1240C70));
    }
    Log("bridge: engine teleport %s", engineTeleport_ ? "ready" : "unavailable");
    f_.worldPack = false;   // set below once the task manager resolves
    if (resolveChain(ini, "objective", objective_)) {
        offObjPos_ = ini.getInt("objective", "pos", 0);
        offObjRadius_ = ini.getInt("objective", "radius", 0);
        offObjTransition_ = ini.getInt("objective", "transition", 0);
        f_.objective = offObjPos_ != 0;
    }
    f_.combat = resolveChain(ini, "combat", combat_);
    {
        // EngineComponents table (getter rva 0x126CC80); LevelMgr is entry 6.
        static const ModuleRange mod = MainModule();
        auto pat = ini.get("engine", "components");
        auto hit = pat.empty() ? std::nullopt : FindPattern(mod, pat);
        componentTable_ = hit ? ResolveRip(*hit, 5, 9) : 0;
        Log("bridge: [engine] components table %s", componentTable_ ? "found" : "not found");
        auto tp = ini.get("engine", "task_graph_mgr");
        auto th = tp.empty() ? std::nullopt : FindPattern(mod, tp);
        taskMgr_ = th ? ResolveRip(*th, 19, 23) : 0;
        Log("bridge: [engine] task graph mgr %s", taskMgr_ ? "found" : "not found");
        f_.worldPack = f_.objective = taskMgr_ != 0;
        // CinematicMgr getter asserts "s_pCinematicMgr"; it starts sub rsp,38h; mov rax,[global].
        auto cine = FindFunctionByString(mod, ini.get("engine", "cinematic_mgr_fn", "s_pCinematicMgr"));
        if (cine && *reinterpret_cast<const uint8_t*>(*cine + 4) == 0x48 && *reinterpret_cast<const uint8_t*>(*cine + 6) == 0x05)
            cinematicMgrPtr_ = ResolveRip(*cine + 4, 3, 7);
        Log("bridge: [engine] cinematic manager %s", cinematicMgrPtr_ ? "found" : "not found");
        // Second half of cinematic-playing?: igc->vfunc(+0x38)(arg) (rva 0x1B2924B).
        auto ip = ini.get("engine", "igc_query");
        auto ih = ip.empty() ? std::nullopt : FindPattern(mod, ip);
        if (ih) { igcObjPtr_ = ResolveRip(*ih, 3, 7); igcArgPtr_ = ResolveRip(*ih + 10, 3, 7); }
        Log("bridge: [engine] igc query %s", igcObjPtr_ ? "found" : "not found");
        // Names for level ids: FNV-1a 64 of every world pack name.
        for (auto& n : SplitList(ini.get("levels", "names"))) {
            uint64_t h = 0xcbf29ce484222325ull;
            for (unsigned char c : n) { h ^= c; h *= 0x100000001b3ull; }
            levelNames_[h] = n;
        }
    }
    f_.puppet = fnGetAnyBuddy_ && npcTeleportSlot_ && fnBoundFrameCtor_ && fnBindingDefault_ && FiberHookActive();
    Log("bridge: player=%d teleport=%d puppet=%d world=%d objective=%d combat=%d",
        f_.localPlayer, f_.teleport, f_.puppet, f_.worldPack, f_.objective, f_.combat);
    return f_.localPlayer;
}

std::optional<PlayerState> GameBridge::ReadLocalPlayer(uint32_t tick) {
    if (!f_.localPlayer) return std::nullopt;
    uintptr_t p = follow(player_);
    if (!p) return std::nullopt;
    PlayerState s;
    s.tick = tick;
    auto pos = PlaceOf(p);
    if (!pos) return std::nullopt;
    s.clock = static_cast<uint32_t>(FrameMs()) | 1u;
    float parentYaw = 0;
    {   // as our own update left it, with the moment it did: even steps for the other PC, whatever the moment of the send
        std::lock_guard lk(ownPlaceMu_);
        if (ownPlaceAt_ && FrameMs() - ownPlaceAt_ < 250) { pos = ownPlace_; parentYaw = ownPlaceYaw_; s.clock = static_cast<uint32_t>(ownPlaceAt_) | 1u; }
    }
    if (ownSpot_.Bad(GetTickCount64(), *pos) && lastSelf_) {
        if (GetTickCount64() - lastZeroLog_ > 2000) { lastZeroLog_ = GetTickCount64(); Log("self: our position read as %.2f %.2f %.2f while moving in memory, keeping the last one", pos->x, pos->y, pos->z); }
        s = *lastSelf_; s.tick = tick;
        return s;
    }
    s.pos = *pos;
    if (offVel_) if (auto v = Read<Vec3>(p + offVel_)) s.vel = *v;
    if (offYaw_) if (auto y = Read<float>(p + offYaw_)) s.yaw = *y;
    if (offRot_) if (auto q = Read<Quat>(p + offRot_)) s.yaw = std::remainder(YawFromQuat(*q) + parentYaw, 6.2831853f);
    if (offHealth_) if (auto h = Read<float>(p + offHealth_)) s.health = static_cast<uint8_t>(*h < 0 ? 0 : (*h > 100 ? 100 : *h));
    s.stance = static_cast<uint8_t>(stance_.load());
    if (aiming_) s.flags |= 1;
    if (firing_) s.flags |= 2;
    if (auto mx = Read<float>(p + 19632 + 0xD0)) s.moveX = *mx;   // NdPlayerJoypad world stick (x, y, z)
    if (auto mz = Read<float>(p + 19632 + 0xD8)) s.moveZ = *mz;
    s.aimYaw = aimYaw_; s.aimPitch = aimPitch_;
    s.gesture = ownGesture_.load();
    if (s.gesture && s.gesture == ownReach_) s.gesture = 0;   // it goes as an event of its own (core/reach.h)
    s.weapon = ownWeapon_.load();
    s.throws = PlayerThrows(0);
    if (ownHealing_) s.flags |= kHealing;
    if (OwnPlayerBurning(GetTickCount64())) s.flags |= kBurning;
    if (auto held = Read<uint64_t>(BuildRva(0x824C860) + 0x528)) {
        s.padHeld = *held;
        if (logPadBits_ && *held != lastPadHeld_) { Log("padbits: held %016llx", static_cast<unsigned long long>(*held)); lastPadHeld_ = *held; }
    }
    {   // moving: compare with the position from at least 100 ms ago
        ULONGLONG now = GetTickCount64();
        if (!moveRefAt_ || now - moveRefAt_ > 400) { moveRefPos_ = s.pos; moveRefAt_ = now; }
        else if (now - moveRefAt_ >= 100) { movingNow_ = IsMoving(moveRefPos_, s.pos, static_cast<unsigned>(now - moveRefAt_)); moveRefPos_ = s.pos; moveRefAt_ = now; }
        if (movingNow_) s.flags |= kMoving;
        if (now < jumpTraceUntil_) Log("jt %llu %.3f %.3f %.3f", now, s.pos.y, s.pos.x, s.pos.z);   // jumptrace <s>
        // Jump: from the player's own "Jump" state when it is readable, else from the rise speed (fallback).
        s.state = ownState_.load();
        bool byState = jumpState_.Update(now, ownJumpSeen_.exchange(false) ? kStateJump : s.state);
        bool bySpeed = jumpDet_.Update(now, s.pos.y, s.pos.x, s.pos.z);
        bool jumpedNow = s.state ? byState : bySpeed;
        if (jumpedNow) s.flags |= kJumped;
        if (jumpedNow && !jumpSentPrev_) Log("jump: own player jumped (%s) at y %.2f, telling the other PC", s.state ? "state" : "speed", s.pos.y);
        if (cloneAnimLog_ && s.state != lastOwnState_) { lastOwnState_ = s.state; Log("animstate: own player state %016llx", static_cast<unsigned long long>(s.state)); }
        jumpSentPrev_ = jumpedNow;
        if (jumpDet_.lastVy > 0.8f && jumpDet_.lastDtMs != lastJumpDbgDt_) { lastJumpDbgDt_ = jumpDet_.lastDtMs; Log("jump: window %u ms, rise %.2f m/s, ground %.2f m/s", jumpDet_.lastDtMs, jumpDet_.lastVy, jumpDet_.lastVh); }
        // Research: the largest rise per state tick, logged every 5 s while it is above 0.5 m/s.
        if (lastStateYAt_ && now > lastStateYAt_) { float vy = (s.pos.y - lastStateY_) * 1000.f / static_cast<float>(now - lastStateYAt_); if (vy > maxRise_) maxRise_ = vy; }
        lastStateY_ = s.pos.y; lastStateYAt_ = now;
        if (now - lastRiseLog_ > 5000) { if (maxRise_ > 0.5f) Log("jump: largest rise in the last 5 s %.2f m/s", maxRise_); maxRise_ = 0; lastRiseLog_ = now; }
    }
    s.shots = shots_;
    {
        std::lock_guard lk(combatMu_);
        s.combat = ownCombat_;
        s.meleeFoe = ownMeleeFoe_;
        if (GetTickCount64() - releaseAt_ < 500) s.releaseView = ownRelease_;
        if (ownCombat_.flags & (kCombatAim | kCombatAimThrow | kCombatReleaseCue | kCombatQuickThrow)) s.throwFrom = ownThrowFrom_;
    }
    if (s.state == kStateDoor) s.door = ownNear_;
    s.shotRays = OwnShotRays().Wire(GetTickCount64());
    s.throwLanding = OwnThrowLanding(1000);
    s.shotTarget = shotTarget_;
    if (InCombat()) s.flags |= 4;
    if (s.health == 0) s.flags |= 8;
    lastSelf_ = s;
    return s;
}

bool GameBridge::TeleportLocalPlayer(const TeleportTo& t) {
    if (!f_.teleport) return false;
    uintptr_t p = follow(player_);
    if (!p) return false;
    if (engineTeleport_) {
        // The engine's own "teleport" event, as the dev menu sends it. Main thread only.
        Vec3 pos = t.pos; float yaw = t.yaw;
        auto run = [](std::function<void()> f) { if (FiberHookActive()) RunOnGameFiber(std::move(f)); else RunOnMainThread(std::move(f)); };
        run([this, pos, yaw] {
            uintptr_t pl = follow(player_);
            bool ok = pl && engineTeleport(pl, pos, yaw);
            Log("engine teleport to %.2f %.2f %.2f: %s", pos.x, pos.y, pos.z, ok ? "sent" : "FAILED");
        });
        return true;
    }
    // Writing the transform alone can be undone by the physics/character
    // controller next frame. The proper route is to call the engine's own
    // teleport function once RE finds it; this is the fallback.
    bool ok = SafeWrite(p + offPos_, &t.pos, sizeof(Vec3));
    if (ok && offYaw_) SafeWrite(p + offYaw_, &t.yaw, sizeof(float));
    return ok;
}

// Puppet v1: the story companion snaps to the remote player's position.
// No walk animation yet (that needs the buddy's move-to API); proves the data path.
// Walking puppet (2026-10-12). The companion's AI is switched off once (bound
// npc-set-script-mode, in script context), then npc-move-to walks or runs her toward the
// remote player. Teleport only when she is far behind, the target is unreachable, or
// she makes no progress. All engine calls run in the task-update phase or a script call.
bool GameBridge::DrivePuppet(uint8_t slot, const PlayerState& s, bool selfMode) {
    if (!f_.puppet) return false;
    ULONGLONG now = GetTickCount64();
    // Self mode (slot 0) locks the companion onto the hidden player, so it ticks faster.
    // A stop (or start) skips the 300 ms wait, so the stand-in reacts at once.
    bool movingFlag = (s.flags & kMoving) != 0;
    bool moveEdge = !selfMode && movingFlag != lastRemoteMoving_;
    if ((!moveEdge && now - lastPuppet_ < (selfMode ? 150u : 300u)) || puppetQueued_) return true;
    lastRemoteMoving_ = movingFlag;
    lastPuppet_ = now;
    puppetQueued_ = true;
    Vec3 pos = s.pos; float yaw = s.yaw;
    int stance = s.stance; bool aim = (s.flags & 1) != 0;
    uint8_t shots = s.shots; uint64_t shotTarget = s.shotTarget;
    CombatWire combat = s.combat;   // a copy: the fiber job below runs after this call has returned
    RunOnGameFiber([this, slot, selfMode, pos, yaw, stance, aim, shots, shotTarget, combat, movingFlag] {
        puppetQueued_ = false;
        if (InCinematic()) return;   // never move actors while a cinematic owns them
        uintptr_t b = puppetSpawner_.empty() ? findBuddyOnFiber() : spawnedProcessOnFiber(puppetSpawner_);
        if (!b) return;
        auto cur = Read<Vec3>(b + offPos_);
        uintptr_t pl = follow(player_);
        auto me = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
        if (!cur || !me) return;
        if (Distance(*me, pos) > puppetMaxDistance_) {
            ULONGLONG t = GetTickCount64();
            if (t - lastPuppetLog_ > 2000) { lastPuppetLog_ = t; Log("puppet: target %.1f m from the local player, skipped", Distance(*me, pos)); }
            return;
        }
        std::string name = ProcessName(b);
        if (name.empty() || name == "?") return;
        if (!puppetAiOff_ || puppetName_ != name) {
            puppetName_ = name;
            puppetAiOff_ = true;
            SetNpcAi(name, false);
            if (selfMode) {
                // The hidden player's capsule blocked her about 1 m short of the spot (log
                // 19:29). npc-disable-character-collider (rva 0x631C70, vtable +6216).
                RunInScriptContext([name] {
                    uint64_t argv[8] = {Fnv1a(name)};
                    uint64_t ret[4] = {};
                    SafeNative(BuildRva(0x631C70), 1, argv, ret);
                });
                colliderOff_ = true;
            }
            Log("puppet: taking over '%s' (AI off%s)", name.c_str(), selfMode ? ", collider off" : "");
            // A dead NPC takes move orders (ret 1) and never moves: `body` spawns made at the
            // spawner's far-off spot came out dead (npc-alive? rva 0x62D110 = 0, 2026-10-15).
            // A spawned body that comes out dead (the infected tunnels' militia spawners make
            // corpses, PC B 2026-10-17) is dropped, removed, and another spawner is tried.
            std::string spawner = puppetSpawner_;
            RunInScriptContext([this, name, spawner] {
                uint64_t argv[8] = {Fnv1a(name)};
                uint64_t ret[4] = {};
                if (SafeNative(BuildRva(0x62D110), 1, argv, ret) && (ret[0] & 0xFF) == 0) {
                    Log("puppet: WARNING '%s' is dead (npc-alive? = 0); it will not move", name.c_str());
                    if (!spawner.empty() && spawner == puppetSpawner_) {
                        badBodySpawners_.insert(spawner);
                        uint64_t k[8] = {Fnv1a(spawner)};
                        SafeNative(BuildRva(0xD4BB40), 1, k, ret);   // kill-entity: despawn the corpse
                        SetPuppetSpawner("");
                        autoBodyTries_ = 0;
                        Log("autobody: '%s' spawns dead, removed it; trying another spawner", spawner.c_str());
                    }
                }
            });
        }
        // Her collider off was not enough: with her inside the player, the player could
        // not move until it pushed her out (user report). player-ignore-object-collision
        // (rva 0xC9CC10) stores the object's handle in the player's collision state
        // (player+20672 -> +0xE0). Re-sent every 2 s in case the game resets it.
        if (selfMode && GetTickCount64() - lastIgnoreAt_ > 2000) {
            lastIgnoreAt_ = GetTickCount64();
            RunInScriptContext([name] {
                uint64_t argv[8] = {Fnv1a(name)};
                uint64_t ret[4] = {};
                SafeNative(BuildRva(0xC9CC10), 1, argv, ret);
            });
            playerIgnoring_ = true;
            // Bump hook saw 0 bumps while she still stepped aside (log 19:49): her
            // navigation treats the player as an obstacle. npc-set-ignore-for-pathfinding
            // <npc> <object> (rva 0x645800, writes npc+7096 -> +0xF8) and
            // npc-flock-set-ignore-player-region-blocking <npc> #t (rva 0x6351A0).
            std::string plName = "player";   // script name of the player ("Player" from ProcessName did not resolve)
            RunInScriptContext([name, plName] {
                uint64_t ret[4] = {};
                if (!plName.empty() && plName != "?") {
                    uint64_t a[8] = {Fnv1a(name), Fnv1a(plName)};
                    SafeNative(BuildRva(0x645800), 2, a, ret);
                }
                uint64_t f[8] = {Fnv1a(name), 1};
                SafeNative(BuildRva(0x6351A0), 2, f, ret);
            });
            if (!navIgnoreLogged_) { navIgnoreLogged_ = true; Log("puppet: '%s' ignores '%s' for pathfinding", name.c_str(), plName.c_str()); }
        }
        if (selfMode) if (auto pid = Read<uint32_t>(b + 0x94)) SetNoBumpProcessId(*pid);   // see BumpHookInstall
        // Camera fade off for the companion (Character+0x9BC). Rewritten every tick:
        // processes relocate and the game may clear it.
        if (noFade_ || noFadeOn_) {
            auto was = Read<uint8_t>(b + 0x9BC);
            uint8_t v = noFade_ ? 1 : 0;
            if (was && *was != v) SafeWrite(b + 0x9BC, &v, 1);
            noFadeOn_ = noFade_ ? 1 : 0;
            if (!noFadeLogged_) { noFadeLogged_ = true; Log("nofade: '%s' +0x9BC was %d, now %d", name.c_str(), was ? *was : -1, v); }
        }
        // Stance: demeanors on companions are 0 ambient, 1 uneasy, 2 aggressive (weapon up),
        // 3 crouch, 4 crawl (prone), 5 search (read from Dina's Npc+7784 table in game).
        // Standing: casual (0) unless the level wants the companion on edge (it asks for 1 or
        // more, e.g. crouch in the infected tunnels); then uneasy (1), the cautious idle the
        // partner's own player shows there (user, 2026-10-18).
        int asked = DemeanorGameAsked();
        int standing = standDemeanor_ >= 0 ? standDemeanor_ : (asked >= 1 ? 1 : 0);
        int demeanor = stance == 2 ? 4 : stance == 1 ? 3 : aim ? 2 : standing;
        // Re-sent every 2 s: level scripts set the companion's demeanor too (she crouch-walked
        // in the infected tunnels while the partner stood, 2026-10-17).
        SetDemeanorOverride(b, demeanor);   // keeps it against level scripts (fiber_hook.cpp)
        if (GetTickCount64() - lastDemOverrideLog_ > 5000) {
            uintptr_t caller = 0;
            uint32_t n = DemeanorOverrides(&caller);
            if (n != lastDemOverrides_) Log("puppet: demeanor %d kept on '%s' (%u overrides, last from +0x%llx)", demeanor, name.c_str(), n, caller ? static_cast<unsigned long long>(caller - BuildRva(0)) : 0ull);
            lastDemOverrides_ = n;
            lastDemOverrideLog_ = GetTickCount64();
        }
        if (demeanor != lastDemeanor_ || GetTickCount64() - lastDemeanorAt_ > 2000) {
            lastDemeanor_ = demeanor;
            lastDemeanorAt_ = GetTickCount64();
            RunInScriptContext([name, demeanor] {
                uint64_t argv[8] = {Fnv1a(name), static_cast<uint64_t>(demeanor), 1};
                uint64_t ret[4] = {};
                SafeNative(BuildRva(0x644620), 3, argv, ret);   // npc-set-demeanor <npc> <d> <force>
            });
        }
        // Aim: weapon up when the player aims (npc-weapon-up, rva 0x64BB40); demeanor 2
        // (aggressive) is already set above. Aiming her at a point (npc-aim-at-point) turned
        // her to face the camera in game, so it is not used.
        // The partner's aim reached her on 1.6 without any visible effect (2026-12-13): the call is now logged once
        // per aim and repeated every second, in case one raise is undone by her own weapon handling.
        if (aim && (!aimingNow_ || GetTickCount64() - lastWeaponUpAt_ > 1000)) {
            const bool first = !aimingNow_;
            aimingNow_ = true;
            lastWeaponUpAt_ = GetTickCount64();
            RunInScriptContext([name, first] {
                uint64_t argv[8] = {Fnv1a(name)};
                uint64_t ret[4] = {};
                const uintptr_t fn = BuildRva(0x64BB40);
                const int ran = SafeNative(fn, 1, argv, ret);
                if (first) Log("puppet: partner aims -> npc-weapon-up on '%s' (%s, returned %llu)", name.c_str(),
                               !fn ? "native not resolved" : ran ? "ran" : "FAULTED", static_cast<unsigned long long>(ret[0]));
            });
        } else if (!aim) {
            if (aimingNow_) {
                Log("puppet: partner stopped aiming ('%s')", name.c_str());
                RunInScriptContext([name] {   // the pair of npc-weapon-up
                    uint64_t argv[8] = {Fnv1a(name)};
                    uint64_t ret[4] = {};
                    if (const uintptr_t down = NativeByName("npc-weapon-down")) SafeNative(down, 1, argv, ret);
                });
            }
            aimingNow_ = false;
        }
        // Shots: the first state from a slot only sets the count; later ones fire the new shots.
        if (!selfMode) {
            auto seen = lastShotsSeen_.find(slot);
            if (seen == lastShotsSeen_.end()) lastShotsSeen_[slot] = shots;
            else if (int n = NewShots(seen->second, shots)) { seen->second = shots; MirrorShots(name, shotTarget, n); }
        }
        if (!selfMode) MirrorNpcCombat(name, slot, combat);
        float gap = Distance(*cur, pos);
        ULONGLONG t = GetTickCount64();
        // Target velocity from successive samples (smoothed), for both slots: the hidden
        // local player (slot 0) or the remote player's network position.
        if (selfPrevAt_ && t > selfPrevAt_) {
            float dt = (t - selfPrevAt_) / 1000.f;
            if (dt < 1.f) {
                Vec3 v = {(pos.x - selfPrevPos_.x) / dt, 0.f, (pos.z - selfPrevPos_.z) / dt};
                selfVel_ = {selfVel_.x * 0.5f + v.x * 0.5f, 0.f, selfVel_.z * 0.5f + v.z * 0.5f};
            } else selfVel_ = {};
        }
        selfPrevPos_ = pos; selfPrevAt_ = t;
        if (!selfMode && !movingFlag) selfVel_ = {};   // the sender says it stopped: trust it
        float speed = std::sqrt(selfVel_.x * selfVel_.x + selfVel_.z * selfVel_.z);
        // Progress check on her own movement (the target itself moves): if she has
        // not moved 0.5 m in 2.5 s while 2+ m away, the path is blocked.
        if (!progressAt_ || Distance(*cur, progressPos_) > 0.5f) { progressPos_ = *cur; progressAt_ = t; }
        bool stuck = moveIssuedAt_ && t - progressAt_ > 2500 && gap > 2.0f;
        // Remote body: with move-to re-issued every 1 s she "stuck"-teleported about every
        // 3 s while the remote walked (LAN sim 2026-10-14). While the remote moves, only a
        // gap over 6 m counts as stuck.
        if (!selfMode && speed > 0.3f && gap < 6.f) stuck = false;
        if (gap > puppetTeleportDistance_ || stuck) {
            alignas(16) float locator[8] = {pos.x, pos.y, pos.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
            bool ok = CallNpcTeleport(b, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
            moveIssuedAt_ = 0;
            progressAt_ = 0;
            Log("puppet: slot %u teleport %s (gap %.1f m%s)", slot, ok ? "sent" : "FAILED", gap, stuck ? ", stuck" : "");
            return;
        }
        // Self mode: follow a point ahead of the hidden player (the camera fades NPCs that
        // stand where the player does). Teleporting her every tick made her twitch ("spazzing"
        // in game), so she walks/runs with move-to and only teleports when 4 m+ behind.
        if (selfMode) {
            ULONGLONG tt = t;
            // Player velocity (selfVel_, above): aiming at the bare player spot left her
            // trailing behind the camera, out of view, whenever the player moved (video
            // 2026-10-12 19:22). So she walks to where the player will be.
            if (herPrevAt_ && tt > herPrevAt_ && tt - herPrevAt_ < 1000) {
                float hd = (tt - herPrevAt_) / 1000.f;
                Vec3 hv = {(cur->x - herPrevPos_.x) / hd, 0.f, (cur->z - herPrevPos_.z) / hd};
                herVel_ = {herVel_.x * 0.5f + hv.x * 0.5f, 0.f, herVel_.z * 0.5f + hv.z * 0.5f};
            }
            herPrevPos_ = *cur; herPrevAt_ = tt;
            // npc-move-to slows her down near the goal: she settled ~1.8 m short of a moving goal
            // at every speed (log 19:24). So the goal runs a fixed distance ahead along the motion.
            // Fixed 1.8 m lead kept her visible but she swung 0.3-3.4 m around the player,
            // sometimes running past the player (video 19:27). Feedback on her along-track error:
            // behind -> aim farther ahead, ahead -> aim closer (never behind the player).
            float lead = 0.f, along = 0.f;
            if (speed > 0.3f) {
                float dx = selfVel_.x / speed, dz = selfVel_.z / speed;
                along = (cur->x - pos.x) * dx + (cur->z - pos.z) * dz;   // + = she is ahead
                // move-in-direction has no arrival slowdown, so it needs far less lead (she ran
                // 1.2-2 m ahead with 1.8 m, selftest 20:00).
                float base = selfDir_ ? selfDirLead_ : selfLead_;
                float metres = std::clamp(base - 1.2f * along, 0.f, 2.5f);
                lead = metres / speed;
            }
            Vec3 at = {pos.x + std::sin(yaw) * selfOffset_ + selfVel_.x * lead, pos.y,
                       pos.z + std::cos(yaw) * selfOffset_ + selfVel_.z * lead};
            float g = Distance(*cur, at);
            if (tt - lastSelfLog_ > 1000) {
                lastSelfLog_ = tt;
                auto ign = pl ? Read<uintptr_t>(pl + 20672) : std::nullopt;
                auto ignH = ign && *ign ? Read<uint64_t>(*ign + 0xE0) : std::nullopt;
                auto navs = Read<uintptr_t>(b + 7096);
                auto navH = navs && *navs ? Read<uint64_t>(*navs + 0xF8) : std::nullopt;
                Log("self: speed %.1f m/s, her gap to target %.1f m, to player %.1f m, ahead %.1f m, ignore %llx, nav-ignore %llx, her speed %.1f, gait %d, scale %.2f", speed, g, Distance(*cur, pos), along, ignH ? *ignH : 0ull, navH ? *navH : 0ull, std::sqrt(herVel_.x * herVel_.x + herVel_.z * herVel_.z), lastGait_, lastScale_);
            }
            // move-to alone kept her 0.4-2.7 m off the player (selftest 19:54). Blend: the
            // walk/run animation stays, and her position is pulled a fraction of the way
            // onto the player each tick by writing Process+0x130 directly (no teleport
            // event, which reset her locomotion and made her twitch).
            if (selfNudge_ > 0.f) {
                float ex = pos.x - cur->x, ez = pos.z - cur->z;
                float e = std::sqrt(ex * ex + ez * ez);
                if (e > 0.2f && e < 4.f) {
                    float nx = cur->x + ex * selfNudge_, nz = cur->z + ez * selfNudge_;
                    SafeWrite(b + offPos_, &nx, sizeof(float));
                    SafeWrite(b + offPos_ + 8, &nz, sizeof(float));
                    ++nudges_;
                }
            }
            // With offset 0 she cannot walk into the player's own collision and stalls
            // about 1 m away (seen in game). Stalled for 1 s: snap onto the spot.
            bool stalled = progressAt_ && tt - progressAt_ > 1000 && g > 0.35f && tt - lastFaceAt_ > 1000;
            if (stalled) lastFaceAt_ = tt;
            // Teleport on her distance to the player, not to the lead point: the lead can be
            // metres ahead, and "g > 4" snapped her forward mid-run (log 18:48, her speed 13 m/s).
            if (Distance(*cur, pos) > 4.f || stalled) {
                alignas(16) float locator[8] = {at.x, at.y, at.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
                CallNpcTeleport(b, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
                moveIssuedAt_ = 0;
                return;
            }
            if (g < 0.35f) {
                // Idle: keep her facing the player's way (move-to leaves her facing her last
                // walk direction, so she seemed to turn around at random).
                auto q = Read<Quat>(b + offRot_);
                float d = q ? std::fabs(std::remainder(YawFromQuat(*q) - yaw, 6.2831853f)) : 0.f;
                if (d > 0.5f && tt - lastFaceAt_ > 1000) {
                    lastFaceAt_ = tt;
                    // npc-stop-and-face returned 1 but did not turn her with her AI off
                    // (2026-10-12). One small teleport onto the spot with the player's
                    // rotation does; once per second at most, so she does not twitch.
                    alignas(16) float locator[8] = {at.x, cur->y, at.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
                    bool ok = CallNpcTeleport(b, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
                    Log("puppet: turn %s from yaw %.2f to %.2f %s", name.c_str(), YawFromQuat(*q), yaw, ok ? "sent" : "FAILED");
                }
                return;
            }
            // Player moving: steer with npc-move-in-direction toward the lead point. move-to
            // slows down near every goal, so she never kept pace (selftest 19:54/19:56).
            if (selfDir_ && speed > 0.3f) {
                float dx = at.x - cur->x, dz = at.z - cur->z;
                float dl = std::sqrt(dx * dx + dz * dz);
                // Gait from the player's speed only, with hysteresis. Switching walk/run on
                // her along-track error made her surge and fall back, swinging -1.5..+2.3 m
                // every ~2 s at a run (log 2026-10-14 18:46). Her pace is trimmed instead
                // with npc-set-movement-speed-scale.
                if (speed > 2.4f) runGait_ = true; else if (speed < 1.9f) runGait_ = false;
                int m = runGait_ ? 1 : 0;
                if (selfStyle_ == 0) m = along > 0.3f ? 0 : speed > 2.5f || along < -0.8f ? 1 : 0;   // 2026-10-12 behaviour

                // Re-send only when the heading turns 12+ degrees, the gait changes, or every
                // 2 s: each new order restarted her stride (her pace jumped 1-4 m/s at a steady
                // 3 m/s player, selftest 18:49-18:50).
                Vec3 nd = {dx / dl, 0.f, dz / dl};
                float dot = nd.x * lastDir_.x + nd.z * lastDir_.z;
                bool resend = selfStyle_ == 0 ? tt - moveIssuedAt_ > 300 : (dot < 0.978f || tt - moveIssuedAt_ > 2000);
                if (dl > 0.05f && (!moveIssuedAt_ || m != lastGait_ || resend)) {
                    lastDir_ = nd;
                    IssueMoveInDir(name, nd, m);
                    dirActive_ = true;
                    moveIssuedAt_ = tt;
                    lastMoveTarget_ = at;
                    lastGait_ = m;
                }
                float nominal = m ? selfRunSpeed_ : selfWalkSpeed_;
                float want = std::max(0.f, speed - selfSpeedGain_ * along);
                if (selfStyle_ == 1) SetSpeedScale(name, std::clamp(want / nominal, 0.5f, 1.6f));
                return;
            }
            SetSpeedScale(name, 1.f);
            // Player just stopped: move-in-direction keeps her walking, so she drifted
            // 2-4 m past the player (selftest 20:01). Replace it with move-to at once.
            if (dirActive_) { dirActive_ = false; moveIssuedAt_ = 0; }
            if (moveIssuedAt_ && tt - moveIssuedAt_ < 500 && Distance(lastMoveTarget_, at) < 0.3f) return;
            // Her run is faster than the player's: with any lead she ended up 1-3 m ahead
            // (log 19:29). Ahead -> walk; behind or far -> run.
            int motion = along > 0.3f ? 0 : (speed > 2.5f || g > 1.5f) ? 1 : 0;
            // move-to stops within ~0.7-1 m of its goal: with the player stopped she
            // parked short for seconds even with collision off (log 19:36). Aim past
            // the spot by that radius along her approach so she ends on it.
            Vec3 goal = at;
            if (speed < 0.3f && g > 0.35f) {
                float k = std::min(0.9f, g) / g;
                goal = {at.x + (at.x - cur->x) * k, at.y, at.z + (at.z - cur->z) * k};
            }
            IssueMoveTo(name, goal, yaw, motion);
            lastMoveTarget_ = at;
            moveIssuedAt_ = tt;
            return;
        }
        // Remote body: same steering as the self puppet. move-to re-issued every 1 s
        // slowed her near each goal, so she fell behind a walking remote (LAN sim
        // 2026-10-14). She steers with move-in-direction toward a lead point instead.
        float along = 0.f;
        Vec3 at = pos;
        if (speed > 0.3f) {
            float dx = selfVel_.x / speed, dz = selfVel_.z / speed;
            along = (cur->x - pos.x) * dx + (cur->z - pos.z) * dz;   // + = she is ahead
            float lead = std::clamp(selfDirLead_ - 1.2f * along, 0.f, 2.5f) / speed;
            at = {pos.x + selfVel_.x * lead, pos.y, pos.z + selfVel_.z * lead};
        }
        float g = Distance(*cur, at);
        if (herPrevAt_ && t > herPrevAt_ && t - herPrevAt_ < 1000) {
            float hd = (t - herPrevAt_) / 1000.f;
            Vec3 hv = {(cur->x - herPrevPos_.x) / hd, 0.f, (cur->z - herPrevPos_.z) / hd};
            herVel_ = {herVel_.x * 0.5f + hv.x * 0.5f, 0.f, herVel_.z * 0.5f + hv.z * 0.5f};
        }
        herPrevPos_ = *cur; herPrevAt_ = t;
        if (t - lastPuppetLog_ > 1000) {
            lastPuppetLog_ = t;
            Log("remote: slot %u speed %.1f m/s%s, her speed %.1f, gap %.1f m, to lead %.1f m, ahead %.1f m, gait %d, scale %.2f, %s, '%s' %p", slot, speed, movingFlag ? " (moving)" : "", std::sqrt(herVel_.x * herVel_.x + herVel_.z * herVel_.z), gap, g, along, lastGait_, lastScale_, dirActive_ ? "dir" : "move-to", name.c_str(), reinterpret_cast<void*>(b));
        }
        if (!remoteDir_) {   // 2026-10-14 behaviour: move-to re-issued every 1 s or 1 m
            if (gap < 1.2f) { moveIssuedAt_ = 0; progressAt_ = 0; return; }
            if (moveIssuedAt_ && t - moveIssuedAt_ < 1000 && Distance(lastMoveTarget_, pos) < 1.0f) return;
            IssueMoveTo(name, pos, yaw, gap > 4.f ? 1 : 0);
            lastMoveTarget_ = pos;
            moveIssuedAt_ = t;
            return;
        }
        if (speed > 0.3f) {
            float dx = at.x - cur->x, dz = at.z - cur->z;
            float dl = std::sqrt(dx * dx + dz * dz);
            if (speed > 2.4f) runGait_ = true; else if (speed < 1.9f) runGait_ = false;
            // Her walk caps near 1.5 m/s whatever the speed scale (LAN sim 07:20), so a walking
            // remote 1.5 m+ ahead stays ahead. Catch up at a run cut down to the remote's speed
            // + 0.5 m/s; back to a walk within 0.5 m, and hold either for 1 s at least. A plain
            // full-speed run (07:04) overshot and flipped gait every few seconds.
            if (remoteCatch_ && !runGait_ && t - catchSince_ > 1000) {
                bool want = catchUp_ ? along < -0.5f : along < -1.5f;
                if (want != catchUp_) { catchUp_ = want; catchSince_ = t; }
            }
            if (runGait_ || !remoteCatch_) catchUp_ = false;
            int m = runGait_ || catchUp_ ? 1 : 0;
            // Re-send on a 12+ degree heading change, a gait change, or every 2 s.
            Vec3 nd = dl > 0.05f ? Vec3{dx / dl, 0.f, dz / dl} : lastDir_;
            float dot = nd.x * lastDir_.x + nd.z * lastDir_.z;
            if (dl > 0.05f && (!moveIssuedAt_ || !dirActive_ || m != lastGait_ || dot < 0.978f || t - moveIssuedAt_ > 2000)) {
                // Starting off facing away: her turn-in-place took ~2 s, so she fell 3-4 m behind
                // on every reversal (line sim 07:37, her speed 0.2-0.4). Snap her heading with one
                // teleport on her own spot first (as the self puppet's idle turn does).
                if (!dirActive_ && remoteSnap_) {
                    auto q = Read<Quat>(b + offRot_);
                    float want = std::atan2(nd.x, nd.z);
                    float diff = q ? std::fabs(std::remainder(YawFromQuat(*q) - want, 6.2831853f)) : 0.f;
                    if (diff > 1.0f) {
                        alignas(16) float locator[8] = {cur->x, cur->y, cur->z, 1.f, 0.f, std::sin(want * 0.5f), 0.f, std::cos(want * 0.5f)};
                        bool ok = CallNpcTeleport(b, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
                        Log("remote: snap turn %.0f deg %s", diff * 57.3f, ok ? "sent" : "FAILED");
                    }
                }
                lastDir_ = nd;
                IssueMoveInDir(name, nd, m);
                dirActive_ = true;
                moveIssuedAt_ = t;
                lastMoveTarget_ = at;
                lastGait_ = m;
            }
            float nominal = m ? selfRunSpeed_ : selfWalkSpeed_;
            float want = std::max(0.f, speed - selfSpeedGain_ * along);
            float scale = catchUp_ ? std::clamp((speed + 0.5f) / selfRunSpeed_, 0.3f, 1.f) : std::clamp(want / nominal, 0.5f, 1.6f);
            SetSpeedScale(name, remoteScale_ > 0.f ? remoteScale_ : scale);   // remotescale <s> pins it for tests
            return;
        }
        SetSpeedScale(name, 1.f);
        // Remote stopped: move-in-direction keeps her walking, so switch to move-to at once.
        // Close by: halt on her own spot. Aiming past the spot (below) made her overshoot a
        // short tap by 2 m and keep walking after the partner let go (2026-10-17).
        if (dirActive_) {
            dirActive_ = false; moveIssuedAt_ = 0;
            IssueStop(name);
            if (gap < 1.5f) {
                stopTarget_ = pos; stopSince_ = t; parked_ = true;
                return;
            }
        }
        if (gap < 0.5f) { moveIssuedAt_ = 0; progressAt_ = 0; return; }
        // Close but not getting closer (a wall, a prop on the spot): park instead of walking
        // into it every second (she walked into a corner by a vending machine, 2026-10-17).
        if (Distance(stopTarget_, pos) > 0.3f) { stopTarget_ = pos; stopSince_ = t; parked_ = false; }
        if ((parked_ && gap < 3.f) || (gap < 1.6f && t - stopSince_ > 3000)) {
            if (!parked_) { parked_ = true; IssueStop(name); Log("remote: parked %.1f m from the partner's spot", gap); }
            return;
        }
        if (moveIssuedAt_ && t - moveIssuedAt_ < 1000 && Distance(lastMoveTarget_, pos) < 0.3f) return;
        int motion = gap > 4.f ? 1 : 0;   // run when behind, walk when close
        // move-to stops ~0.7-1 m short of its goal: aim past the spot along her approach.
        float k = gap > 1.5f ? std::min(0.9f, gap) / gap : 0.f;
        Vec3 goal = {pos.x + (pos.x - cur->x) * k, pos.y, pos.z + (pos.z - cur->z) * k};
        IssueMoveTo(name, goal, yaw, motion);
        lastMoveTarget_ = pos;
        moveIssuedAt_ = t;
    }, true);
    return true;
}

void GameBridge::ReleasePuppet() {
    SetDemeanorOverride(0, -1);
    if (!puppetAiOff_) return;
    std::string name = puppetName_;
    RunInScriptContext([name] {   // back to ambient before her AI resumes
        uint64_t argv[8] = {Fnv1a(name), 0, 1};
        uint64_t ret[4] = {};
        SafeNative(BuildRva(0x644620), 3, argv, ret);
    });
    SetNpcAi(puppetName_, true);
    SetNoBumpProcessId(0);
    SetSpeedScale(name, 1.f);
    if (playerIgnoring_) {   // player-ignore-object-collision with no object clears it
        playerIgnoring_ = false;
        RunInScriptContext([] {
            uint64_t argv[8] = {0};
            uint64_t ret[4] = {};
            SafeNative(BuildRva(0xC9CC10), 1, argv, ret);
        });
    }
    if (colliderOff_) {   // npc-enable-character-collider, rva 0x632E20
        colliderOff_ = false;
        RunInScriptContext([name] {
            uint64_t argv[8] = {Fnv1a(name)};
            uint64_t ret[4] = {};
            SafeNative(BuildRva(0x632E20), 1, argv, ret);
        });
    }
    if (noFadeOn_) {   // let the camera fade her again
        noFadeOn_ = 0;
        RunOnGameFiber([this] {
            uintptr_t b = puppetSpawner_.empty() ? findBuddyOnFiber() : spawnedProcessOnFiber(puppetSpawner_);
            uint8_t v = 0;
            if (b) SafeWrite(b + 0x9BC, &v, 1);
            // undo npc-set-ignore-for-pathfinding (handle at npc+7096 -> +0xF8)
            if (auto navs = b ? Read<uintptr_t>(b + 7096) : std::nullopt; navs && *navs) {
                uint8_t zero[16] = {};
                SafeWrite(*navs + 0xF8, zero, sizeof(zero));
            }
        });
    }
    Log("puppet: released '%s' (AI on)", puppetName_.c_str());
    puppetAiOff_ = false;
    moveIssuedAt_ = 0;
    progressAt_ = 0;
    lastDemeanor_ = -1;
}

// npc-set-script-mode (rva 0x647210) <npc> <1=AI off/0=on> <bound>, in script context.
void GameBridge::SetNpcAi(const std::string& name, bool on) {
    RunInScriptContext([name, on] {
        uintptr_t fn = BuildRva(0x647210);
        if (!fn) return;
        uint64_t argv[8] = {Fnv1a(name), on ? 0ull : 1ull, on ? 0ull : 1ull};
        uint64_t ret[4] = {};
        SafeNative(fn, 3, argv, ret);
    });
}

// npc-move-to (rva 0x63F0E0) <npc> <bound-frame*> <motion> <goal>, in script context.
void GameBridge::IssueMoveTo(const std::string& name, const Vec3& pos, float yaw, int motion) {
    RunInScriptContext([this, name, pos, yaw, motion] {
        uintptr_t fn = BuildRva(0x63F0E0);
        if (!fn) return;
        alignas(16) float locator[8] = {pos.x, pos.y, pos.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
        alignas(16) uint8_t binding[64] = {};
        alignas(16) uint8_t bf[128] = {};
        reinterpret_cast<BindingDefaultFn>(fnBindingDefault_)(binding);
        reinterpret_cast<BoundFrameCtorFn>(fnBoundFrameCtor_)(bf, locator, binding);
        uint64_t argv[16] = {Fnv1a(name), reinterpret_cast<uint64_t>(bf), static_cast<uint64_t>(motion), 0, 0, 0, 0, 0};
        uint64_t ret[4] = {};
        SafeNative(fn, 8, argv, ret);
    });
}

// npc-set-movement-speed-scale (native rva 0x646740): <npc> <float>. Sent when it changes.
void GameBridge::SetSpeedScale(const std::string& name, float s) {
    ULONGLONG t = GetTickCount64();
    if (std::fabs(s - lastScale_) < 0.03f && t - lastScaleAt_ < 1000) return;
    lastScale_ = s; lastScaleAt_ = t;
    RunInScriptContext([name, s] {
        uint32_t bits; std::memcpy(&bits, &s, 4);
        uint64_t argv[8] = {Fnv1a(name), bits};
        uint64_t ret[4] = {};
        SafeNative(BuildRva(0x646740), 2, argv, ret);
    });
}

// npc-move-in-direction (native rva 0x63E7F0): <npc> <vector*> <motion> [goal] [bool] [bool].
// Keeps her walking/running along a direction with no goal to slow down for.
// npc-stop <npc> (rva 0x648B60, DcNpcStop). A move-to on her own spot did not cancel a
// move-in-direction: she kept walking the last way 5 m after the partner stopped (07:33 log).
void GameBridge::IssueStop(const std::string& name) {
    RunInScriptContext([name] {
        uint64_t argv[8] = {Fnv1a(name)};
        uint64_t ret[4] = {};
        SafeNative(BuildRva(0x648B60), 1, argv, ret);
    });
}

void GameBridge::IssueMoveInDir(const std::string& name, const Vec3& dir, int motion) {
    RunInScriptContext([name, dir, motion] {
        uintptr_t fn = BuildRva(0x63E7F0);
        if (!fn) return;
        alignas(16) float v[4] = {dir.x, 0.f, dir.z, 0.f};
        uint64_t argv[8] = {Fnv1a(name), reinterpret_cast<uint64_t>(v), static_cast<uint64_t>(motion), 0, 0, 0};
        uint64_t ret[4] = {};
        SafeNative(fn, 6, argv, ret);
    });
}

void GameBridge::QueueRestartFromCheckpoint() {
    RunInScriptContext([] {
        uint64_t argv[8] = {};
        uint64_t ret[4] = {};
        bool ok = SafeNative(BuildRva(0x427500), 0, argv, ret);
        Log("m7: restart from checkpoint %s", ok ? "requested" : "FAULT");
    });
}

void GameBridge::QueueGameClock(bool paused) {
    RunInScriptContext([paused] {
        uint64_t argv[8] = {};
        uint64_t ret[4] = {};
        bool ok = SafeNative(BuildRva(paused ? 0x41A060 : 0x427B40), 0, argv, ret);
        Log("m7: game clock %s%s", paused ? "paused" : "resumed", ok ? "" : " (FAULT)");
    });
}

std::optional<bool> GameBridge::IsPaused() const {
    if (!componentTable_) return std::nullopt;
    auto clock = Read<uintptr_t>(componentTable_ + 1 * 8);
    auto scale = clock && *clock ? Read<float>(*clock + 0xF8) : std::nullopt;
    auto g = Read<uintptr_t>(BuildRva(0x3603768));
    auto flag = g && *g ? Read<uint8_t>(*g + 99) : std::nullopt;
    if (!scale && !flag) return std::nullopt;
    return (scale && *scale == 0.f) || (flag && *flag);
}

// From the story task system (see PollTasks): the active chapter's world pack.
std::string GameBridge::CurrentWorldPack() { return chapterWorld_; }

// The host's current story task as an objective. Its position is where the host
// stood when the task began (the engine's own task position is not mapped yet).
// A chapter change counts as a scene transition for the hold-to-teleport gate.
std::optional<Objective> GameBridge::CurrentObjective() {
    if (taskName_.empty()) return std::nullopt;
    Objective o;
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : taskName_) { h ^= c; h *= 0x100000001b3ull; }
    o.id = static_cast<uint32_t>(h ^ (h >> 32));
    o.label = taskName_;
    o.pos = taskStartPos_;
    o.radius = 12.f;
    o.isTransition = chapterChanged_ ? 1 : 0;
    return o;
}

bool GameBridge::InCombat() {
    if (!f_.combat) return false;
    uintptr_t p = follow(combat_);
    return p != 0;
}

namespace {
constexpr size_t kSelfBytes = 0x1000;
constexpr size_t kKidBytes = 0x400;
constexpr size_t kMaxKids = 96;

bool LooksLikeHeapPtr(uintptr_t p) { return p > 0x10000 && p < 0x7FFFFFFFFFFF && (p & 7) == 0; }

bool PlausiblePos(const float* f) {
    for (int i = 0; i < 3; ++i) if (!(f[i] > -20000.f && f[i] < 20000.f)) return false;
    return std::fabs(f[0]) + std::fabs(f[1]) + std::fabs(f[2]) > 0.5f;
}
} // namespace

void GameBridge::DiscoverTick() {
    uintptr_t obj = follow(player_);
    if (!obj) return;
    Snapshot s;
    s.obj = obj;
    s.self.resize(kSelfBytes);
    if (!SafeRead(obj, s.self.data(), kSelfBytes)) return;
    for (size_t off = 0; off + 8 <= kSelfBytes && s.kidPtrs.size() < kMaxKids; off += 8) {
        uintptr_t p; std::memcpy(&p, &s.self[off], 8);
        if (!LooksLikeHeapPtr(p)) continue;
        std::vector<uint8_t> kid(kKidBytes);
        if (!SafeRead(p, kid.data(), kKidBytes)) continue;
        s.kidPtrs.push_back(off);
        s.kids.push_back(std::move(kid));
    }

    if (last_.obj == obj) {
        auto scan = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint64_t tag) {
            for (size_t o = 0; o + 12 <= a.size() && o + 12 <= b.size(); o += 4) {
                float fa[3], fb[3];
                std::memcpy(fa, &a[o], 12); std::memcpy(fb, &b[o], 12);
                if (!PlausiblePos(fa) || !PlausiblePos(fb)) continue;
                float dx = fb[0] - fa[0], dy = fb[1] - fa[1], dz = fb[2] - fa[2];
                float horiz = std::sqrt(dx * dx + dz * dz);
                // About 1 s between ticks: walking/running moves 0.3-12 m, mostly horizontally.
                if (horiz > 0.3f && horiz < 12.f && std::fabs(dy) < 3.f) scores_[tag | o] += 1;
            }
        };
        scan(last_.self, s.self, 0);
        for (size_t i = 0; i < s.kids.size() && i < last_.kids.size(); ++i)
            if (s.kidPtrs[i] == last_.kidPtrs[i]) scan(last_.kids[i], s.kids[i], (uint64_t)(s.kidPtrs[i] + 1) << 32);
    }
    last_ = std::move(s);

    if (++discoverTicks_ % 15 == 0 && !scores_.empty()) {
        std::vector<std::pair<int, uint64_t>> top;
        for (auto& [k, v] : scores_) top.push_back({v, k});
        std::sort(top.rbegin(), top.rend());
        Log("discover: player=%p, best position candidates after %d s of play:", reinterpret_cast<void*>(obj), discoverTicks_);
        for (size_t i = 0; i < top.size() && i < 8; ++i) {
            uint64_t k = top[i].second;
            uint32_t field = static_cast<uint32_t>(k & 0xffffffff);
            uint32_t via = static_cast<uint32_t>(k >> 32);
            if (via) Log("  score %3d  [player+0x%X] -> +0x%X", top[i].first, via - 1, field);
            else Log("  score %3d  player+0x%X", top[i].first, field);
        }
    }
}

namespace {
// Npc::Teleport(BoundFrame*, bool, bool, bool): the virtual the script natives
// npc-teleport / npc-teleport-to call (rva 0x649B90 / 0x649DE0), slot +4520.
using NpcTeleportFn = void (*)(uintptr_t npc, void* boundFrame, uint64_t a, uint64_t b, int c);
bool CallNpcTeleport(uintptr_t npc, uint32_t slot, uintptr_t fnBind, uintptr_t fnBf, const float* locator) {
    g_faultStage = 10;
    __try {
        alignas(16) uint8_t binding[64] = {};
        alignas(16) uint8_t boundFrame[128] = {};
        reinterpret_cast<BindingDefaultFn>(fnBind)(binding);
        reinterpret_cast<BoundFrameCtorFn>(fnBf)(boundFrame, locator, binding);
        g_faultStage = 11;
        uintptr_t vt = *reinterpret_cast<uintptr_t*>(npc);
        auto fn = *reinterpret_cast<NpcTeleportFn*>(vt + slot);
        fn(npc, boundFrame, 1, 1, 1);
        return true;
    } __except (RecordFault(GetExceptionInformation())) {
        return false;
    }
}

using GetAnyBuddyFn = uintptr_t (*)();
uintptr_t CallGetAnyBuddy(uintptr_t fn) {
    __try { return reinterpret_cast<GetAnyBuddyFn>(fn)(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return ~uintptr_t(0); }
}
} // namespace

uintptr_t GameBridge::findBuddyOnFiber() {
    if (!fnGetAnyBuddy_) return 0;
    uintptr_t b = CallGetAnyBuddy(fnGetAnyBuddy_);
    if (b == ~uintptr_t(0)) { Log("buddy: GetAnyBuddy faulted"); return 0; }
    return b;
}

void GameBridge::QueueBuddyReport() {
    RunOnGameFiber([this] {
        uintptr_t b = findBuddyOnFiber();
        uintptr_t pl = follow(player_);
        if (!b) { Log("buddy: none (no companion in this scene?)"); return; }
        auto pos = Read<Vec3>(b + offPos_);
        auto q = Read<Quat>(b + offRot_);
        auto id = Read<uint32_t>(b + 0x94);
        auto vt = Read<uintptr_t>(b);
        static const ModuleRange mod = MainModule();
        float dist = -1;
        if (pl && pos) if (auto pp = Read<Vec3>(pl + offPos_)) dist = Distance(*pp, *pos);
        Log("buddy: Npc %p vtable +0x%llx id %u pos %.2f %.2f %.2f yaw %.2f, %.1f m from player",
            reinterpret_cast<void*>(b), vt ? static_cast<unsigned long long>(*vt - mod.base) : 0ull, id ? *id : 0,
            pos ? pos->x : 0, pos ? pos->y : 0, pos ? pos->z : 0, q ? YawFromQuat(*q) : 0.f, dist);
    });
}

std::optional<Vec3> GameBridge::TakeStoryDina() {
    std::lock_guard lk(storyMu_);
    auto sample = storySample_;
    storySample_.reset();
    return GetTickCount64() - storyAt_ < 500 ? sample : std::nullopt;
}

// The worker only enables this in a matching Watchtower task. Resolve the
// actual buddy on the game fiber, separately from both playable characters.
void GameBridge::QueueStoryDina(std::optional<Vec3> host, bool correct) {
    const auto queued = GetTickCount64();
    RunInScriptContext([this, host, correct, queued] {
        const auto now = GetTickCount64();
        if (now < storyQuietAfter_.load() || !storyActive_ || cloneApart_ || now - queued > 300 || InCinematic() || InCombat() ||
            now - taskChangeAt_.load() < 20000 || now - levelChangeAt_.load() < 20000) return;
        const auto buddy = findBuddyOnFiber();
        const auto local = PlayerProcess(0), remote = PlayerProcess(1);
        if (!buddy || !local || !remote || buddy == local || buddy == remote) return;
        const auto name = ProcessName(buddy);
        if (name != "dina" && name != "Dina") {
            static uint64_t lastLog = 0;
            if (now - lastLog > 10000) { Log("story Dina: skipped buddy '%s'", name.c_str()); lastLog = now; }
            return;
        }
        uint64_t args[8] = {Fnv1a(name)}, scripted[4] = {}, ap[4] = {};
        if (!SafeNative(BuildRva(0x63C270), 1, args, scripted) || (scripted[0] & 255) ||
            !SafeNative(BuildRva(0x636280), 1, args, ap) || ap[0]) return;
        auto pos = Read<Vec3>(buddy + offPos_), me = Read<Vec3>(local + offPos_);
        if (!pos || !me || !SpotSane(*me) || !WorldSpotUsable(*pos, &*me) || Distance(*pos, *me) > 25) return;
        if (!host) {
            std::lock_guard lk(storyMu_);
            storySample_ = pos;
            storyAt_ = now;
            return;
        }
        if (!WorldSpotUsable(*host, &*me)) return;
        const auto delta = Distance(*pos, *host);
        Log("story Dina: host %.2f %.2f %.2f local %.2f %.2f %.2f drift %.2f m mode %s",
            host->x, host->y, host->z, pos->x, pos->y, pos->z, delta, correct ? "correct" : "log");
        if (!correct || !f_.puppet || !storyDrift_.Correct(now, *pos, *host, *me)) return;
        auto q = Read<Quat>(buddy + offRot_);
        auto other = Read<Vec3>(remote + offPos_);
        if (!q || !other || !SpotSane(*other) || Distance(*other, *host) < 1.5f) return;
        const float half = YawFromQuat(*q) * 0.5f;
        if (!std::isfinite(half)) return;
        alignas(16) float locator[8] = {host->x, host->y, host->z, 1, 0, std::sin(half), 0, std::cos(half)};
        bool ok = CallNpcTeleport(buddy, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
        Log("story Dina: position correction %s", ok ? "requested" : "failed");
    });
}

void GameBridge::QueueBuddyTeleport(const Vec3& pos, float yaw) {
    if (!engineTeleport_) { Log("buddy: engine teleport unavailable"); return; }
    RunOnGameFiber([this, pos, yaw] {
        uintptr_t b = findBuddyOnFiber();
        if (!b) { Log("buddy: none to move"); return; }
        bool ok;
        if (npcTeleportSlot_) {
            alignas(16) float locator[8] = {pos.x, pos.y, pos.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
            ok = CallNpcTeleport(b, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
            if (!ok) Log("buddy: npc teleport fault stage %d code 0x%08lX at %p", g_faultStage, g_faultCode, reinterpret_cast<void*>(g_faultAddr));
        } else {
            ok = engineTeleport(b, pos, yaw, npcTeleportEvent_);
        }
        Log("buddy: teleport to %.2f %.2f %.2f: %s", pos.x, pos.y, pos.z, ok ? "sent" : "FAILED");
    });
}

uintptr_t GameBridge::levelMgr() const {
    if (!componentTable_) return 0;
    auto m = Read<uintptr_t>(componentTable_ + 6 * 8);
    return m ? *m : 0;
}

// LevelMgr+424: u32 count, +432: Level** (see LevelMgr::OnLoadLevel, rva 0x1A4D2A0).
// Level+80: name StringId64. Read without the manager's lock; SafeRead guards races.
std::vector<std::pair<uint64_t, uintptr_t>> GameBridge::readLevels() const {
    std::vector<std::pair<uint64_t, uintptr_t>> out;
    uintptr_t m = levelMgr();
    if (!m) return out;
    auto n = Read<uint32_t>(m + 424);
    auto arr = Read<uintptr_t>(m + 432);
    if (!n || !arr || !*arr || *n > 8192) return out;
    for (uint32_t i = 0; i < *n; ++i) {
        auto lv = Read<uintptr_t>(*arr + 8ull * i);
        if (!lv || !*lv) continue;
        auto sid = Read<uint64_t>(*lv + 80);
        if (sid) out.push_back({*sid, *lv});
    }
    return out;
}

// Level+0x48: char* name (seen in game: "efm-museum-flashback", "anim-joel", ...).
std::string GameBridge::levelName(uint64_t sid, uintptr_t level) {
    auto it = levelNames_.find(sid);
    if (it != levelNames_.end()) return it->second;
    if (level) {
        auto q = Read<uintptr_t>(level + 0x48);
        char t[96]{};
        if (q && *q && SafeRead(*q, t, sizeof(t) - 1)) {
            size_t len = 0;
            while (len < sizeof(t) - 1 && t[len] >= 0x20 && t[len] < 0x7F) ++len;
            if (len >= 2 && t[len] == 0) { levelNames_[sid] = t; return t; }
        }
    }
    char buf[32]; snprintf(buf, sizeof(buf), "sid:%016llx", static_cast<unsigned long long>(sid));
    return buf;
}

void GameBridge::PollLevels() {
    auto now = readLevels();
    if (now.empty()) return;
    std::vector<uint64_t> ids;
    std::string added, removed;
    int nAdd = 0, nRem = 0;
    std::vector<std::string> changed;
    for (auto& [sid, lv] : now) {
        ids.push_back(sid);
        std::string name = levelName(sid, lv);   // cache names while the Level is alive
        if (!levels_.empty() && std::find(levels_.begin(), levels_.end(), sid) == levels_.end()) {
            ++nAdd; changed.push_back(name); if (added.size() < 600) added += " " + name;
        }
    }
    for (uint64_t old : levels_)
        if (std::find(ids.begin(), ids.end(), old) == ids.end()) { ++nRem; changed.push_back(levelName(old, 0)); if (removed.size() < 600) removed += " " + levelName(old, 0); }
    if (levels_.empty()) Log("level: %zu packages loaded at start", ids.size());
    else if (nAdd || nRem) { const bool ours = OnlyOurs(changed, ourLevels_); (ours ? ourLevelsAt_ : levelChangeAt_) = GetTickCount64(); Log("level: %s+%d [%s ] -%d [%s ] now %zu", ours ? "(our outfit files) " : "", nAdd, added.c_str(), nRem, removed.c_str(), ids.size()); }
    levels_ = std::move(ids);
}

void GameBridge::DumpLevels() {
    auto lv = readLevels();
    Log("levels: %zu loaded (LevelMgr %p)", lv.size(), reinterpret_cast<void*>(levelMgr()));
    for (auto& [sid, p] : lv) {
        std::string strs;
        // Pointers inside the Level that lead to readable text: candidate name fields.
        for (uint32_t off = 0; off < 0x200 && strs.size() < 300; off += 8) {
            auto q = Read<uintptr_t>(p + off);
            if (!q || *q < 0x10000 || *q > 0x7FFFFFFFFFFF) continue;
            char t[48]{};
            if (!SafeRead(*q, t, sizeof(t) - 1)) continue;
            size_t len = 0;
            while (len < sizeof(t) - 1 && t[len] >= 0x20 && t[len] < 0x7F) ++len;
            if (len >= 4 && t[len] == 0) { strs += " +0x"; char o[8]; snprintf(o, 8, "%X", off); strs += o; strs += "=\""; strs += t; strs += "\""; }
        }
        Log("  %s at %p%s", levelName(sid, p).c_str(), reinterpret_cast<void*>(p), strs.c_str());
    }
}

namespace {
// Readable C string at p, or empty.
std::string TextAt(uintptr_t p) {
    char t[80]{};
    if (!p || p < 0x10000 || p > 0x7FFFFFFFFFFF || !SafeRead(p, t, sizeof(t) - 1)) return {};
    size_t len = 0;
    while (len < sizeof(t) - 1 && t[len] >= 0x20 && t[len] < 0x7F) ++len;
    return (len >= 3 && t[len] == 0) ? std::string(t, len) : std::string();
}
// "+0xOFF=text" for every pointer in [p, p+bytes) that leads to text.
std::string StringsIn(uintptr_t p, uint32_t bytes) {
    std::string out;
    for (uint32_t off = 0; off < bytes && out.size() < 400; off += 8) {
        auto q = Read<uintptr_t>(p + off);
        if (!q) continue;
        auto t = TextAt(*q);
        if (t.empty()) continue;
        char o[16]; snprintf(o, sizeof(o), " +0x%X=", off);
        out += o; out += t;
    }
    return out;
}
} // namespace

// GameTaskGraphMgr (AddWantLoads, rva 0x1B6DD90): circular list at +224 of
// nodes {next, prev, graph}; graph+288 -> active subnode (its +16 feeds level loads).
void GameBridge::DumpTasks() {
    if (!taskMgr_) { Log("tasks: manager not found"); return; }
    uintptr_t head = taskMgr_ + 224;
    auto node = Read<uintptr_t>(head);
    int i = 0;
    while (node && *node && *node != head && i < 8) {
        auto graph = Read<uintptr_t>(*node + 16);
        uintptr_t g = graph ? *graph : 0;
        auto sub = g ? Read<uintptr_t>(g + 288) : std::nullopt;
        uintptr_t sn = sub ? *sub : 0;
        Log("tasks[%d]: graph %p%s", i, reinterpret_cast<void*>(g), g ? StringsIn(g, 0x140).c_str() : "");
        if (sn) {
            auto sid = Read<uint64_t>(sn + 16);
            Log("tasks[%d]: active subnode %p sid %016llx%s", i, reinterpret_cast<void*>(sn),
                sid ? static_cast<unsigned long long>(*sid) : 0ull, StringsIn(sn, 0x100).c_str());
        }
        node = Read<uintptr_t>(*node);
        ++i;
    }
    Log("tasks: %d graph(s)", i);
}

// Layout seen in game: each list node {next, prev, task}; task+0 = char* task name
// ("efm-discover-museum-space"); task+288 -> chapter record {+0 name, +0x10 world
// pack, +0x40 day label} ("ellie-flashback-museum", "world-ellie-flashback-museum", "Ellie Day 1").
void GameBridge::PollTasks() {
    if (!taskMgr_) return;
    uintptr_t head = taskMgr_ + 224;
    auto node = Read<uintptr_t>(head);
    if (!node || !*node || *node == head) return;
    auto task = Read<uintptr_t>(*node + 16);
    if (!task || !*task) return;
    auto namePtr = Read<uintptr_t>(*task);
    std::string name = namePtr ? TextAt(*namePtr) : std::string();
    auto chap = Read<uintptr_t>(*task + 288);
    std::string world, day;
    if (chap && *chap) {
        if (auto w = Read<uintptr_t>(*chap + 0x10)) world = TextAt(*w);
        if (auto d = Read<uintptr_t>(*chap + 0x40)) day = TextAt(*d);
    }
    if (name.empty() || name == taskName_) return;
    chapterChanged_ = !chapterWorld_.empty() && !world.empty() && world != chapterWorld_;
    if (uintptr_t pl = follow(player_)) if (auto p = Read<Vec3>(pl + offPos_)) taskStartPos_ = *p;
    taskChangeAt_ = GetTickCount64();
    Log("task: %s (%s, %s)%s", name.c_str(), world.c_str(), day.c_str(), chapterChanged_ ? " CHAPTER CHANGE" : "");
    taskName_ = name;
    if (!world.empty()) chapterWorld_ = world;
}

// cinematic-playing? (native rva 0x1B29110): CinematicMgr+0xA8 holds a process
// handle {ptr, id} for the current cinematic; the cinematic process keeps it alive
// while flags +1432 or +1384 are set (otherwise the native treats it as ended).
namespace {
using IgcQueryFn = bool (*)(uintptr_t self, uint64_t arg);
int CallIgcQuery(uintptr_t obj, uint64_t arg) {
    __try {
        uintptr_t vt = *reinterpret_cast<uintptr_t*>(obj);
        return reinterpret_cast<IgcQueryFn>(*reinterpret_cast<uintptr_t*>(vt + 0x38))(obj, arg) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
} // namespace

bool GameBridge::InCinematic() { return igcPlaying_ == 1 || cinePlaying_; }

// Raw handle check; PollCinematic debounces it into cinePlaying_.
bool GameBridge::rawCinematic() {
    if (!cinematicMgrPtr_) return false;
    auto mgr = Read<uintptr_t>(cinematicMgrPtr_);
    if (!mgr || !*mgr) return false;
    auto hp = Read<uintptr_t>(*mgr + 0xA8);
    auto hid = Read<uint32_t>(*mgr + 0xB0);
    if (!hp || !*hp || !hid || !*hid) return false;
    auto proc = Read<uintptr_t>(*hp + 8);
    if (!proc || !*proc) return false;
    auto id = Read<uint32_t>(*proc + 148);
    if (!id || *id != *hid) return false;
    // Verified in game 2026-10-11: during a cutscene the handle is live; the flags
    // at +1432/+1384 and the IGC query stayed 0, so the live handle is the signal.
    return true;
}

// Logs every change of the raw inputs too, so a missed cutscene can be diagnosed.
void GameBridge::PollCinematic() {
    // The IGC half must run on a game fiber.
    if (igcObjPtr_ && FiberHookActive() && !igcQueued_) {
        igcQueued_ = true;
        RunOnGameFiber([this] {
            igcQueued_ = false;
            auto obj = Read<uintptr_t>(igcObjPtr_);
            auto arg = Read<uint64_t>(igcArgPtr_);
            igcPlaying_ = (obj && *obj && arg) ? CallIgcQuery(*obj, *arg) : 0;
        });
    }
    char raw[160] = "no manager";
    if (auto mgr = cinematicMgrPtr_ ? Read<uintptr_t>(cinematicMgrPtr_) : std::nullopt; mgr && *mgr) {
        auto hp = Read<uintptr_t>(*mgr + 0xA8);
        auto hid = Read<uint32_t>(*mgr + 0xB0);
        uintptr_t proc = 0; uint32_t pid = 0; uint8_t fa = 0, fb = 0;
        if (hp && *hp) if (auto p = Read<uintptr_t>(*hp + 8)) proc = *p;
        if (proc) { if (auto v = Read<uint32_t>(proc + 148)) pid = *v; if (auto v = Read<uint8_t>(proc + 1432)) fa = *v; if (auto v = Read<uint8_t>(proc + 1384)) fb = *v; }
        snprintf(raw, sizeof(raw), "handle %s id %u/%u flags %u,%u igc %d", proc ? "live" : "none",
                 hid ? *hid : 0, pid, fa, fb, igcPlaying_.load());
    }
    if (cineRaw_ != raw) { Log("cinematic raw: %s", raw); cineRaw_ = raw; }
    // The handle drops for ~0.5 s between shots; hold "playing" 1.5 s after it ends.
    ULONGLONG t = GetTickCount64();
    if (rawCinematic() || igcPlaying_ == 1) cineSeen_ = t;
    int now = (cineSeen_ && t - cineSeen_ < 1500) ? 1 : 0;
    cinePlaying_ = now != 0;
    if (now != cineState_) {
        if (cineState_ != -1) Log("cinematic: %s", now ? "started" : "ended");
        cineState_ = now;
    }
}

namespace {
// The fixed rvas below are those of the April 2025 exe (PE timestamp 0x67ED75F7). For the 2025-07 exe (0x687DF976,
// patch 1.6) they are translated with src/mod/build_map_687DF976.h, made by comparing the two exes (tools/binmap):
// an rva that is not in the table is unknown and is never guessed. On any other build only script natives are
// relocated, by their registered names (native_reloc), and everything else stays off.
uintptr_t BuildRva(uint32_t rva) {
    static const ModuleRange mod = MainModule();
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(mod.base + reinterpret_cast<const IMAGE_DOS_HEADER*>(mod.base)->e_lfanew);
    const uint32_t ts = nt->FileHeader.TimeDateStamp;
    if (ts == 0x67ED75F7) return mod.base + rva;
    if (ts == kBuildMapTo && g_buildMap) {
        static bool announced = false;
        if (!announced) { announced = true; Log("build map: exe %08X, fixed rvas of the %08X exe are translated (%zu in the table)", ts, kBuildMapFrom, sizeof(kBuildMap) / sizeof(kBuildMap[0])); }
        const BuildMapEntry* end = kBuildMap + sizeof(kBuildMap) / sizeof(kBuildMap[0]);
        const BuildMapEntry* it = std::lower_bound(kBuildMap, end, rva, [](const BuildMapEntry& e, uint32_t r) { return e.oldRva < r; });
        if (it != end && it->oldRva == rva) return mod.base + it->newRva;
    }
    return RelocatedNative(rva);
}
using BoolArgFn = bool (*)(uint64_t);
using LookupFn = uintptr_t (*)(uint64_t);
int SafeBoolCall(uintptr_t f, uint64_t a) { __try { return reinterpret_cast<BoolArgFn>(f)(a) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; } }
uintptr_t SafeLookup(uintptr_t f, uint64_t a) { __try { return reinterpret_cast<LookupFn>(f)(a); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }
} // namespace

// spawn-character-devmenu.cpp (rva 0x441CE0): gate IsDebugMemoryAvailable (rva 0x122D520),
// list = ScriptManager lookup (rva 0x1353DF0) of 0x83B038A657C850A5:
// {u32 count; entry* (40 bytes: +8 category id, +24 required levels, +32 names)}.
void GameBridge::QueueSpawnListDump() {
    RunOnGameFiber([] {
        uintptr_t gate = BuildRva(0x122D520), lookup = BuildRva(0x1353DF0);
        if (!gate || !lookup) { Log("spawnlist: exe build differs, skipped"); return; }
        Log("spawnlist: debug memory available = %d", SafeBoolCall(gate, 0));
        uintptr_t list = SafeLookup(lookup, 0x83B038A657C850A5ull);
        Log("spawnlist: list %p", reinterpret_cast<void*>(list));
        if (!list) return;
        auto count = Read<uint32_t>(list);
        auto entries = Read<uintptr_t>(list + 8);
        if (!count || !entries) return;
        Log("spawnlist: %u categories", *count);
        for (uint32_t i = 0; i < *count && i < 40; ++i) {
            uintptr_t e = *entries + 40ull * i;
            std::string head = StringsIn(e, 40);
            std::string names;
            if (auto nl = Read<uintptr_t>(e + 32); nl && *nl) {
                auto nc = Read<uint32_t>(*nl);
                auto arr = Read<uintptr_t>(*nl + 8);
                for (uint32_t k = 0; nc && arr && k < *nc && names.size() < 500; ++k)
                    if (auto np = Read<uintptr_t>(*arr + 16ull * k)) names += " " + TextAt(*np);
                if (nc) names = "(" + std::to_string(*nc) + ")" + names;
            }
            std::string levels;
            if (auto ll = Read<uintptr_t>(e + 24); ll && *ll) {
                auto lc = Read<uint32_t>(*ll);
                auto arr = Read<uintptr_t>(*ll + 8);
                for (uint32_t k = 0; lc && arr && k < *lc && levels.size() < 200; ++k)
                    if (auto lp = Read<uintptr_t>(*arr + 16ull * k)) levels += " " + TextAt(*lp);
            }
            Log("spawnlist[%u]:%s levels[%s ] names %s", i, head.c_str(), levels.c_str(), names.c_str());
        }
    }, true);
}

// Layout from NetGameManager::GetStartSpawnerId (rva 0x953390): Level+256 -> spawner
// table {+8 EntitySpawner** array, +16 int count}; spawner+88 = name id (get-spawner-name).
void GameBridge::DumpSpawners(const std::string& filter) {
    auto lv = readLevels();
    size_t total = 0, shown = 0;
    for (auto& [sid, level] : lv) {
        auto tab = Read<uintptr_t>(level + 256);
        if (!tab || !*tab) continue;
        auto arr = Read<uintptr_t>(*tab + 8);
        auto cnt = Read<int32_t>(*tab + 16);
        if (!arr || !*arr || !cnt || *cnt <= 0 || *cnt > 20000) continue;
        total += *cnt;
        for (int32_t i = 0; i < *cnt; ++i) {
            auto sp = Read<uintptr_t>(*arr + 8ull * i);
            if (!sp || !*sp) continue;
            auto nameId = Read<uint64_t>(*sp + 88);
            std::string strs = StringsIn(*sp, 0x180);
            std::string hay = Lower(strs);
            if (!filter.empty() && hay.find(filter) == std::string::npos) continue;
            if (shown++ >= 60) continue;
            Log("spawner: level %s #%d %p id %016llx%s", levelName(sid, level).c_str(), i, reinterpret_cast<void*>(*sp),
                nameId ? static_cast<unsigned long long>(*nameId) : 0ull, strs.c_str());
        }
    }
    Log("spawners: %zu in %zu levels, %zu matched '%s'", total, lv.size(), shown, filter.c_str());
}

namespace {
using NativeFn = uint64_t* (*)(uint64_t* ret, int argc, uint64_t* argv, void* ctx);
int CallNative(uintptr_t f, int argc, uint64_t* argv, uint64_t* ret) {
    __try { reinterpret_cast<NativeFn>(f)(ret, argc, argv, nullptr); return 1; }
    __except (RecordFault(GetExceptionInformation())) { return 0; }
}
// Catching a native's fault does not make it harmless: its argument list stays registered with the script system
// (+0x1C454D0 opens it, +0x1C45570 closes it) and the game breaks there later, in some other native (live 2026-12-22).
// So a faulting native is a bug to fix here; name it once.
int SafeNative(uintptr_t f, int argc, uint64_t* argv, uint64_t* ret) {
    if (!f) return 0;   // not in this exe: calling it raised a fault for nothing (v8, 17:30:01)
    if (CallNative(f, argc, argv, ret)) return 1;
    static std::atomic<uintptr_t> last{0};
    if (last.exchange(f) != f) Log("native: +0x%llx FAULTED (argc %d); the game may break later in a script call",
        static_cast<unsigned long long>(f - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))), argc);
    return 0;
}
uint64_t Fnv1a(const std::string& s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : s) { h ^= c; h *= 0x100000001b3ull; }
    return h;
}
} // namespace

// Script natives are fn(ret, argc, argv, ctx): argv is an array of 8-byte script values,
// symbols are FNV-1a ids (see c-spawn-npc, rva 0x626240, and its arg iterator rva 0x1C3F180).
void GameBridge::QueueNativeCall(const std::string& lineIn) {
    bool inScript = !lineIn.empty() && lineIn[0] == '!';
    std::string line = inScript ? lineIn.substr(1) : lineIn;
    std::istringstream in(line);
    std::string rvaText; in >> rvaText;
    // "native [!]@npc-move-to sid:dina ..." calls a script native by its registered name on any build;
    // "native [!]63F0E0 ..." keeps using the April 2025 rva (translated by BuildRva).
    uintptr_t fn = (!rvaText.empty() && rvaText[0] == '@') ? NativeByName(rvaText.substr(1))
                                                          : BuildRva(static_cast<uint32_t>(std::stoul(rvaText, nullptr, 16)));
    if (!fn) { Log("native: %s is not available on this exe build, skipped", rvaText.c_str()); return; }
    std::vector<uint64_t> args;
    std::string a, desc;
    while (in >> a) {
        desc += " " + a;
        if (a.rfind("sid:", 0) == 0) args.push_back(Fnv1a(a.substr(4)));
        else args.push_back(std::stoull(a, nullptr, 0));
    }
    args.resize(args.size() + 8, 0);   // tolerate optional args read past argc
    int argc = static_cast<int>(args.size() - 8);
    auto task = [fn, args, argc, desc, rvaText]() mutable {
        uint64_t ret[4] = {};
        int ok = SafeNative(fn, argc, args.data(), ret);
        if (ok) Log("native %s(%s ) -> 0x%llx", rvaText.c_str(), desc.c_str(), static_cast<unsigned long long>(ret[0]));
        else Log("native %s(%s ) FAULT 0x%08lX at %p", rvaText.c_str(), desc.c_str(), g_faultCode, reinterpret_cast<void*>(g_faultAddr));
    };
    if (inScript) RunInScriptContext(task); else RunOnGameFiber(task, true);
}

namespace {
// Process::GetName (vtable +40), used by the engine in "Npc '%s' ..." messages.
using NameFn = const char* (*)(uintptr_t self);
const char* RawProcessName(uintptr_t proc) {
    __try {
        uintptr_t vt = *reinterpret_cast<uintptr_t*>(proc);
        return reinterpret_cast<NameFn>(*reinterpret_cast<uintptr_t*>(vt + 40))(proc);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
std::string ProcessName(uintptr_t proc) {
    const char* n = RawProcessName(proc);
    return n ? TextAt(reinterpret_cast<uintptr_t>(n)) : std::string("?");
}
} // namespace

void GameBridge::QueueProcess(uintptr_t procIn, bool here, float metres) {
    RunOnGameFiber([this, procIn, here, metres] {
        static const ModuleRange mod = MainModule();
        uintptr_t proc = procIn;
        auto vt = Read<uintptr_t>(proc);
        // c-spawn-npc returns a handle node, like the player handle: process = *(node + 8).
        if (!vt || *vt < mod.base || *vt >= mod.base + mod.size) {
            auto inner = Read<uintptr_t>(proc + 8);
            if (inner && *inner) { proc = *inner; vt = Read<uintptr_t>(proc); }
        }
        auto id = Read<uint32_t>(proc + 0x94);
        auto pos = Read<Vec3>(proc + offPos_);
        uintptr_t pl = follow(player_);
        auto me = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
        Log("proc %p '%s': vtable +0x%llx id %u pos %.2f %.2f %.2f, %.1f m from player", reinterpret_cast<void*>(proc), ProcessName(proc).c_str(),
            vt ? static_cast<unsigned long long>(*vt - mod.base) : 0ull, id ? *id : 0, pos ? pos->x : 0, pos ? pos->y : 0,
            pos ? pos->z : 0, (pos && me) ? Distance(*pos, *me) : -1.f);
        if (!here || !me || !vt) return;
        auto q = Read<Quat>(pl + offRot_);
        float yaw = q ? YawFromQuat(*q) : 0.f;
        Vec3 t = {me->x + std::cos(yaw) * metres, me->y + 0.2f, me->z - std::sin(yaw) * metres};
        alignas(16) float locator[8] = {t.x, t.y, t.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
        bool ok = CallNpcTeleport(proc, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
        auto after = Read<Vec3>(proc + offPos_);
        Log("proc %p: teleport %.0f m beside player to %.2f %.2f %.2f %s; now at %.2f %.2f %.2f", reinterpret_cast<void*>(proc), metres,
            t.x, t.y, t.z, ok ? "sent" : "FAILED", after ? after->x : 0, after ? after->y : 0, after ? after->z : 0);
    });
}

// Must run on a game fiber (calls the get-spawner native, rva 0xD45850).
uintptr_t GameBridge::spawnedProcessOnFiber(const std::string& spawner) {
    uintptr_t getSpawner = BuildRva(0xD45850);
    if (!getSpawner) return 0;
    uint64_t argv[8] = {Fnv1a(spawner)};
    uint64_t ret[4] = {};
    if (!SafeNative(getSpawner, 1, argv, ret) || !ret[0]) return 0;
    auto node = Read<uintptr_t>(ret[0] + 96);
    auto hid = Read<uint32_t>(ret[0] + 104);
    if (!node || !*node || !hid || !*hid) return 0;
    auto p = Read<uintptr_t>(*node + 8);
    if (!p || !*p) return 0;
    auto id = Read<uint32_t>(*p + 148);
    return (id && *id == *hid) ? *p : 0;
}

// Spawner "already spawned" check (rva 0x650960) reads the handle at spawner+96/+104.
void GameBridge::QueueSpawned(const std::string& spawner, bool here, float metres) {
    RunOnGameFiber([this, spawner, here, metres] {
        uintptr_t proc = spawnedProcessOnFiber(spawner);
        if (!proc) { Log("spawned: %s has no live process", spawner.c_str()); return; }
        Log("spawned: %s -> process %p", spawner.c_str(), reinterpret_cast<void*>(proc));
        QueueProcess(proc, here, metres);
    }, true);
}

// npc-move-to(npc-name, bound-frame*, int motion, int goal, symbol, bool, bool, symbol).
// The worker (rva 0x640020) rejects motion >= 3 and off-navmesh targets, and only
// "waits" inside a script context, so calling it from the mod just starts the move.
void GameBridge::QueueMoveTo(const std::string& npcName, float metres, int motion, int goal, bool inScript) {
    // Script context makes the command owned by the borrowed script thread (it may be
    // cancelled when that thread moves on); without one the command has no owner.
    std::function<void()> task = [this, npcName, metres, motion, goal] {
        uintptr_t fn = BuildRva(0x63F0E0);
        uintptr_t pl = follow(player_);
        auto me = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
        auto q = pl ? Read<Quat>(pl + offRot_) : std::nullopt;
        if (!fn || !me) { Log("moveto: not available"); return; }
        float yaw = q ? YawFromQuat(*q) : 0.f;
        Vec3 t = {me->x + std::cos(yaw) * metres, me->y, me->z - std::sin(yaw) * metres};
        alignas(16) float locator[8] = {t.x, t.y, t.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
        alignas(16) uint8_t binding[64] = {};
        alignas(16) uint8_t bf[128] = {};
        reinterpret_cast<BindingDefaultFn>(fnBindingDefault_)(binding);
        reinterpret_cast<BoundFrameCtorFn>(fnBoundFrameCtor_)(bf, locator, binding);
        uint64_t argv[16] = {Fnv1a(npcName), reinterpret_cast<uint64_t>(bf), static_cast<uint64_t>(motion), static_cast<uint64_t>(goal), 0, 0, 0, 0};
        uint64_t ret[4] = {};
        int ok = SafeNative(fn, 8, argv, ret);
        Log("moveto: %s -> %.2f %.2f %.2f motion %d goal %d: %s ret 0x%llx", npcName.c_str(), t.x, t.y, t.z, motion, goal,
            ok ? "called" : "FAULT", static_cast<unsigned long long>(ret[0]));
    };
    if (inScript) RunInScriptContext(task); else RunOnGameFiber(task, true);
}

namespace {
using ArgIterInitFn = void* (*)(void* it, int argc, uint64_t* argv, void* ctx, int minArgs);
using NpcArgFn = uintptr_t (*)(void* it, int advance, char quiet);
uintptr_t SafeNpcArg(uintptr_t init, uintptr_t reader, uint64_t sid) {
    __try {
        alignas(16) uint8_t it[128] = {};
        uint64_t argv[4] = {sid};
        reinterpret_cast<ArgIterInitFn>(init)(it, 1, argv, nullptr, 1);
        return reinterpret_cast<NpcArgFn>(reader)(it, 1, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return ~uintptr_t(0); }
}
} // namespace

void GameBridge::QueueResolveNpcArg(const std::string& name) {
    RunOnGameFiber([this, name] {
        uintptr_t init = BuildRva(0x1C3F180), reader = BuildRva(0x3FF7D0);
        if (!init || !reader) return;
        uintptr_t npc = SafeNpcArg(init, reader, Fnv1a(name));
        if (npc == ~uintptr_t(0)) { Log("npcarg: %s faulted", name.c_str()); return; }
        auto id = npc ? Read<uint32_t>(npc + 0x94) : std::nullopt;
        Log("npcarg: '%s' -> Npc %p id %u name '%s'", name.c_str(), reinterpret_cast<void*>(npc), id ? *id : 0,
            npc ? ProcessName(npc).c_str() : "");
    }, true);
}

// SsContext (ss-context.cpp): per-job slot 5 or a global default (getter rva 0x1D91F80);
// +896 current stack index; entry i at +8+56*i: group instance, +16+56*i: thread instance.
void GameBridge::QueueScriptContextReport() {
    RunInScriptContext([] {
        uintptr_t get = BuildRva(0x1D91F80);
        if (!get) return;
        uintptr_t ctx = reinterpret_cast<uintptr_t (*)()>(get)();
        auto idx = Read<int32_t>(ctx + 896);
        int i = idx ? *idx : -9;
        auto grp = (i >= 0 && i < 16) ? Read<uintptr_t>(ctx + 8 + 56ull * i) : std::nullopt;
        auto thr = (i >= 0 && i < 16) ? Read<uintptr_t>(ctx + 16 + 56ull * i) : std::nullopt;
        Log("scriptctx: ctx %p index %d group %p thread %p%s", reinterpret_cast<void*>(ctx), i,
            reinterpret_cast<void*>(grp ? *grp : 0), reinterpret_cast<void*>(thr ? *thr : 0),
            grp && *grp ? StringsIn(*grp, 0x80).c_str() : "");
    });
}

void GameBridge::QueuePlayerLinks() {
    RunOnGameFiber([this] {
        static const ModuleRange mod = MainModule();
        uintptr_t pl = follow(player_);
        if (!pl) return;
        auto isProcess = [&](uintptr_t q) {
            auto vt = Read<uintptr_t>(q);
            return vt && *vt >= mod.rdata && *vt < mod.rdata + mod.rdataSize && Read<uint32_t>(q + 0x94);
        };
        int shown = 0;
        for (uint32_t off = 0; off < 0x400 && shown < 40; off += 8) {
            auto q = Read<uintptr_t>(pl + off);
            if (!q || *q < 0x10000 || *q == pl || !isProcess(*q)) continue;
            ++shown;
            auto vt = Read<uintptr_t>(*q);
            Log("links: player+0x%X -> %p vt +0x%llx '%s'%s", off, reinterpret_cast<void*>(*q),
                vt ? static_cast<unsigned long long>(*vt - mod.base) : 0ull, ProcessName(*q).c_str(), StringsIn(*q, 0x100).c_str());
        }
        Log("links: %d process pointers in player+0..0x400", shown);
    });
}

namespace {
// PropInventory at Player+11264 (player-set-prop-visible, rva 0xDBCF70):
// def(i) rva 0x1E1D050, object(i) rva 0x1E1D2D0. DrawControl of an object: rva 0x1AFD810;
// hide all meshes rva 0x147ECD0(dc, -1, 0), show rva 0x1484610(dc, -1, 0).
using PropAtFn = uintptr_t (*)(uintptr_t inv, uint32_t idx);
using DrawCtlFn = uintptr_t (*)(uintptr_t obj);
using MeshVisFn = void (*)(uintptr_t dc, uint64_t mask, uint64_t zero);
int SafeSetObjectVisible(uintptr_t obj, bool visible) {
    __try {
        uintptr_t dc = reinterpret_cast<DrawCtlFn>(BuildRva(0x1AFD810))(obj);
        if (!dc) return 0;
        // Show takes a fourth argument, the meshes to show, as SafeShowMeshes says: without it whatever r9 held decided, and
        // the story's Dina came back from the swap without chest and arms (user, logs a9ca41b7 and d92a1464).
        if (visible) reinterpret_cast<void (*)(uintptr_t, uint64_t, uint64_t, uint64_t)>(BuildRva(0x1484610))(dc, 0xFFFFFFFFull, 0, 0xFFFFFFFFull);
        else reinterpret_cast<MeshVisFn>(BuildRva(0x147ECD0))(dc, 0xFFFFFFFFull, 0);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
uintptr_t SafePropObject(uintptr_t inv, uint32_t idx) {
    __try {
        if (!reinterpret_cast<PropAtFn>(BuildRva(0x1E1D050))(inv, idx)) return 0;
        return reinterpret_cast<PropAtFn>(BuildRva(0x1E1D2D0))(inv, idx);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return ~uintptr_t(0); }
}
} // namespace

namespace {
using WalkCb = char (*)(uintptr_t proc, uintptr_t ctx);
using WalkFn = void (*)(uintptr_t mgr, uintptr_t root, WalkCb cb, uintptr_t ctx, int flags);
struct WalkState { bool visible; int count; uintptr_t root; Vec3 nearPos; float radius; int seen; std::string* names;
                   bool capture; std::vector<uint32_t>* captured; const std::vector<uint32_t>* ids; };
char VisibilityVisitor(uintptr_t proc, uintptr_t ctx) {
    auto* st = reinterpret_cast<WalkState*>(ctx);
    ++st->seen;
    if (!proc || proc == st->root) return 1;
    if (st->radius > 0) {   // attachables list: only objects sitting on the player
        auto p = Read<Vec3>(proc + 0x130);
        if (!p || Distance(*p, st->nearPos) > st->radius) return 1;
        // ...and one of the player's: ids captured while the companion stood apart
        // (owner handles are not stored in these objects; checked in game).
        auto id = Read<uint32_t>(proc + 148);
        if (!id) return 1;
        if (st->capture) { st->captured->push_back(*id); }
        else if (st->ids && std::find(st->ids->begin(), st->ids->end(), *id) == st->ids->end()) return 1;
    }
    if (SafeSetObjectVisible(proc, st->visible) == 1) {
        ++st->count;
        if (st->names && st->names->size() < 300) *st->names += " " + ProcessName(proc);
    }
    return 1;
}
int SafeWalk(uintptr_t walk, uintptr_t mgr, uintptr_t root, WalkState* st) {
    __try { reinterpret_cast<WalkFn>(walk)(mgr, root, &VisibilityVisitor, reinterpret_cast<uintptr_t>(st), 0); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int SafeWalk(uintptr_t walk, uintptr_t mgr, uintptr_t root, WalkState*, WalkCb cb, uintptr_t ctx) {
    __try { reinterpret_cast<WalkFn>(walk)(mgr, root, cb, ctx, 0); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
} // namespace

namespace {
// Hide the real Dina's attachables by owner. The objects store no owner handle (attachowners, 2026-11-02), but each
// sits on its owner: cloth exactly on the character, held gear and the mask within about 1.3 m. An object belongs to
// the nearest of Dina, the player and the clone; ambiguous ones stay as they are, so the player's own cloth is safe.
int SafeMeshCounts(uintptr_t proc, int* total, int* visible, uintptr_t* arrOut, std::string* bits);
int SafeApplyMeshMask(uintptr_t proc, uint32_t mask, int total);
// Which of a thing's meshes are seen now (bit i = mesh i), and how many it has; nothing when none is.
uint32_t SeenMeshes(uintptr_t proc, int* total) {
    int t = 0, v = 0; uintptr_t arr = 0; uint32_t mask = 0; *total = 0;
    if (SafeMeshCounts(proc, &t, &v, &arr, nullptr) != 1 || !arr) return 0;
    *total = t;
    for (int i = 0; i < t && i < 32; ++i) if (Read<uint8_t>(arr + 912ull * i + 900).value_or(0)) mask |= 1u << i;
    return mask;
}
struct OwnerHide {
    Vec3 pos[3]; bool has[3];       // 0 Dina, 1 player, 2 clone
    std::unordered_map<uint32_t, int>* cache;
    int seen = 0, hid = 0, kept = 0, skipped = 0;
    std::string* names; uint64_t sig = 0;
    std::unordered_map<uint32_t, uint32_t>* done = nullptr;   // ids of what was hidden, and which of its meshes were seen
    const std::unordered_set<uintptr_t>* others = nullptr;   // cloth that the players' own lists name: never hers, however near they stand
};
struct GearShow { const std::unordered_map<uint32_t, uint32_t>* ids; int n = 0; };
char GearShowVisitor(uintptr_t proc, uintptr_t ctx) {
    auto* st = reinterpret_cast<GearShow*>(ctx);
    if (const auto id = proc ? Read<uint32_t>(proc + 148) : std::nullopt; id) if (const auto had = st->ids->find(*id); had != st->ids->end() && had->second) {
        int total = 0; SeenMeshes(proc, &total);
        st->n += SafeApplyMeshMask(proc, had->second, total) > 0;
    }
    return 1;
}
char OwnerHideVisitor(uintptr_t proc, uintptr_t ctx) {
    auto* st = reinterpret_cast<OwnerHide*>(ctx);
    if (!proc) return 1;
    ++st->seen;
    auto p = Read<Vec3>(proc + 0x130);
    auto id = Read<uint32_t>(proc + 148);
    if (!p || !id) return 1;
    float d[3];
    for (int i = 0; i < 3; ++i) d[i] = st->has[i] ? Distance(*p, st->pos[i]) : 1e9f;
    int nr = 0;
    for (int i = 1; i < 3; ++i) if (d[i] < d[nr]) nr = i;
    float second = 1e9f;
    for (int i = 0; i < 3; ++i) if (i != nr && d[i] < second) second = d[i];
    if (st->others) {
        if (st->others->count(proc)) { st->done->erase(*id); ++st->kept; return 1; }
        // The clone stands where she stands: what is new could be of either, so it waits until they are apart.
        if (st->has[2] && !st->done->count(*id) && d[0] >= 0.05f && Distance(st->pos[0], st->pos[2]) < 1.2f) { ++st->skipped; return 1; }
    }
    int owner = -1;
    if (st->others && st->done->count(*id)) owner = 0;
    else if (d[nr] < 0.05f) owner = nr;                                   // cloth: exactly on its character
    else if (d[nr] < 1.8f && second - d[nr] > 0.5f) owner = nr;    // clear
    auto c = st->cache->find(*id);
    if (owner >= 0) (*st->cache)[*id] = owner;
    else if (c != st->cache->end()) owner = c->second;                   // seen clearly before
    else if (d[nr] < 1.8f && nr == 0 && second - d[nr] > 0.2f) owner = 0;
    if (owner != 0) { if (owner > 0) ++st->kept; else if (d[nr] < 1.8f) ++st->skipped; return 1; }
    int total = 0; const uint32_t seen = st->done ? SeenMeshes(proc, &total) : 0;
    if (SafeSetObjectVisible(proc, false) == 1) {
        ++st->hid;
        if (st->done) { if (seen) (*st->done)[*id] = seen; else st->done->emplace(*id, 0u); }
        st->sig = st->sig * 1099511628211ull + *id;
        if (st->names && st->names->size() < 300) *st->names += " " + ProcessName(proc) + "@" + std::to_string(int(d[0] * 100) / 100.0f).substr(0, 4);
    }
    return 1;
}
} // namespace

namespace {
// attachowners: for every attachable, report where it sits and which offsets hold a pointer (or a
// pointer to a struct holding one) to Dina, the player or the clone. Research for the owner link.
struct OwnerScan { uintptr_t who[3]; const char* tag[3]; uint32_t ids[3]; int n; };
char OwnerVisitor(uintptr_t proc, uintptr_t ctx) {
    auto* sc = reinterpret_cast<OwnerScan*>(ctx);
    if (!proc) return 1;
    ++sc->n;
    std::string hits;
    for (uint32_t off = 0; off < 0x300 && hits.size() < 400; off += 8) {
        auto v = Read<uintptr_t>(proc + off);
        if (!v || !*v) continue;
        for (int i = 0; i < 3; ++i) {
            if (!sc->who[i]) continue;
            if (*v == sc->who[i]) { hits += " +" + std::to_string(off) + "=" + sc->tag[i]; continue; }
            if (*v < 0x10000) continue;
            for (uint32_t o2 = 0; o2 < 0x100; o2 += 8) {
                auto w = Read<uintptr_t>(*v + o2);
                if (w && *w == sc->who[i]) { hits += " +" + std::to_string(off) + "->+" + std::to_string(o2) + "=" + sc->tag[i]; break; }
            }
        }
    }
    auto id = Read<uint32_t>(proc + 148);
    auto p = Read<Vec3>(proc + 0x130);
    Log("attachowners: %s id %u pos %.1f %.1f %.1f:%s", ProcessName(proc).c_str(), id ? *id : 0, p ? p->x : 0.f, p ? p->y : 0.f,
        p ? p->z : 0.f, hits.c_str());
    return 1;
}
} // namespace

// The partner's reported spot is far from this PC's own player: another area or level (11-02 11:30: B stood in the
// tunnels at -423 / 38 while A's spot was -67 / -205, sections said "same", and the clone teleported into the void and
// fell 300 m, again every 19 s). Hysteresis: far above [clone] FarMetres, near again below two thirds of it.
bool GameBridge::PartnerFar() {
    Vec3 tgt; bool have;
    { std::lock_guard lk(cloneMu_); tgt = cloneTarget_; have = cloneHasTarget_; }
    uintptr_t p0 = PlayerProcess(0);
    auto me = p0 ? Read<Vec3>(p0 + offPos_) : std::nullopt;
    bool valid = have && me && WorldSpotUsable(*me, &tgt) && WorldSpotUsable(tgt, &*me);
    float d = valid ? Distance(tgt, *me) : 0.f;
    bool wasFar = partnerDistance_.isFar_;
    bool isFar = partnerDistance_.Update(GetTickCount64(), d, cloneFarMetres_, valid);
    if (isFar != wasFar) Log("clone: partner is %.0f m from this PC's player: %s", d, isFar ? "another area, clone hidden, not driven or spawned" : "close again");
    return isFar;
}

void GameBridge::StartCollisionTest() { collMin_ = 1e9f; collTestUntil_ = GetTickCount64() + 10000; Log("collisiontest: measuring for 10 s"); }

// Collision test helper: the left-stick value that walks this PC's own player straight at her clone. Stick forward
// walks along the camera, so the stick angle is the bearing to the clone minus the camera yaw (aimYaw_, read from the
// camera's reticle ray every 100 ms). Nothing is moved; send the logged line to cmd.txt.
void GameBridge::QueueFacePartner() {
    RunOnGameFiber([this] {
        uintptr_t p0 = PlayerProcess(0), p1 = PlayerProcess(1);
        auto me = p0 ? Read<Vec3>(p0 + offPos_) : std::nullopt;
        auto cl = p1 ? Read<Vec3>(p1 + offPos_) : std::nullopt;
        if (!me || !cl) { Log("facepartner: no player 0 or no clone"); return; }
        float dx = cl->x - me->x, dz = cl->z - me->z, dist = std::sqrt(dx * dx + dz * dz);
        float cam = aimYaw_.load(), rel = std::atan2(dx, dz) - cam;
        int sx = static_cast<int>(std::sin(rel) * 32767.f), sy = static_cast<int>(std::cos(rel) * 32767.f);
        Log("facepartner: clone %.2f m away, bearing %.2f, camera yaw %.2f; walk at her: stick l %d %d %d", dist, std::atan2(dx, dz), cam, sx, sy,
            static_cast<int>(std::clamp(dist / 2.f, 0.5f, 6.f) * 1000.f));
    }, true);
}

void GameBridge::QueueKillClone() { RemoveCloneForLoad(99); }

void GameBridge::QueueAttachOwners() {
    RunOnGameFiber([this] {
        uintptr_t walk = BuildRva(0x1448C10);
        auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
        uintptr_t b = findBuddyOnFiber();
        if (!walk || !mgr || !*mgr || !b) return;
        OwnerScan sc{{b, follow(player_), PlayerProcess(1)}, {"dina", "player", "clone"}, {}, 0};
        for (int i = 0; i < 3; ++i) {
            auto p = sc.who[i] ? Read<Vec3>(sc.who[i] + offPos_) : std::nullopt;
            Log("attachowners: %s %llx pos %.1f %.1f %.1f", sc.tag[i], static_cast<unsigned long long>(sc.who[i]), p ? p->x : 0.f, p ? p->y : 0.f, p ? p->z : 0.f);
        }
        for (uint32_t off : {512u, 528u}) {
            auto r = Read<uintptr_t>(*mgr + off);
            if (!r || !*r) continue;
            Log("attachowners: list +%u", off);
            __try { reinterpret_cast<WalkFn>(walk)(*mgr, *r, &OwnerVisitor, reinterpret_cast<uintptr_t>(&sc), 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) { Log("attachowners: walk faulted"); }
        }
    }, true);
}

int GameBridge::WalkSubtreeSetVisible(uintptr_t root, bool visible, bool quiet) {
    uintptr_t walk = BuildRva(0x1448C10);
    auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
    if (!walk || !mgr || !*mgr) return -1;
    WalkState st{visible, 0, root, {}, 0.f, 0, nullptr, false, nullptr, nullptr};
    if (!SafeWalk(walk, *mgr, root, &st)) return -2;
    // Attachables (flashlight, holstered guns) hang off ProcessMgr+512/+528, not the player.
    auto me = Read<Vec3>(root + offPos_);
    std::string names;
    for (uint32_t off : {512u, 528u}) {
        auto r = Read<uintptr_t>(*mgr + off);
        if (!r || !*r || !me) continue;
        // Capture the player's attachments only while the companion is not on her spot.
        uintptr_t b = findBuddyOnFiber();
        auto bp = b ? Read<Vec3>(b + offPos_) : std::nullopt;
        bool companionClose = bp && Distance(*bp, *me) < 3.f;
        bool capture = !companionClose;
        if (capture && off == 512u) playerAttachIds_.clear();
        WalkState a{visible, 0, 0, *me, 2.0f, 0, &names, capture, &playerAttachIds_, &playerAttachIds_};
        SafeWalk(walk, *mgr, *r, &a);
        st.count += a.count;
        if (!quiet) Log("visible: attachables +%u: %d seen, %d of the player's%s%s", off, a.seen, a.count, capture ? " (captured)" : "", names.c_str());
        names.clear();
    }
    return st.count;
}

void GameBridge::QueueShowAllAttachables() {
    RunOnGameFiber([this] {
        uintptr_t walk = BuildRva(0x1448C10);
        auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
        if (!walk || !mgr || !*mgr) return;
        int total = 0;
        for (uint32_t off : {512u, 528u}) {
            auto r = Read<uintptr_t>(*mgr + off);
            if (!r || !*r) continue;
            WalkState a{true, 0, 0, {}, 0.f, 0, nullptr, false, nullptr, nullptr};
            SafeWalk(walk, *mgr, *r, &a);
            total += a.count;
        }
        Log("visible: %d attachables shown", total);
    }, true);
}

void GameBridge::QueueDemeanorNames() {
    RunOnGameFiber([this] {
        uintptr_t b = findBuddyOnFiber();
        if (!b) return;
        auto n = Read<uint32_t>(b + 7776);
        std::string out;
        for (uint32_t i = 0; n && i < *n && i < 16; ++i) {
            auto def = Read<uintptr_t>(b + 7784 + 8ull * i);
            auto name = def && *def ? Read<uintptr_t>(*def) : std::nullopt;
            out += " " + std::to_string(i) + "=" + (name ? TextAt(*name) : std::string("-"));
        }
        Log("demeanors: %u:%s", n ? *n : 0, out.c_str());
    });
}

// Natives: player-is-crouched? rva 0xC9DF90, player-is-prone? 0xC9E260, player-is-aiming? 0xC9DEC0.
void GameBridge::PollStance() {
    if (stanceQueued_) return;
    stanceQueued_ = true;
    RunOnGameFiber([this] {
        stanceQueued_ = false;
        if (!PlayerProcess(0)) { stance_ = 0; aiming_ = false; return; }
        uint64_t argv[4] = {}, ret[4] = {};
        int st = 0;
        if (SafeNative(BuildRva(0xC9E260), 0, argv, ret) && ret[0]) st = 2;
        else if ((ret[0] = 0, SafeNative(BuildRva(0xC9DF90), 0, argv, ret)) && ret[0]) st = 1;
        ret[0] = 0;
        bool aim = SafeNative(BuildRva(0xC9DEC0), 0, argv, ret) && ret[0];
        stance_ = st;
        aiming_ = aim;
    }, true);
}

// player-is-firing? (rva 0xB92990) and player-get-target (rva 0xC9C070, the name id of what
// the player aims at; 0 when nothing). Polled every 100 ms so a single tap is seen.
void GameBridge::PollFiring() {
    if (firingQueued_.exchange(true)) return;
    RunOnGameFiber([this] {
        firingQueued_ = false;
        if (!PlayerProcess(0)) { firing_ = false; ownWeapon_ = 0; return; }
        uint64_t argv[4] = {}, ret[4] = {};
        bool firing = SafeNative(BuildRva(0xB92990), 0, argv, ret) && (ret[0] & 0xFF);
        firing_ = firing;
        // Aim direction (camera-get-dir-through-reticle 0x407A70: a boxed vector through the
        // player's camera manager, Player+21800 index), sent to the other PC for the clone's aim.
        ret[0] = 0;
        if (SafeNative(BuildRva(0x407A70), 0, argv, ret) && ret[0]) {
            if (auto d = Read<Vec3>(ret[0])) {
                float h = std::sqrt(d->x * d->x + d->z * d->z);
                if (h > 1e-4f || std::fabs(d->y) > 1e-4f) { aimYaw_ = std::atan2(d->x, d->z); aimPitch_ = std::atan2(d->y, h); }
            }
        }
        // Weapon in hand for the clone on the other PC (core/weaponsync.h): the aimed throwable while one is up
        // (player-get-aimed-grenade 0xC9B110), else get-player-weapon-id (0xC8F1D0).
        ret[0] = 0;
        uint64_t aimedGrenade = SafeNative(BuildRva(0xC9B110), 0, argv, ret) ? ret[0] : 0;
        ret[0] = 0;
        uint64_t inHand = SafeNative(BuildRva(0xC8F1D0), 0, argv, ret) ? ret[0] : 0;
        uint64_t w = aimedGrenade ? aimedGrenade : inHand;
        if (w != ownWeapon_.exchange(w)) Log("weapon: own player now holds %016llx%s", static_cast<unsigned long long>(w), aimedGrenade ? " (aimed throwable)" : "");
        if (uint32_t th = PlayerThrows(0); th != lastThrowsLogged_) { lastThrowsLogged_ = th; Log("weapon: own player threw (%u so far), holding %016llx", th, static_cast<unsigned long long>(w)); }
        if (!shotCounter_.Update(firing, GetTickCount64())) return;
        ret[0] = 0;
        uint64_t target = SafeNative(BuildRva(0xC9C070), 0, argv, ret) ? ret[0] : 0;
        shotTarget_ = target;
        shots_ = shotCounter_.shots;
        ULONGLONG t = GetTickCount64();
        if (t - lastTargetLog_ > 1000) { lastTargetLog_ = t; Log("shots: fired (%u so far), target %016llx", shotCounter_.shots, static_cast<unsigned long long>(target)); }
    }, true);
}

// load-level (native rva 0xD4D170) takes a C string (the package name): it builds a
// WantLoadInfo (sub_141AAED90 caches the string, hashes it) and calls
// LoadRegistry::AddWantLoad. Passing a pointer to the hash instead (2026-10-12) read
// garbage as the name and most likely crashed the game. is-level-loaded? (rva 0xD48660)
// takes the id. All .psarc archives, world-rogue included, are open from start-up.
void GameBridge::QueueLoadPackage(const std::string& name, bool load, bool log) {
    RunInScriptContext([name, load, log] {
        uint64_t sid = Fnv1a(name);
        uint64_t ret[4] = {};
        if (load) {
            uint64_t argv[8] = {reinterpret_cast<uint64_t>(name.c_str())};
            bool ok = SafeNative(BuildRva(0xD4D170), 1, argv, ret);
            if (log) Log("loadpkg: request '%s' ok=%d ret=%llx", name.c_str(), ok, ret[0]);
        }
        uint64_t q[8] = {sid};
        uint64_t r2[4] = {};
        bool ok2 = SafeNative(BuildRva(0xD48660), 1, q, r2);
        if (log) Log("loadpkg: '%s' loaded? ok=%d ret=%llx", name.c_str(), ok2, r2[0]);
    });
}

// Actor packages (actor97/*.pak, e.g. dina-player-skel) are wanted with WantLoadInfo
// type 2, as LoadRegistry::AddLevelDependentActors does (sub_141AEDDB0). load-level only
// makes type 1 (level) wants, which never loaded an actor package (2026-10-14).
//   name = StringCache::Cache(g_cache 0x3603798, str)          rva 0x28F2010
//   WantLoadInfo(info, type, name, sid)                          rva 0x1AAEE20
//   LoadRegistry::AddWantLoad(g_registry 0x3603788, info, true)  rva 0x1AEDF40
// Runs in the task-update phase like the other heavy engine calls.
// True if <game>\build\pc\main\actor97.txt lists this actor package. Wanting a name that is
// not a package hits a debug-break in WantLoadInfo::AsyncLoadConstructor ("Asset %s not
// found"): "military-pistol-pelvis" (a mesh part name) crashed the game on 2026-10-14.
static bool IsActorPackage(const std::string& name) {
    static std::vector<std::string> names;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring p = exe; p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"build\\pc\\main\\actor97.txt";
        std::string text;
        if (FILE* f = _wfopen(p.c_str(), L"rb")) {
            char buf[65536]; size_t n;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
            fclose(f);
        }
        std::istringstream ss(text); std::string line;
        while (std::getline(ss, line)) { while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back(); if (!line.empty()) names.push_back(line); }
        std::sort(names.begin(), names.end());
        Log("loadactor: %zu actor packages listed in actor97.txt", names.size());
    }
    return std::binary_search(names.begin(), names.end(), name);
}

void GameBridge::QueueLoadActor(const std::string& name) {
    if (!IsActorPackage(name)) { Log("loadactor: '%s' is not in actor97.txt, refused (would crash)", name.c_str()); return; }
    RunOnGameFiber([name] {
        using CacheFn = const char* (*)(uintptr_t, const char*);
        using InfoFn = void* (*)(void*, int16_t, const char*, uint64_t);
        using AddFn = void (*)(uintptr_t, void*, uint8_t);
        uintptr_t cache = BuildRva(0x3603798), reg = BuildRva(0x3603788);
        auto cachePtr = cache ? Read<uintptr_t>(cache) : std::nullopt;
        auto regPtr = reg ? Read<uintptr_t>(reg) : std::nullopt;
        if (!cachePtr || !*cachePtr || !regPtr || !*regPtr) { Log("loadactor: registry or string cache not found"); return; }
        const char* cached = reinterpret_cast<CacheFn>(BuildRva(0x28F2010))(*cachePtr, name.c_str());
        alignas(16) uint8_t info[64] = {};
        reinterpret_cast<InfoFn>(BuildRva(0x1AAEE20))(info, 2, cached, Fnv1a(name));
        reinterpret_cast<AddFn>(BuildRva(0x1AEDF40))(*regPtr, info, 1);
        Log("loadactor: wanted '%s' (type 2, flags %02x, def %llx)", name.c_str(), info[34],
            static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(info + 16)));
    }, true);
}

// LoadRegistry::RemoveWantLoad(*rva 0x3603788, sid, false), rva 0x1AF1270 (as the particle
// manager unloads its packs). Used to drop the bad type-1 want that load-level made for
// "dina-player-skel", which seems to block the actor (type 2) load of the same name.
void GameBridge::QueueUnwant(const std::string& name, int times) {
    RunOnGameFiber([name, times] {
        using RemoveFn = void (*)(uintptr_t, uint64_t, uint8_t);
        auto regPtr = Read<uintptr_t>(BuildRva(0x3603788));
        if (!regPtr || !*regPtr) { Log("unwant: registry not found"); return; }
        // Wants may be reference counted: keepload re-added the type-1 want ~200 times.
        for (int i = 0; i < times; ++i) reinterpret_cast<RemoveFn>(BuildRva(0x1AF1270))(*regPtr, Fnv1a(name), 0);
        Log("unwant: removed wants for '%s' x%d", name.c_str(), times);
    }, true);
}

// Player look swap to No Return's playable Dina. Wants her 12 actor packages (type 2, see
// QueueLoadActor), then polls player-request-set-look-id (native rva 0xCA1880) once a
// second: it returns 0 and changes nothing until every package the look needs is loaded.
// Never use load-level (type 1) on these names: a type-1 want on "dina-player-skel"
// left that package unloadable for the rest of the session (2026-10-14).
void GameBridge::StartLookSwap(const std::string& look, const std::vector<std::string>& packages) {
    // Part lists from bin.psarc dc1/look2/characters.bin (tools/dsar.py), plus the skeleton
    // and backpack-rogue-ellie-base, which the look also needs (it stayed refused without it).
    static const std::map<std::string, std::vector<const char*>> kLooks = {
        {"dina-player", {"dina-player-head", "dina-player-hair", "dina-player-seattle-body", "dina-player-backpack",
                         "dina-player-backpack-gas-can", "dina-player-r-forearm-bandage", "dina-player-l-bicep-bandage",
                         "dina-player-leg-holster-r", "dina-player-hair-cloth", "dina-player-seattle-jacket-cloth",
                         "dina-player-backpack-zip-cloth"}},
        {"dina-player-no-jacket", {"dina-player-head", "dina-player-hair", "dina-player-no-jacket-body", "dina-player-backpack",
                         "dina-player-backpack-gas-can", "dina-player-no-jacket-r-forearm-bandage",
                         "dina-player-no-jacket-l-bicep-bandage", "dina-player-leg-holster-r", "dina-player-hair-cloth",
                         "dina-player-backpack-zip-cloth"}},
        {"dina-player-patrol", {"dina-player-head", "dina-player-patrol-hair", "dina-player-patrol-body", "dina-player-backpack",
                         "dina-player-backpack-gas-can", "dina-player-patrol-r-forearm-bandage",
                         "dina-player-patrol-l-bicep-bandage", "dina-player-patrol-glove", "dina-player-leg-holster-r",
                         "dina-player-side-strand-cloth", "dina-player-backpack-zip-cloth"}},
        {"dina-player-patrol-no-jacket", {"dina-player-head", "dina-player-patrol-hair", "dina-player-patrol-no-jacket-body",
                         "dina-player-backpack", "dina-player-backpack-gas-can", "dina-player-patrol-no-jacket-r-forearm-bandage",
                         "dina-player-patrol-no-jacket-l-bicep-bandage", "dina-player-patrol-hand", "dina-player-leg-holster-r",
                         "dina-player-side-strand-cloth", "dina-player-vest-zipper-cloth", "dina-player-backpack-zip-cloth"}},
    };
    const auto slot = ReadCloneSlot(0);
    if (!slot.Live() || deferSetup_) { Log("look: no stable local player, skipped"); return; }
    auto job = std::make_shared<LookJob>();
    job->guard = {slot.node, slot.id, taskChangeAt_.load(), GetTickCount64()};
    job->look = look;
    if (!packages.empty()) {
        // Only actor packages can be wanted (QueueLoadActor refuses the rest), so only
        // those are waited on.
        for (const auto& p : packages) if (IsActorPackage(p)) job->packages.push_back(p);
    } else {
        auto it = kLooks.find(look);
        if (it == kLooks.end()) { Log("look: no package list for '%s'", look.c_str()); return; }
        job->packages = {"dina-player-skel", "backpack-rogue-ellie-base"};
        for (const char* p : it->second) job->packages.push_back(p);
    }
    if (job->packages.empty()) { Log("look: no validated actor packages"); return; }
    CancelLookSwap();
    lookJob_ = job;
    for (const auto& p : job->packages) QueueLoadActor(p);
    ourLevels_.insert(ourLevels_.end(), job->packages.begin(), job->packages.end());
    ownPkgs_ = job->packages; ownHold_ = {Fnv1a(look), 0}; ownHeld_ = true;
    HoldPackages(true, ownPkgs_);
    Log("look: wanting %zu packages for '%s', player ID %u", job->packages.size(), look.c_str(), slot.id);
}

// Player look state (RE 2026-10-14, sub_140DBB470/sub_140DBB490/sub_140DAB290):
//   +384   current look id
//   +21032 requested base look (player-request-set-look-id writes it)
//   +21040 pending look; applied by sub_140DAB290 once sub_140DB1950 says its packages are
//          ready, then cleared. A request whose packages never load stays pending forever.
//   +21048 keep-state flag, +21049 look locked by a player state (sub_140DBB680, set from
//          the controller at rva 0xB71D70)
// The engine keeps players in a table of {Process*, id} at rva 0x411A510 (GetPlayer =
// entry 0, sub_140DA5C30(i) = entry i). The Factions code spawns one per NetPlayerTracker
// (sub_140DB4340 stores entry [index]); story mode only fills 0. spawn-player (0xCAA920)
// builds the spawn info from the checkpoint's player data (global rva 0x35F71A0, 0x2080 per
// character, index from sub_141B6E4C0/sub_14105E5E0) and calls SpawnPlayer(out, 0, art, 0, 0, info).
namespace {
int SafeSpawnPlayer(uintptr_t fn, uint8_t* out, unsigned index, const char* art, uint8_t* info) {
    using Fn = uint64_t (*)(uint8_t*, unsigned, const char*, uint64_t, uint64_t, uint8_t*);
    __try { reinterpret_cast<Fn>(fn)(out, index, art, 0, 0, info); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_faultCode = GetExceptionCode(); return 0; }
}
// Diagnostic only: query the same checkpoint selector as spawn-player, without
// initializing inventory, spawning a player, or modifying the checkpoint table.
int SafeInspectSpawnInfo(uint8_t* dst, int* index) {
    using GetFn = uint64_t (*)(uint64_t, uint64_t, uint64_t);
    using IdxFn = int (*)(uint64_t, uint64_t);
    __try {
        uint64_t mgr = reinterpret_cast<GetFn>(BuildRva(0x1B6E4C0))(BuildRva(0x9334570), 0, 0);
        if (!mgr) return 0;
        *index = reinterpret_cast<IdxFn>(BuildRva(0x105E5E0))(mgr, 0);
        uint8_t* table = *reinterpret_cast<uint8_t**>(BuildRva(0x35F71A0));
        if (!table || *index < 0 || *index > 63) return 0;
        SIZE_T n = 0;
        return ReadProcessMemory(GetCurrentProcess(), table + 0x2080ull * (*index), dst, 0x2080, &n) && n == 0x2080;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_faultCode = GetExceptionCode(); return -1; }
}
int SafeBuildSpawnInfo(uint8_t* dst) {
    using GetFn = uint64_t (*)(uint64_t, uint64_t, uint64_t);
    using IdxFn = int (*)(uint64_t, uint64_t);
    using InitFn = void (*)(uint8_t*);
    __try {
        uint64_t mgr = reinterpret_cast<GetFn>(BuildRva(0x1B6E4C0))(BuildRva(0x9334570), 0, 0);
        int ci = reinterpret_cast<IdxFn>(BuildRva(0x105E5E0))(mgr, 0);
        uint8_t* table = *reinterpret_cast<uint8_t**>(BuildRva(0x35F71A0));
        if (!table || ci < 0) return -1;
        std::memcpy(dst, table + 0x2080ull * ci, 0x2080);
        alignas(16) uint8_t inv[0x6D0] = {};
        reinterpret_cast<InitFn>(BuildRva(0xAB04F0))(inv);
        std::memcpy(dst + 64, inv, 0x6C8);
        return ci;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_faultCode = GetExceptionCode(); return -2; }
}
} // namespace

// A load is starting (load request hook): remove the clone now, before the load respawns player 0.
// Clone mode spawns her again once our player has been back 5 s.
static std::atomic<unsigned> g_loadRequests{0};
static std::atomic<unsigned> g_loadMode{0};
unsigned LoadRequests() { return g_loadRequests; }
unsigned LoadMode() { return g_loadMode; }
// The game removes a character with its lock held (+0x10) and "being removed" set (+0xC, bit 2), and runs its closing script
// meanwhile. That script is a place where our own work gets its turn, and asking there for the same character to be removed waits for a
// lock this very thread holds: the load never ended (log 776441e9, 10:33:49; user: "clavado ahi en la pantalla de carga").
// 13414C0 in that log's code: test [r15+0Ch],4; or 4; call the character's own closing, all inside the lock.
static bool BeingRemoved(uintptr_t process) { const auto f = process ? Read<uint8_t>(process + 0xC) : std::nullopt; return f && (*f & 4); }
static uintptr_t CloneProcess(unsigned index = 1) {   // 0: our own player
    const uintptr_t entry = BuildRva(0x411A510) + 16 * index; const auto node = Read<uintptr_t>(entry); const auto id = Read<uint32_t>(entry + 8);
    const auto proc = node && *node && id && *id ? Read<uintptr_t>(*node + 8) : std::nullopt; return proc && *proc && Read<uint32_t>(*proc + 148) == id ? *proc : 0;
}
std::string GameBridge::LoadState() {
    const uintptr_t her = CloneProcess(); char t[160];
    snprintf(t, sizeof t, "the clone %s, our work in the game's scripts %s", !her ? "is gone" : BeingRemoved(her) ? "is STILL being removed" : "is there", combatQueued_ ? "waits" : "runs");
    return t;
}
// 1 removed, 0 not possible, 2 the game is at it already.
static int KillClone() {
    if (BeingRemoved(CloneProcess())) return 2;
    uint64_t k[8] = {Fnv1a("player-2")}, kr[4] = {};
    return SafeNative(BuildRva(0xD4BB40), 1, k, kr) && kr[0] ? 1 : 0;   // kill-entity
}
// Loading a save from the pause menu (mode 4): our player is gone within 6 ms of the request, and the game's scripts, where our own
// removal waits for its turn, come 95 ms later. Both times she was still there, the game's own removal of her after him went wrong:
// it hung (776441e9, 10:33:49), and it closed on its own check "FixedSizeHeap::Free dataIn == pHeapBlock" (323b7a3d, 11:08:34).
// Whenever she went first (modes 1 and 5) the load was fine. So here she goes inside the request, before the game hears of it.
// The game's removal of one character, the one kill-entity ends in (0xD4F0F4), and what it checks before (0x13414EC).
struct Fns { uintptr_t kill = 0, manager = 0; };
static Fns FindRemoval() {   // apart: MSVC takes no __try next to objects to clean up
    const auto image = MainModule(); const auto call = [&](uintptr_t at) -> uintptr_t { const auto op = Read<uint8_t>(at); const auto d = Read<int32_t>(at + 1); const uintptr_t to = op && *op == 0xE8 && d ? at + 5 + *d : 0; return to >= image.text && to < image.text + image.textSize ? to : 0; };
    const uintptr_t native = NativeByName("kill-entity"), body = native ? call(native + 0x13) : 0;
    return body ? Fns{call(body + 0x134), call(body + 0xE4)} : Fns{};
}
static const Fns& Removal() { static const Fns f = FindRemoval(); return f; }
static const char* KillCloneNow() {
    const Fns& f = Removal();
    const uintptr_t her = CloneProcess();
    if (!her) return "there is no clone";
    if (BeingRemoved(her)) return "the game is at it already";
    if (!f.kill || !f.manager) return "NOT possible: the game's removal was not recognised";
    if (!RunsOnGameFiber()) return "NOT possible: this is not one of the game's own threads";
    __try {
        const uintptr_t m = reinterpret_cast<uintptr_t (*)(uint32_t, uint32_t)>(f.manager)(0x13, 0);
        // 13414EC: cmp byte [rax+40h],0; jne on: it is SET while a removal is allowed. v8.47 had it the wrong way round and did nothing.
        if (!m || !*reinterpret_cast<const uint8_t*>(m + 0x40)) return "NOT possible: the game allows no removal now";
        reinterpret_cast<void (*)(uintptr_t)>(f.kill)(her);
    } __except (GetExceptionCode() == EXCEPTION_BREAKPOINT ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return "FAULTED"; }   // its own checks stay its own
    return BeingRemoved(her) || !CloneProcess() ? "removed, before the game goes on" : "asked, but she is still there";
}
void RemoveCloneForLoad(unsigned mode) {
    if (mode != 99) { ++g_loadRequests; g_loadMode = mode; }
    ReleaseClonePackages();
    Log("load request: mode %u, removing the clone in the script context", mode);   // 11-02: loads at 09:33 and 11:25 logged nothing; is the hook reached?
    if (mode == 4) {
        // Read only: what a player does when removed (its +0x1C0), and the way from there to the check that failed (log 323b7a3d).
        static bool said = false; if (const uintptr_t her = CloneProcess(); her && !std::exchange(said, true)) {
            const auto image = MainModule(); const auto table = Read<uintptr_t>(her); const auto closing = table ? Read<uintptr_t>(*table + 0x1C0) : std::nullopt;
            for (const uintptr_t at : {closing.value_or(0), image.base + 0xB0E094, image.base + 0xB0F0BA, image.base + 0x4B5C3D}) {
                DWORD64 owner = 0; const auto* f = at >= image.text && at < image.text + image.textSize ? RtlLookupFunctionEntry(at, &owner, nullptr) : nullptr;
                if (f && owner == image.base) LogCodeOnce("player-removed", image.base + f->BeginAddress, 6144);
            }
        }
        const uintptr_t own = CloneProcess(0); const bool his = !own || BeingRemoved(own);
        Log("load: at once: the clone: %s%s", KillCloneNow(), his ? " (our player was gone already)" : "");
    }
    RunInScriptContext([mode] {
        uint64_t argv[8] = {Fnv1a("player-2")}, ret[4] = {};
        if (BeingRemoved(CloneProcess())) { Log("load: the game starts a load (mode %u) and is removing the clone itself; left to it", mode); return; }
        if (!SafeNative(BuildRva(0xD3BA00), 1, argv, ret) || !(ret[0] & 0xFF)) { Log("load request: mode %u, no clone entity to remove", mode); return; }   // entity-exists?
        Log("load: the game starts a load (mode %u); clone removed first: %s", mode, KillClone() ? "yes" : "FAILED");
    });
}

// Player 1's table entry still holds a handle whose process is gone: a clone removed without a level load
// since. Spawning into it faulted and froze the game (PC A 10-21 08:04:57, after a hand-run kill-entity).
CloneSlot GameBridge::ReadCloneSlot(unsigned index) {
    const auto entry = BuildRva(0x411A510) + 16ull * index;
    auto node = Read<uintptr_t>(entry);
    auto id = Read<uint32_t>(entry + 8);
    if (!node || !id) return {};
    if (!*node) return {0, 0, *id, 0, true};
    auto proc = Read<uintptr_t>(*node + 8);
    if (!proc) return {};
    auto pid = *proc ? Read<uint32_t>(*proc + 148) : std::optional<uint32_t>(0);
    if (!pid) return {};
    return {*node, *proc, *id, *pid, true};
}

bool GameBridge::PlayerSlotHeld(unsigned index) {
    uintptr_t tab = BuildRva(0x411A510);
    auto node = Read<uintptr_t>(tab + 16ull * index);
    return node && *node && !PlayerProcess(index);
}

uintptr_t GameBridge::PlayerProcess(unsigned index, CloneSlot* validated) {
    if (validated) *validated = {};
    uintptr_t tab = BuildRva(0x411A510);
    auto node = Read<uintptr_t>(tab + 16ull * index);
    auto id = Read<uint32_t>(tab + 16ull * index + 8);
    if (!node || !*node || !id || !*id) return 0;
    auto proc = Read<uintptr_t>(*node + 8);
    if (!proc || !*proc) return 0;
    auto pid = Read<uint32_t>(*proc + 148);   // the handle is live while the ids match (GetPlayer does the same)
    if (!pid || *pid != *id) return 0;
    if (validated) *validated = {*node, *proc, *id, *pid, true};
    return *proc;
}

void GameBridge::QueuePlayerBeside(unsigned index, float metres) {
    RunOnGameFiber([this, index, metres] {
        uintptr_t p0 = PlayerProcess(0), p = PlayerProcess(index);
        auto me = p0 ? Read<Vec3>(p0 + offPos_) : std::nullopt;
        auto q = p0 ? Read<Quat>(p0 + offRot_) : std::nullopt;
        if (!p || !me) { Log("playertp: no player %u or no player 0", index); return; }
        float yaw = q ? YawFromQuat(*q) : 0.f;
        Vec3 at = {me->x + std::cos(yaw) * metres, me->y + 0.2f, me->z - std::sin(yaw) * metres};
        bool ok = engineTeleport(p, at, yaw);
        Log("playertp: player %u to %.2f %.2f %.2f: %s", index, at.x, at.y, at.z, ok ? "sent" : "FAILED");
    }, true);
}

// set-all-meshes-visible (rva 0xD54D00) on a process pointer: draw control = sub_141AFD810(p),
// show = sub_141484610(dc, -1, 0). Player 1's meshes came up hidden (head and props only).
namespace {
// The show function takes a 4th argument, a bit mask of which meshes to show (bit i = mesh i of
// the draw control). We called it with 3, so the mask was whatever r9 held: some meshes were never
// shown. That is the clone's missing torso and arms (2026-10-19). Hide takes no mask.
int SafeShowMeshes(uintptr_t proc, bool visible) {
    using DcFn = uintptr_t (*)(uintptr_t);
    using ShowFn = void (*)(uintptr_t, uint32_t, uint64_t, uint32_t);
    using HideFn = void (*)(uintptr_t, uint32_t, uint64_t);
    __try {
        uintptr_t dc = reinterpret_cast<DcFn>(BuildRva(0x1AFD810))(proc);
        if (!dc) return 0;
        if (visible) reinterpret_cast<ShowFn>(BuildRva(0x1484610))(dc, 0xFFFFFFFFu, 0, 0xFFFFFFFFu);
        else reinterpret_cast<HideFn>(BuildRva(0x147ECD0))(dc, 0xFFFFFFFFu, 0);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// Draw control meshes (sub_141484610): count at dc+20, entries of 912 bytes at *(dc+8), visibility
// bits at entry+900. Returns -1 on a fault; total and visible counts out.
int SafeApplyMeshMask(uintptr_t proc, uint32_t mask, int total) {
    // Whole-set hide, then show the masked meshes: the game's own two calls (a per-mesh hide faulted, 11:37).
    using DcFn = uintptr_t (*)(uintptr_t);
    using ShowFn = void (*)(uintptr_t, uint32_t, uint64_t, uint32_t);
    using HideFn = void (*)(uintptr_t, uint32_t, uint64_t);
    __try {
        uintptr_t dc = reinterpret_cast<DcFn>(BuildRva(0x1AFD810))(proc);
        if (!dc) return 0;
        uintptr_t arr = *reinterpret_cast<uintptr_t*>(dc + 8);
        int changed = 0;
        for (int i = 0; i < total && i < 32; ++i) if ((((mask >> i) & 1) != 0) != (*reinterpret_cast<uint8_t*>(arr + 912ull * i + 900) != 0)) ++changed;
        if (!changed) return 0;
        reinterpret_cast<HideFn>(BuildRva(0x147ECD0))(dc, 0xFFFFFFFFu, 0);
        reinterpret_cast<ShowFn>(BuildRva(0x1484610))(dc, 0xFFFFFFFFu, 0, mask);
        return changed;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int SafeMeshCounts(uintptr_t proc, int* total, int* visible, uintptr_t* arrOut = nullptr, std::string* bits = nullptr) {
    using DcFn = uintptr_t (*)(uintptr_t);
    __try {
        uintptr_t dc = reinterpret_cast<DcFn>(BuildRva(0x1AFD810))(proc);
        if (!dc) return 0;
        uint32_t n = *reinterpret_cast<uint32_t*>(dc + 20);
        uintptr_t arr = *reinterpret_cast<uintptr_t*>(dc + 8);
        int vis = 0;
        for (uint32_t i = 0; i < n && i < 64; ++i) {
            uint8_t f = *reinterpret_cast<uint8_t*>(arr + 912ull * i + 900), g = *reinterpret_cast<uint8_t*>(arr + 912ull * i + 902);
            if (f) ++vis;
            if (bits) {
                uint64_t id = *reinterpret_cast<uint64_t*>(arr + 912ull * i + 0x18);   // the mesh's name id
                char t[48]; snprintf(t, sizeof(t), " %u:%s:%016llx", i, f ? "on" : "off", static_cast<unsigned long long>(id)); *bits += t;
            }
        }
        if (arrOut) *arrOut = arr;
        *total = static_cast<int>(n); *visible = vis;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
} // namespace

// player-request-set-look-id (0xCA1880) ends in sub_140DBB470(player, look sid, 0, 1, 1) on
// GetPlayer(); this calls it on player <index> instead.
namespace {
int SafeSetLook(uintptr_t player, uint64_t look) {
    using Fn = void (*)(uintptr_t, uint64_t, uint64_t, uint8_t, uint8_t);
    __try { reinterpret_cast<Fn>(BuildRva(0xDBB470))(player, look, 0, 1, 1); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
} // namespace

void GameBridge::QueuePlayerLook(unsigned index, const std::string& look) {
    RunInScriptContext([this, index, look] {
        uintptr_t p = PlayerProcess(index);
        if (!p) { Log("playerlook: no player %u", index); return; }
        int r = SafeSetLook(p, Fnv1a(look));
        Log("playerlook: player %u look '%s': %s", index, look.c_str(), r ? "requested" : "FAULT");
    });
}

// Player+21796 = the player's joypad (net-get-joypad-from-player, 0x9B1340: engine joypad slot =
// 2 + (value != 0)); Player+21800 = player index. Live: player 0 has 0/0, the spawned player 1/1.
void GameBridge::QueuePlayerJoypad(unsigned index, int joypad) {
    RunOnGameFiber([this, index, joypad] {
        uintptr_t p = PlayerProcess(index);
        if (!p) { Log("playerjoy: no player %u", index); return; }
        auto was = Read<int32_t>(p + 21796);
        bool ok = SafeWrite(p + 21796, &joypad, 4);
        // The joypad controller (Player+12264, made in Player::CreateControllers with the player
        // index) keeps its own copy: controller+304 -> +428 (sub_140CB6460).
        auto ctrl = Read<uintptr_t>(p + 12264);
        auto sub = ctrl && *ctrl ? Read<uintptr_t>(*ctrl + 304) : std::nullopt;
        auto subWas = sub && *sub ? Read<int32_t>(*sub + 428) : std::nullopt;
        bool ok2 = sub && *sub && SafeWrite(*sub + 428, &joypad, 4);
        Log("playerjoy: player %u joypad %d -> %d %s; controller copy %d -> %s", index, was ? *was : -1, joypad, ok ? "set" : "FAILED",
            subWas ? *subWas : -1, ok2 ? "set" : "not found");
    }, true);
}

void GameBridge::WantCloneLook(const std::vector<std::string>& packages) {
    clonePkgs_.clear();
    for (const auto& p : packages) if (IsActorPackage(p)) clonePkgs_.push_back(p);
    for (const auto& p : clonePkgs_) QueueLoadActor(p);
    if (!OnlyOurs(clonePkgs_, ourLevels_)) ourLevels_.insert(ourLevels_.end(), clonePkgs_.begin(), clonePkgs_.end());
    clonePackages_.Reset();
    if (clonePkgs_.empty()) Log("clone: no validated actor packages, preload blocked");
    Log("clone: wanting %zu actor packages for the clone's look", clonePkgs_.size());
}

// The game empties its whole wish list and writes it again, without ours, when it believes the player changed region
// (test 13: 3 of 3 disappearances). Right after it does, and before the loader looks at the list, hers go back in.
namespace {
struct HeldSet {   // the files one body wears
    const char* who; std::atomic<bool> on{false}; std::atomic<uint32_t> back{0};
    size_t n=0; uint64_t sids[kWishMost]{}; const char* names[kWishMost]{};   // names: the game's own cached copies, never freed
};
std::mutex g_heldMu;
HeldSet g_heldClone{"clone"}, g_heldOwn{"our own player"};
void RestoreWishes() {
    using InfoFn = void* (*)(void*, int16_t, const char*, uint64_t);
    using AddFn = void (*)(uintptr_t, void*, uint8_t);
    for (auto* set : {&g_heldClone, &g_heldOwn}) {
        if (!set->on.load()) continue;
        uint64_t sids[kWishMost]; const char* names[kWishMost]; size_t n;
        { std::lock_guard lk(g_heldMu); n = set->n; std::copy_n(set->sids, n, sids); std::copy_n(set->names, n, names); }
        const uint64_t missing = MissingWishesSafe(BuildRva(0x3603788), sids, n);
        if (!missing) continue;
        const auto reg = Read<uintptr_t>(BuildRva(0x3603788));
        if (!reg || !*reg) return;
        for (size_t i = 0; i < n; ++i) if (missing >> i & 1) {
            alignas(16) uint8_t info[64] = {};
            reinterpret_cast<InfoFn>(BuildRva(0x1AAEE20))(info, 2, names[i], sids[i]);
            reinterpret_cast<AddFn>(BuildRva(0x1AEDF40))(*reg, info, 1);
        }
        ++set->back;
    }
}
}
void GameBridge::HoldPackages(bool own, const std::vector<std::string>& packages) {
    if (!RegionHookInstall(&RestoreWishes)) Log("clone: packages cannot be held through a region change");
    RunOnGameFiber([own, packages] {
        const auto cache = Read<uintptr_t>(BuildRva(0x3603798));
        if (!cache || !*cache) return;
        auto& set = own ? g_heldOwn : g_heldClone;
        const char* names[kWishMost]; uint64_t sids[kWishMost]; size_t n = 0, left = 0;
        for (const auto& p : packages) if (IsActorPackage(p)) {
            if (n == kWishMost) { ++left; continue; }
            names[n] = reinterpret_cast<const char* (*)(uintptr_t, const char*)>(BuildRva(0x28F2010))(*cache, p.c_str()); sids[n++] = Fnv1a(p);
        }
        { std::lock_guard lk(g_heldMu); set.n = n; std::copy_n(sids, n, set.sids); std::copy_n(names, n, set.names); }
        set.on = n != 0;
        Log("hold: %zu packages of %s kept through region changes%s", n, set.who, left ? " (too many, some NOT)" : "");
    }, true);
}
namespace { void ReleaseClonePackages() { g_heldClone.on = false; } }
bool GameBridge::ClonePackagesHeld() const { return g_heldClone.on.load(); }
void GameBridge::HoldClonePackages() { HoldPackages(false, clonePkgs_); }
// The mod's own thread: what the hook did, when our own look's files are kept, and a second chance should the hook be missing.
void GameBridge::TickHeldPackages(unsigned long long now) {
    for (auto* set : {&g_heldClone, &g_heldOwn})
        if (const auto n = set->back.exchange(0)) Log("hold: the game emptied its package list, those of %s put back at once (x%u)", set->who, n);
    if (now - lastWishCheck_ < 100) return;
    lastWishCheck_ = now;
    const auto body = ReadCloneSlot(0);
    using Act = OwnLookHold::Act;
    // The job says what the asked look became; +21040 is a look the game has accepted and not put on yet.
    if (lookJob_ && lookJob_->guard.applied) ownHold_.look = lookJob_->guard.applied;
    const uint64_t current = body.Live() ? Read<uint64_t>(body.process + 384).value_or(0) : 0;
    const bool changing = body.Live() && ((lookJob_ && lookJob_->active) || Read<uint64_t>(body.process + 21040).value_or(1));
    switch (ownHold_.Poll(now, body.Live(), current, changing, ownHeld_)) {
    case Act::Hold: ownHeld_ = true; for (const auto& p : ownPkgs_) QueueLoadActor(p); HoldPackages(true, ownPkgs_); break;
    case Act::Release: ownHeld_ = false; g_heldOwn.on = false; Log("hold: packages of our own player no longer kept (the body is gone or looks different)"); break;
    case Act::None: break;
    }
    if (!ownHeld_) g_heldOwn.on = false;   // also when the request to hold ran after the release
    if (now - lastRewish_ < 500) return;
    for (auto* set : {&g_heldClone, &g_heldOwn}) {
        if (!set->on.load()) continue;
        uint64_t sids[kWishMost]; size_t n;
        { std::lock_guard lk(g_heldMu); n = set->n; std::copy_n(set->sids, n, sids); }
        if (!MissingWishesSafe(BuildRva(0x3603788), sids, n)) continue;
        lastRewish_ = now;
        Log("hold: packages of %s are no longer wanted, asking again", set->who);
        for (const auto& p : set == &g_heldOwn ? ownPkgs_ : clonePkgs_) QueueLoadActor(p);
    }
}
// Who removes her, with a trap in every thread of the game: it answered its question long ago, and it is set and taken out in the
// middle of a load. Only when asked for ([debug] death_watch).
void GameBridge::WatchCloneSpawn() { if (!deathWatch_) { FaultWatchStart(); return; } DeathWatchArm(BuildRva(0x3603788), BuildRva(0x1AF1270), BuildRva(0x411A510)); }

static bool ActorPackagesReady(const std::vector<std::string>& packages) {
    if (packages.empty()) return false;
    for (const auto& p : packages) {
        uint64_t argv[8] = {Fnv1a(p)}, ret[4] = {};
        if (!SafeNative(BuildRva(0xD48660), 1, argv, ret) || !ret[0]) return false;
    }
    return true;
}

void GameBridge::QueueCloneLookCheck() {
    if (clonePkgsQueued_.exchange(true)) return;
    const auto ticket = clonePackages_.Ticket();
    std::vector<std::string> pkgs = clonePkgs_;
    RunInScriptContext([this, pkgs, ticket] {
        clonePackages_.Complete(ticket, ActorPackagesReady(pkgs));
        clonePkgsQueued_ = false;
    });
}

void GameBridge::QueuePlotState(const std::string& npc) {
    if (plotQueued_.exchange(true)) return;
    RunInScriptContext([this, npc] {
        plotQueued_ = false;
        uint64_t a[8] = {Fnv1a(npc)}, r[4] = {};
        plotScripted_ = SafeNative(BuildRva(0x63C270), 1, a, r) && (r[0] & 0xFF);
        uint64_t b[8] = {Fnv1a(npc)}, r2[4] = {};
        plotAp_ = SafeNative(BuildRva(0x636280), 1, b, r2) ? r2[0] : 0;
    });
}

void GameBridge::QueuePlayerToBuddy(unsigned index) {
    RunOnGameFiber([this, index] {
        uintptr_t p = PlayerProcess(index), b = findBuddyOnFiber();
        auto bp = b ? Read<Vec3>(b + offPos_) : std::nullopt;
        auto q = b ? Read<Quat>(b + offRot_) : std::nullopt;
        if (!p || !bp) return;
        bool ok = engineTeleport(p, *bp, q ? YawFromQuat(*q) : 0.f);
        // The other PC's own player has to come here too, or the drift snap pulls the clone back
        // to where they stood before the plot moment (plotsim 06:32: snapped 6.8 m straight away).
        { std::lock_guard lk(cloneMu_); plotEndPos_ = *bp; plotEndYaw_ = q ? YawFromQuat(*q) : 0.f; }
        cloneFixAt_ = GetTickCount64() + 3000;   // no snap for 5 s while the other player arrives
        plotEndReady_ = true;
        Log("clone mode: player %u moved onto the companion's spot %.1f %.1f %.1f: %s", index, bp->x, bp->y, bp->z, ok ? "sent" : "FAILED");
    }, true);
}

void GameBridge::QueuePlayerShow(unsigned index, bool visible) {
    RunInScriptContext([this, index, visible] {
        uintptr_t p = PlayerProcess(index);
        if (!p) { Log("playershow: no player %u", index); return; }
        if (visible && index == 1 && SwapScene() && !help_.Shown()) { Log("playershow: player 1 stays hidden, the story's Dina has her part"); return; }
        int r = SafeShowMeshes(p, visible);
        // Her cloth (jacket, sleeves: ProcessCharCloth props at Player+11264) is separate objects with their
        // own draw control; they stayed hidden on the clone (props 0/1 visible, 11:40), which is her
        // missing arms. Show them with her.
        int cloth = ShowPlayerProps(p, visible);
        Log("playershow: player %u meshes %s, %d cloth/props %s", index, r == 1 ? (visible ? "set visible" : "hidden") : r == 0 ? "has no draw control" : "FAULT",
            cloth, visible ? "shown" : "hidden");
    });
}

// Weapon natives (tools/native.py): give-player-weapon 0xC8F870 (weapon id, ammo int, bool; sends
// the player process a give-weapon event), get-player-slotted-pistol 0xC8ED20 (no args, the pistol
// id), player-has-weapon? 0xC9C980 (weapon id). All use GetPlayer() for "the player".
// Play straight on the gesture controller, as Player::Active::Update does (0x140AD9565):
// sub_141DDA660(controller = player+0x54F8, out, gesture id, vec4 (zeros here), params = null).
namespace {
int PlayGestureDirect(uintptr_t fn, uintptr_t proc, uint64_t gid) {
    __try {
        uintptr_t gc = *reinterpret_cast<uintptr_t*>(proc + 0x54F8);
        if (!gc) return -1;
        alignas(16) uint8_t out[64] = {};
        alignas(16) float vec[4] = {};
        reinterpret_cast<void (*)(uintptr_t, void*, uint64_t, void*, void*)>(fn)(gc, out, gid, vec, nullptr);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
}

// A process's playing gesture on a layer, as get-currently-playing-gesture (rva 0x7BB0E0) reads it:
// gesture controller = proc vfunc +1168, current id = controller vfunc +136 (out, layer). 0 = none.
static uint64_t GestureOf(uintptr_t proc, int layer, BagG1* sampled = nullptr) {
    if (sampled) *sampled = {};
    __try {
        if (!proc) return 0;
        auto vt = *reinterpret_cast<uintptr_t**>(proc);
        uintptr_t gc = reinterpret_cast<uintptr_t (*)(uintptr_t)>(vt[1168 / 8])(proc);
        if (!gc) return 0;
        auto gvt = *reinterpret_cast<uintptr_t**>(gc);
        uint64_t out[2] = {};
        auto r = reinterpret_cast<uint64_t* (*)(uintptr_t, void*, uint32_t)>(gvt[136 / 8])(gc, out, static_cast<uint32_t>(layer));
        if (!r) return 0;
        const uint64_t value = *r;
        if (sampled) *sampled = BagG1::Returned(value);
        return value;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void LogBagShot(BagShotRow row, const BagShotSample& sample, BagShotEnd end, unsigned seen) {
    if (row == BagShotRow::End) {
        const char* reason = end == BagShotEnd::CycleEnded ? "cycle-ended" : end == BagShotEnd::NewCycle ? "new-cycle" :
                             end == BagShotEnd::TimedOut ? "timeout" : "interrupted";
        Log("bagphaseonce: end=%s sampled[before,intro,hold,close]=%u,%u,%u,%u", reason,
            seen & 1u, (seen >> 1) & 1u, (seen >> 2) & 1u, (seen >> 3) & 1u);
        return;
    }
    const char* label = row == BagShotRow::Before ? "before-open" : row == BagShotRow::Intro ? "intro" :
                        row == BagShotRow::Hold ? "hold" : "close";
    const char* baseQuality = sample.base ? sample.base->status() : "not-sampled";
    char baseId[32] = "-";
    if (sample.base && sample.base->kind == BagG1::Id)
        std::snprintf(baseId, sizeof baseId, "%016llx", static_cast<unsigned long long>(sample.base->id));
    char g1Id[32] = "-";
    if (sample.g1.kind == BagG1::Id)
        std::snprintf(g1Id, sizeof g1Id, "%016llx", static_cast<unsigned long long>(sample.g1.id));
    Log("bagphaseonce: phase=%s t=%llu base_status=%s base_id=%s g1_status=%s g1_id=%s", label,
        static_cast<unsigned long long>(sample.at), baseQuality, baseId, sample.g1.status(), g1Id);
}

// Every 100 ms on a game fiber: this PC's own idle gesture (layer 1) for the state packet, the
// partner's started on the clone (GestureSync), and with gesturelog every layer change.
// Idle gestures (owner 10-20: "wiping nose"): player 0 plays one about every 20 s on layer 1,
// each 2.5-3.6 s; the clone never starts her own.
static uint64_t PlayerStateOf(uintptr_t p);   // below, next to PlayerStanceOf
static uint64_t AnimStateOf(uintptr_t proc, BagG1* sampled = nullptr);
static void AnimLayersOf(uintptr_t proc, char* out, size_t n);
// The medkit. The gesture that plays while the health climbs is sent whatever its layer, moving or not (GestureSync
// only copied idle ones, standing). Every change is logged for the first heals: if the bandage is not a gesture, these
// rows say what it is.
uint64_t GameBridge::WatchHealing(uintptr_t p0, uint64_t state) {
    if (!p0) { ownHealing_ = false; return 0; }
    auto readFloat = [this](const char* native) {
        static std::map<std::string, uintptr_t> fns;
        auto f = fns.find(native);
        if (f == fns.end()) { f = fns.emplace(native, NativeByName(native)).first; if (!f->second) Log("heal: %s not found", native); }
        uint64_t argv[8] = {}, ret[4] = {};
        if (healReadOff_ || !f->second) return NAN;
        if (!SafeNative(f->second, 0, argv, ret)) { healReadOff_ = true; Log("heal: %s failed, not read any more", native); return NAN; }
        float v; const uint32_t bits = static_cast<uint32_t>(ret[0]); std::memcpy(&v, &bits, 4);
        return v;
    };
    const float health = readFloat("get-player-health"), progress = readFloat("player-get-heal-progress");
    const bool was = ownHealing_, is = heal_.Update(GetTickCount64(), progress, health);
    ownHealing_ = is;
    if (is != was) { Log("heal: %s, health %.1f, progress %.3f", is ? "our player heals" : "over", health, progress); healGesture_ = 0; }
    if (!is) return 0;
    uint64_t seen[4] = {state, GestureOf(p0, 0), GestureOf(p0, 1), GestureOf(p0, 2)};
    for (int layer : {2, 1, 3}) if (!healGesture_ && seen[layer]) healGesture_ = seen[layer];
    char layers[sizeof healLayers_]{};
    AnimLayersOf(p0, layers, sizeof layers);
    if (healRows_ < 120 && (std::memcmp(seen, healSeen_, sizeof seen) || std::strcmp(layers, healLayers_))) {
        ++healRows_;
        std::memcpy(healSeen_, seen, sizeof seen); std::memcpy(healLayers_, layers, sizeof layers);
        Log("healtrace: health %.1f progress %.3f state %016llx gestures %016llx %016llx %016llx base %016llx layers%s", health, progress,
            (unsigned long long)seen[0], (unsigned long long)seen[1], (unsigned long long)seen[2], (unsigned long long)seen[3],
            (unsigned long long)AnimStateOf(p0), layers);
    }
    return healGesture_;
}

void GameBridge::PollGestures() {
    if (gesturePollQueued_.exchange(true)) return;
    RunOnGameFiber([this] {
        gesturePollQueued_ = false;
        const auto p0 = PlayerProcess(0);
        const auto p1 = PlayerProcess(1);
        if (bagPhaseOnceRequested_.exchange(false) && !bagPhaseOnce_.active()) {
            bagPhaseOnce_.Arm();
            bagPhaseActor_ = p0;
        }
        if (bagPhaseOnce_.active() && (!gestureLog_ || !p0 || p0 != bagPhaseActor_))
            bagPhaseOnce_.Interrupt(LogBagShot);
        BagG1 observedG1{}; // failure/null stays unavailable; do not change legacy 0 semantics
        ownGesture_ = GestureOf(p0, 1, bagPhaseOnce_.active() ? &observedG1 : nullptr);
        // Own player state for the packet (traversal copying); any entry into "Jump" is kept until the next
        // packet reads it, so a jump shorter than the poll still goes out.
        uint64_t st = PlayerStateOf(p0);
        if (st == kStateJump && ownState_.load() != kStateJump) ownJumpSeen_ = true;
        const bool inventory = st == kInventoryState;
        const bool wasInventory = ownState_.load() == kInventoryState;
        if (inventory != wasInventory) Log("inventory: %s stance %d", inventory ? "open" : "closed", stance_.load());
        ownState_ = st;
        if (st == kStateDoor && ownDoorPrev_ != st) Log("door: our own player opens one, the other PC is told");
        ownDoorPrev_ = st;
        if (const uint64_t hg = WatchHealing(p0, st)) ownGesture_ = hg;
        // Read the local animation graph; never drive the remote inventory UI.
        if (gestureLog_ && p0 && st) {
            if (p0 != bagProcess_) {
                bagProcess_ = p0;
                bagGraph_.Reset();
                bagTraceAfter_ = bagTraceState_ = bagTraceBase_ = 0;
                bagTraceLayers_[0] = 0;
            }
            const auto now = GetTickCount64();
            std::optional<BagG1> shotBase;
            std::optional<BagGraphPhase> shotPhase;
            if (wasInventory && !inventory) bagTraceAfter_ = now + 700;
            if (inventory || now < bagTraceAfter_) {
                char layers[sizeof bagTraceLayers_]{};
                BagG1 sampledBase{};
                const auto base = AnimStateOf(p0, &sampledBase);
                AnimLayersOf(p0, layers, sizeof layers);
                shotBase = sampledBase;
                if (auto phase = bagGraph_.Observe(now, st, base)) {
                    shotPhase = phase;
                    const char* node = *phase == BagGraphPhase::Opening ? "inventory-intro" :
                                       *phase == BagGraphPhase::Loop ? "inventory-loop" : "inventory-outro";
                    (void)node;
                }
                const bool edge = inventory != wasInventory;
                if (edge || st != bagTraceState_ || base != bagTraceBase_ ||
                    std::strcmp(layers, bagTraceLayers_) != 0) {
                    const char* phaseName = shotPhase ? (*shotPhase == BagGraphPhase::Opening ? "inventory-intro" :
                                                         *shotPhase == BagGraphPhase::Loop ? "inventory-loop" : "inventory-outro") :
                                            (edge ? (inventory ? "enter" : "exit") : (inventory ? "inventory" : "tail"));
                    Log("bagtrace: t=%llu phase=%s state=%016llx base_status=%s base=%016llx layers=%s",
                        now, phaseName,
                        static_cast<unsigned long long>(st), sampledBase.status(),
                        static_cast<unsigned long long>(base), layers);
                    bagTraceState_ = st;
                    bagTraceBase_ = base;
                    std::memcpy(bagTraceLayers_, layers, sizeof layers);
                }
            } else {
                bagTraceAfter_ = bagTraceState_ = bagTraceBase_ = 0;
                bagTraceLayers_[0] = 0;
            }
            if (bagPhaseOnce_.active())
                bagPhaseOnce_.Observe({now, observedG1, shotBase}, inventory, shotPhase, LogBagShot);
        } else {
            bagPhaseOnce_.Interrupt(LogBagShot);
            bagProcess_ = 0;
            bagGraph_.Reset();
            bagTraceAfter_ = bagTraceState_ = bagTraceBase_ = 0;
            bagTraceLayers_[0] = 0;
        }
        bool partnerMoving; { std::lock_guard lk(cloneMu_); partnerMoving = cloneTargetMoving_; }
        auto remoteGesture = partnerGesture_.load();
        if (cloneCombat_ && ReleaseGesture(remoteGesture)) remoteGesture = 0;
        // GestureSync (core/gesturesync.h): each partner gesture once, only while they stand.
        if (uint64_t g = gestureSync_.Update(remoteGesture, partnerMoving, p1 ? GestureOf(p1, 1) : 0, cloneGestureSync_ && p1, partnerHealing_)) {
            int r = PlayGestureDirect(BuildRva(0x1DDA660), p1, g);
            Log("clonegesture: the other player started %016llx; the clone plays it%s: %s", static_cast<unsigned long long>(g), partnerHealing_ ? " (medkit)" : "", r == 1 ? "started" : "FAILED");
        }
        if (!gestureLog_ && !inventory && !wasInventory) return;
        uintptr_t ps[2] = {p0, p1};
        for (int i = 0; i < 2; ++i) for (int layer = 0; layer < 3; ++layer) {
            uint64_t g = GestureOf(ps[i], layer);
            if (g != lastGesture_[i][layer]) {
                Log("gesture: player %d layer %d %016llx (was %016llx)", i, layer, static_cast<unsigned long long>(g), static_cast<unsigned long long>(lastGesture_[i][layer]));
                lastGesture_[i][layer] = g;
            }
        }
    });
}

// The backpack's engine side (core/bagmotion.h): the game's own calls, on the clone's own backpack controller. Script
// context only. Used only if the exe holds the very code that was read in the logs, and if the controller is hers.
namespace {
constexpr uintptr_t kBagStartRva = 0xAFA930, kBagActionRva = 0xBBAD70, kBagPushRva = 0x2028660, kBagClearRva = 0x20280A0,
                    kBagBeginRva = 0x2028260, kBagLeaveRva = 0xAFC380, kBagNewRva = 0x122DB10, kBagVtableRva = 0x2C99D98,   // read from our own controller in short run 2
                    kBagLeaveArgRva = 0x2C99578;   // the name the Inventory state passes to leave when it ends
bool BagCodeKnown() {
    static const bool known = [] {
        struct { uintptr_t rva; size_t size; uint64_t sum; } const parts[] = {
            {kBagStartRva, 3033, 0x368e0c1fc86ab6e3ull}, {kBagActionRva, 427, 0xff9a5d0283b0b8e0ull}, {kBagPushRva, 81, 0x60ce6c119dd5da78ull},
            {kBagClearRva, 187, 0x4366d091a11fad6dull}, {kBagLeaveRva, 508, 0x2ee920bc11d87074ull}};
        const auto image = MainModule();
        for (const auto& c : parts) {
            uint64_t h = 0xcbf29ce484222325ull;
            for (size_t o = 0; o < c.size; ++o) {
                const auto b = c.rva + c.size < image.size ? Read<uint8_t>(image.base + c.rva + o) : std::nullopt;
                if (!b) { h = 0; break; }
                h = (h ^ *b) * 0x100000001b3ull;
            }
            if (h != c.sum) { Log("bag: the game's code at +0x%llx is not the known one, nothing will be played", (unsigned long long)c.rva); return false; }
        }
        Log("bag: the game's backpack code is the known one");
        return true;
    }();
    return known;
}
int BagStartCall(uintptr_t ctl) {
    __try { reinterpret_cast<void (*)(uintptr_t)>(MainModule().base + kBagStartRva)(ctl); return 1; }
    __except (RecordFault(GetExceptionInformation())) { return 0; }
}
int BagLeaveCall(uintptr_t ctl) {
    __try {
        const auto base = MainModule().base;
        reinterpret_cast<void (*)(uintptr_t, uint64_t)>(base + kBagLeaveRva)(ctl, *reinterpret_cast<uint64_t*>(base + kBagLeaveArgRva));
        return 1;
    }
    __except (RecordFault(GetExceptionInformation())) { return 0; }
}
int BagClearCall(uintptr_t ctl) {
    __try { reinterpret_cast<void (*)(uintptr_t, int, bool)>(MainModule().base + kBagClearRva)(ctl, 0, true); return 1; }
    __except (RecordFault(GetExceptionInformation())) { return 0; }
}
// The end of +0xAFA930 with another state: clear, begin, new action, push.
int BagPushCall(uintptr_t ctl, uint64_t state) {
    __try {
        const auto base = MainModule().base;
        reinterpret_cast<void (*)(uintptr_t, int, bool)>(base + kBagClearRva)(ctl, 0, true);
        reinterpret_cast<void (*)(uintptr_t, int)>(base + kBagBeginRva)(ctl, 0);
        auto mem = reinterpret_cast<uintptr_t (*)(size_t)>(base + kBagNewRva)(0x58);
        if (!mem) return 0;
        const auto action = reinterpret_cast<uintptr_t (*)(uintptr_t, uint64_t, uintptr_t, bool)>(base + kBagActionRva)(mem, state, ctl + 0x140, false);
        reinterpret_cast<void (*)(uintptr_t, int, uintptr_t)>(base + kBagPushRva)(ctl, 0, action);
        return 1;
    } __except (RecordFault(GetExceptionInformation())) { return 0; }
}
const char* BagName(uint64_t b) { return b == kBagIntro ? " inventory-intro" : b == kBagLoop ? " inventory-loop" : b == kBagOutro ? " inventory-outro" : ""; }
constexpr unsigned kBagHoldMs = 300;   // renewed by every TickBag while she shows it: if the ticks stop, she is free again
class CloneBagEngine : public BagMotionEngine {
    std::function<CloneSlot()> read_;
    bool faulted_ = false;
    uintptr_t Her() const { const auto s = read_(); return s.Live() ? s.process : 0; }
    uintptr_t Controller() const {
        const auto her = Her();
        const auto ctl = her && !faulted_ && BagCodeKnown() ? Read<uintptr_t>(her + 0x2F58) : std::nullopt;
        if (!ctl || !*ctl) return 0;
        const auto vt = Read<uintptr_t>(*ctl), owner = Read<uintptr_t>(*ctl + 0x118);
        if (vt && owner && *vt == MainModule().base + kBagVtableRva && *owner == her) return *ctl;
        Log("bag: controller %llx: table +0x%llx, owner %llx, she is %llx", (unsigned long long)*ctl, (unsigned long long)(vt.value_or(0) - MainModule().base),
            (unsigned long long)owner.value_or(0), (unsigned long long)her);
        return 0;
    }
    bool Did(const char* what, int r) {
        if (!r) { faulted_ = true; Log("bag: %s FAULTED, not used again in this run", what); }
        return r != 0;
    }
public:
    explicit CloneBagEngine(std::function<CloneSlot()> read) : read_(std::move(read)) {}
    bool Live(const CloneSlot& s) override { return s.Live() && SameBody(read_()) == s; }   // s comes from SameBody too
    bool CanStart() override { return PlayerStateOf(Her()) == Fnv1a("Move"); }
    uint64_t Base() override { return AnimStateOf(Her()); }
    bool Start() override {
        const auto c = Controller();
        if (!c) { Log("bag: her backpack controller is not usable"); return false; }
        if (!MoveHoldInstall()) return false;
        MoveHoldTrace(12);
        MoveHold(GetTickCount64() + kBagHoldMs);   // before the call: no Move update may come between
        const bool ok = Did("start", BagStartCall(c));
        Log("bag: the game's start ran on her controller %llx, base now %016llx%s", (unsigned long long)c, (unsigned long long)Base(), BagName(Base()));
        return ok;
    }
    uint64_t Queued() override {   // first action of the queue (fiber_hook.cpp NoteQueue reads the same)
        const auto c = Controller();
        const auto q = c ? Read<uintptr_t>(c + 0x120) : std::nullopt; const auto list = q ? Read<uintptr_t>(*q + 0x120) : std::nullopt;
        const auto a = list ? Read<uintptr_t>(*list) : std::nullopt;
        return a && *a && *a != *list - 8 ? Read<uint64_t>(*a + 0x50).value_or(0) : 0;
    }
    bool Push(uint64_t s) override { const auto c = Controller(); MoveHoldTrace(8); MoveHold(GetTickCount64() + kBagHoldMs); Log("bag: placing%s on her", BagName(s)); return c && Did("placing", BagPushCall(c, s)); }
    bool Clear() override { const auto c = Controller(); return c && Did("clear", BagClearCall(c)); }
    bool Leave() override { const auto c = Controller(); return c && Did("leave", BagLeaveCall(c)); }
    void Note(const char* what, uint64_t id) override {
        const auto her = Her();
        Log("bag: %s (%016llx%s), her state %016llx base %016llx%s", what, (unsigned long long)id, BagName(id), (unsigned long long)PlayerStateOf(her),
            (unsigned long long)AnimStateOf(her), BagName(AnimStateOf(her)));
    }
};
} // namespace

void GameBridge::SetBagVisual(bool on) {
    if (bagWanted_.exchange(on) == on) return;
    ResetBagReceiver();
    if (on && CloneGuarded()) MoveHoldInstall();
    Log("bagvisual: %s", on ? "on" : "off");
}

bool GameBridge::CloneGuarded() {
    return ActiveUpdateHookInstall(BuildRva(0xAD61E0)) && CommandGroupHooksInstall(BuildRva(0x15B6C90), BuildRva(0x15B6D70));
}
// Both full-body states side by side while our own bag is open and shortly after: ours is the control for hers.
void GameBridge::FieldCheckBag(unsigned long long now, uintptr_t p0) {
    if (!p0) return;
    if (PlayerStateOf(p0) == kInventoryState) bagTraceUntil_ = now + 3000;
    if (now >= bagTraceUntil_) return;
    const uint64_t own = AnimStateOf(p0), hers = AnimStateOf(PlayerProcess(1));
    if (own == bagSeen_[0] && hers == bagSeen_[1]) return;
    bagSeen_[0] = own; bagSeen_[1] = hers;
    Log("fieldcheck: bag own %016llx%s, clone %016llx%s", (unsigned long long)own, BagName(own), (unsigned long long)hers, BagName(hers));
}

void GameBridge::FieldCheckMelee(unsigned long long now, uintptr_t p0, const CombatReading& own) {
    if (own.state == kStateMelee) meleeTraceUntil_ = now + 1000;
    if (now >= meleeTraceUntil_) return;
    // get-melee-attack-time-passed is not called: it takes an attack object, not a character, and faulted (see SafeNative).
    static const uintptr_t inAttack = NativeByName("character-in-melee-attack?");
    uint64_t argv[8] = {Fnv1a("player")}, ret[4] = {};
    const int in = inAttack && SafeNative(inAttack, 1, argv, ret) ? int(ret[0] & 0xFF) : -1;
    Log("fieldcheck: melee state %d since-attack %.3f attack %016llx action %016llx in-attack %d base %016llx", own.state == kStateMelee, own.sinceAttack, (unsigned long long)own.attack, (unsigned long long)own.action, in,
        (unsigned long long)AnimStateOf(p0));
}

void GameBridge::SampleClone(unsigned long long now, const CloneSlot& slot, bool present) {
    DeathWatchFollow(slot.node, present);
    if (!present && cloneSampled_) ReleaseClonePackages();
    if (present && !slot.Live()) return;   // being moved in memory this instant (ClonePresence)
    if (present) {
        auto& last = cloneSamples_[(cloneSampleN_ + 31) % 32];
        if (cloneSampled_ && now - last.at < 30) return;
        if (!cloneSampled_) { cloneSampleN_ = 0; for (auto& s : cloneSamples_) s = {}; }
        cloneSampled_ = true;
        const auto p0 = PlayerProcess(0);
        auto& s = cloneSamples_[cloneSampleN_++ % 32];
        s = {now, slot.process, slot.processId, Read<Vec3>(slot.process + offPos_).value_or(Vec3{}),
             p0 ? Read<Vec3>(p0 + offPos_).value_or(Vec3{}) : Vec3{}, PlayerStateOf(slot.process), AnimStateOf(slot.process)};
        return;
    }
    if (!cloneSampled_) return;
    cloneSampled_ = false;
    for (unsigned i = 0; i < 32; ++i) {
        const auto& s = cloneSamples_[(cloneSampleN_ + i) % 32];
        if (s.at) Log("cloneend: -%llu ms proc %p at (%.2f %.2f %.2f) own (%.2f %.2f %.2f) state %016llx base %016llx", now - s.at, reinterpret_cast<void*>(s.process),
            s.pos.x, s.pos.y, s.pos.z, s.own.x, s.own.y, s.own.z, static_cast<unsigned long long>(s.state), static_cast<unsigned long long>(s.base));
    }
    Log("cloneend: slot now id %u process %p process id %u", slot.id, reinterpret_cast<void*>(slot.process), slot.processId);
    // Script natives called on her by name while `prueba` runs: every code address in the native's object, to be
    // looked up in docs/natives_1.6_names.txt.
    const auto exe = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    for (const auto& [obj, count] : NativeTraceDump()) {
        std::string code;
        for (unsigned o = 0; o < 64; o += 8) if (const auto v = Read<uintptr_t>(obj + o); v && *v > exe && *v < exe + 0x3000000) { char b[24]; snprintf(b, sizeof b, " +0x%llx", static_cast<unsigned long long>(*v - exe)); code += b; }
        Log("cloneend: script native called on her %u times:%s", count, code.c_str());
    }
}

void GameBridge::TickBag() {
    if (!BagBusy() || bagQueued_.exchange(true)) return;
    RunInScriptContext([this] {
        bagQueued_ = false;
        const auto now = GetTickCount64();
        if (!bagEngine_) {
            bagEngine_ = std::make_unique<CloneBagEngine>([this] { return ReadCloneSlot(1); });
            bagPlayback_ = std::make_unique<BagMotion>(*bagEngine_);
        }
        const auto slot = ReadCloneSlot(1);
        const auto p0 = PlayerProcess(0);
        const bool body = slot.Live() && p0 && slot.process != p0;
        if (fieldActive_) {
            FieldCheckBag(now, p0);
            if (now >= fieldUntil_) {
                fieldActive_ = false;
                Log("prueba: end");
                OverlayNotify(L"Prueba terminada. Ya podés cerrar el juego.");
            }
        }
        bagPlayback_->Now(now);
        if (bagWanted_) {
            bagActive_ = true;
            // While she is moved in memory her slot has no process for an instant: this tick says nothing about her.
            if (!bagPresence_.Update(slot, now) || slot.Live()) {
                bagReceiver_.Poll(cloneDrive_ && body && CloneGuarded() ? SameBody(slot) : CloneSlot{}, now, *bagPlayback_);
                bagPlayback_->Tick();
            }
        } else if (bagActive_) { bagPlayback_->Stop(); bagPlayback_->Target({}); bagActive_ = false; }
        bagHolds_ = bagPlayback_->Showing();
        MoveHold(bagHolds_ ? GetTickCount64() + kBagHoldMs : 0);
        MoveHoldLog();
    });
}

void GameBridge::QueuePlayGesture(const std::string& who, uint64_t gestureId) {
    RunInScriptContext([who, gestureId] {
        uint64_t argv[8] = {Fnv1a(who), gestureId};
        uint64_t ret[4] = {};
        bool ok = SafeNative(BuildRva(0x187B110), 2, argv, ret);
        Log("gesture: play %016llx on '%s': %s", static_cast<unsigned long long>(gestureId), who.c_str(), ok ? "sent" : "FAULT");
    });
}

// Play a gesture as the debug menu's "Play Gesture" does (sub_1407B8D20): SendEvent sub_14156F870
// (out, from handle, message id (64-bit string id), to handle, 4 args {value, type}) with message
// 0x76422DBE97EDB607 and args (gesture id: type 7 string id, layer: type 2 int). simple-gesture
// sends 0x0663375E248663BE with the gesture id only. Handles are {process+128, process+148}.
namespace {
struct EvArg { int64_t v; int32_t t; int32_t pad; };
int SendGestureEvent(uintptr_t fn, uintptr_t proc, uint64_t msg, uint64_t gid, int layer) {
    __try {
        alignas(16) uint8_t out[32] = {};
        alignas(16) uint64_t from[2] = {0, 0}, to[2] = {*reinterpret_cast<uint64_t*>(proc + 128), *reinterpret_cast<uint32_t*>(proc + 148)};
        EvArg a1{static_cast<int64_t>(gid), 7, 0}, a2{layer, 2, 0}, a3{0, 0, 0}, a4{0, 0, 0};
        if (msg == 0x0663375E248663BEull) { a2 = {0, 0, 0}; }
        reinterpret_cast<void (*)(void*, void*, uint64_t, void*, void*, void*, void*, void*)>(fn)(out, from, msg, to, &a1, &a2, &a3, &a4);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
}

void GameBridge::QueueGestureDirect(unsigned index, uint64_t gestureId) {
    RunOnGameFiber([this, index, gestureId] {
        uintptr_t p = PlayerProcess(index);
        int r = p ? PlayGestureDirect(BuildRva(0x1DDA660), p, gestureId) : -2;
        Log("gesture: direct %016llx on player %u: %s", static_cast<unsigned long long>(gestureId), index, r == 1 ? "called" : r == 0 ? "FAULT" : "no controller");
    });
}

void GameBridge::QueueGestureEvent(unsigned index, uint64_t gestureId, int layer, bool simple) {
    RunOnGameFiber([this, index, gestureId, layer, simple] {
        uintptr_t p = PlayerProcess(index);
        uint64_t msg = simple ? 0x0663375E248663BEull : 0x76422DBE97EDB607ull;
        bool ok = p && SendGestureEvent(BuildRva(0x156F870), p, msg, gestureId, layer);
        Log("gesture: event %016llx %016llx layer %d to player %u: %s", static_cast<unsigned long long>(msg), static_cast<unsigned long long>(gestureId), layer, index, ok ? "sent" : "FAILED");
    });
}

// Section sync: task natives (rva) task-get-current 0xD61110 (node), task-get-current-world-id 0xD61380,
// task-get-current-node-id 0xD611A0, task-get-current-symbol 0xD612F0, task-find 0xD60F60 (a, b) -> node,
// task-play-debug! 0xD61500 (a, b, continue): finds the node like task-find and queues it to play from that
// continue (0 = the task's default start; sub_141C46890 with deferred = 1, picked up by the task manager).
void GameBridge::QueueReadSectionIds() {
    std::string task = taskName_;
    RunInScriptContext([this, task] {
        uint64_t argv[8] = {}, ret[4] = {};
        auto call = [&](uint32_t rva, int argc) { ret[0] = 0; return SafeNative(BuildRva(rva), argc, argv, ret) ? ret[0] : 0ull; };
        uint64_t node = call(0xD61110, 0), world = call(0xD61380, 0), nodeId = call(0xD611A0, 0), sym = call(0xD612F0, 0);
        uint64_t name = Fnv1a(task);
        const uint64_t cand[][2] = {{world, nodeId}, {nodeId, world}, {world, sym}, {nodeId, sym}, {world, name}, {nodeId, name}, {sym, name}, {sym, nodeId}};
        uint64_t a = 0, b = 0;
        for (const auto& c : cand) {
            if (!c[0] && !c[1]) continue;
            argv[0] = c[0]; argv[1] = c[1];
            if (node && call(0xD60F60, 2) == node) { a = c[0]; b = c[1]; break; }
        }
        Log("section: task '%s' node %p world %016llx node-id %016llx symbol %016llx name %016llx -> find %016llx %016llx%s", task.c_str(), reinterpret_cast<void*>(node),
            static_cast<unsigned long long>(world), static_cast<unsigned long long>(nodeId), static_cast<unsigned long long>(sym), static_cast<unsigned long long>(name),
            static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), a || b ? "" : " (no pair found the current task)");
        sectionFindA_ = a; sectionFindB_ = b;
        std::lock_guard lk(sectionMu_); sectionIdsTask_ = task;
    });
}

void GameBridge::QueueJumpToSection(uint64_t a, uint64_t b) {
    RunInScriptContext([a, b] {
        // The clone goes first (kill-entity 0xD4BB40 on 'player-2'): the jump reloads player 0, and the game
        // asserts when player 0 spawns while a player 1 exists (PC B 10-21 07:14:55, as 10-19 11:17).
        // Clone mode spawns her again once our player has been back 5 s.
        const bool killed = KillClone() != 0;
        Log("section: clone removed before the jump: %s", killed ? "yes" : "no clone");
        uint64_t argv[8] = {a, b, 0}, ret[4] = {};
        bool ok = SafeNative(BuildRva(0xD61500), 3, argv, ret);
        Log("section: task-play-debug! %016llx %016llx from its start: %s", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), ok ? "queued" : "FAULT");
    });
}

void GameBridge::QueueGiveWeapon(unsigned index, const std::string& name, int ammo) {
    RunInScriptContext([this, index, name, ammo] {
        uintptr_t p = PlayerProcess(index);
        if (!p) { Log("giveweapon: no player %u", index); return; }
        uint64_t argv[8] = {}, ret[4] = {};
        uint64_t sid = name.empty() ? 0 : Fnv1a(name);
        if (!sid && SafeNative(BuildRva(0xC8ED20), 0, argv, ret)) sid = ret[0];
        if (!sid) { Log("giveweapon: no weapon id (player 0 has no slotted pistol?)"); return; }
        SetPlayerOverride(p);
        uint64_t give[8] = {sid, static_cast<uint64_t>(ammo), 0};
        ret[0] = 0;
        bool ok = SafeNative(BuildRva(0xC8F870), 3, give, ret) != 0;
        uint64_t has[8] = {sid}, hr[4] = {};
        bool hasIt = SafeNative(BuildRva(0xC9C980), 1, has, hr) && hr[0];
        SetPlayerOverride(0);
        Log("giveweapon: player %u weapon %016llx%s%s ammo %d: %s, has it now: %s", index, static_cast<unsigned long long>(sid),
            name.empty() ? "" : " ", name.c_str(), ammo, ok ? "sent" : "FAULT", hasIt ? "yes" : "no (the event lands on her next update)");
    });
}

void GameBridge::QueueWeaponInfo(unsigned index) {
    RunInScriptContext([this, index] {
        uint64_t argv[8] = {}, ret[4] = {};
        uint64_t slotted = SafeNative(BuildRva(0xC8ED20), 0, argv, ret) ? ret[0] : 0;
        uintptr_t p = PlayerProcess(index);
        bool has = false;
        if (p && slotted) {
            SetPlayerOverride(p);
            uint64_t a[8] = {slotted}, r[4] = {};
            has = SafeNative(BuildRva(0xC9C980), 1, a, r) && r[0];
            SetPlayerOverride(0);
        }
        Log("weaponinfo: player 0 slotted pistol %016llx; player %u has it: %s", static_cast<unsigned long long>(slotted), index, has ? "yes" : "no");
    });
}

// M6 pickups, log-only (2026-10-19). Name the pickup processes taken here (for the other PC), and
// check whether a pickup the other PC took exists here (entity-exists? 0xD3BA00, by name id).
bool GameBridge::InstallGlass() { return offPos_ && GlassInstall(MainModule().base, unsigned(offPos_)); }
void GameBridge::QueueGlass(std::vector<GlassSeen> seen, std::vector<GlassBreak> tries) {
    RunInScriptContext([this, seen = std::move(seen), tries = std::move(tries)] {
        static int rows = 0;
        for (const auto& s : seen) if (rows < 200) {
            ++rows; const auto& b = s.b; uintptr_t found = 0; const bool there = GlassSame(b.pane, s.thing, found);
            Log("glass: broke here: '%s' %016llx piece %d at %.1f %.1f %.1f, %s, fields %u of kinds %u/%u/%u, by its name: %s", ProcessName(s.thing).c_str(), static_cast<unsigned long long>(b.pane), static_cast<int>(b.piece), s.at.x, s.at.y, s.at.z,
                s.fresh ? "whole until now" : "another piece", b.n, b.args[0].kind, b.args[1].kind, b.args[2].kind, there ? "found" : found ? "ANOTHER one" : "NOT found");
            const auto& h = b.hit; if (h.on) Log("glass: by a hit at %.1f %.1f %.1f way %.2f %.2f %.2f force %.1f damage %.1f radius %.2f, %.2f %.2f, flags %x", h.v[0], h.v[1], h.v[2], h.v[4], h.v[5], h.v[6], h.v[8], h.v[9], h.v[10], h.v[11], h.v[12], h.flags);
            else Log("glass: what hit it was NOT found, the partner's breaks without noise");
        }
        for (const auto& b : tries) {
            uintptr_t thing = 0; const GlassDid did = GlassDo(b, &thing);
            static const char* const said[] = {"is not here yet", "was broken already", "BROKE, the game has it in pieces", "asked, but the game does NOT have it in pieces", "FAILED", "broke WITHOUT noise"};
            static int notHere = 0; if (did == GlassDid::NotHere ? notHere++ < 40 : rows++ < 400)
                Log("glass: the partner's: %016llx piece %d%s%s%s %s", static_cast<unsigned long long>(b.pane), static_cast<int>(b.piece), thing ? " '" : "", thing ? ProcessName(thing).c_str() : "", thing ? "'" : "", said[int(did)]);
            std::lock_guard lk(enemyMu_); glassTried_.push_back({b, did});
        }
    });
}
std::vector<std::pair<GlassBreak, GlassDid>> GameBridge::TakeGlassTried() { std::lock_guard lk(enemyMu_); return std::exchange(glassTried_, {}); }
void GameBridge::QueueLogAttacks(std::vector<AttackRecord> recs, uint32_t droppedFromRing) {
    RunOnGameFiber([recs, droppedFromRing] {
        static const char* kHook[3] = {"send", "post", "player"};
        struct Line { AttackRecord a; int n; };
        std::vector<Line> lines;
        for (const auto& a : recs) {
            bool merged = false;
            for (auto& l : lines)
                if (l.a.hook == a.hook && l.a.victim == a.victim && l.a.attacker == a.attacker && l.a.type == a.type &&
                    l.a.attackerType == a.attackerType && l.a.verdict == a.verdict && l.a.victimProc == a.victimProc) { ++l.n; merged = true; break; }
            if (!merged && lines.size() < 12) lines.push_back({a, 1});
        }
        for (const auto& l : lines) {
            const auto& a = l.a;
            std::string vn = a.victimProc ? std::string(a.victimName) : std::string("-");
            std::string an = a.attackerProc ? std::string(a.attackerName) : std::string("-");
            Log("attack: %s, '%s' (player %d) -> '%s' (player %d), kind %u, attacker type %016llx, x%d: %s", kHook[a.hook < 3 ? a.hook : 0],
                an.c_str(), a.attacker, vn.c_str(), a.victim, a.type, static_cast<unsigned long long>(a.attackerType), l.n, VerdictName(a.verdict));
        }
        if (droppedFromRing) Log("attack: %u records lost (ring full)", droppedFromRing);
    }, true);
}
void GameBridge::QueuePickupCheck(uint64_t sid, const std::string& name, bool despawn) {
    RunInScriptContext([sid, name, despawn] {
        uint64_t argv[8] = {sid}, ret[4] = {};
        bool here = SafeNative(BuildRva(0xD3BA00), 1, argv, ret) && (ret[0] & 0xFF);
        if (here && despawn) {   // kill-entity 0xD4BB40: despawn by name id
            uint64_t k[8] = {sid}, kr[4] = {};
            bool ok = SafeNative(BuildRva(0xD4BB40), 1, k, kr) != 0;
            Log("pickup: '%s' taken on the other PC, removed here: %s", name.c_str(), ok ? "done" : "FAULT");
        } else {
            Log("pickup: '%s' (%016llx) taken on the other PC; it %s here (%s)", name.c_str(), static_cast<unsigned long long>(sid),
                here ? "exists" : "does not exist", despawn ? "nothing to remove" : "kept by the loot rule");
        }
    });
}

// One poll step after a look change: show her meshes again if any is hidden, and record the counts.
void GameBridge::QueueCloneMeshPoll() {
    RunInScriptContext([this] {
        uintptr_t p = PlayerProcess(1);
        int total = 0, vis = 0;
        if (!p || SafeMeshCounts(p, &total, &vis) != 1) return;
        if (remoteMaskCount_.load() == total) {
            uint32_t applied = 0, rm = remoteMask_.load();
            uintptr_t arr0 = 0; int t0 = 0, v0 = 0;
            if (SafeMeshCounts(p, &t0, &v0, &arr0) == 1)
                for (int i = 0; i < total && i < 32; ++i) {
                    auto id = Read<uint64_t>(arr0 + 912ull * i + 0x18);
                    if (!(id && variantMeshIds_.count(*id)) || ((rm >> i) & 1)) applied |= 1u << i;
                }
            SafeApplyMeshMask(p, applied, total);
        }
        else if (vis < total) SafeShowMeshes(p, true);
        // Her cloth props count too (hidden cloth was her missing arms).
        auto inv = Read<uintptr_t>(p + 11264);
        for (uint32_t i = 0; inv && *inv && i < 48; ++i) {
            uintptr_t obj = SafePropObject(*inv, i);
            if (obj == ~uintptr_t(0)) break;
            int t = 0, v = 0;
            if (obj && SafeMeshCounts(obj, &t, &v) == 1) { if (v < t) SafeShowMeshes(obj, true); total += t; vis += v; }
        }
        meshTotal_ = total; meshVisible_ = vis;
    });
}

// Visible-mesh mask of player <index> (bit i = mesh i shown), read from memory; -1 count on failure.
uint32_t GameBridge::ReadMeshMask(unsigned index, int* count) {
    *count = -1;
    uintptr_t p = PlayerProcess(index);
    int total = 0, vis = 0; uintptr_t arr = 0;
    if (!p || SafeMeshCounts(p, &total, &vis, &arr) != 1 || !arr || total <= 0 || total > 32) return 0;
    uint32_t m = 0;
    for (int i = 0; i < total; ++i) if (auto f = Read<uint8_t>(arr + 912ull * i + 900); f && *f) m |= 1u << i;
    *count = total;
    return m;
}

// Mirror a mesh mask onto player <index>: show the meshes in it, hide the others (same calls as the
// game's own show/hide, one mesh at a time: +900 bits, sub_141483220(dc), sub_14147E360(dc, i, on)).
void GameBridge::QueueApplyMeshMask(unsigned index, uint32_t mask, int count) {
    RunInScriptContext([this, index, mask, count] {
        uintptr_t p = PlayerProcess(index);
        int total = 0, vis = 0; uintptr_t arr = 0;
        if (!p || SafeMeshCounts(p, &total, &vis, &arr) != 1 || total != count) {
            Log("meshmask: player %u has %d meshes, the other PC %d: not mirrored", index, total, count);
            return;
        }
        // Mirror only the variant meshes; every other mesh stays shown (the host's own camera may hide some).
        uint32_t applied = 0;
        for (int i = 0; i < total && i < 32; ++i) {
            auto id = Read<uint64_t>(arr + 912ull * i + 0x18);
            bool variant = id && variantMeshIds_.count(*id);
            if (!variant || ((mask >> i) & 1)) applied |= 1u << i;
        }
        int changed = SafeApplyMeshMask(p, applied, total);
        if (changed) Log("meshmask: player %u now %08x of %d meshes (%d changed; the other PC's own look state)", index, mask, count, changed);
    });
}

// Raw draw-control mesh entries (count x 912 bytes) of player <index>, for comparing two players.
std::vector<uint8_t> GameBridge::MeshEntries(unsigned index) {
    std::vector<uint8_t> out;
    uintptr_t p = PlayerProcess(index);
    int total = 0, vis = 0; uintptr_t arr = 0;
    if (!p || SafeMeshCounts(p, &total, &vis, &arr) != 1 || !arr || total <= 0 || total > 64) return out;
    out.resize(static_cast<size_t>(total) * 912);
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(arr), out.data(), out.size(), &got)) out.clear();
    return out;
}

// Read-only: player <index>'s prop inventory (Player+11264, as for the companion), each prop's name
// and whether it is visible, plus which player the GetPlayer() override really returns (weapon
// natives act on GetPlayer(): it must be player 1, never player 0, the owner's own Ellie).
int GameBridge::ShowPlayerProps(uintptr_t p, bool visible) {
    auto inv = Read<uintptr_t>(p + 11264);
    int n = 0;
    for (uint32_t i = 0; inv && *inv && i < 48; ++i) {
        uintptr_t obj = SafePropObject(*inv, i);
        if (obj == ~uintptr_t(0)) break;
        if (obj && SafeShowMeshes(obj, visible) == 1) ++n;
    }
    return n;
}

void GameBridge::QueuePlayerProps(unsigned index) {
    RunOnGameFiber([this, index] {
        uintptr_t p = PlayerProcess(index), p0 = PlayerProcess(0);
        if (!p) { Log("props: no player %u", index); return; }
        SetPlayerOverride(p);
        uintptr_t got = reinterpret_cast<uintptr_t (*)()>(BuildRva(0xDA8A80))();
        SetPlayerOverride(0);
        Log("props: GetPlayer() with the override = %p, player %u = %p, player 0 = %p (%s)", reinterpret_cast<void*>(got), index,
            reinterpret_cast<void*>(p), reinterpret_cast<void*>(p0), got == p && got != p0 ? "override hits player 1 only" : "OVERRIDE NOT SAFE");
        auto inv = Read<uintptr_t>(p + 11264);
        std::string names; int n = 0;
        for (uint32_t i = 0; inv && *inv && i < 48; ++i) {
            uintptr_t obj = SafePropObject(*inv, i);
            if (obj == ~uintptr_t(0)) break;
            if (!obj) continue;
            int t = 0, v = 0;
            SafeMeshCounts(obj, &t, &v);
            names += " " + ProcessName(obj) + "(" + std::to_string(v) + "/" + std::to_string(t) + ")";
            ++n;
        }
        Log("props: player %u has %d props:%s", index, n, names.c_str());
    }, true);
}

bool GameBridge::CloneIsDina() {
    auto p = PlayerProcess(1); if (!p) return false;
    auto sk = Read<uint32_t>(p + 0x1A8); auto look = Read<uint64_t>(p + 384);
    return sk && look && *sk == 0x5810a940u && *look == 0x57e7ad8e62d36813ull;
}
bool GameBridge::CloneIsEllie() {
    auto p = PlayerProcess(1); if (!p) return false;
    auto sk = Read<uint32_t>(p + 0x1A8); auto look = Read<uint64_t>(p + 384);
    return sk && look && *sk == 0xaa644c88u && (*look == 0xc7b0f9ad15cf8832ull || *look == 0x712c65c6c3e102bfull);
}

bool GameBridge::CloneUsesEllieSkeleton() {
    // Conservative fingerprint of the exact Ellie checkpoint and incomplete clone
    // observed in P2.2. The 0x1A8 field is not a verified 64-bit skeleton SID.
    uintptr_t local = PlayerProcess(0), clone = PlayerProcess(1);
    if (!local || !clone) return false;
    auto ls = Read<uint64_t>(local + 0x1A8), cs = Read<uint64_t>(clone + 0x1A8);
    auto ll = Read<uint64_t>(local + 384), cl = Read<uint64_t>(clone + 384);
    auto lp = Read<uint64_t>(local + 21040), cp = Read<uint64_t>(clone + 21040);
    return ls && cs && *ls == 0xaa644c88ull && *cs == *ls &&
        ll && *ll == 0x712c65c6c3e102bfull && cl && *cl == 0xc7b0f9ad15cf8832ull &&
        lp && cp && !*lp && !*cp;
}

void GameBridge::QueueEllieRecovery() {
    RunInScriptContext([this] {
        if (cloneApart_.load() || !CloneUsesEllieSkeleton()) {
            Log("P2.3: recovery refused in script context (fingerprint changed)"); return;
        }
        uintptr_t p = PlayerProcess(1);
        int r = p ? SafeSetLook(p, Fnv1a("ellie-seattle")) : 0;
        Log("P2.3: guarded Ellie recovery %s", r ? "requested" : "FAULT");
    });
}

void GameBridge::QueueCloneBody(unsigned index) {
    // Memory reads only (the draw-control getter is a plain accessor): run now, so it also works
    // while the game is paused in the background, when script-context tasks wait.
    [this, index] {
        uintptr_t p = PlayerProcess(index);
        if (p) {
            auto sid = [this, p](uint32_t off) { auto v = Read<uint64_t>(p + off); return v ? static_cast<unsigned long long>(*v) : 0ull; };
            Log("P2.3: identity player %u skeleton %016llx current %016llx base %016llx pending %016llx expected Ellie %016llx Dina %016llx", index, sid(0x1A8), sid(384), sid(21032), sid(21040), static_cast<unsigned long long>(Fnv1a("ellie-skel")), static_cast<unsigned long long>(Fnv1a("dina-player-skel")));
        }
        int total = 0, vis = 0;
        uintptr_t arr = 0; std::string bits;
        int r = p ? SafeMeshCounts(p, &total, &vis, &arr, &bits) : 0;
        Log("clonebody: player %u meshes %d, visible %d, hidden %d%s (entries %p, meshes:%s)", index, total, vis, total - vis,
            r < 0 ? " (fault)" : r == 0 ? " (no draw control)" : "", reinterpret_cast<void*>(arr), bits.c_str());
    }();
}

void GameBridge::ActiveCount() {
    if (!ActiveUpdateHookInstall(BuildRva(0xAD61E0))) return;
    Log("activecount: calls per player since last time:%s", ActiveUpdateCounts().c_str());
}

uintptr_t GameBridge::JoypadSlot(int slot) {
    if (!componentTable_) return 0;
    auto c1 = Read<uintptr_t>(componentTable_ + 1 * 8);
    return c1 && *c1 ? *c1 + 0x520 + 0x2570ull * slot : 0;
}

void GameBridge::SetCloneWeapon(uint64_t weapon, uint32_t throws, uint64_t state, bool aimingThrowable) {
    if (!cloneWeaponActions_) return;
    unsigned long long now = GetTickCount64();
    // A throw is counted after the partner's weapon has gone back to the one before (seen 2026-12-14: "holding 0" and
    // the melee weapon at the 2nd and 3rd throw), so the clone pressed RT with the throwable no longer in her hand and
    // sometimes nothing was thrown. She now keeps the last aimed throwable for 2.5 s after the partner stops aiming it.
    if (aimingThrowable && weapon) { throwableHold_ = weapon; throwHoldUntil_ = now + 2500; }
    partnerWeapon_ = (throwableHold_ && now < throwHoldUntil_) ? throwableHold_ : weapon;
    if (const char* what = weaponPress_.UpdateThrows(now, throws)) {
        bool threw = std::string(what) == "throw";
        Log("cloneweapon: the other player %s (count %u, holding %016llx)%s", threw ? "threw" : "restarted their count", throws,
            static_cast<unsigned long long>(weapon), threw ? (cloneCombat_ ? ": tracked by combat replay" : ": pressing RT on the clone") : "");
    }
    if (weaponPress_.UpdateState(now, state)) Log("cloneweapon: the other player swung (Melee): %s", cloneCombat_ ? "tracked by combat replay" : "pressing X on the clone");
}

// The clone's weapon follows the partner's (WeaponEquip): read what she holds, give her the partner's weapon if she
// lacks it (give-player-weapon 0xC8F870: id, ammo, flag) and draw it (player-instant-draw-weapon-by-name 0xC9DA80:
// id, blend seconds, flag), all for player 1 through the GetPlayer override.
void GameBridge::QueueCloneEquip() {
    if (equipBusy_.exchange(true)) return;
    RunInScriptContext([this] {
        uintptr_t cp = PlayerProcess(1);
        if (!cp) { equipBusy_ = false; return; }
        uint64_t argv[8] = {}, ret[4] = {};
        SetPlayerOverride(cp);
        uint64_t aimed = SafeNative(BuildRva(0xC9B110), 0, argv, ret) ? ret[0] : 0;
        ret[0] = 0;
        uint64_t inHand = SafeNative(BuildRva(0xC8F1D0), 0, argv, ret) ? ret[0] : 0;
        uint64_t holds = aimed ? aimed : inHand;
        uint64_t want = weaponEquip_.Update(GetTickCount64(), partnerWeapon_.load(), holds);
        if (want) {
            uint64_t has[8] = {want}, hr[4] = {};
            bool hasIt = SafeNative(BuildRva(0xC9C980), 1, has, hr) && hr[0];
            bool gave = false;
            if (!hasIt) { uint64_t give[8] = {want, 30, 0}, gr[4] = {}; gave = SafeNative(BuildRva(0xC8F870), 3, give, gr) != 0; }
            float blend = 0.f; uint32_t bits; std::memcpy(&bits, &blend, 4);
            uint64_t draw[8] = {want, bits, 0}, dr[4] = {};
            bool drew = SafeNative(BuildRva(0xC9DA80), 3, draw, dr) != 0;
            Log("cloneweapon: clone holds %016llx, the other player %016llx: %s%s (try %d)", static_cast<unsigned long long>(holds), static_cast<unsigned long long>(want),
                hasIt ? "" : (gave ? "given, " : "give FAULT, "), drew ? "drawn" : "draw FAULT", weaponEquip_.tries);
        }
        SetPlayerOverride(0);
        equipBusy_ = false;
    });
}

void GameBridge::SetCloneMove(float x, float z, uint64_t held, const Vec3* pos, float yaw, bool moving, int stance, float aimYaw, float aimPitch, uint8_t flags, uint64_t state, uint32_t clock) {
    cloneAimingFlag_ = (flags & 1) != 0; cloneFiringFlag_ = (flags & 2) != 0;
    // Traversal (core/traversal.h): the partner entering Jump, Edge, Ladder or Evade presses the button that
    // starts it on the clone (A, A, Y, LB) for 150 ms. With a state from the sender, this replaces the kJumped tap.
    // [clone] Traversal (default off since 10-20 07:20): on PC B a copied jump press threw the clone to the world
    // origin and out of the world (213-477 m drift), then the game removed her and a camera crashed on the null
    // player. Until that is understood, no traversal press and no kJumped tap: she follows by stick and snap.
    if (!cloneTraversal_ || mirrorActive_) flags &= static_cast<uint8_t>(~kJumped);
    if (state && cloneTraversal_ && !mirrorActive_) {
        if (auto* t = traversal_.Update(GetTickCount64(), state); t && MoveFollow::Mine(state)) traversal_.Drop();   // MoveFollow sees to it
        else if (t && !(held & t->button))
            Log("clonetraversal: %s -> button %llx at y %.2f", t->name, static_cast<unsigned long long>(t->button), pos ? pos->y : 0.f);
        flags &= static_cast<uint8_t>(~kJumped);
    }
    // Jump (kJumped rising edge): tap A for 150 ms, unless their pad already holds A (a pad partner's A
    // reaches her through the button copy).
    bool jumped = (flags & kJumped) != 0;
    if (jumped && !cloneJumpedPrev_ && !(held & 0x20)) { cloneJumpUntil_ = GetTickCount64() + 150; Log("clonejump: the other player jumped at y %.2f; tapping A", pos ? pos->y : 0.f); }
    cloneJumpedPrev_ = jumped;
    cloneAimYaw_ = aimYaw; cloneAimPitch_ = aimPitch;
    { std::lock_guard lk(cloneMu_); yawLead_.Add(GetTickCount64(), aimYaw); }   // standing-turn lead (YawLead)
    cloneMoveX_ = x; cloneMoveZ_ = z; cloneHeld_ = held; cloneMoveAt_ = GetTickCount64();
    if (stance >= 0) cloneWantStance_ = stance;
    bool usable = true;
    if (pos) { std::lock_guard lk(cloneMu_); usable = WorldSpotUsable(*pos); }
    if (pos && (!usable || !std::isfinite(yaw))) {   // their player is reloading: keep the last good spot
        ULONGLONG t = GetTickCount64();
        if (t - lastBadSpotLog_ > 2000) { lastBadSpotLog_ = t; Log("clonedrive: ignoring a broken spot from the other PC (%g %g %g, yaw %g)", pos->x, pos->y, pos->z, yaw); }
        pos = nullptr;
    }
    if (pos) { std::lock_guard lk(cloneMu_); cloneTarget_ = *pos; cloneTargetYaw_ = yaw; cloneTargetMoving_ = moving; cloneHasTarget_ = true; track_.Add(FrameMs(), clock, *pos); if (state) { door_.Partner(GetTickCount64(), state, *pos, yaw); move_.Partner(GetTickCount64(), state, *pos, yaw); } }
}

// The player's state machine state name id: sub_14133D6B0(player, out) -> pointer to it (FNV-1a of "Move",
// "Jump", "Fall", "Edge", "Ladder"...; found via get-player-jump-or-fall-top-pos-y 0xE64350, 2026-10-20). 0 if unreadable.
static uint64_t PlayerStateOf(uintptr_t p) {
    __try {
        if (!p) return 0;
        alignas(16) uint8_t buf[16] = {};
        auto r = reinterpret_cast<uint64_t* (*)(uintptr_t, void*)>(BuildRva(0x133D6B0))(p, buf);
        return r ? *r : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// A player's stance from its own vtable, as player-is-crouched? (0xC9DF90) and player-is-prone?
// (0xC9E260) do for player 0: prone = vfunc +2928, crouched = vfunc +5232 or sub_14133DD70(hash).
// 0 stand, 1 crouch, 2 prone, -1 unreadable.
static int PlayerStanceOf(uintptr_t p) {
    __try {
        auto vt = *reinterpret_cast<uintptr_t*>(p);
        using Fn = uint64_t (*)(uintptr_t);
        if (static_cast<uint8_t>(reinterpret_cast<Fn>(*reinterpret_cast<uintptr_t*>(vt + 2928))(p))) return 2;
        if (static_cast<uint8_t>(reinterpret_cast<Fn>(*reinterpret_cast<uintptr_t*>(vt + 5232))(p))) return 1;
        using Has = uint64_t (*)(uintptr_t, uint64_t);
        if (static_cast<uint8_t>(reinterpret_cast<Has>(BuildRva(0x133DD70))(p, 0xCD7743F6969479EBull))) return 1;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// A process's current base-layer animation state name id, as player-is-landing-from-fall? reads it
// (native 0xE74BF0): sub_141AFCAD0(proc) -> anim control, sub_141440CD0(ctl, layer 0x9A7CE19BAA54C278)
// -> layer, sub_1415FDC10(layer, out) -> pointer to the state's name id. 0 if unreadable.
static uint64_t AnimStateOf(uintptr_t proc, BagG1* sampled) {
    if (sampled) *sampled = {};
    __try {
        if (!proc) return 0;
        auto ctl = reinterpret_cast<uintptr_t (*)(uintptr_t)>(BuildRva(0x1AFCAD0))(proc);
        if (!ctl) return 0;
        auto layer = reinterpret_cast<uintptr_t (*)(uintptr_t, uint64_t)>(BuildRva(0x1440CD0))(ctl, 0x9A7CE19BAA54C278ull);
        if (!layer) return 0;
        uint8_t buf[16] = {};
        auto r = reinterpret_cast<uint64_t* (*)(uintptr_t, void*)>(BuildRva(0x15FDC10))(layer, buf);
        if (!r) return 0;
        const uint64_t value = *r;
        if (sampled) *sampled = BagG1::Returned(value);
        return value;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// Idle fidget research (2026-10-20): every active layer of a process's anim control, as
// "id type[:state]" with the layer id's low 32 bits. Anim control +32 count, +40 entries of 32
// bytes {u64 id, layer*, .., u8 active at +20} (sub_141440CD0); layer +8 type (2 = state layer,
// state id through sub_1415FDC10 as above).
static void AnimLayersOf(uintptr_t proc, char* out, size_t n) {
    out[0] = 0;
    __try {
        if (!proc) { snprintf(out, n, " (no-proc)"); return; }
        auto ctl = reinterpret_cast<uintptr_t (*)(uintptr_t)>(BuildRva(0x1AFCAD0))(proc);
        if (!ctl) { snprintf(out, n, " (no-ctl)"); return; }
        uint32_t cnt = *reinterpret_cast<uint32_t*>(ctl + 32);
        uintptr_t ents = *reinterpret_cast<uintptr_t*>(ctl + 40);
        if (!cnt) { snprintf(out, n, " (zero-entries)"); return; }
        if (!ents) { snprintf(out, n, " (no-entries)"); return; }
        size_t p = 0;
        size_t activeCount = 0;
        for (uint32_t i = 0; i < cnt && i < 32 && p + 64 < n; ++i) {
            uintptr_t e = ents + 32ull * i;
            uint64_t id = *reinterpret_cast<uint64_t*>(e);
            uintptr_t layer = *reinterpret_cast<uintptr_t*>(e + 8);
            bool active = *reinterpret_cast<uint8_t*>(e + 20) != 0;
            if (!active || !layer) continue;
            ++activeCount;
            uint32_t type = *reinterpret_cast<uint32_t*>(layer + 8);
            if (type == 2) {
                uint8_t buf[16] = {};
                auto r = reinterpret_cast<uint64_t* (*)(uintptr_t, void*)>(BuildRva(0x15FDC10))(layer, buf);
                if (!r) p += snprintf(out + p, n - p, " %08x t2:unavail", static_cast<uint32_t>(id));
                else p += snprintf(out + p, n - p, " %08x t2:%016llx", static_cast<uint32_t>(id), static_cast<unsigned long long>(*r));
            } else {
                p += snprintf(out + p, n - p, " %08x t%u", static_cast<uint32_t>(id), type);
            }
        }
        if (!activeCount) snprintf(out, n, " (none-active:%u)", cnt);
    } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, " (unreadable)"); }
}

// Jump probes for the clone (10-20 static RE): KickPlayerJumpProbes (sub_140E1F330) runs once per frame and kicks
// each player's jump controller (Player+12224, vfunc +656) for i < the engine's player count (component 0 vfunc
// +200), which is 1 in the story: player 1's probes never run, so her jump picks a stale/empty landing target.
// That fits the 10-20 07:20 crash (a copied jump threw her to the origin). Kick hers the same way, inside the same
// process scope calls (sub_14133B8C0 / sub_14133C140) the game wraps it in. Game fiber only.
static bool KickCloneJumpProbes(uintptr_t p) {
    __try {
        auto jc = *reinterpret_cast<uintptr_t*>(p + 12224);
        if (!jc) return false;
        auto vt = *reinterpret_cast<uintptr_t*>(jc);
        static const char* kFile = "coop/game_bridge.cpp"; static const char* kFn = "KickCloneJumpProbes";
        reinterpret_cast<void (*)(uintptr_t, const char*, uint64_t, const char*)>(BuildRva(0x133B8C0))(p, kFile, 1, kFn);
        reinterpret_cast<void (*)(uintptr_t)>(*reinterpret_cast<uintptr_t*>(vt + 656))(jc);
        reinterpret_cast<void (*)(const char*, uint64_t, const char*)>(BuildRva(0x133C140))(kFile, 2, kFn);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Combat sync (core/combatsync.h, 2026-10-21). One player's weapon state from the script natives, in the script
// context. player = 0 reads our own player; otherwise GetPlayer() is pointed at that player for the calls.
namespace {
int64_t CombatNative(uint32_t rva, int argc = 0, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, bool* ok = nullptr) {
    uint64_t argv[8] = {a0, a1, a2}, ret[4] = {};
    bool good = SafeNative(BuildRva(rva), argc, argv, ret) != 0;
    if (ok) *ok = good;
    return good ? static_cast<int64_t>(ret[0]) : 0;
}
}
// The two melee natives below are not called themselves: a fault inside a native leaves its argument list open and the
// game stops later (CallNative). Their short bodies (read from the 2026-12-22 logs) are repeated here, and only if
// this exe's natives still have exactly that code.
namespace {
template <size_t N> const uint8_t* CodeIn(std::array<uint8_t, 0xB0>& code, uintptr_t fn, const int (&want)[N]) {
    const auto got = fn ? Read<std::array<uint8_t, 0xB0>>(fn) : std::nullopt;
    if (!got) return nullptr;
    code = *got;
    for (size_t at = 0; at + N <= code.size(); ++at) {
        size_t i = 0;
        while (i < N && (want[i] < 0 || code[at + i] == want[i])) ++i;
        if (i == N) return &code[at];
    }
    return nullptr;
}
// get-current-melee-action-name: attack = character->vf[E90](); definition = f(attack); *definition is its name.
uintptr_t MeleeDefinitionFn() {
    static const uintptr_t fn = [] {
        std::array<uint8_t, 0xB0> code;
        const uintptr_t native = NativeByName("get-current-melee-action-name");
        const uint8_t* at = CodeIn(code, native, {0x48,0x8B,0x00, 0xFF,0x90,0x90,0x0E,0x00,0x00, 0x48,0x85,0xC0, 0x74,0x0B, 0x48,0x8B,0xC8, 0xE8,-1,-1,-1,-1, 0x48,0x8B,0x18});
        int32_t d = 0; if (at) std::memcpy(&d, at + 18, 4);
        const uintptr_t to = at ? native + (at - code.data()) + 22 + d : 0;
        Log("combat: melee action names %s", to ? "readable" : "not readable (another game version)");
        return to;
    }();
    return fn;
}
uint64_t MeleeActionCall(uintptr_t character, uintptr_t definition) {
    __try {
        using Fn = uintptr_t (*)(uintptr_t);
        const auto attack = reinterpret_cast<Fn>((*reinterpret_cast<uintptr_t**>(character))[0xE90 / 8])(character);
        const auto def = attack ? reinterpret_cast<Fn>(definition)(attack) : 0;
        return def ? *reinterpret_cast<uint64_t*>(def) : 0;
    } __except (RecordFault(GetExceptionInformation())) { return 0; }
}
uint64_t MeleeActionOf(uintptr_t character) {
    const uintptr_t f = MeleeDefinitionFn();
    return character && f ? MeleeActionCall(character, f) : 0;
}
// player-start-melee-action: player+0x3108 ->vf[128](action). The native drops the answer; it says whether she took it.
int MeleeStartCall(uintptr_t player, uint64_t action) {
    __try {
        const auto ctl = *reinterpret_cast<uintptr_t*>(player + 0x3108);
        if (!ctl) return -1;
        return reinterpret_cast<bool (*)(uintptr_t, uint64_t)>((*reinterpret_cast<uintptr_t**>(ctl))[0x128 / 8])(ctl, action);
    } __except (RecordFault(GetExceptionInformation())) { return -2; }
}
// What a character's melee controller knows about its own fighter: controller->vf[1D0]() (0x1270 bytes, +0x140 handle
// node, +0x148 id). The game copies it over the attacker of every request (+0xE52590) and then picks the move. The
// clone's was never filled in: her request lost her there and faulted at +0xE41C37 (2026-12-22, tests 6 and 7).
constexpr size_t kFighterSize = 0x1270, kFighterNode = 0x140, kFighterId = 0x148;
uintptr_t MeleeFighterCall(uintptr_t player) {
    __try {
        const auto ctl = *reinterpret_cast<uintptr_t*>(player + 0x3108);
        return ctl ? reinterpret_cast<uintptr_t (*)(uintptr_t)>((*reinterpret_cast<uintptr_t**>(ctl))[0x1D0 / 8])(ctl) : 0;
    } __except (RecordFault(GetExceptionInformation())) { return 0; }
}
// Gives the clone's card her handle, position and facing, in the places where ours holds ours. Ours naming us is the
// proof that the layout is right; a card the game filled in for her is left alone.
void FillCloneFighter(uintptr_t p0, uintptr_t p1, uint32_t offPos, uint32_t offRot) {
    static uint32_t filledFor = 0;
    static int said = 0;
    static bool off = false;
    if (off) return;
    const auto n0 = Read<uintptr_t>(p0 + 0x80), n1 = Read<uintptr_t>(p1 + 0x80);
    const auto i0 = Read<uint32_t>(p0 + 0x94), i1 = Read<uint32_t>(p1 + 0x94);
    if (!n0 || !n1 || !*n0 || !*n1 || !i0 || !i1 || !*i0 || !*i1) return;
    const uintptr_t ours = MeleeFighterCall(p0), hers = MeleeFighterCall(p1);
    if (!ours || !hers || ours == hers) { static int misses = 0; off = ++misses > 40; if (!said) { said = 1; Log("fighter: cards own %llx clone %llx, not usable", (unsigned long long)ours, (unsigned long long)hers); } return; }
    const auto a = Read<std::array<uint8_t, kFighterSize>>(ours), b = Read<std::array<uint8_t, kFighterSize>>(hers);
    if (!a || !b) return;
    const auto at = [](const auto& c, size_t o, auto v) { std::memcpy(&v, c.data() + o, sizeof v); return v; };
    const bool known = at(*a, kFighterNode, uintptr_t{}) == *n0 && at(*a, kFighterId, uint32_t{}) == *i0;
    const auto herNode = at(*b, kFighterNode, uintptr_t{}); const auto herId = at(*b, kFighterId, uint32_t{});
    const bool isHers = herNode == *n1 && herId == *i1;
    if (said < 2 && (known || isHers)) {
        said = 2;
        Log("fighter: own card %llx names us %d (node %llx id %u), clone card %llx node %llx id %u (hers: node %llx id %u)", (unsigned long long)ours, known, (unsigned long long)*n0, *i0,
            (unsigned long long)hers, (unsigned long long)herNode, herId, (unsigned long long)*n1, *i1);
        for (size_t o = 0; o < kFighterSize; o += 16) {
            if (!std::memcmp(a->data() + o, b->data() + o, 16)) continue;
            char x[33]{}, y[33]{};
            for (int i = 0; i < 16; ++i) { snprintf(x + 2 * i, 3, "%02x", (*a)[o + i]); snprintf(y + 2 * i, 3, "%02x", (*b)[o + i]); }
            Log("fighter: +%03zx own %s clone %s", o, x, y);
        }
    }
    // A card with an owner is filled in by the game every frame (its job at +0xE590E0 leaves out the ones without). Step
    // in again only if it stays behind her.
    if (isHers) {
        static uint32_t keptFor = 0;
        static int behind = 0;
        const auto p = Read<Vec3>(p1 + offPos); const Vec3 c = at(*b, 0x120, Vec3{});
        const bool with = p && std::fabs(c.x - p->x) < 1.f && std::fabs(c.y - p->y) < 1.f && std::fabs(c.z - p->z) < 1.f;
        behind = with ? 0 : behind + 1;
        if (with && keptFor != *i1 && at(*b, 0xC0, 0.f) == 1.f) { keptFor = *i1; Log("fighter: the game keeps the clone's card itself now"); }
        if (behind < 30) return;
        behind = 0;
        static int late = 0;
        if (++late <= 5) Log("fighter: clone card at %.2f %.2f %.2f, she is at %.2f %.2f %.2f", c.x, c.y, c.z, p ? p->x : 0, p ? p->y : 0, p ? p->z : 0);
    }
    if (!known) return;
    const auto pos0 = Read<Vec3>(p0 + offPos), pos1 = Read<Vec3>(p1 + offPos);
    const auto rot0 = Read<Quat>(p0 + offRot), rot1 = Read<Quat>(p1 + offRot);
    std::string places;
    bool ok = true;
    for (size_t o = 0; pos0 && pos1 && rot0 && rot1 && o + 16 <= kFighterSize; o += 4) {
        if (o + 16 > kFighterNode && o < kFighterId + 8) continue;
        const Vec3 v = at(*a, o, Vec3{}); const Quat q = at(*a, o, Quat{});
        const auto near4 = [](float m, float n, float d) { return std::fabs(m - n) < d; };
        char t[24];
        if (std::fabs(v.x) + std::fabs(v.z) > 5.f && near4(v.x, pos0->x, .3f) && near4(v.y, pos0->y, .3f) && near4(v.z, pos0->z, .3f)) {
            ok = SafeWrite(hers + o, &*pos1, sizeof(Vec3)) && ok; snprintf(t, sizeof t, " pos+%zx", o); places += t;
        } else if (std::fabs(q.y) > .1f && near4(q.x, rot0->x, .03f) && near4(q.y, rot0->y, .03f) && near4(q.z, rot0->z, .03f) && near4(q.w, rot0->w, .03f)) {
            ok = SafeWrite(hers + o, &*rot1, sizeof(Quat)) && ok; snprintf(t, sizeof t, " rot+%zx", o); places += t;
        }
    }
    if (!isHers) { ok = SafeWrite(hers + kFighterId, &*i1, 4) && ok; ok = SafeWrite(hers + kFighterNode, &*n1, 8) && ok; }
    if (filledFor != *i1) Log("fighter: clone card filled for id %u: %s, places%s", *i1, ok ? "ok" : "FAILED", places.empty() ? " none" : places.c_str());
    filledFor = *i1;
    if (!ok) off = true;
}
int StartMeleeAction(uintptr_t player, uint64_t action, bool& asHer) {   // 1 taken, 0 refused, <0 not possible
    static const bool known = [] {
        std::array<uint8_t, 0xB0> code;
        return CodeIn(code, NativeByName("player-start-melee-action"),
            {0x48,0x8B,0x88,0x08,0x31,0x00,0x00, 0x48,0x8B,0x11, 0x4C,0x8B,0x82,0x28,0x01,0x00,0x00, 0x48,0x8B,0x54,0x24,-1, 0x41,0xFF,0xD0}) != nullptr;
    }();
    // It faulted once inside the game's own choice of the move, on a character that was not there, and the game went on
    // (2026-12-22 20:19:15).
    static int faults = 0;
    // One is enough: a start broken off half-way leaves something the game stops at seconds later (2026-12-25 13:05:44).
    if (!known || faults) return -1;
    asHer = true;
    if (asHer) SetPlayerOverride(player);
    ClonePromptsFree(400);
    const int r = MeleeStartCall(player, action);
    SetPlayerOverride(0);
    if (r == -2) ++faults;
    return r;
}
} // namespace
static CombatReading ReadCombatOf(uintptr_t player, uintptr_t stateOf) {
    CombatReading r;
    if (player) SetPlayerOverride(player);
    r.weapon = static_cast<uint64_t>(CombatNative(0xC8F1D0));                  // get-player-weapon-id (in hand)
    bool ok = false;
    int64_t clip = CombatNative(0xC8EF60, 1, 0, 0, 0, &ok);                    // get-player-weapon-ammo-in-clip (0 = in hand)
    r.clip = ok ? static_cast<int>(static_cast<int32_t>(clip)) : -1;
    int64_t total = CombatNative(0xC8F270, 0, 0, 0, 0, &ok);                   // get-player-weapon-total-ammo
    r.total = ok ? static_cast<int>(static_cast<int32_t>(total)) : -1;
    r.reloading = (CombatNative(0xC9E3A0) & 0xFF) != 0;                        // player-is-reloading?
    r.switching = (CombatNative(0xC90B80) & 0xFF) != 0;                        // is-player-switching-weapon?
    // player-is-aiming? asks the player's camera manager (sub_140D97180); the clone's (manager 1) has no camera,
    // so hers is not read: her GunMove state shows her aim in the log.
    if (!player) r.aiming = (CombatNative(0xC9DEC0) & 0xFF) != 0;
    r.aimingThrowable = (CombatNative(0xC9DF00) & 0xFF) != 0;                  // player-is-aiming-throwable?
    r.grenade = static_cast<uint64_t>(CombatNative(0xC9B110));                 // player-get-aimed-grenade
    r.firing = (CombatNative(0xB92990) & 0xFF) != 0;                           // player-is-firing?
    if (player) SetPlayerOverride(0);
    r.state = PlayerStateOf(stateOf);
    if (r.weapon == 0) r.clip = r.total = -1;
    if (!player) {
        // How it is called is not documented: read-only, given 'player' (ignored if it takes nothing), and believed
        // by MeleeSwing only while it behaves like seconds.
        static const uintptr_t since = NativeByName("get-player-time-since-last-attack");
        uint64_t argv[8] = {Fnv1a("player")}, ret[4] = {};
        if (since && SafeNative(since, 1, argv, ret)) { const uint32_t b = static_cast<uint32_t>(ret[0]); std::memcpy(&r.sinceAttack, &b, 4); }
        static const uintptr_t attack = NativeByName("get-current-melee-attack");
        if (r.state == kStateMelee && attack) {
            ret[0] = 0; if (SafeNative(attack, 1, argv, ret)) r.attack = ret[0];
            if (r.attack) r.action = MeleeActionOf(stateOf);
        }
    }
    return r;
}
static std::string CombatText(const CombatReading& r) {
    char b[220];
    snprintf(b, sizeof(b), "weapon %016llx clip %d/%d%s%s%s%s%s grenade %016llx state %016llx", static_cast<unsigned long long>(r.weapon), r.clip, r.total,
        r.aiming ? " aiming" : "", r.aimingThrowable ? " aiming-throwable" : "", r.reloading ? " reloading" : "", r.switching ? " switching" : "",
        r.firing ? " firing" : "", static_cast<unsigned long long>(r.grenade), static_cast<unsigned long long>(r.state));
    return b;
}
unsigned long long GameBridge::GetTickCount64Ms() { return GetTickCount64(); }

void GameBridge::ResetCloneSource() {
    cloneDrive_ = false;
    glideUntil_ = 0;
    { std::lock_guard lk(cloneMu_); track_.Reset(); door_.Reset(); }
    glideWay_ = PlaceProbe::None; partnerSpeed_ = 0;
    PartnerShotRays().Reset();
    resetReplay_ = true;
    cloneHeld_ = 0;
    cloneMoveAt_ = 0;
    SetCloneFaceDir(0, false, 0, 1);
    SetCloneAim(false, 0, 0, 1, 0, 0, 0);
    partnerWeapon_ = throwableHold_ = 0;
    partnerGesture_ = 0; partnerHealing_ = false; SetCloneBurning(false);
    { std::lock_guard lk(combatMu_); partnerCombatAt_ = 0; heldRelease_.reset(); }
    SetCloneWorldStick(false, 0, 0);
    SetCloneRawStick(false, 0, 0);
    SetCloneRawRightStick(0, 0);
    SetCloneRawButtons(0);
    SetCloneAimHeld(false);
}

namespace { float NativeFloat(uint32_t rva, uint64_t sid); float NativeMaxHealth(uint64_t sid); bool NativeAlive(uint64_t sid); void NativeSetHealth(uint64_t sid, float h); }   // below, with the enemies
uint64_t GameBridge::EnemyOf(uint64_t value) {
    if (value < 0x10000) return 0;
    std::lock_guard lk(fireGuardMu_);
    if (const auto p = enemyProcs_.find(value); p != enemyProcs_.end()) return p->second;
    for (const auto& [p, sid] : enemyProcs_) if (sid == value) return sid;
    return 0;
}
namespace {
// The attack our player is making holds the fighters of it, as the cards do: handle node and id of each.
constexpr size_t kAttackScan = 0x5000;
struct AttackBytes { uint8_t b[kAttackScan]; };
uintptr_t MeleeAttackCall(uintptr_t character) {
    __try { return reinterpret_cast<uintptr_t (*)(uintptr_t)>((*reinterpret_cast<uintptr_t**>(character))[0xE90 / 8])(character); }
    __except (RecordFault(GetExceptionInformation())) { return 0; }
}
}
// Whom our player fights or holds. The game's own answers first; if they name nobody, the attack itself is searched for
// the handle of an enemy. Never a guess by distance.
void GameBridge::ReadOwnMelee(uintptr_t p0, CombatReading& own) {
    const bool holds = HoldsSomebody(own.state);
    if (own.state != kStateMelee && !holds) {
        ownFoe_ = 0;
        std::lock_guard lk(combatMu_); ownMeleeFoe_.reset();
        return;
    }
    static const uintptr_t natives[4] = {NativeByName("get-current-melee-attacker"), NativeByName("get-current-melee-defender"),
                                         NativeByName("get-current-melee-target"), NativeByName("character-in-melee-attack-as-defender?")};
    uint64_t said[4] = {};
    const char* how = "";
    if (own.state == kStateMelee) {
        for (int i = 0; i < 4; ++i) { uint64_t argv[8] = {Fnv1a("player")}, ret[4] = {}; if (natives[i] && SafeNative(natives[i], 1, argv, ret)) said[i] = ret[0]; }
        const uint64_t attacker = EnemyOf(said[0]);
        own.defending = attacker && (said[3] & 0xFF) && !MeleeSoloAction(own.action);
        uint64_t foe = own.defending ? attacker : EnemyOf(said[1]);
        how = "defender";
        if (!foe) { foe = EnemyOf(said[2]); how = "target"; }
        if (!foe && own.action) {
            how = "attack";
            if (const uintptr_t at = MeleeAttackCall(p0)) {
                std::vector<std::pair<uint64_t, uint64_t>> known;   // node, id << 32 | which
                std::vector<uint64_t> sids;
                { std::lock_guard lk(fireGuardMu_); for (const auto& [p, sid] : enemyProcs_) {
                    const auto node = Read<uint64_t>(p + 0x80); const auto id = Read<uint32_t>(p + 0x94);
                    if (node && *node && id && *id) { known.push_back({*node, *id}); sids.push_back(sid); }
                } }
                for (size_t page = 0; page < kAttackScan && !foe && !known.empty(); page += 0x400) {
                    const auto c = Read<std::array<uint64_t, 0x82>>(at + page);   // two words over, for a pair across the edge
                    if (!c) break;
                    for (size_t w = 0; w + 2 < c->size() && !foe; ++w) for (size_t k = 0; k < known.size(); ++k)
                        if ((*c)[w] == known[k].first && static_cast<uint32_t>((*c)[w + 1]) == known[k].second) { foe = sids[k]; break; }
                }
            }
        }
        if (foe) ownFoe_ = foe; else if (own.action && own.action != lastOwnCombat_.action) ownFoe_ = 0;
        const uint64_t now4[4] = {own.action, ownFoe_, said[0], said[1]};
        if (foeRows_ < 150 && std::memcmp(now4, foeSeen_, sizeof now4)) {
            ++foeRows_; std::memcpy(foeSeen_, now4, sizeof now4);
            Log("meleefoe: action %016llx%s against %016llx (by %s; attacker %llx, defender %llx, target %llx, as defender %d)%s", (unsigned long long)own.action, MeleeSoloAction(own.action) ? "" : " (two bodies)",
                (unsigned long long)ownFoe_, foe ? how : "none", (unsigned long long)said[0], (unsigned long long)said[1], (unsigned long long)said[2], int(said[3] & 0xFF), own.defending ? ", it is attacking us" : "");
        }
    }
    std::optional<MeleeFoe> out;
    if (ownFoe_ && !own.defending) if (const uintptr_t p = enemyProcess(ownFoe_)) {
        const auto at = Read<Vec3>(p + offPos_); const auto q = Read<Quat>(p + offRot_);
        if (at && q && EnemyPlace::Finite(*at)) out = MeleeFoe{ownFoe_, *at, YawFromQuat(*q)};
    }
    std::lock_guard lk(combatMu_); ownMeleeFoe_ = out;
}
// start-melee-action <attacker> <victim> <move> ...: 1 it runs on her, 0 refused, <0 not possible. The first 512 bytes of
// it were read in the v5 log: both are looked up by id, then the move; the rest may be left empty.
int GameBridge::StartPair(uint64_t foe, uint64_t action) {
    static const uintptr_t start = NativeByName("start-melee-action");
    if (!start || pairFaults_) return -1;   // once is enough: broken off inside, the game may stop later
    const uintptr_t her = PlayerProcess(1);
    if (!her) return -1;
    uint64_t argv[8] = {Fnv1a("player-2"), foe, action}, ret[4] = {};
    ClonePromptsFree(400);
    SetPlayerOverride(her);
    const int ran = SafeNative(start, 8, argv, ret);
    SetPlayerOverride(0);
    const uintptr_t after = PlayerProcess(1);
    const uint64_t plays = after == her ? MeleeActionOf(after) : 0;
    static int said = 0;
    if (said++ < 60) Log("meleepair: start-melee-action %016llx on %016llx: %s, answer %llx, she now does %016llx", (unsigned long long)action, (unsigned long long)foe, ran ? "ran" : "FAULTED", (unsigned long long)ret[0], (unsigned long long)plays);
    if (!ran) { ++pairFaults_; return -2; }
    return (ret[0] & 0xFF) || plays == action ? 1 : 0;
}
// What our own player is about to use, to know the door by its name when they open it. Reads one global of the game.
void GameBridge::WatchOwnDoor(unsigned long long now, uint64_t state) {
    static const uintptr_t best = NativeByName("get-best-nearby-interactable");
    const bool door = state == kStateDoor;
    if (door && !ownDoor_) Log("door: ours is %016llx, chosen %llu ms ago", (unsigned long long)ownNear_.load(), ownNear_ ? now - ownNearAt_.load() : 0ull);
    ownDoor_ = door;
    uint64_t argv[8] = {}, ret[4] = {};
    if (!door && best && SafeNative(best, 0, argv, ret) && ret[0]) { ownNear_ = ret[0]; ownNearAt_ = now; }
}
// Our own hand taking something. What happens around it is written down as well: which of the three signs the game gives, and
// what the body plays, has not been seen in any log yet.
void GameBridge::WatchReach(unsigned long long now, uintptr_t p0, uint64_t state) {
    ReachIn in; in.now = now; in.taken = PickedUpCount();
    DWORD front = 0; GetWindowThreadProcessId(GetForegroundWindow(), &front);
    in.pressed = ((Read<uint64_t>(BuildRva(0x824C860) + 0x528).value_or(0) & 0x10) || (useKey_ && (GetAsyncKeyState(useKey_) & 0x8000))) && front == GetCurrentProcessId() && !IsPaused().value_or(false);
    in.blocked = state == OpenWatch::kScript || state == kStateDoor || state == kStateLadder || state == kStateMelee || state == kStateJump || state == kInventoryState || HoldsSomebody(state) || ownHealing_ || InCinematic();
    in.usable = now - ownNearAt_ < 300 ? ownNear_.load() : 0;
    for (int l = 0; l < 4; ++l) in.gesture[l] = GestureOf(p0, l);
    const auto there = [](uint64_t sid) { uint64_t argv[8] = {sid}, ret[4] = {}; return SafeNative(BuildRva(0xD3BA00), 1, argv, ret) && (ret[0] & 0xFF); };
    if (const uint64_t t = reachWatch_.Thing(); t) {
        if (t != reachThing_) { reachThing_ = t; reachThere_ = there(t); }
        else if (reachThere_ && !there(t)) { in.gone = true; reachThere_ = false; }
    } else reachThing_ = 0;
    const uint64_t before = reachWatch_.Thing();
    Reach r = reachWatch_.Update(in);
    if (const uint64_t t = reachWatch_.Thing(); t && t != before) {
        // Which of the game's hands goes with it: known now, once it is taken the thing is gone.
        const uintptr_t thing = GameThing(t); const auto at = thing ? Read<Vec3>(thing + offPos_) : std::nullopt, me = Read<Vec3>(p0 + offPos_); const auto q = Read<Quat>(p0 + offRot_);
        const bool low = PlayerStanceOf(p0) > 0; int height = low ? 0 : 50; bool left = false, seen = false;
        if (at && me && q && std::hypot(at->x - me->x, at->z - me->z) < 3 && std::fabs(at->y - me->y) < 3) {
            const float r = YawFromQuat(*q); seen = true; height = static_cast<int>((at->y - me->y) * 100); left = (at->x - me->x) * std::cos(r) - (at->z - me->z) * std::sin(r) > 0.05f;
        }
        ownHand_ = PickHand(low, height, left, [](const Hand&) { return true; });
        static int told = 0; if (told++ < 200) Log("reach: it lies %d cm over our feet%s, %s side, %s: %s", height, seen ? "" : " (not known, a guess)", left ? "left" : "right", low ? "crouched" : "standing", ownHand_->name);
        static uint64_t said = 0; static int rows = 0;
        if (t != std::exchange(said, t) && rows++ < 200) { const uintptr_t thing = GameThing(t); Log("reach: the button to use is down at %016llx '%s'", (unsigned long long)t, thing ? ProcessName(thing).c_str() : "?"); }
    }
    if (reachWatch_.Watching(now) && reachRows_ < 300) {
        uint64_t seen[6] = {state, in.gesture[0], in.gesture[1], in.gesture[2], in.gesture[3], in.taken};
        char layers[sizeof reachLayers_]{}; AnimLayersOf(p0, layers, sizeof layers);
        if (std::memcmp(seen, reachSeen_, sizeof seen) || std::strcmp(layers, reachLayers_)) {
            ++reachRows_; std::memcpy(reachSeen_, seen, sizeof seen); std::memcpy(reachLayers_, layers, sizeof layers);
            Log("reachtrace: usable %016llx state %016llx gestures %016llx %016llx %016llx %016llx taken %u base %016llx layers%s", (unsigned long long)in.usable, (unsigned long long)seen[0], (unsigned long long)seen[1], (unsigned long long)seen[2],
                (unsigned long long)seen[3], (unsigned long long)seen[4], in.taken, (unsigned long long)AnimStateOf(p0), layers);
        }
    }
    if (ownReach_ && in.gesture[1] != ownReach_ && in.gesture[2] != ownReach_ && in.gesture[3] != ownReach_) ownReach_ = 0;
    if (!r.why) return;
    ownReach_ = r.gesture;
    if (!r.gesture && ownHand_) r.gesture = ownHand_->gesture;   // the body named none: the one that fits
    Log("reach: our player takes something: %016llx, gesture %016llx (%s)", (unsigned long long)r.thing, (unsigned long long)r.gesture, ReachWhy(r.why));
    std::lock_guard lk(reachMu_); if (reachOut_.size() < 16) reachOut_.push_back(r);
}
std::vector<Reach> GameBridge::TakeReaches() { std::lock_guard lk(reachMu_); return std::exchange(reachOut_, {}); }
void GameBridge::QueueReach(const Reach& r) { std::lock_guard lk(reachMu_); if (reachIn_.size() < 4) reachIn_.push_back(r); }
// Drawers, cabinets and lockers (core/reach.h Opened). How the game is asked for what plays and to play it is as in Twelve Weeks
// by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), winmm/src/engine/script.cpp and tools/ext/t2r-ext.c animate_now.
namespace {
uint64_t ClipOf(uint64_t who) {   // the animation on its first layer, by name; 0 none
    static const uintptr_t fn = NativeByName("get-object-anim"); static bool off = false;
    uint64_t argv[8] = {who, 1}, ret[4] = {}; if (!fn || off || !who) return 0;
    if (!SafeNative(fn, 2, argv, ret)) { off = true; Log("open: get-object-anim FAULTED, left alone from now on"); return 0; }
    return ret[0];
}
float ClipLength(uint64_t who, uint64_t clip) {   // 0: this body does not have it
    static const uintptr_t fn = NativeByName("get-animation-duration"); static bool off = false;
    uint64_t argv[8] = {who, clip}, ret[4] = {}; if (!fn || off || !clip) return 0;
    if (!SafeNative(fn, 2, argv, ret)) { off = true; Log("open: get-animation-duration FAULTED, left alone from now on"); return 0; }
    float v; const uint32_t low = uint32_t(ret[0]); std::memcpy(&v, &low, 4); return v > 0.05f && v < 60.f ? v : 0.f;
}
// A place as the game's scripts hold it: two words that say so, what it hangs from, and where it is on that.
struct alignas(16) Frame { uint32_t magic[2] = {0x7fcccccc, 0x7fcccccc}; uint64_t binding = 0; float up[8] = {0, 0, 0, 0, 0, 0, 0, 1}, own[8] = {0, 0, 0, 1, 0, 0, 0, 1}; };
static_assert(sizeof(Frame) == 0x50);
Place FromWords(const float* w) { Place p; std::memcpy(p.p, w, 12); std::memcpy(p.q, w + 4, 16); return p; }
Frame ToFrame(const Place& p) { Frame f; std::memcpy(f.own, p.p, 12); std::memcpy(f.own + 4, p.q, 16); return f; }
std::optional<Place> FromFrame(uint64_t at) {
    const auto f = at && at != ~0ull ? Read<Frame>(at) : std::nullopt; if (!f) return std::nullopt;
    const Place p = f->magic[0] == 0x7fcccccc && f->magic[1] == 0x7fcccccc ? FromWords(f->up) * FromWords(f->own) : FromWords(reinterpret_cast<const float*>(&*f));
    return p.Sound() ? std::optional(p) : std::nullopt;
}
float PhaseOf(uint64_t who, uint64_t clip) {   // 0 .. 1, -1 not playing or unknown
    static const uintptr_t fn = NativeByName("get-animation-phase"); static bool off = false; float best = -1; if (!fn || off || !clip) return best;
    for (uint64_t layer = 0; layer < 4; ++layer) {
        uint64_t argv[8] = {who, layer, clip}, ret[4] = {}; if (!SafeNative(fn, 3, argv, ret)) { off = true; Log("open: get-animation-phase FAULTED, left alone from now on"); return -1; }
        float v; const uint32_t low = uint32_t(ret[0]); std::memcpy(&v, &low, 4); if (std::isfinite(v) && v >= 0 && v <= 1.01f) best = std::max(best, v);
    }
    return best;
}
// Where the body is at that moment of the clip when it is laid out around `at`.
std::optional<Place> BodyAt(uint64_t who, uint64_t clip, const Place& at, float phase) {
    static const uintptr_t fn = NativeByName("get-channel-locator-from-ap-ref"); static bool off = false; if (!fn || off || !clip) return std::nullopt;
    const Frame f = ToFrame(at); uint64_t argv[8] = {who, clip, reinterpret_cast<uint64_t>(&f), 0, Fnv1a("align"), Fnv1a("apReference")}, ret[4] = {}; std::memcpy(&argv[3], &phase, 4);
    if (!SafeNative(fn, 6, argv, ret)) { off = true; Log("open: get-channel-locator-from-ap-ref FAULTED, left alone from now on"); return std::nullopt; }
    return FromFrame(ret[0]);
}
constexpr const char* kParts[9] = {"drawer", "cab-r", "cab-l", "cab-r-short", "cab-l-short", "door", "door-l", "door-r", "handle"};   // what moves on such furniture
std::optional<Place> PartOf(uint64_t thing, int part) {
    static const uintptr_t fn = NativeByName("get-joint-locator"); static bool off = false; if (!fn || off) return std::nullopt;
    uint64_t argv[8] = {thing, Fnv1a(kParts[part])}, ret[4] = {}; if (!SafeNative(fn, 2, argv, ret)) { off = true; Log("open: get-joint-locator FAULTED, left alone from now on"); return std::nullopt; }
    return FromFrame(ret[0]);
}
bool PlayClip(uint64_t who, uint64_t clip, float blend, const Place* around = nullptr, float from = 0) {
    static const uintptr_t alloc = NativeByName("#%alloc-array"), play = NativeByName("animate_"); static bool off = false;
    if (!alloc || !play || off) return false;
    const int n = around || from > 0 ? 2 : 1; uint64_t a[8] = {Fnv1a("single-frame"), 16, uint64_t(n), 1}, r[4] = {};
    if (!SafeNative(alloc, 4, a, r) || !r[0]) { off = true; Log("open: no room for the arguments of animate, left alone from now on"); return false; }
    const auto table = Read<uintptr_t>(r[0]); if (!table || !*table) return false;
    uintptr_t entry[2] = {}; for (int i = 0; i < n; ++i) { const auto e = Read<uintptr_t>(*table + 8 * i); if (!e || !*e || !Read<uint64_t>(*e + 8)) return false; entry[i] = *e; }
    *reinterpret_cast<int32_t*>(entry[0]) = 28; *reinterpret_cast<uint64_t*>(entry[0] + 8) = 0; std::memcpy(reinterpret_cast<void*>(entry[0] + 8), &blend, 4);   // 28: how long it blends in
    static Frame f;   // the game copies it
    if (around) { f = ToFrame(*around); *reinterpret_cast<int32_t*>(entry[1]) = 10; *reinterpret_cast<uint64_t*>(entry[1] + 8) = reinterpret_cast<uint64_t>(&f); }   // 10: what it is laid out around
    else if (from > 0) { *reinterpret_cast<int32_t*>(entry[1]) = 58; *reinterpret_cast<uint64_t*>(entry[1] + 8) = 0; std::memcpy(reinterpret_cast<void*>(entry[1] + 8), &from, 4); }   // 58: where in it to begin
    uint64_t b[8] = {who, clip, r[0]}, out[4] = {};
    if (!SafeNative(play, 3, b, out)) { off = true; Log("open: animate FAULTED, left alone from now on"); return false; }
    return true;
}
// The game's gesture_ with its own parameters, the two flags off that only a script task can use.
bool GestureWithParams(uint64_t who, uint64_t gesture, uint64_t& said) {
    static const uintptr_t alloc = NativeByName("alloc-gesture-play-params"), play = NativeByName("gesture_"); static bool off = false; if (!alloc || !play || off) return false;
    uint64_t none[8] = {}, r[4] = {}; if (!SafeNative(alloc, 0, none, r) || !r[0] || r[0] == ~0ull || !Read<Frame>(r[0]) || !Read<uint64_t>(r[0] + 0x88)) { off = true; Log("reach: no parameters for gesture_, left alone from now on"); return false; }
    reinterpret_cast<uint8_t*>(r[0])[0x20] = 0; reinterpret_cast<uint8_t*>(r[0])[0x21] = 0;
    uint64_t a[8] = {who, gesture, r[0]}, out[4] = {}; if (!SafeNative(play, 3, a, out)) { off = true; Log("reach: gesture_ FAULTED, left alone from now on"); return false; }
    said = out[0]; return true;
}
}
// The partner's, on the clone, with the game's own hands (core/reach.h kHands): asked of her gestures directly, then by the game's native, and
// only if her body plays neither, a movement of ours (core/bodypose.h Grab).
void GameBridge::HandOut(unsigned long long now, uintptr_t her, uint64_t gesture) {
    static const uint64_t hers = Fnv1a("player-2");
    if (const Hand* h = HandOf(gesture)) {   // is it there on her? else the nearest that is
        static bool told = false;
        if (!std::exchange(told, true)) { std::string all; char t[24]; for (const auto& x : kHands) { snprintf(t, sizeof t, " (%.2f s)", ClipLength(hers, x.clip)); all += std::string(" ") + x.name + t; } Log("reach: the game's hands on her, 0 is not there:%s", all.c_str()); }
        const Hand* got = PickHand(h->crouched, h->height, h->left, [&](const Hand& x) { return ClipLength(hers, x.clip) > 0; });
        if (got) h = got;
        gesture = h->gesture; Log("reach: for her %s%s", h->name, got ? "" : ", though none seems to be there");
    }
    const int ran = PlayGestureDirect(BuildRva(0x1DDA660), her, gesture);
    Log("reach: the clone is given %016llx: %s", (unsigned long long)gesture, ran == 1 ? "asked" : "FAILED");
    herReach_ = gesture; herReachAt_ = now; herReachTry_ = 0; herWay_ = PlayerStanceOf(her);
}
void GameBridge::TickHand(unsigned long long now, uintptr_t her) {
    if (grabAt_ && now - grabAt_ > 700) { grabAt_ = 0; Log("reach: our own hand was on her body in %u frames", OwnGrabFrames(1)); }
    if (!herReach_) return;
    for (int l = -1; l < 4; ++l) if (GestureOf(her, l) == herReach_) { Log("reach: the clone plays it, the game's own, layer %d, after %llu ms, way %d", l, now - herReachAt_, herReachTry_ + 1); herReach_ = 0; return; }
    if (now - herReachAt_ <= 100) return;   // seen after 31 to 47 ms when it takes (log 8afb5f63)
    static const uint64_t hers = Fnv1a("player-2"); ++herReachTry_; uint64_t said = 0;
    if (herReachTry_ == 1) { const bool ok = GestureWithParams(hers, herReach_, said); Log("reach: not yet; the game's gesture_: %s, it says %016llx (stance %d)", ok ? "asked" : "not possible", (unsigned long long)said, herWay_); herReachAt_ = now; return; }
    if (herReachTry_ == 2) {   // crouched none of them took (same log), standing all did: the standing one, for the arm alone
        const Hand* h = HandOf(herReach_); const Hand* up = PickHand(false, h ? h->height : 50, h && h->left, [](const Hand& x) { return !x.crouched && ClipLength(Fnv1a("player-2"), x.clip) > 0; });
        if (up && up->gesture != herReach_) { herReach_ = up->gesture; const int ran = PlayGestureDirect(BuildRva(0x1DDA660), her, herReach_); Log("reach: not yet; the standing one, %s: %s", up->name, ran == 1 ? "asked" : "FAILED"); herReachAt_ = now; return; }
    }
    Log("reach: the clone does NOT play %016llx in any way", (unsigned long long)std::exchange(herReach_, 0));
    bodypose::Grab g; g.kind = bodypose::Grab::Take; g.height = PlayerStanceOf(her) == 0 ? 0.55f : 0.20f;
    const bool ok = OwnGrab(1, BuildRva(0x411A510), her, g); grabAt_ = ok ? now : 0;
    Log("reach: so a hand of ours: %s", ok ? "begun" : "NOT possible on this body");
}
void GameBridge::TickReach(unsigned long long now) {
    std::vector<Reach> in; { std::lock_guard lk(reachMu_); in.swap(reachIn_); }
    const uintptr_t her = PlayerProcess(1);
    if (!her) { herReach_ = 0; grabAt_ = 0; if (!in.empty()) Log("reach: the partner takes something, but there is no clone"); return; }
    TickHand(now, her);
    if (in.empty()) return;
    const Reach r = in.back(); const uint64_t state = PlayerStateOf(her);
    bool lies; { std::lock_guard lk(downMu_); lies = GetTickCount64() - downAt_ < 1000 && (downNow_.herDown || downNow_.herDead); }
    bool does = false; for (int l = 0; l < 4 && r.gesture; ++l) does |= GestureOf(her, l) == r.gesture;
    const char* no = copyGiven_ ? "the copy of the pose shows it" : InCinematic() ? "a scene plays" : lies ? "she is down" : now < openHold_ ? "she opens something" :
                     state == kStateDoor || state == kStateLadder || state == kStateMelee || HoldsSomebody(state) ? "she is busy" : does ? "she does it already" : nullptr;
    if (no) { Log("reach: the partner takes something, not played: %s", no); return; }
    HandOut(now, her, r.gesture ? r.gesture : kHands[PlayerStanceOf(her) > 0 ? 6 : 0].gesture);
}
void GameBridge::WatchOpen(unsigned long long now, uintptr_t p0, uint64_t state) {
    static uint64_t asked = 0; static bool holds = false;
    const uint64_t near_ = now - ownNearAt_ < 1500 ? ownNear_.load() : 0;
    if (near_ != std::exchange(asked, near_)) { const uintptr_t t = near_ ? GameThing(near_) : 0; holds = t && IsContainer(ProcessName(t)); if (holds) openNear_ = near_; }
    if (holds) openLately_.Saw(now, near_);
    // Not always the container itself: what lies in it is chosen in its place, seen through the open side (log 776441e9, 10:32:50: the locker at
    // 48.98, the health kit in it at 50.21, and our player opened the locker). Then it is the one, of those near a moment ago, that moves.
    if (openWatch_.Thing() && !openSure_) for (const uint64_t c : openLately_.Since(now)) if (const float ph = PhaseOf(c, ClipOf(c)); ph > 0.01f && ph < 0.99f) {
        openSure_ = true; openWatch_.Is(c); openNear_ = c; Log("open: it was not what the button was for; %016llx moves, at %.2f of its animation", (unsigned long long)c, ph); break;
    }
    const uint64_t thing = openWatch_.Thing();
    const uint64_t clip = thing ? ClipOf(thing) : 0, body = thing ? ClipOf(Fnv1a("player")) : 0;
    if (const uint64_t seen[3] = {thing, clip, body}; thing && std::memcmp(seen, openSeen_, sizeof seen)) {
        std::memcpy(openSeen_, seen, sizeof seen); static int rows = 0;
        if (rows++ < 120) { char layers[1024]; const uintptr_t t = GameThing(thing); AnimLayersOf(t, layers, sizeof layers); Log("open: ours plays %016llx (%.2f s), the thing %016llx (%.2f s), its layers%s", (unsigned long long)body, ClipLength(Fnv1a("player"), body), (unsigned long long)clip, ClipLength(thing, clip), layers); }
    }
    const auto pos = Read<Vec3>(p0 + offPos_); const auto q = Read<Quat>(p0 + offRot_); if (!pos || !q || InCinematic()) return;
    static const uint64_t ourselves = Fnv1a("player"); static const auto placeOf = [](Quat turn, Vec3 at) { Place p; p.p[0] = at.x; p.p[1] = at.y; p.p[2] = at.z; std::memcpy(p.q, &turn, 16); return p; };
    // Another of the kind, not opened yet, for the clone alone (dina cajon): this is how it is with two PCs.
    if (openAsk_ == 1) {
        const uintptr_t t = openNear_ ? GameThing(openNear_) : 0; const auto tp = t ? Read<Vec3>(t + offPos_) : std::nullopt; const auto tq = t ? Read<Quat>(t + offRot_) : std::nullopt;
        if (!tp || !tq || Distance(*tp, *pos) > 2.6f) openAsk_ = 3; else if (openedHere_.count(openNear_)) openAsk_ = 4;
        else {
            const std::string name = ProcessName(t).substr(0, 9); const std::pair<Opened, Place>* like = nullptr;
            for (const auto& k : openKnown_) if (ClipLength(openNear_, k.first.thingClip) > 0) { const uintptr_t kt = GameThing(k.first.thing); if (!like || (kt && ProcessName(kt).substr(0, 9) == name)) like = &k; }
            const bool locker = IsLocker(ProcessName(t)); const auto usual = KnownOpening(locker);   // one of the kind, of an earlier day
            if (!like && ClipLength(openNear_, usual.first.thingClip) > 0) like = &usual;
            Opened twin; if (like) twin = Twin(like->first, like->second, openNear_, placeOf(*tq, *tp)); else { twin.thing = openNear_; twin.pos = *pos; twin.yaw = YawFromQuat(*q); twin.twin = true; }   // its own script knows how
            OnFloor(twin, pos->y);
            openAsk_ = 2; std::lock_guard lk(reachMu_); openOut_.push_back(twin);
        }
        Log("open: another of the kind asked for: %016llx '%s': %s", (unsigned long long)openNear_, t ? ProcessName(t).c_str() : "?", openAsk_ == 2 ? "yes" : openAsk_ == 3 ? "none is near" : "it is open already");
    }
    // What the game laid our body's animation out around: where the body is now, less where the clip has it at this moment.
    Place around; bool known = false;
    if (thing && body && state == OpenWatch::kScript) if (const float ph = PhaseOf(ourselves, body); ph >= 0) if (const auto c = BodyAt(ourselves, body, {}, ph)) {
        around = placeOf(*q, *pos) * c->Back(); known = around.Sound(); static int rows = 0;
        if (known && rows++ < 150) Log("open: ours at %.2f of it, %.2f %.2f %.2f yaw %.2f: laid out around %.2f %.2f %.2f yaw %.2f", ph, pos->x, pos->y, pos->z, YawFromQuat(*q), around.p[0], around.p[1], around.p[2], around.Yaw());
    }
    if (thing && openSure_ && clip && (parts_.thing != thing || parts_.hers)) WatchParts(now, thing, clip, false, ClipLength(thing, clip));
    uint64_t one = holds ? near_ : 0;
    if (!thing) { openSure_ = one != 0; if (!one) for (const uint64_t c : openLately_.Since(now)) if (const uintptr_t t = GameThing(c)) if (const auto at = Read<Vec3>(t + offPos_); at && std::hypot(at->x - pos->x, at->z - pos->z) < 1.8f) { one = c; break; } }
    Opened o; if (!openWatch_.Update(now, state, one, *pos, YawFromQuat(*q), clip, body, o, known ? &around : nullptr)) return;
    if (!openSure_) { Log("open: our player did something by a container, but none of them moved"); return; }
    const uintptr_t t = GameThing(o.thing); openedHere_.insert(o.thing);
    if (const auto tp = t ? Read<Vec3>(t + offPos_) : std::nullopt; tp) if (const auto tq = Read<Quat>(t + offRot_); tq && o.thingClip) { if (openKnown_.size() > 30) openKnown_.erase(openKnown_.begin()); openKnown_.push_back({o, placeOf(*tq, *tp)}); Log("open: it is at %.2f %.2f %.2f yaw %.2f", tp->x, tp->y, tp->z, YawFromQuat(*tq)); }
    Log("open: our player opens %016llx '%s': it plays %016llx, the body %016llx%s", (unsigned long long)o.thing, t ? ProcessName(t).c_str() : "?", (unsigned long long)o.thingClip, (unsigned long long)o.bodyClip, o.fixed ? "" : "; what it is laid out around is NOT known");
    std::lock_guard lk(reachMu_); if (openOut_.size() < 8) openOut_.push_back(o);
}
// Does the furniture really move? Its doors and drawers are looked at while it should. If they do not on this PC's own copy, the next way.
void GameBridge::WatchParts(unsigned long long now, uint64_t thing, uint64_t clip, bool hers, float length) {
    parts_ = {}; parts_.thing = thing; parts_.clip = clip; parts_.hers = hers; parts_.length = length; parts_.from = now; std::string all;
    for (int i = 0; i < 9; ++i) if (const auto p = PartOf(thing, i)) { parts_.last[i] = *p; parts_.has[i] = parts_.any = true; all += std::string(" ") + kParts[i]; }
    if (hers && !realOpen_.On()) parts_.run.Begin(now, length);
    static int rows = 0; if (rows++ < 60) Log("open: %s: its parts:%s", hers ? "for the partner" : "by our player", parts_.any ? all.c_str() : " none by the names known");
}
void GameBridge::TickParts(unsigned long long now) {
    auto& w = parts_; if (!w.thing) return;
    if (!GameThing(w.thing)) { w.thing = 0; return; }
    float most = 0; for (int i = 0; i < 9; ++i) if (w.has[i]) if (const auto p = PartOf(w.thing, i)) { most = std::max(most, p->From(w.last[i])); w.last[i] = *p; }
    // The jump to the first pose is no opening: one done again goes from open to closed at once (1.63 in log 776441e9, taken for it by v8.44).
    const float since = float(now - w.from) / 1000; if (since > 0.15f) w.path += most;
    const float ph = PhaseOf(w.thing, w.clip);
    if (w.hers) {
        using Do = ClipRun::Do; const auto was = w.run.Way(); const ClipRun::Out go = w.run.Update(now, ph, w.any ? w.path : -1.f);
        if (w.run.Way() != was) Log("open: the clip stands at %.2f after %.2f s, its parts went %.2f: %s", ph, since, w.path, w.run.Name());
        if (go.what == Do::Again) PlayClip(w.thing, w.clip, 0.f, nullptr, go.value);
        else if (go.what != Do::Nothing) {
            static const uintptr_t speed = NativeByName("set-animation-speed"), phase = NativeByName("set-animation-phase"); static bool off = false; const uintptr_t fn = go.what == Do::Speed ? speed : phase;
            for (uint64_t layer = 0; layer < 4 && fn && !off; ++layer) { uint64_t a[8] = {w.thing, 0, layer, w.clip}, r[4] = {}; std::memcpy(&a[1], &go.value, 4); if (!SafeNative(fn, 4, a, r)) { off = true; Log("open: set-animation-%s FAULTED, left alone from now on", go.what == Do::Speed ? "speed" : "phase"); } }
        }
    }
    if (now - w.rowAt >= 200) { w.rowAt = now; static int rows = 0; if (rows++ < 400) Log("open: %s, way %d: %.2f s, the clip at %.2f, its parts went %.2f so far", w.hers ? "for the partner" : "by our player", w.hers ? w.run.Way() : 0, since, ph, w.path); }
    if (since > w.length + 0.4f && (!w.hers || w.run.Over())) { SayContainer(w.hers ? "after hers" : "after ours", w.thing); Log("open: %s, way %d: done, its parts went %.2f: %s", w.hers ? "for the partner" : "by our player", w.hers ? w.run.Way() : 0, w.path, !w.any ? "no parts to judge by" : w.path < 0.04f ? "it did NOT move" : "it moved"); w.thing = 0; }
}
std::vector<Opened> GameBridge::TakeOpened() { std::lock_guard lk(reachMu_); return std::exchange(openOut_, {}); }
void GameBridge::QueueOpened(const Opened& o, bool again) { std::lock_guard lk(reachMu_); openAgain_ = again; if (openIn_.size() < 4) openIn_.push_back(o); }
// How the game itself has a container: the same is written down after our own player opened one, to compare.
void GameBridge::SayContainer(const char* when, uint64_t thing) {
    static int rows = 0; if (rows++ > 60) return;
    static const uintptr_t ask[3] = {NativeByName("get-script-state"), NativeByName("interactable-enabled?"), NativeByName("get-openable-spawned-pickup")}; uint64_t say[3] = {};
    for (int i = 0; i < 3; ++i) { uint64_t a[8] = {thing}, r[4] = {}; if (ask[i] && SafeNative(ask[i], 1, a, r)) say[i] = r[0]; }
    Log("open: %s: its script is at %016llx, to be used %d, what it gave %016llx", when, (unsigned long long)say[0], int(say[1] & 0xFF), (unsigned long long)say[2]);
}
// The script a thing of the world runs, as kill-entity asks for it (0xD4F031).
static uintptr_t FindScriptOf() {   // apart: MSVC takes no __try next to objects to clean up
    const auto image = MainModule(); const auto call = [&](uintptr_t at) -> uintptr_t { const auto op = Read<uint8_t>(at); const auto d = Read<int32_t>(at + 1); const uintptr_t to = op && *op == 0xE8 && d ? at + 5 + *d : 0; return to >= image.text && to < image.text + image.textSize ? to : 0; };
    const uintptr_t native = NativeByName("kill-entity"), body = native ? call(native + 0x13) : 0;
    if (body) SetScriptAsker(call(body + 0xAA));
    return body ? call(body + 0x71) : 0;
}
static uintptr_t ScriptAsk() { static const uintptr_t fn = FindScriptOf(); return fn; }
static uintptr_t ScriptOf(uintptr_t process) {
    const uintptr_t fn = ScriptAsk();
    if (!fn || !process) return 0;
    __try { return reinterpret_cast<uintptr_t (*)(uintptr_t)>(fn)(process); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static std::atomic<uint64_t> openingNow_{0};   // what the partner opens right now
void GameBridge::SayCalls(const char* when) {
    static int rows = 0; if (rows++ > 40) return;
    std::vector<ScriptCall> v; const unsigned n = ScriptForCalls(&v); std::string all; char x[40]; std::unordered_map<uintptr_t, uint64_t> ids; for (const auto& e : NativeRegistry()) ids[e.obj] = e.id;
    for (const auto& c : v) { snprintf(x, sizeof x, " %016llx%s x%u", (unsigned long long)ids[c.native], c.named ? "*" : "", c.times); if (all.size() > 850) { Log("open: %s, its script called:%s", when, all.c_str()); all.clear(); } all += x; }
    Log("open: %s, its script called:%s; %u times in all (* named the player)", when, all.c_str(), n);
}
// A message to a container; `as` is the player meanwhile.
bool GameBridge::SendTo(uintptr_t thing, uintptr_t as, uintptr_t sender, const Heard& h) {
    const auto handle = [](uintptr_t p, uint64_t (&o)[2]) { o[0] = p ? Read<uint64_t>(p + 0x80).value_or(0) : 0; o[1] = p ? Read<uint32_t>(p + 0x94).value_or(0) : 0; };
    uint64_t to[2], from[2]; handle(thing, to); handle(sender, from); if (!to[0] || !fnEventSend_) return false;
    alignas(16) uint8_t out[64] = {}; uint64_t v[4][2]; for (int i = 0; i < 4; ++i) { v[i][0] = h.value[i]; v[i][1] = static_cast<uint64_t>(h.kind[i]) << 32; }
    const auto* a = reinterpret_cast<const EventArg*>(v); bool ok = true;
    SetPlayerOverride(as);
    __try { reinterpret_cast<EventSendFn>(fnEventSend_)(out, from, h.name, reinterpret_cast<const ProcessHandle*>(to), a, a + 1, a + 2, a + 3); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    SetPlayerOverride(0);
    return ok;
}
// Opened for good on this PC, by its own script, with the clone as who opens it. False: not this way.
bool GameBridge::RealOpenBegin(unsigned long long now, uintptr_t her) {
    const uintptr_t t = GameThing(opening_.thing), script = realOff_ || !t ? 0 : ScriptOf(t);
    if (!script) { Log("open: not with its own script: %s", realOff_ ? "that moved our own player before" : !t ? "it is not here" : "it has none"); return false; }
    SayContainer("before hers", opening_.thing); openingNow_ = opening_.thing;
    openTail_ = 0;
    ScriptFor([]() -> uintptr_t { const uintptr_t at = GameThing(openingNow_); return at ? ScriptOf(at) : 0; }, []() -> uintptr_t { return g_updateBridge ? g_updateBridge->PlayerProcess(1) : 0; }, 120000);
    arm_ = {}; realOpen_.Begin({now, 0, PlayerStateOf(her), PlayerStateOf(PlayerProcess(0)), 0});
    Log("open: with its own script, she as who opens it"); return true;
}
// Whether our own player's arm goes to what the partner opens: the user sees it, the log did not.
void GameBridge::WatchArm(int why) {
    const uintptr_t me = PlayerProcess(0); armWatchAt_[0] = JointTurnAt(me, armSide_ ? bodypose::ShoulderR : bodypose::ShoulderL); armWatchAt_[1] = JointTurnAt(me, armSide_ ? bodypose::ElbowR : bodypose::ElbowL);
    if (armWatchAt_[0] && armWatchAt_[1]) armWatchWant_ = why; else Log("arm: its joints are not known, not watched");
}
void GameBridge::LookAtArm(unsigned long long now) {
    static unsigned long long at = 0; static int bad = 0; static const uintptr_t joint = NativeByName("get-joint-position");
    const uintptr_t t = GameThing(opening_.thing); if (now - at < 80 || !joint || bad > 5 || !t) return;
    at = now; const auto thing = Read<Vec3>(t + offPos_); Vec3 v[4]; const char* const names[4] = {"r_shoulder", "r_wrist", "l_shoulder", "l_wrist"};
    if (!thing) return;
    for (int i = 0; i < 4; ++i) { uint64_t argv[8] = {Fnv1a("player"), Fnv1a(names[i])}, ret[4] = {}; const auto p = SafeNative(joint, 2, argv, ret) && ret[0] ? Read<Vec3>(ret[0]) : std::nullopt; if (!p || !SpotSane(*p)) { ++bad; return; } v[i] = *p; }
    const float right = ArmWatch::Towards(v[0], v[1], *thing), left = ArmWatch::Towards(v[2], v[3], *thing); arm_.Saw(std::max(right, left));
    // Who writes the arm: looked at once while it reaches, and once later. And whether what is measured is our player at all.
    static bool seen = false; if (!arm_.Reached() || std::exchange(seen, true)) return;
    const uintptr_t me = PlayerProcess(0), her = PlayerProcess(1); const auto mine = me ? Read<Vec3>(me + offPos_) : std::nullopt, hers = her ? Read<Vec3>(her + offPos_) : std::nullopt;
    Log("arm: the %s one; that shoulder is %.2f m from our player and %.2f from her", right > left ? "right" : "left", mine ? std::hypot(v[0].x - mine->x, v[0].z - mine->z) : -1.f, hers ? std::hypot(v[0].x - hers->x, v[0].z - hers->z) : -1.f);
    armSide_ = right > left; WatchArm(1); armWatchLater_ = now + 8000;
}
void GameBridge::SayArm() {
    static const char* const ways[] = {"its hand given to her", "and the goals left out"};
    Log("open: OUR arm, %s: %.2f m towards it at first, %.2f at most, %d looks: %s", ways[armProbe_.Now()], arm_.First(), arm_.Most(), arm_.Looks(), arm_.Looks() < 8 ? "not measured" : arm_.Reached() ? "it REACHED for it" : "it stayed");
    for (const auto& l : HandTieSaid()) Log("tie: %s", l.c_str());
    if (arm_.Looks() >= 8 && armProbe_.Result(arm_.Reached())) Log("open: %s", armProbe_.Kept() ? "so it is done from now on" : armProbe_.Failed() ? "neither way keeps it still" : "the next one the other way");
    arm_ = {};
}
void GameBridge::RealOpenTick(unsigned long long now, uintptr_t her) {
    using Do = RealOpen::Do; const uint64_t clip = ClipOf(opening_.thing), hers = Fnv1a("player-2");
    const Do what = realOpen_.Update({now, PhaseOf(opening_.thing, clip), PlayerStateOf(her), PlayerStateOf(PlayerProcess(0)), ScriptForCalls()});
    if (what == Do::Nothing) {
        if (realOpen_.On()) openHold_ = now + 500;
        if (const uintptr_t t = GameThing(opening_.thing)) if (const auto at = Read<Vec3>(t + offPos_)) HandTie(BuildRva(0x411A510), offPos_, at->x, at->z, armProbe_.Now() == ArmProbe::Alone);
        if (realOpen_.Moving()) LookAtArm(now);
        if (realOpen_.Moving() && openBody_ && now - openAt_ > 400) {   // it opened: does she do it?
            openBody_ = false; const uint64_t plays = ClipOf(hers), state = PlayerStateOf(her); const bool does = RealOpen::Moved(state) || plays == opening_.bodyClip;
            Log("open: she plays %016llx, state %016llx: %s", (unsigned long long)plays, (unsigned long long)state, does ? "moved by it" : !opening_.bodyClip ? "not moved by it, and no animation is known" : PlayClip(hers, opening_.bodyClip, 0.15f, opening_.fixed ? &opening_.at : nullptr) ? "not moved by it: given ours" : "not moved by it, ours FAILED");
        }
        return;
    }
    // Not interact-with: it marks the thing as used (0x1BB4469) and its script did nothing, so our own player could not open it any more
    // either (log 5afe2446: "to be used 0", three times).
    if (what == Do::Use || what == Do::Tell) {
        const uintptr_t t = GameThing(opening_.thing); const bool ran = t && SendTo(t, her, her, Heard::Open(opening_.thing));
        Log("open: %s: %s", what == Do::Use ? "told as when our player opens it" : "nothing yet; once more", ran ? "sent" : "FAILED"); openHold_ = now + 1500; return;
    }
    if (what == Do::Began) {
        // The game takes the button away when our player presses it (log 474e9fbe, "to be used" 0 after ours and 1 after hers). Here nobody did.
        static const uintptr_t off = NativeByName("interactable-disable"); uint64_t v[8] = {opening_.thing}, r[4] = {}; const int done = SafeNative(off, 1, v, r); SayContainer(done ? "its button is taken away" : "its button could NOT be taken away", opening_.thing);
        const float length = ClipLength(opening_.thing, clip); Log("open: it opens for her: %016llx (%.2f s), she plays %016llx, state %016llx", (unsigned long long)clip, length, (unsigned long long)ClipOf(hers), (unsigned long long)PlayerStateOf(her)); WatchParts(now, opening_.thing, clip, true, length); openAt_ = now; openBody_ = true; openHold_ = now + 1500; return; }
    SayArm(); SayCalls(what == Do::Over ? "over" : what == Do::GaveUp ? "it did not begin" : "it moves OUR player"); openHold_ = 0; openStep_ = 0; openBody_ = false; if (what == Do::Over) { openTail_ = opening_.thing; ScriptForLeave(); } else ScriptForEnd();
    if (what == Do::Over) { SayContainer("now", opening_.thing); openDone_ = 1; return; }
    openedHere_.erase(opening_.thing); if (what == Do::TookOurs) { realOff_ = true; return; }
    // The way of v8.45: seen open, but for the game it is not.
    openDone_ = 2; if (opening_.thingClip) { realNot_ = true; std::lock_guard lk(reachMu_); openIn_.insert(openIn_.begin(), opening_); }
}
// The partner opens one: she stands where they stood and does it, and this PC's own copy moves with her.
// She is done, but its script goes on for a while waiting to be told that what is inside is taken, on our own pad. It stays hers until it is
// through with that, or our own player comes to it.
void GameBridge::TickOpenTail(unsigned long long now) {
    static unsigned long long since = 0, looked = 0; static uint64_t of = 0; if (!openTail_) { of = 0; return; }
    if (of != openTail_) { of = openTail_; since = now; } if (now - looked < 100) return; looked = now;
    static const uintptr_t state = NativeByName("get-script-state"); uint64_t a[8] = {openTail_}, r[4] = {}; const uintptr_t t = GameThing(openTail_), p0 = PlayerProcess(0);
    const uint64_t at = t && state && SafeNative(state, 1, a, r) ? r[0] : 0; const auto its = t ? Read<Vec3>(t + offPos_) : std::nullopt, ours = p0 ? Read<Vec3>(p0 + offPos_) : std::nullopt;
    const bool here = its && ours && std::hypot(its->x - ours->x, its->z - ours->z) < 1.2f, through = !t || at == 0x3112ec9aa29ab642ull;   // where it ends (log 474e9fbe)
    if (!here && !through && now - since < 100000) return;
    Log("open: it is ours again after %llu ms: %s, its script at %016llx", now - since, through ? "it is through" : here ? "our player is at it" : "long enough", (unsigned long long)at); openTail_ = 0; ScriptForEnd();
}
void GameBridge::TickOpen(unsigned long long now) {
    TickOpenTail(now);
    if (armWatchLater_ && now > armWatchLater_) { armWatchLater_ = 0; WatchArm(2); }
    static const uint64_t hers = Fnv1a("player-2");
    if (const unsigned n = LoadRequests() + CheckpointRestarts(); n != openLoads_) { openLoads_ = n; openedHere_.clear(); openStep_ = 0; openHold_ = 0; ScriptForEnd(); openTail_ = 0; realOpen_ = {}; parts_.thing = 0; openNear_ = 0; openLately_ = {}; std::lock_guard lk(reachMu_); openIn_.clear(); }
    TickParts(now);
    const uintptr_t her = PlayerProcess(1);
    if (!openStep_) {
        bool again; { std::lock_guard lk(reachMu_); if (openIn_.empty()) return; opening_ = openIn_.front(); openIn_.erase(openIn_.begin()); again = openAgain_; }
        const uintptr_t t = GameThing(opening_.thing); const bool new_ = openedHere_.insert(opening_.thing).second, seenOnly = std::exchange(realNot_, false);
        if (t && her && new_ && !again && !seenOnly) {
            const auto at = Read<Vec3>(her + offPos_); const uint64_t state = PlayerStateOf(her); bool lies; { std::lock_guard lk(downMu_); lies = GetTickCount64() - downAt_ < 1000 && (downNow_.herDown || downNow_.herDead); }
            if (at && !InCinematic() && !lies && state != kStateMelee && !HoldsSomebody(state) && WorldSpotUsable(opening_.pos, &*at) && RealOpenBegin(now, her)) {
                Log("open: the partner's %016llx '%s'", (unsigned long long)opening_.thing, ProcessName(t).c_str());
                { std::lock_guard lk(cloneMu_); openSpot_ = opening_.pos; openYaw_ = opening_.yaw; }
                openAt_ = now; openHold_ = now + 1500; openPlace_ = true; openStep_ = 10; return;
            }
        }
        float length = t ? ClipLength(opening_.thing, opening_.thingClip) : 0.f;
        const char* said = !t ? "is not in this level" : !new_ && !again ? "was open here already" : length <= 0 ? "does not have that animation" : (WatchParts(now, opening_.thing, opening_.thingClip, true, length), PlayClip(opening_.thing, opening_.thingClip, 0.f)) ? "is asked to open" : "FAILED";
        Log("open: the partner's %016llx '%s' %s (%016llx, %.2f s)", (unsigned long long)opening_.thing, t ? ProcessName(t).c_str() : "?", said, (unsigned long long)opening_.thingClip, length);
        const auto at = her ? Read<Vec3>(her + offPos_) : std::nullopt; const uint64_t state = her ? PlayerStateOf(her) : 0;
        bool lies; { std::lock_guard lk(downMu_); lies = GetTickCount64() - downAt_ < 1000 && (downNow_.herDown || downNow_.herDead); }
        const char* no = !her || !at ? "there is no clone" : copyGiven_ ? "the copy of the pose shows it" : InCinematic() ? "a scene plays" : lies ? "she is down" : state == kStateMelee || HoldsSomebody(state) ? "she fights" :
                         !WorldSpotUsable(opening_.pos, &*at) ? "that place cannot be" : nullptr;
        openAt_ = now;
        if (no) { Log("open: the clone does not do it: %s", no); return; }
        // Where the clip has her at its start; without what it is laid out around, where the partner stood.
        const auto start = opening_.fixed ? BodyAt(hers, opening_.bodyClip, opening_.at, 0.f) : std::nullopt; const Vec3 there = start ? Vec3{start->p[0], opening_.pos.y, start->p[2]} : opening_.pos; const float yaw = start ? start->Yaw() : opening_.yaw;
        const bool good = Distance(there, opening_.pos) < 2.f; if (!good) opening_.fixed = false;
        Log("open: she begins at %.2f %.2f %.2f yaw %.2f; the partner stood at %.2f %.2f %.2f yaw %.2f%s", there.x, there.y, there.z, yaw, opening_.pos.x, opening_.pos.y, opening_.pos.z, opening_.yaw, !start ? " (no start known)" : good ? "" : " (too far, not used)");
        { std::lock_guard lk(cloneMu_); openSpot_ = good ? there : opening_.pos; openYaw_ = good ? yaw : opening_.yaw; }
        openHold_ = now + 2400; openPlace_ = true; openStep_ = 1; openBody_ = false;
        return;
    }
    if (!her) { openStep_ = 0; openHold_ = 0; ScriptForEnd(); openTail_ = 0; realOpen_ = {}; return; }
    if (openStep_ == 10) { RealOpenTick(now, her); return; }
    const auto ours = [&](const char* why) { Log("open: her body: %s; a hand that takes instead", why); HandOut(now, her, kHands[PlayerStanceOf(her) > 0 ? 4 : 2].gesture); };
    if (openStep_ == 1 && now - openAt_ >= 100) {   // she is there by now
        openStep_ = 2; const float length = ClipLength(hers, opening_.bodyClip); openBody_ = length > 0 && PlayClip(hers, opening_.bodyClip, 0.15f, opening_.fixed ? &opening_.at : nullptr);
        if (openBody_) { openHold_ = openAt_ + 100 + static_cast<unsigned long long>(std::min(length, 4.f) * 1000); Log("open: her body is given %016llx (%.2f s)", (unsigned long long)opening_.bodyClip, length); }
        else ours(length > 0 ? "the game would not play it" : "she does not have that animation");
    } else if (openStep_ == 2 && now - openAt_ >= 350) {   // does she?
        openStep_ = 3; const uint64_t clip = ClipOf(hers), thing = ClipOf(opening_.thing);
        Log("open: now she plays %016llx, the thing %016llx", (unsigned long long)clip, (unsigned long long)thing);
        if (openBody_ && clip != opening_.bodyClip) { openBody_ = false; openHold_ = now + 1800; ours("it did not begin"); }
    } else if (openStep_ == 3 && now >= openHold_) {
        openStep_ = 0; static const uintptr_t stop = NativeByName("stop-animating"); uint64_t a[8] = {hers}, r[4] = {};
        if (openBody_ && ClipOf(hers) == opening_.bodyClip && stop) SafeNative(stop, 1, a, r);
        const auto end = Read<Vec3>(her + offPos_); const auto meant = opening_.fixed ? BodyAt(hers, opening_.bodyClip, opening_.at, 1.f) : std::nullopt;
        if (end) Log("open: over at %.2f %.2f %.2f, meant to be at %.2f %.2f", end->x, end->y, end->z, meant ? meant->p[0] : 0.f, meant ? meant->p[2] : 0.f);
    }
}
// The story's own Dina, while the game moves our player for a scene or to be helped up (user, 2026-12-25: E at such a place in
// wat-explore-crossover and nothing more came). Where she is and whether a script has her. Log only.
// The story's Dina, seen or not. Her looks, her gear, being bumped into and being noticed: nothing else. The older
// QueueCompanionHidden also sets her script mode, which is the story's own, and shows whatever lies within 1.2 m of her.
// The game moves characters in memory while they live (twice in 2 s in the help up of log d92a1464), so who is who goes by id.
static uint32_t IdOf(uintptr_t proc) { return proc ? Read<uint32_t>(proc + 148).value_or(0) : 0; }
void GameBridge::ShowStoryDina(uintptr_t dina, bool visible, bool news) {
    const uint64_t id = Fnv1a(ProcessName(dina));
    uint64_t one[8] = {id}, none[8] = {visible ? 0ull : id}, vis[8] = {id, visible ? 1ull : 0ull}, inv[8] = {id, visible ? 0ull : 1ull}, ret[4] = {};
    int bodyOf = 0; const uint32_t body = SeenMeshes(dina, &bodyOf);
    if (!visible && body) { swapBody_ = body; swapBodyOf_ = IdOf(dina); }
    int ran = SafeNative(BuildRva(0xD54D00), 2, vis, ret);
    if (visible && swapBodyOf_ == IdOf(dina) && swapBody_) SafeApplyMeshMask(dina, swapBody_, bodyOf);   // the ones she had, not all
    if (visible) { const uint32_t after = SeenMeshes(dina, &bodyOf); Log("storyswap: her body: meshes %x of %d seen, %x before she was hidden", after, bodyOf, swapBodyOf_ == IdOf(dina) ? swapBody_ : 0u); }
    if (news) {
        ran += SafeNative(BuildRva(visible ? 0x632E20 : 0x631C70), 1, one, ret);   // her collider
        ran += SafeNative(BuildRva(0xC9CC10), 1, none, ret);                       // our player walks through her
        ran += SafeNative(BuildRva(visible ? 0x633300 : 0x632260), 1, one, ret);   // she notices enemies
        ran += SafeNative(BuildRva(0x423490), 2, inv, ret);                        // and they her
        ran += SafeNative(BuildRva(0x421FF0), 2, inv, ret);
    }
    RunOnGameFiber([this, dina, visible, news, ran] {
        const uintptr_t walk = BuildRva(0x1448C10), clone = PlayerProcess(1), own = PlayerProcess(0);
        const auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
        if (findBuddyOnFiber() != dina) return;   // another level by now
        const auto at = Read<Vec3>(dina + offPos_), me = own ? Read<Vec3>(own + offPos_) : std::nullopt, her = clone ? Read<Vec3>(clone + offPos_) : std::nullopt;
        if (!walk || !mgr || !*mgr || !at || !me) return;
        OwnerHide oh{}; std::string names; GearShow back{&swapGear_};
        if (static uint32_t whose = 0; std::exchange(whose, IdOf(dina)) != IdOf(dina) || swapGear_.size() > 512) swapGear_.clear();   // another Dina, other pieces
        if (attachOwner_.size() > 4096) attachOwner_.clear();
        oh.names = &names; oh.cache = &attachOwner_; oh.done = &swapGear_;
        oh.has[0] = oh.has[1] = true; oh.pos[0] = *at; oh.pos[1] = *me;
        // The clone's jacket, hair and bag are pieces of their own. When she goes on from where the story's Dina ended the two
        // stand on one spot, and what lies there must not be taken for the other's.
        std::unordered_set<uintptr_t> cloth; int back1 = 0;
        for (const uintptr_t p : {own, clone}) {
            const auto inv = p ? Read<uintptr_t>(p + 11264) : std::nullopt;
            for (uint32_t i = 0; inv && *inv && i < 48; ++i) {
                const uintptr_t obj = SafePropObject(*inv, i);
                if (obj == ~uintptr_t(0)) break;
                if (!obj) continue;
                cloth.insert(obj);
                int t = 0, v = 0;
                if (p == clone && !visible && SafeMeshCounts(obj, &t, &v) == 1 && v < t && SafeShowMeshes(obj, true) == 1) ++back1;
            }
        }
        oh.others = &cloth;
        if (static int rows = 0; back1 && rows++ < 40) Log("storyswap: %d pieces of the clone's own were hidden, shown again (%.1f m from the story's Dina)", back1, her ? Distance(*at, *her) : -1.f);
        if (her) { oh.has[2] = true; oh.pos[2] = *her; }
        for (uint32_t off : {512u, 528u}) if (const auto r = Read<uintptr_t>(*mgr + off); r && *r) {
            if (visible) SafeWalk(walk, *mgr, *r, nullptr, &GearShowVisitor, reinterpret_cast<uintptr_t>(&back));
            else SafeWalk(walk, *mgr, *r, nullptr, &OwnerHideVisitor, reinterpret_cast<uintptr_t>(&oh));
        }
        if (visible) {
            std::string had; char b[32]; int none = 0;
            for (const auto& [id, mask] : swapGear_) if (mask) { snprintf(b, sizeof b, " %x", mask); had += b; } else ++none;
            Log("storyswap: her pieces: %d of %zu shown again, %d were not seen before; meshes%s", back.n, swapGear_.size(), none, had.c_str());
            // Kept: in a help up she is hidden again with the clone beside her, when a piece not known as hers must wait.
        }
        if (news) Log("storyswap: the story's Dina %s: %d of 6 orders ran, %d pieces of hers%s", visible ? "shown" : "hidden", ran, visible ? back.n : oh.hid, names.c_str());
    }, true);
}
// The help up, played by the clone in the story Dina's place (core/scenehelp.h; "dina ayuda"). Log d92a1464 gave the order: the
// game sends each of the two 'play-animation' with a block that names the animation and holds the spot of the world it is tied
// to. fiber_hook gives the clone the same order in the same moment. Script context, each 60 ms.
static bool InScenePose(uintptr_t proc) {
    static const uint64_t once = Fnv1a("s_script-full-body-ap"), loop = Fnv1a("s_script-full-body-loop-ap");
    const uint64_t s = AnimStateOf(proc); return s == once || s == loop;
}
void GameBridge::TickSceneHelp(unsigned long long now, uintptr_t me, uintptr_t dina, uintptr_t clone, bool ours, bool cine, bool scripted) {
    using Do = SceneHelp::Do;
    const auto pd = dina ? Read<Vec3>(dina + offPos_) : std::nullopt, pc = clone ? PlaceOf(clone) : std::nullopt, pm = me ? PlaceOf(me) : std::nullopt;
    if (IdOf(clone) != helpClone_ || IdOf(dina) != helpDina_) {
        if (help_.Holds()) Log("scenehelp: begun again, another clone or Dina (%u %u, before %u %u)", IdOf(clone), IdOf(dina), helpClone_, helpDina_);
        help_.Reset(); helpClone_ = IdOf(clone); helpDina_ = IdOf(dina);
    }
    const bool can = helpOn_.load() && swapOn_.load() && pd && pc && pm && !cine && !cloneApart_.load() && !help_.Failed() && Distance(*pd, *pm) < 12.f && (ours || help_.Holds());
    const uintptr_t send = BuildRva(0x156F870);
    SceneRelayArm(can && send ? dina : 0, can && send ? clone : 0, send);
    if (const int sent = SceneRelayTake(); sent > 0) help_.Sent(now);
    else if (sent < 0) { helpOn_ = false; Log("scenehelp: the clone's side had an error, not used again"); }
    const bool pose = clone && InScenePose(clone);
    const float d = pd && pc ? Distance(*pd, *pc) : 99.f;
    const Do what = help_.Update(now, pose, d < 0.8f, SwapScene(), scripted);
    helping_ = help_.Holds();
    if (what != Do::None) Log("scenehelp: %s (in the pose %d, %.2f m from the story's Dina, state %016llx)", what == Do::ShowPartner ? "the clone plays the part, she is the one shown" :
        what == Do::ShowStory ? "the clone does not play it, the story's Dina is shown" : "over", pose, d, static_cast<unsigned long long>(PlayerStateOf(clone)));
    if (what == Do::ShowPartner && dina) { ShowStoryDina(dina, false, false); QueuePlayerShow(1, true); helpHideAt_ = now; }
    if (what == Do::ShowStory && dina && SwapScene()) { ShowStoryDina(dina, true, false); QueuePlayerShow(1, false); }
    if ((what == Do::ShowStory || what == Do::Over) && pose) {
        static const uintptr_t stop = NativeByName("stop-animating");
        uint64_t a[8] = {Fnv1a("player-2")}, r[4] = {};
        Log("scenehelp: her animation stopped: %d", stop ? SafeNative(stop, 1, a, r) : -1);
    }
    if (help_.Shown() && dina && now - helpHideAt_ > 1000) { ShowStoryDina(dina, false, false); helpHideAt_ = now; }   // a piece that came later
    if (help_.Shown() && clone) {   // she is the one to be seen: whatever else hid her, whole again
        int total = 0; static int fixes = 0;
        if (const uint32_t seen = SeenMeshes(clone, &total); !seen && total) { if (fixes++ < 40) Log("scenehelp: the clone was hidden while she plays the part, shown again"); QueuePlayerShow(1, true); }
    }
    // How the scene goes, twice a second: the three of them.
    static unsigned long long rowAt = 0; static int rows = 0;
    if ((help_.Holds() || SwapScene()) && !cine && now - rowAt >= 500 && rows < 300 && pd && pm) {
        rowAt = now; ++rows;
        Log("scenehelp: dina %016llx at %.2f %.2f %.2f; clone %016llx (%016llx) at %.2f %.2f %.2f, %.2f m apart; we %016llx at %.2f %.2f %.2f", static_cast<unsigned long long>(AnimStateOf(dina)), pd->x, pd->y, pd->z,
            static_cast<unsigned long long>(clone ? AnimStateOf(clone) : 0), static_cast<unsigned long long>(clone ? PlayerStateOf(clone) : 0), pc ? pc->x : 0.f, pc ? pc->y : 0.f, pc ? pc->z : 0.f, d,
            static_cast<unsigned long long>(AnimStateOf(me)), pm->x, pm->y, pm->z);
    }
}
void GameBridge::TickStorySwap(unsigned long long now, uint64_t own) {
    using Show = StorySwap::Show;
    const bool on = swapOn_.load();
    if ((!on && swap_.Now() == Show::Both && !help_.Holds()) || now - swapLookAt_ < 60) return;
    swapLookAt_ = now;
    const uintptr_t me = PlayerProcess(0), clone = PlayerProcess(1);
    uintptr_t dina = findBuddyOnFiber();
    if (dina && (dina == me || dina == clone || Lower(ProcessName(dina)) != "dina")) dina = 0;
    const auto at = dina ? Read<Vec3>(dina + offPos_) : std::nullopt;
    const auto mine = me ? PlaceOf(me) : std::nullopt;
    bool scripted = false;
    if (dina) { uint64_t a[8] = {Fnv1a(ProcessName(dina))}, r[4] = {}; scripted = SafeNative(BuildRva(0x63C270), 1, a, r) && (r[0] & 0xFF); }
    // Far from us and by herself she may do as the story likes, unseen.
    const bool ours = own == Fnv1a("ScriptMove") || own == Fnv1a("Script") || own == Fnv1a("Investigate");
    const float d = at && mine ? Distance(*at, *mine) : 99.f;
    const bool cine = InCinematic(), news = swap_.Update(now, on, clone && !cloneApart_.load(), at && mine, cine, swap_.Helps(scripted, ours, d));
    static bool wasScripted = false; static int rows = 0;
    if (scripted != wasScripted && rows++ < 120) Log("storyswap: a scripted move of hers %s, %.1f m from us, our state %016llx, cutscene %d", scripted ? "begins" : "is over", d, static_cast<unsigned long long>(own), cine);
    wasScripted = scripted;
    const Show show = swap_.Now();
    swapShown_ = static_cast<int>(show);
    if (news) {
        Log("storyswap: %s (on %d, clone %d, story's Dina %d, cutscene %d, scripted %d, %.1f m from us, our state %016llx)", show == Show::Story ? "the story's Dina has her part, the clone is hidden" :
            show == Show::Partner ? "the clone is shown, the story's Dina is hidden" : "both are shown", on, clone != 0, dina != 0, cine, scripted, d, static_cast<unsigned long long>(own));
        if (dina) ShowStoryDina(dina, show != Show::Partner, true);
        if (clone) QueuePlayerShow(1, show != Show::Story);
        if (swap_.Ended() && scripted) Log("storyswap: she still waits for us there, the clone stays where she is");
        else if (swap_.Ended() && clone && at) {   // the clone goes on from where she ended
            const auto q = Read<Quat>(dina + offRot_); const float yaw = q ? YawFromQuat(*q) : 0.f; const Vec3 to = *at;
            { std::lock_guard lk(swapMu_); swapEnd_ = to; }
            RunOnGameFiber([this, clone, to, yaw] {
                if (PlayerProcess(1) != clone) return;
                cloneFixAt_ = GetTickCount64(); { std::lock_guard lk(cloneMu_); move_.Reset(); }
                const auto her = PlaceOf(clone);
                const bool there = her && Distance(*her, to) < 0.6f;   // she played the part herself
                Log("storyswap: the clone goes on from %.1f %.1f %.1f: %s", to.x, to.y, to.z, there ? "she is there" : engineTeleport(clone, to, yaw) ? "sent" : "FAILED");
            }, true);
        }
        swapAt_ = now;
    } else if (show == Show::Partner && dina && (IdOf(dina) != swapDina_ || now - swapAt_ > 1000)) {   // a new one after a load, or a piece that came later
        ShowStoryDina(dina, false, IdOf(dina) != swapDina_); swapAt_ = now;
    } else if (show == Show::Story && clone && IdOf(clone) != swapClone_ && !help_.Shown()) QueuePlayerShow(1, false);
    TickSceneHelp(now, me, dina, clone, ours, cine, scripted);
    swapDina_ = IdOf(dina); swapClone_ = IdOf(clone);
}
// Our own states, view and command groups around things like a note (log 4a35a9d7), and whether the view was left behind.
void GameBridge::WatchOwnView(unsigned long long now, uintptr_t me, uint64_t own) {
    static uint64_t was = 0; static unsigned long long rowAt = 0; static int rows = 0; static std::string groups;
    const auto at = me ? PlaceOf(me) : std::nullopt; float q[4]; Vec3 view;
    if (!at || !CamLocatorHookInstall(BuildRva(0x1B1A020)) || !OwnCameraRotation(q, &view)) return;
    if (viewStuck_.Update(now, view, *at, InCinematic())) {
        viewStuckNews_ = true;
        Log("ownview: STUCK, the view stays at %.2f %.2f %.2f and we are at %.2f %.2f %.2f, state %016llx; groups%s", view.x, view.y, view.z, at->x, at->y, at->z, static_cast<unsigned long long>(own), CommandGroupsOn().c_str());
    }
    if (rows >= 700) return;
    if (own != was) {
        const Vec3 z = LocatorZ(q); ++rows;
        Log("ownstate: %016llx -> %016llx at %.2f %.2f %.2f, view %.2f m off, yaw %.2f", static_cast<unsigned long long>(was), static_cast<unsigned long long>(own), at->x, at->y, at->z, Distance(view, *at), std::atan2(z.x, z.z));
        was = own;
    }
    if (now - rowAt > 500) if (std::string g = CommandGroupsOn(); g != groups) { rowAt = now; ++rows; groups = std::move(g); Log("groups: (ours/hers/left out)%s", groups.c_str()); }
}
void GameBridge::FreeOwnView() {
    RunInScriptContext([] {
        Log("ownview: asked to let go; groups%s", CommandGroupsOn().c_str());
        for (const char* n : {"force-player-enter-inspect", "player-investigate-make-readable", "camera-disable", "camera-disable-all", "camera-abandon-all"}) if (const uintptr_t fn = NativeByName(n)) LogCodeOnce(n, fn, 1024);
        const uintptr_t fn = NativeByName("camera-disable-all"); uint64_t argv[8] = {}, ret[4] = {};
        Log("ownview: camera-disable-all: %s", !fn ? "not there" : SafeNative(fn, 0, argv, ret) ? "ran" : "FAULTED");
    });
}
void GameBridge::WatchStoryPartner(unsigned long long now, uint64_t own) {
    const bool on = own == Fnv1a("ScriptMove") || own == Fnv1a("Script") || own == Fnv1a("Investigate");
    static uint64_t was = 0; static unsigned long long at = 0; static int rows = 0;
    const bool news = own != was && (on || was == Fnv1a("ScriptMove") || was == Fnv1a("Script") || was == Fnv1a("Investigate"));
    was = own;
    if ((!news && !(on && now - at > 1000)) || rows >= 200) return;
    at = now; ++rows;
    const auto name = [](uint64_t s) { return s == Fnv1a("ScriptMove") ? "ScriptMove" : s == Fnv1a("Script") ? "Script" : s == Fnv1a("Investigate") ? "Investigate" : "over"; };
    const uintptr_t me = PlayerProcess(0), her = PlayerProcess(1), buddy = findBuddyOnFiber();
    const auto pm = me ? PlaceOf(me) : std::nullopt, ph = her ? PlaceOf(her) : std::nullopt;
    const auto pb = buddy && buddy != me && buddy != her ? Read<Vec3>(buddy + offPos_) : std::nullopt;
    if (!pm) return;
    if (!pb) { Log("storypartner: %s at %.1f %.1f %.1f, no companion of the story; the clone %.1f m off", name(own), pm->x, pm->y, pm->z, ph ? Distance(*pm, *ph) : -1.f); return; }
    uint64_t a[8] = {Fnv1a(ProcessName(buddy))}, r[4] = {}, b[4] = {};
    const bool scripted = SafeNative(BuildRva(0x63C270), 1, a, r) && (r[0] & 0xFF);
    const bool pack = SafeNative(BuildRva(0x636280), 1, a, b) && b[0];
    Log("storypartner: %s at %.1f %.1f %.1f, '%s' %.1f m off (%.1f %.1f %.1f), scripted %d, in an action pack %d; the clone %.1f m from us, %.1f m from her", name(own), pm->x, pm->y, pm->z, ProcessName(buddy).c_str(),
        Distance(*pm, *pb), pb->x, pb->y, pb->z, scripted, pack, ph ? Distance(*pm, *ph) : -1.f, ph ? Distance(*pb, *ph) : -1.f);
}
uint64_t GameBridge::OwnNear() const { return GetTickCount64() - ownNearAt_.load() < 1500 ? ownNear_.load() : 0; }
// The door in front of her, used by her. As read in the game's code:
//   get-closest-enabled-interactable <metres> <lowest> <highest>   around the player asked about, 0 = none
//   interact-with <thing> <who> <nobody?>        request-interact <thing> <who> ...
// player-enter-ladder <value> <point>: finds a ladder at the point (vf+0x178 of the part at player+0x3230) and, only with one,
// puts "the player" on it. With no point the game takes one above and ahead of the player's feet. v8.14 gave it the feet: it
// found nothing until she touched the ladder, and then put her on it 1.2 m too low, under the floor (17:52:02). How far above
// and ahead, and what the value is when nobody says, are read from that code.
void GameBridge::AskLadder(uintptr_t p1, int way) {
    static const uintptr_t enter = NativeByName("player-enter-ladder");
    static bool off = false, once = false;
    static float up = 1.25f, ahead = 0.5f, value = 1.5f;
    if (off || !enter || PlayerProcess(1) != p1) return;
    const auto her = PlaceOf(p1);
    if (!her) return;
    if (!once) {   // read only
        once = true;
        const auto part = Read<uintptr_t>(p1 + 0x3230), table = part && *part ? Read<uintptr_t>(*part) : std::nullopt;
        const uintptr_t fn = table ? Read<uintptr_t>(*table + 0x178).value_or(0) : 0;
        const auto constant = [fn](uint32_t at, uint32_t lead, uint32_t size) -> std::optional<float> {   // the float an instruction loads
            const auto head = Read<uint32_t>(fn + at); const auto disp = Read<int32_t>(fn + at + size - 4);
            return head && *head == lead && disp ? Read<float>(fn + at + size + *disp) : std::nullopt;
        };
        if (fn) {
            const auto u = constant(0xF6, 0xB841E2C4, 9), a = constant(0xFF, 0xB859E2C4, 9), v = constant(0x19B, 0x0510FAC5, 8), r = constant(0x144, 0x1510FAC5, 8);
            const bool sane = u && a && *u > 0.f && *u < 2.5f && *a >= 0.f && *a < 2.f;
            if (sane) { up = *u; ahead = *a; if (v && std::fabs(*v) <= 10.f) value = *v; }
            Log("ladder: the game looks %.2f m above and %.2f m ahead, within %.2f, value %.2f: %s", u.value_or(-99.f), a.value_or(-99.f), r.value_or(-99.f), v.value_or(-99.f), sane ? "used" : "not usable, 1.25 and 0.50 then");
        }
    }
    Vec3 at; float yaw;
    { std::lock_guard lk(cloneMu_); at = move_.Rung(way); yaw = move_.RungYaw(way); }
    const Vec3 to = LadderPoint(at, yaw, up, ahead);
    alignas(16) float point[4] = {to.x, to.y, to.z, 1.f};
    uint64_t argv[8] = {}, ret[4] = {};
    std::memcpy(&argv[0], &value, 4); argv[1] = reinterpret_cast<uint64_t>(point);
    SetPlayerOverride(p1);
    const int ran = SafeNative(enter, 2, argv, ret);
    SetPlayerOverride(0);
    off = !ran;
    Log("ladder: asked for her %s: at %.2f %.2f %.2f, she is at %.2f %.2f %.2f: %s", way == 2 ? "where the partner is on it" : "where the partner took it", to.x, to.y, to.z, her->x, her->y, her->z, ran ? "ran" : "FAULTED, left alone from now on");
}
void GameBridge::AskDoor(uintptr_t p1, int way) {
    static const uintptr_t closest = NativeByName("get-closest-enabled-interactable"), now = NativeByName("interact-with"), ask = NativeByName("request-interact");
    const uintptr_t f = way == 1 ? now : ask;
    if (doorFaults_ || !closest || !f || PlayerProcess(1) != p1) return;
    const float range[3] = {1.8f, -1.f, 2.2f};
    uint64_t argv[8] = {}, ret[4] = {};
    for (int i = 0; i < 3; ++i) std::memcpy(&argv[i], &range[i], 4);
    const uint64_t named = partnerDoor_.load();   // the partner says which one: around her the game finds none (2026-12-25 16:12:24)
    SetPlayerOverride(p1);
    const int found = named ? 1 : SafeNative(closest, 3, argv, ret);
    const uint64_t thing = named ? named : found ? ret[0] : 0;
    if (static bool once = false; thing && !once) {   // read only: what the two natives call on the door itself, and the ladder ones
        once = true;
        const uintptr_t proc = enemyProcess(thing);
        const auto part = proc ? Read<uintptr_t>(proc + 0x4A8) : std::nullopt;
        const auto table = part && *part ? Read<uintptr_t>(*part) : std::nullopt;
        if (table) for (const int at : {0x10, 0x30}) if (const auto fn = Read<uintptr_t>(*table + at)) LogCodeOnce(at == 0x10 ? "door-vf-10" : "door-vf-30", *fn, 2048);
        for (const char* n : {"player-enter-ladder", "player-force-ladder-climb-up", "interactable-enabled?"}) if (const uintptr_t fn = NativeByName(n)) LogCodeOnce(n, fn, 1024);
    }
    int ran = 0;
    if (thing) { uint64_t a[8] = {thing, Fnv1a("player-2")}, r[4] = {}; ran = SafeNative(f, 2, a, r); }
    SetPlayerOverride(0);
    doorFaults_ += !found || (thing && !ran);
    Log("door: %s: %s %016llx: %s", way == 1 ? "interact-with" : "request-interact", named ? "the partner's door" : "the closest thing to her is", (unsigned long long)thing, !found ? "FAULTED" : !thing ? "nothing to use" : ran ? "asked for her" : "FAULTED");
}
// The game shows what to press beside whoever holds an enemy, or could hit or grab one. On the clone that is the partner's to
// see, not ours. The game's two switches take nothing, are one for all, and count for one frame only. v8.5 to v8.7 asked for
// them from TickCombat, every second or third frame, and the prompts stayed. Now they are asked for in every frame.
void GameBridge::HidePrompts() {
    GameBridge* b = g_updateBridge;
    if (!b) return;
    static const uintptr_t natives[2] = {NativeByName("player-suppress-meatshield-hud"), NativeByName("player-block-melee-prompts")};
    const auto now = GetTickCount64();
    // The cameras of a blow, while it is only she who strikes. By their code they are switches like the two above.
    static const char* const names[3] = {"disable-melee-animated-cameras", "melee-camera-disable", "disable-melee-camera-npc-focus"};
    static uintptr_t cams[3] = {OneFrameSwitch(names[0]) ? NativeByName(names[0]) : 0, OneFrameSwitch(names[1]) ? NativeByName(names[1]) : 0, OneFrameSwitch(names[2]) ? NativeByName(names[2]) : 0};
    if (now < b->blowViewUntil_) for (int i = 0; i < 3; ++i) if (cams[i]) {
        uint64_t argv[8] = {}, ret[4] = {};
        if (!SafeNative(cams[i], 0, argv, ret)) { cams[i] = 0; Log("blowview: %s FAULTED, left alone from now on", names[i]); }
    }
    for (int i = 0; i < 2; ++i) {
        PromptHide& h = b->promptHide_[i];
        if (!natives[i] || h.off || now >= h.until) continue;
        uint64_t argv[8] = {}, ret[4] = {};
        if (SafeNative(natives[i], 0, argv, ret)) ++h.asked;
        else { h.off = true; Log("hideprompt: %s FAULTED, left alone from now on", i ? "blow" : "hold"); }
    }
    b->DownFrame();
}
// Down and up. Which of the game's calls to use, what they take and in which order is learned from Twelve Weeks by Kellie -
// https://github.com/kelliex3/Twelve-Weeks (GPL-3.0; see NOTICE), tools/ext/t2r-ext.c feature_downed, downed_set, revived_recv.
namespace {
bool DownCall(const char* name, int argc = 0, uint64_t a = 0, uint64_t b = 0, uint64_t* out = nullptr) {
    static std::mutex mu; static std::map<std::string, uintptr_t> fns;
    uintptr_t fn; {
        std::lock_guard lk(mu);
        auto f = fns.find(name);
        if (f == fns.end()) { f = fns.emplace(name, NativeByName(name)).first; Log("downed: %s: %s", name, f->second ? "found" : "NOT in this game"); }
        fn = f->second;
    }
    if (!fn) return false;
    uint64_t argv[8] = {a, b}, ret[4] = {};
    if (!SafeNative(fn, argc, argv, ret)) { std::lock_guard lk(mu); fns[name] = 0; Log("downed: %s FAULTED, left alone from now on", name); return false; }
    if (out) *out = ret[0];
    return true;
}
uint64_t FloatArg(float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; }
float OwnHealthNow() {   // a whole number in this build, a float in others
    uint64_t r = 0; if (!DownCall("get-player-health", 0, 0, 0, &r)) return -1.f;
    const uint32_t lo = uint32_t(r); float f; std::memcpy(&f, &lo, 4);
    return lo > 0x10000 && f > 0.0001f && f < 100000.f ? f : float(int32_t(lo));
}
const uint64_t kOwnSid = Fnv1a("player"), kHerSid = Fnv1a("player-2");
void CannotDie(uint64_t who, bool on) { DownCall("character-set-invincibility-cannot-die-threshold", 2, who, FloatArg(on ? 1.f : -1.f)); }
const char* const kReachOut = "ellie-scav-tense-crouch-pickup-0cm-right-arm--move-fw-part--gesture";   // the hand that reaches down, of the game itself
}
float GameBridge::OwnHealth() const { return GetTickCount64() - downHpAt_ < 600 ? downHp_.load() : -1.f; }
void GameBridge::OrderDown(const DownOrders& o) {
    const auto now = GetTickCount64();
    { std::lock_guard lk(downMu_); const int keep = downNow_.health; downNow_ = o; if (!o.health) downNow_.health = keep; downAt_ = now; }
    if (downQueued_ && now - downAsk_ < 2000) return;
    if (!o.health && !o.die && now - downAsk_ < 50) return;
    downAsk_ = now; downQueued_ = true;
    RunInScriptContext([this, now] {
        downQueued_ = false;
        if (GetTickCount64() - now > 1500) return;   // from before a load
        DownOrders d; { std::lock_guard lk(downMu_); d = downNow_; downNow_.health = 0; }
        DownScript(d);
    });
}
void GameBridge::DownFrame() {
    DownOrders d; { std::lock_guard lk(downMu_); if (GetTickCount64() - downAt_ > 300) return; d = downNow_; }
    if (d.guard) DownCall("set-player-cannot-die");
    if (d.reach || d.down) DownCall("disable-interact-one-frame");
    static const uint64_t camera = Fnv1a("camera"), move = Fnv1a("move");
    if (d.down) {
        DownCall("player-fake-health-percent", 1, FloatArg(0.01f));
        DownCall("player-disable-unholstering"); DownCall("player-disable-auto-stand-up");
        DownCall("joypad-disable-all-commands-except", 2, camera, move);
        DownCall("joypad-set-stick-scale", 2, move, FloatArg(0.85f));
    } else if (d.helping) DownCall("joypad-disable-all-commands-except", 2, camera, camera);
}
// What a body does in these moments is shown with animations of our own; the game's lying and crouching stay beneath them, for where
// it can go and what can hit it. False: this body cannot show them, so the game's own have to do.
bool GameBridge::ShowDown(unsigned index, uintptr_t me, uintptr_t other, bool down, bool helping, bool dead, float done, bool cared) {
    DownShow& s = downShow_[index]; const auto now = GetTickCount64(); bodypose::Order o;
    const auto pos = Read<Vec3>(me + offPos_); const auto q = Read<Quat>(me + offRot_); if (!pos || !q) return false;
    const float yaw = YawFromQuat(*q);
    if (down != s.down) { s.down = down; s.lay = down && PlayerStanceOf(me) == 2; s.upUntil = down || dead ? 0 : now + 2200; s.at = 0; s.speed = 0; }
    if (s.at && now > s.at && now - s.at < 500) {   // the way it crawls, along where it looks
        const float dt = float(now - s.at) / 1000.f, v = ((pos->x - s.pos.x) * std::sin(yaw) + (pos->z - s.pos.z) * std::cos(yaw)) / dt;
        if (std::fabs(v) < 6) s.speed += (v - s.speed) * std::min(1.f, dt * 7);
    }
    s.pos = *pos; s.at = now;
    if (const auto at = other ? Read<Vec3>(other + offPos_) : std::nullopt) { const float dx = at->x - pos->x, dz = at->z - pos->z; o.away = std::sqrt(dx * dx + dz * dz); o.turn = o.away < 0.15f ? 0 : std::remainder(std::atan2(dx, dz) - yaw, 6.2831853f) * 57.29578f; if (const auto r = Read<Quat>(other + offRot_)) o.face = std::remainder(YawFromQuat(*r) - yaw, 6.2831853f) * 57.29578f; }
    o.speed = s.speed;
    if (dead) o.what = bodypose::Order::None;
    else if (down) { o.what = bodypose::Order::Down; o.lay = s.lay; o.cared = cared; }
    else if (now < s.upUntil) o.what = bodypose::Order::Up;
    else if (helping) { o.what = bodypose::Order::Helping; o.done = done; }
    const bool can = OwnPoseTick(index, BuildRva(0x411A510), me, o);
    if (can && OwnPoseShown(index) && now - s.rowAt >= 1000) {   // where the joints really are, to hold against what was meant
        s.rowAt = now; static const uintptr_t joint = NativeByName("get-joint-position"); static int rows = 0, bad = 0; std::string out;
        if (joint && bad < 5 && rows++ < 200) {
            for (const char* n : {"pelvis", "headb", "l_wrist", "r_wrist", "l_knee"}) {
                uint64_t argv[8] = {index ? kHerSid : kOwnSid, Fnv1a(n)}, ret[4] = {}; const auto v = SafeNative(joint, 2, argv, ret) && ret[0] ? Read<Vec3>(ret[0]) : std::nullopt;
                if (!v) { ++bad; break; }
                const float x = v->x - pos->x, z = v->z - pos->z; char b[96]; snprintf(b, sizeof b, " %s %.2f/%.2f/%.2f", n, x * std::cos(yaw) - z * std::sin(yaw), v->y - pos->y, x * std::sin(yaw) + z * std::cos(yaw)); out += b;
            }
            Log("ownpose: body %u in the game (left/up/ahead):%s, stance %d", index, out.c_str(), PlayerStanceOf(me));
        }
    }
    return can;
}
void GameBridge::DownScript(const DownOrders& asked) {
    const auto now = GetTickCount64();
    const uintptr_t me = PlayerProcess(0), her = PlayerProcess(1);
    if (!me) return;
    DownOrders d = asked;
    // In the game's own death already: no health, no lying down, that is for nobody to undo (log 93a32ffb).
    if (PlayerStateOf(me) == kStateDeath) { if (!downDying_) Log("downed: the game is in its own death, health %.0f: left alone", OwnHealthNow()); downDying_ = true; d.guard = d.down = d.helping = d.standing = d.die = false; d.health = 0; } else downDying_ = false;
    static bool told = false;
    if (!told) {
        told = true;
        for (const char* n : {"set-player-cannot-die", "character-set-invincibility-cannot-die-threshold", "set-player-health", "kill-player", "player-force-prone", "player-already-dead?"}) if (const uintptr_t fn = NativeByName(n)) LogCodeOnce(n, fn, 320);
    }
    float hp = OwnHealthNow();
    if (d.guard != downGuardWas_ || (d.guard && now - downGuardAt_ > 2000)) {
        if (d.guard != downGuardWas_) Log("downed: a deadly blow now %s (health %.0f)", d.guard ? "knocks down" : "kills", hp);
        downGuardWas_ = d.guard; downGuardAt_ = now; CannotDie(kOwnSid, d.guard);
    }
    if (d.guard && hp >= 0 && hp < 1.f) { Log("downed: health %.1f while it must not die, put at 1", hp); DownCall("set-player-health", 1, 1); hp = 1.f; }   // at 0 it counts as dead
    if (d.health) { DownCall("set-player-health", 1, uint64_t(d.health)); const float was = hp; hp = OwnHealthNow(); Log("downed: health %.0f -> %.0f (asked %d)", was, hp, d.health); }
    if (d.die && now - downKillAt_ > 300) {
        downKillAt_ = now; CannotDie(kOwnSid, false); downGuardWas_ = false;
        DownCall("set-player-health", 1, 0); const bool ran = DownCall("kill-player"); hp = OwnHealthNow();
        Log("downed: the game's own death: %s, health %.0f", ran ? "asked" : "FAILED", hp);
    }
    downHp_ = hp; downHpAt_ = now;
    const bool ownShown = ShowDown(0, me, her, d.down, d.helping, d.die, d.done, d.herHelps), herShown = her && ShowDown(1, her, me, d.herDown, d.herHelps, d.herDead, d.herDone, d.helping);
    if (d.down != downWas_) {
        downWas_ = d.down; downSince_ = now; downProneAt_ = 0;
        if (d.down) DownCall("holster-player-weapon-instantly", 2);
        Log("downed: our player %s, stance %d", d.down ? "goes down" : "is up", PlayerStanceOf(me));
    }
    if (d.down && PlayerStanceOf(me) != 2 && now - downProneAt_ > 400) {   // a drop off a ledge may take it out of lying for a moment
        downProneAt_ = now; const bool ran = DownCall("player-force-prone");
        static int rows = 0; if (rows++ < 40) Log("downed: lie down: %s, stance %d, state %016llx", ran ? "asked" : "FAILED", PlayerStanceOf(me), static_cast<unsigned long long>(PlayerStateOf(me)));
    }
    if (d.standing && PlayerStanceOf(me) != 0) DownCall("player-force-stand");
    if (d.helping) {
        if (PlayerStanceOf(me) == 0) { downCrouched_ = true; DownCall("player-force-crouch"); }
        downStandUp_ = now + 1500;
    } else if (downCrouched_) {   // it was us who made it crouch, so it stands up again too (video of v8.34: it stayed down)
        const int st = PlayerStanceOf(me);
        if (d.down || d.die || st == 0 || now >= downStandUp_) { Log("downed: our player after helping: stance %d", st); downCrouched_ = false; }
        else DownCall("player-force-stand");
    }
    // The game's own hand that reaches down, for a body that cannot show ours: while helping, begun again as it ends.
    const auto reach = [&](bool on, bool& was, const char* who) { static unsigned long long next[2] = {}; auto& n = next[who[6] != 0]; if (on && (!was || now >= n)) { n = now + 1400; QueuePlayGesture(who, Fnv1a(kReachOut)); } was = on; };
    reach(d.helping && !ownShown, downHelpWas_, "player"); if (her) reach(d.herHelps && !herShown, downHerHelpWas_, "player-2");
    if (!her) { downHerGuardWas_ = downHerWas_ = false; return; }
    // Her: whether she dies is for the other PC to say.
    if (d.herGuard != downHerGuardWas_ || (d.herGuard && now - downHerGuardAt_ > 2000)) { downHerGuardWas_ = d.herGuard; downHerGuardAt_ = now; CannotDie(kHerSid, d.herGuard); }
    if (d.herDown != downHerWas_) { downHerWas_ = d.herDown; downHerProneAt_ = 0; if (!d.herDown) { downHerStand_ = now + 1200; quietBUntil_ = now + 1500; }   // what we hear of the partner may still say lying
         Log("downed: the clone %s, stance %d", d.herDown ? "goes down" : "gets up", PlayerStanceOf(her)); }
    const int stance = PlayerStanceOf(her);
    if (d.herDown) {
        quietBUntil_ = now + 500;   // no B from the stance copy: this does it
        if (stance != 2 && now - downHerProneAt_ > 400) {
            downHerProneAt_ = now; SetPlayerOverride(her); const bool ran = DownCall("player-force-prone"); SetPlayerOverride(0);
            static int rows = 0; if (rows++ < 40) Log("downed: the clone, lie down: %s, stance %d -> %d", ran ? "asked" : "FAILED", stance, PlayerStanceOf(her));
        }
    } else if (now < downHerStand_ && stance == 2) { SetPlayerOverride(her); DownCall("player-force-stand"); SetPlayerOverride(0); }
}
// Whether the switches are on when our own player is updated: the proof that asking for them works.
void GameBridge::WatchPrompts() {
    static const uintptr_t at[2] = {PromptSwitch("player-suppress-meatshield-hud"), PromptSwitch("player-block-melee-prompts")};
    const auto now = GetTickCount64();
    for (int i = 0; i < 2; ++i) if (at[i] && now < promptHide_[i].until) { ++promptHide_[i].frames; if (Read<uint8_t>(at[i]).value_or(0)) ++promptHide_[i].on; }
}
// The one for blows is left alone while an enemy is near our own player, who needs to see theirs.
void GameBridge::HideBlowPrompt(unsigned long long now, uint64_t ownState, uintptr_t p0, uintptr_t p1) {
    if (now >= blowPromptNext_) {   // who is near whom: ten times a second
        blowPromptNext_ = now + 100;
        const auto me = Read<Vec3>(p0 + offPos_), her = Read<Vec3>(p1 + offPos_);
        std::vector<std::pair<uint64_t, uint64_t>> known; { std::lock_guard lk(fireGuardMu_); known.assign(enemyProcs_.begin(), enemyProcs_.end()); }
        bool mine = !me || !her || ownState == kStateMelee || HoldsSomebody(ownState), hers = false;
        if (!mine) for (const auto& [proc, sid] : known) {
            const auto at = Read<Vec3>(static_cast<uintptr_t>(proc) + offPos_);
            if (!at || !EnemyPlace::Finite(*at)) continue;
            const bool a = Distance(*at, *me) < 4.f, b = Distance(*at, *her) < 5.f;
            if ((a || b) && NativeAlive(sid)) { mine |= a; hers |= b; }
        }
        const bool hide = hers && !mine;
        static int rows = 0;
        if (hide != blowPromptHide_ && rows++ < 30) Log("blowprompt: %s", hide ? "she is by an enemy and we are not: hidden" : mine ? "left alone, an enemy is near us" : "nobody near her");
        blowPromptHide_ = hide;
    }
    if (blowPromptHide_) promptHide_[1].until = now + 150;
}
// Her blows must not touch our view. Says how much it turned and how far the camera was from us, during them and before.
void GameBridge::WatchBlowView(unsigned long long now, uintptr_t p0, bool on) {
    if (on) blowViewUntil_ = now + 150;
    float q[4]; Vec3 at; const auto me = Read<Vec3>(p0 + offPos_);
    if (me && CamLocatorHookInstall(BuildRva(0x1B1A020)) && OwnCameraRotation(q, &at)) {
        const Vec3 z = LocatorZ(q); const float yaw = std::atan2(z.x, z.z), off = Distance(at, *me);
        BlowView& v = blowView_[on];
        if (on != blowViewOn_) { if (on) v = {}; else SayBlowView(); blowViewOn_ = on; blowView_[on] = {}; blowView_[on].from = now; blowView_[on].yaw = yaw; }
        else if (!on && now - v.from > 2000) { v = {}; v.from = now; v.yaw = yaw; }   // before: the last two seconds
        v.turned += std::fabs(std::remainder(yaw - v.yaw, 6.2831853f)); v.yaw = yaw;
        v.least = std::min(v.least, off); v.most = std::max(v.most, off); v.until = now;
    }
}
void GameBridge::SayBlowView() {
    static int rows = 0; if (rows++ >= 60) return;
    const BlowView &a = blowView_[1], &b = blowView_[0];
    Log("blowview: her blows, %llu ms: our view turned %.2f rad, camera %.2f to %.2f m from us (before, %llu ms: %.2f rad, %.2f to %.2f m)",
        a.until - a.from, a.turned, a.least, a.most, b.until - b.from, b.turned, b.least, b.most);
}
// What her blow is at, as "meleefoe:" says it of our own.
void GameBridge::TraceCloneBlow(uint64_t state, uint64_t action) {
    static const uintptr_t natives[3] = {NativeByName("get-current-melee-target"), NativeByName("get-current-melee-defender"), NativeByName("get-current-melee-attack")};
    uint64_t now[4] = {state == kStateMelee ? action : 0};
    if (state == kStateMelee) for (int i = 0; i < 3; ++i) { uint64_t argv[8] = {Fnv1a("player-2")}, ret[4] = {}; if (natives[i] && SafeNative(natives[i], 1, argv, ret)) now[i + 1] = ret[0]; }
    if (!std::memcmp(now, cloneBlowSeen_, sizeof now)) return;
    std::memcpy(cloneBlowSeen_, now, sizeof now);
    static int rows = 0;
    if (rows++ < 200) Log("cloneblow: %s action %016llx target %llx defender %llx attack %llx", state == kStateMelee ? "in" : "out", (unsigned long long)now[0], (unsigned long long)now[1], (unsigned long long)now[2], (unsigned long long)now[3]);
}
MeleePair::Do GameBridge::CloneBlow(unsigned long long now, uintptr_t p0, uintptr_t p1, uint64_t action, uint8_t seq) {
    using Do = MeleePair::Do;
    std::optional<MeleeFoe> foe; { std::lock_guard lk(combatMu_); foe = partnerFoe_; }
    MeleePair::In in; in.action = action; in.seq = seq;
    if (partnerBlows_[0] != action) { partnerBlows_[2] = partnerBlows_[1].load(); partnerBlows_[1] = partnerBlows_[0].load(); partnerBlows_[0] = action; }
    if (foe) {
        if (!BlowCameraHooksInstall()) {   // with somebody in front of her the game would look for a camera she has not
            static bool said = false; if (!std::exchange(said, true)) Log("meleepair: no blows at an enemy, the blow camera could not be hooked");
            return Do::Drop;
        }
        in.foe = foe->sid; in.canPair = !pairFaults_ && BlendHookInstall() && NativeByName("start-melee-action");
        in.ours = ownFoe_ == foe->sid;
        const uintptr_t e = NativeAlive(foe->sid) ? enemyProcess(foe->sid) : 0;
        const auto at = e ? Read<Vec3>(e + offPos_) : std::nullopt; const auto q = e ? Read<Quat>(e + offRot_) : std::nullopt;
        const auto me = Read<Vec3>(p0 + offPos_);
        in.here = at && q && me;
        if (in.here) {
            in.apart = Distance(*at, foe->pos); in.turned = std::fabs(std::remainder(YawFromQuat(*q) - foe->yaw, 6.2831853f)); in.ourPlayer = Distance(*me, foe->pos);
        }
    }
    in.doing = MeleeActionOf(p1); in.inMelee = lastCloneCombat_.state == kStateMelee; in.holding = HoldsSomebody(lastCloneCombat_.state);
    if (foe && in.here) {
        const auto her = Read<Vec3>(p1 + offPos_); in.reach = her ? Distance(*her, foe->pos) : 0.f;
        const auto copy = Read<Vec3>(enemyProcess(foe->sid) + offPos_); in.gap = her && copy ? Distance(*her, *copy) : 0.f;
        static const uintptr_t defends = NativeByName("character-in-melee-attack-as-defender?");
        uint64_t argv[8] = {foe->sid}, ret[4] = {};
        in.taken = defends && SafeNative(defends, 1, argv, ret) && (ret[0] & 0xFF);
    }
    in.landed = foe && cloneHitSid_ == foe->sid && cloneHitAt_ >= combatMeleeAskedAt_;
    quietBUntil_ = GetTickCount64() + 600;   // B in the first moments of a move is a dodge: the clone's grab was gone after 50 ms
    Do what = pair_.Next(now, in);
    const Do asked = what;
    if (what == Do::Place && !PlaceEnemy(foe->sid, foe->pos, foe->yaw)) what = Do::Wait;
    if (what == Do::Pair) {
        const int took = StartPair(foe->sid, action);
        if (took == 1) pair_.Started(now, foe->sid, action);
        else what = MeleeSoloAction(action) || MeleeTransfer(action) || meleehits::Begins(action) ? Do::Solo : took == 0 ? Do::Wait : Do::Drop;
    }
    if (what == Do::Already) { if (foe) pair_.Started(now, foe->sid, action); }
    if (what != pairSaid_ || seq != pairSaidSeq_) {
        pairSaid_ = what; pairSaidSeq_ = seq;
        static const char* const names[] = {"wait", "victim brought", "started with its victim", "swing alone", "her own first blow", "left out", "the game took her there itself"};
        const auto her = Read<Vec3>(p1 + offPos_);
        Log("meleepair: blow #%u %016llx for %016llx: %s%s (here %d, %.2f m and %.2f rad off, %.2f m from her and ours %.2f m, ours too %d, she is in %016llx%s%s, it is taken %d)", unsigned(seq), (unsigned long long)action, (unsigned long long)in.foe, names[int(what)],
            asked == Do::Pair && what != Do::Pair ? " after the game refused the pair" : "", int(in.here), in.apart, in.turned, foe && her ? Distance(*her, foe->pos) : 0.f, in.gap, int(in.ours),
            (unsigned long long)in.doing, in.inMelee ? ", melee" : "", in.holding ? ", holding" : "", int(in.taken));
    }
    return what;
}
SoloClone GameBridge::ReadSoloClone() {
    SoloClone c; { std::lock_guard lk(combatMu_); c = soloClone_; }
    const uintptr_t her = PlayerProcess(1);
    const auto at = her ? Read<Vec3>(her + offPos_) : std::nullopt;
    c.present = at && EnemyPlace::Finite(*at) && WorldSpotUsable(*at);
    if (c.present) c.pos = *at;
    return c;
}
// The bandage (core/healreplay.h).
void GameBridge::TickHeal(unsigned long long now, uintptr_t p1, const CombatReading& her) {
    static const uintptr_t progressFn = NativeByName("player-get-heal-progress");
    static const uint64_t sid = Fnv1a("player-2");
    const bool partner = partnerHealing_.load();
    if (!partner && !healReplay_.On()) { cloneHealUntil_ = 0; healReplay_.Update(now, false, false, NAN); return; }
    float progress = NAN;
    if (progressFn) {
        uint64_t argv[8] = {}, ret[4] = {};
        SetPlayerOverride(p1); const int ran = SafeNative(progressFn, 0, argv, ret); SetPlayerOverride(0);
        if (ran) { const uint32_t bits = static_cast<uint32_t>(ret[0]); std::memcpy(&progress, &bits, 4); }
    }
    const float full = NativeMaxHealth(sid);
    const auto o = healReplay_.Update(now, partner, her.weapon == kHealthKit && !her.switching, progress);
    // The game refuses a medkit at full health.
    if (o.began && full > 1.f && NativeFloat(0x40F7A0, sid) > full * 0.6f) NativeSetHealth(sid, full * 0.6f);
    if (o.began) Log("heal: the partner heals, the clone uses her medkit (progress %.3f)", progress);
    if (o.switched) Log("heal: no progress on her (%.3f), trying the other button", progress);
    if (o.ended) { if (full > 1.f) NativeSetHealth(sid, full); Log("heal: over on the clone, progress %.3f, the button %s", progress, healReplay_.Moved() ? "worked" : "did NOTHING"); }
    if (o.hold) {
        cloneHealX_ = o.byX; cloneHealUntil_ = now + 150;
        static int rows = 0; static std::string last; char layers[1024]; AnimLayersOf(p1, layers, sizeof layers);
        if (rows < 60 && last != layers) { ++rows; last = layers; Log("healtrace: clone progress %.3f state %016llx base %016llx layers%s", progress, (unsigned long long)her.state, (unsigned long long)AnimStateOf(p1), layers); }
    } else cloneHealUntil_ = 0;
}

void GameBridge::TickCombat() {
    if (combatQueued_.exchange(true)) return;
    RunInScriptContext([this] {
        combatQueued_ = false;
        if (BeingRemoved(CloneProcess()) || BeingRemoved(PlayerProcess(0))) return;   // this may be running inside that (see BeingRemoved)
        unsigned long long now = GetTickCount64();
        uintptr_t p0 = PlayerProcess(0);
        if (!p0) {
            ResetQuickThrow();
            if (const auto press = throwDiag_.Take(); press.Active())
                Log("throwdiag: reset slot=1 id=%llu seq=%d age_ms=%llu reason=local_player_missing",
                    press.id, press.seq, press.Age(now));
            return;
        }
        // Sender: our player's state and events, sent in every PlayerState (ReadLocalPlayer).
        CombatReading own = ReadCombatOf(0, p0);
        ReadOwnMelee(p0, own);
        WatchOwnDoor(now, own.state);
        if (reachOn_) { WatchReach(now, p0, own.state); WatchOpen(now, p0, own.state); TickReach(now); TickOpen(now); }
        WatchStoryPartner(now, own.state);
        WatchOwnView(now, p0, own.state);
        TickStorySwap(now, own.state);
        {   // our pose on the clone, when both do the same kind of thing; the rest is as before
            // Ellie's clips do not exist for Dina's rig (log feac64d3: none of the frames), so alone her own pose makes the whole way:
            // packed, read, evened out and shown on herself a tenth of a second late.
            const bool on = copyOn_.load() && !InCinematic(), loop = copyLoop_.load();
            const uintptr_t her = on ? PlayerProcess(1) : 0;
            const bool give = her && !helping_.load() && !cloneApart_.load() && !InScenePose(her);
            AnimCopyTick(on && (!loop || give), give, BuildRva(0x411A510), loop ? 1 : 0, her);
            copyGiven_ = give;
        }
        if (now < fieldUntil_) FieldCheckMelee(now, p0, own);
        if (!deathProcs_.empty() || deaths_.Any()) stepDeaths();
        const uint32_t slot0Throws = PlayerThrows(0);
        combatSender_.useThrowCount = throwHooks_; combatSender_.throwCount = slot0Throws;
        auto prior = combatSender_.wire.throwSeq;
        CombatWire w = combatSender_.Update(now, own);
        const auto gesture = ownGesture_.load();
        ThrowView camera{aimYaw_.load(), aimPitch_.load()};
        std::optional<Vec3> from;
        if (float ray[6]; OwnAimRay(ray, 300)) if (auto me = Read<Vec3>(p0 + offPos_); me && Distance(*me, {ray[0], ray[1], ray[2]}) < 8.f) from = Vec3{ray[0], ray[1], ray[2]};
        combatSender_.threw = throwCue_.Update(now, own, gesture, camera, w, combatSender_.threw, prior);
        combatSender_.wire.throwSeq = w.throwSeq;
        if (combatSender_.threw) {
            uint32_t releases, launches;
            ThrowHookHits(releases, launches);
            Log("throw source %s gesture %016llx stance %d hooks %u/%u", throwCue_.inferred ? "gesture" : "engine",
                (unsigned long long)gesture, stance_.load(), releases, launches);
        }
        // The general combat pointer was unmapped on both Watchtower PCs.
        // Suppress host samples and client correction during observed actions.
        if (w.flags || combatSender_.shots || combatSender_.threw || combatSender_.swung)
            storyQuietAfter_ = now + 3000;
        {
            std::lock_guard lk(combatMu_);
            ownCombat_ = w;
            // The start of the ray goes with the view that is sent: the last one while aiming, or the one of a quick throw.
            if (own.aimingThrowable || (combatSender_.threw && (w.flags & kCombatQuickThrow))) {
                if (combatSender_.threw || ownThrowFrom_.has_value() != from.has_value())
                    Log("throwfrom: own ray starts %s, view yaw %.3f pitch %.3f", from ? (std::to_string(from->x) + " " + std::to_string(from->y) + " " + std::to_string(from->z)).c_str() : "unknown", camera.yaw, camera.pitch);
                ownThrowFrom_ = from;
            } else if (own.aiming) ownThrowFrom_ = from;   // a gun: her look starts where ours does too
            if (combatSender_.threw) {
                ThrowView v = throwCue_.inferred ? throwCue_.view : camera;
                releaseAt_ = now;
                ownRelease_ = v.Valid() ? std::optional<ThrowView>(v) : std::nullopt;
                Log("throw tx: seq %u yaw %.3f pitch %.3f flags %u", unsigned(w.throwSeq), v.yaw, v.pitch, unsigned(w.flags));
                Log("throwdiag: sample slot=0 seq=%u source=%s view_valid=%d yaw_rad=%.3f pitch_rad=%.3f physical_vector=unknown expected_landing=unknown actual_landing=unknown",
                    unsigned(w.throwSeq), throwCue_.inferred ? "gesture" : "engine", int(ownRelease_.has_value()), v.yaw, v.pitch);
            }
        }
        OwnShotRays().Assign(now, w.fireSeq, combatSender_.shots);
        if (combatSender_.shots) {
            Log("combat: own shot x%d (weapon %016llx, clip %d)", combatSender_.shots, static_cast<unsigned long long>(own.weapon), own.clip);
            const auto rays = OwnShotRays().Wire(now);
            if (!rays.empty() && rays.front().seq == w.fireSeq) Log("shotray: own shot %u from %.2f %.2f %.2f along %.4f %.4f %.4f", unsigned(w.fireSeq), rays[0].from.x, rays[0].from.y, rays[0].from.z, rays[0].dir.x, rays[0].dir.y, rays[0].dir.z);
            else Log("shotray: own shot %u: its line was not seen", unsigned(w.fireSeq));
        }
        for (CloneShotNote n; TakeCloneShotNote(n);) {
            ++cloneShots_;
            if (n.replaced) Log("shotray: clone's bullet flies the partner's line of shot %u: from %.2f %.2f %.2f along %.4f %.4f %.4f (hers was %.2f m and %.1f deg off)", unsigned(n.seq), n.from.x, n.from.y, n.from.z, n.dir.x, n.dir.y, n.dir.z, n.fromOff, n.degOff);
            else Log("shotray: clone's bullet keeps her own line (shot %u, partner's start %.1f m away)", unsigned(n.seq), n.fromOff);
        }
        if (combatSender_.threw) Log("combat: own throw (grenade %016llx)", static_cast<unsigned long long>(own.grenade ? own.grenade : lastOwnCombat_.grenade));
        if (combatSender_.reloaded) Log("combat: own reload (weapon %016llx, clip %d)", static_cast<unsigned long long>(own.weapon), own.clip);
        if (combatSender_.swung) Log("combat: own melee #%u by %s (since-attack %.3f, clock %s)", unsigned(w.meleeSeq), combatSender_.Melee().byClock ? "attack clock" : "state entry",
                                     own.sinceAttack, combatSender_.Melee().Trusted() ? "trusted" : "not trusted");
        if (own.weapon != lastOwnCombat_.weapon || own.aiming != lastOwnCombat_.aiming || own.aimingThrowable != lastOwnCombat_.aimingThrowable ||
            own.reloading != lastOwnCombat_.reloading || (combatLog_ && own != lastOwnCombat_))
            Log("combat: own %s", CombatText(own).c_str());
        lastOwnCombat_ = own;
        // Receiver: the partner's on the clone.
        uintptr_t p1 = PlayerProcess(1);
        SetThrowPlayers(p0, p1);   // also without a clone: our own throw is measured and sent either way
        if (resetReplay_.exchange(false) || !cloneDrive_ || !cloneCombat_ || !p1 || !CloneGuarded()) {
            { std::lock_guard lk(combatMu_); heldRelease_.reset(); }
            if (const auto press = throwDiag_.Take(); press.Active())
                Log("throwdiag: reset slot=1 id=%llu seq=%d age_ms=%llu reason=replay_inactive",
                    press.id, press.seq, press.Age(now));
            ResetQuickThrow();
            combatReplay_ = {};  // A replacement player starts from the next fresh counters.
            pair_.Reset(); healReplay_.Reset(); clonePaired_ = cloneHolding_ = false; cloneHealUntil_ = 0;
            cloneCombatAim_ = false;
            cloneTriggerUntil_ = cloneMeleeUntil_ = 0;
            SetCloneAimHeld(false);
            return;
        }
        bool front = GameWindowFocused();
        combatReplay_.padFire = combatFireMode_ == 1 || (combatFireMode_ == 0 && front);
        CombatWire pw; ThrowView view; unsigned long long pat;
        { std::lock_guard lk(combatMu_); pw = partnerCombat_; view = partnerView_; pat = partnerCombatAt_; }
        bool fresh = pat && now - pat < 500 && !cloneApart_.load();
        CombatReading her = ReadCombatOf(p1, p1);
        if (!quickThrowEnabled_ || !quickThrowSolo_ || !mirrorActive_ || !front || !fresh || !throwHooks_ ||
            now < combatTestUntil_ || !GameWindowFocused()) {
            ResetQuickThrow();
        } else {
            uint32_t contexts[2][3]{};
            ThrowContextHits(contexts);
            const bool quiet = !combatThrowPressAt_ && !combatReplay_.ThrowPending() &&
                !her.switching && !her.reloading && her.clip < 0;
            const bool ordinary = combatSender_.threw || combatReplay_.HasWireThrow(pw);
            // Physical left button, high bit only; this branch is focused, solo F7,
            // fresh, and explicitly enabled. No background input sampling.
            std::optional<bool> leftDown;
            if (quickThrow_.WantsClick(own, her.weapon))
                leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const auto cue = quickThrow_.Update(now, own, her.weapon, quiet, ordinary, camera, contexts[1], slot0Throws, leftDown);
            if (cue.reason)
                Log("quickthrow: %s", cue.reason);
            const bool localSafe = own.state != kInventoryState && own.clip < 0 && !own.switching && !own.reloading &&
                !own.aiming && !own.aimingThrowable && !own.grenade;
            if (quickEchoItem_) {
                if (now - quickPressAt_ > 650 || quickThrow_.LastClick() > quickPressAt_ ||
                    !localSafe || (own.weapon && own.weapon != quickEchoItem_)) {
                    quickEchoItem_ = 0;
                } else if (combatReplay_.HasWireThrow(pw) && (!pw.weapon || pw.weapon == quickEchoItem_) &&
                    !(pw.flags & (kCombatAim | kCombatAimThrow | kCombatReleaseCue)) && combatReplay_.IgnoreSoloWireEcho(pw)) {
                    quickEchoItem_ = 0;
                    Log("quickthrow: possible late solo echo ignored");
                }
            }
            if (quickReplayItem_ && (!combatReplay_.SoloThrowPending() || !localSafe ||
                her.weapon != quickReplayItem_ || her.clip >= 0 || her.switching || her.reloading ||
                (own.weapon && own.weapon != quickReplayItem_) || (pw.weapon && pw.weapon != quickReplayItem_) ||
                combatReplay_.HasWireThrow(pw))) {
                combatReplay_.CancelSoloThrow();
                quickReplayItem_ = 0;
                Log("quickthrow: local replay cancelled");
            }
            if (cue.weapon && (!pw.weapon || pw.weapon == cue.weapon) && pw.clip < 0 &&
                combatReplay_.RequestSoloThrow(now, pw, cue.weapon, cue.view)) {
                quickReplayItem_ = cue.weapon;
                Log("quickthrow: queued in solo mirror (clone may aim)");
            }
            if (quickReplayItem_) pw.weapon = quickReplayItem_;  // Local replay copy only.
        }
        const bool quickPending = quickReplayItem_ && combatReplay_.SoloThrowPending();
        CombatActions a = combatReplay_.Update(now, pw, her, fresh, view);
        if (a.shotSeq >= 0) PartnerShotRays().Arm(now, static_cast<uint8_t>(a.shotSeq));
        if (quickPending && a.throwPressed) {
            quickEchoItem_ = quickReplayItem_;
            quickPressAt_ = now;
            quickReplayItem_ = 0;
            Log("quickthrow: one local replay request (release not verified)");
        } else if (quickPending && a.throwCancelled) {
            quickReplayItem_ = 0;
            Log("quickthrow: ordinary replay gate cancelled");
        }
        {
            std::lock_guard lk(combatMu_);
            if (a.holdView) heldRelease_ = a.view;
            else heldRelease_.reset();
        }
        if (a.throwCancelled) Log("throw rx: cancelled seq %u item %016llx clone %016llx switching %d throwable %d",
            unsigned(pw.throwSeq), (unsigned long long)pw.weapon, (unsigned long long)her.weapon,
            int(her.switching), int(her.aimingThrowable));
        if (a.throwPressed) {
            Log("throw rx: seq %u held %d yaw %.3f pitch %.3f flags %u", unsigned(pw.throwSeq),
                int(a.holdView), a.view.yaw, a.view.pitch, unsigned(pw.flags));
            Log("throwdiag: requested slot=1 seq=%u held_view=%d held_yaw_rad=%.3f held_pitch_rad=%.3f state_age_ms=%llu",
                unsigned(pw.throwSeq), int(a.holdView), a.view.yaw, a.view.pitch, pat && now >= pat ? now - pat : 0ull);
        }
        cloneCombatAim_ = a.aim; cloneTriggerUntil_ = a.triggerUntil; cloneMeleeUntil_ = a.meleeUntil;
        // combattest (research, 10-21): drive her without the partner, to see what reaches her on this PC (her pad
        // input with the game behind other windows) and how fast her body answers.
        if (now < combatTestUntil_) {
            std::lock_guard lk(combatMu_);
            a = CombatActions{};   // the test alone drives her (no draw/holster from the partner's state meanwhile)
            cloneCombatAim_ = false; cloneTriggerUntil_ = 0; cloneMeleeUntil_ = 0;
            if (combatTestKind_ == "aim" || combatTestKind_ == "fire") cloneCombatAim_ = true;
            if (combatTestKind_ == "fire" && now >= combatTestNextAt_ && combatTestLeft_ > 0) {
                combatTestNextAt_ = now + 500; --combatTestLeft_; combatShotAskedAt_ = now;
                if (combatReplay_.padFire) cloneTriggerUntil_ = now + 70; else a.fire = 1;
                auto aimByte = Read<uint8_t>(p1 + 19632 + 0x294);   // NdPlayerJoypad aim held (sub_140BE5860)
                Log("combattest: RT press (clip %d, %d left; her joypad aim byte %d, game in front %d, slot copies %u)", her.clip, combatTestLeft_, aimByte ? *aimByte : -1, GameWindowFocused() ? 1 : 0, CloneRawHits());
            }
            if (combatTestKind_ == "melee" && now >= combatTestNextAt_ && combatTestLeft_ > 0) { combatTestNextAt_ = now + 700; --combatTestLeft_; cloneMeleeUntil_ = now + 100; Log("combattest: X press"); }
            if (combatTestKind_ == "draw" && combatTestLeft_ > 0) { a.draw = combatTestWeapon_; combatTestLeft_ = 0; }
            if (combatTestKind_ == "holster" && combatTestLeft_ > 0) { a.holster = true; combatTestLeft_ = 0; }
            if (combatTestKind_ == "reload" && combatTestLeft_ > 0) { a.reload = true; combatTestLeft_ = 0; }
            if (combatTestKind_ == "clip" && combatTestLeft_ > 0) { a.setClip = static_cast<int>(combatTestWeapon_); combatTestLeft_ = 0; Log("combattest: her clip %d -> %d", her.clip, a.setClip); }
            if (combatTestKind_ == "grenade" && combatTestLeft_ > 0) { a.selectGrenade = combatTestWeapon_; combatTestLeft_ = 0; }
        }
        // Latency (the owner's 0.3 s): from asking her to the clone's own reading showing it.
        if (her.weapon && her.weapon != lastCloneCombat_.weapon && combatDrawAskedAt_ && her.weapon == combatDrawAsked_) {
            Log("combat: clone now holds %016llx, %llu ms after the draw was asked", static_cast<unsigned long long>(her.weapon), now - combatDrawAskedAt_); combatDrawAskedAt_ = 0;
        }
        if (her.weapon == lastCloneCombat_.weapon && her.clip >= 0 && lastCloneCombat_.clip >= 0 && her.clip < lastCloneCombat_.clip && !her.reloading && combatShotAskedAt_) {
            Log("combat: clone fired (clip %d -> %d), %llu ms after the trigger", lastCloneCombat_.clip, her.clip, now - combatShotAskedAt_); combatShotAskedAt_ = 0;
        }
        const uint32_t ht = PlayerThrows(1);
        // Diagnostic-only snapshots of existing mod-owned counters. Aggregate
        // deltas are not projectile-to-actor joins and are not an atomic sample.
        auto throwDiagSnapshot = [&] {
            ThrowDiagCounts snapshot{0, 0, slot0Throws, ht};
            ThrowHookHits(snapshot.release, snapshot.launch);
            ThrowContextHits(snapshot.context);
            return snapshot;
        };
        auto logThrowObservation = [&](const ThrowDiagPress& press, const char* terminal) {
            if (!press.Active()) return;
            const auto change = CompareThrowDiagCounts(press.counts, throwDiagSnapshot());
            const bool coverage = press.rawCoverage && throwHooks_;
            const auto& ctx = change.delta.context;
            Log("throwdiag2: window slot=1 id=%llu seq=%d age_ms=%llu terminal=%s raw=%s release_delta=%u launch_delta=%u slot_changes=%s slot0_delta=%u slot1_delta=%u release_context_0=%u release_context_1=%u release_context_unknown=%u launch_context_0=%u launch_context_1=%u launch_context_unknown=%u coverage=%s owner_for_projectile=unknown physical_vector=unknown actual_landing=unknown",
                press.id, press.seq, press.Age(now), terminal, change.Raw(coverage),
                change.delta.release, change.delta.launch, change.Slots(), change.delta.slot0,
                change.delta.slot1, ctx[0][0], ctx[0][1], ctx[0][2], ctx[1][0], ctx[1][1], ctx[1][2],
                coverage ? "both" : "incomplete");
        };
        if (ht != cloneThrowsSeen_) {
            if (combatThrowPressAt_) Log("combat: clone threw (her count %u), %llu ms after the RT press", ht, now - combatThrowPressAt_);
            const auto press = throwDiag_.Take();
            if (ht <= cloneThrowsSeen_) {
                Log("throwdiag: counter_reset slot=1 id=%llu seq=%d before=%u after=%u",
                    press.id, press.seq, cloneThrowsSeen_, ht);
            } else if (press.InWindow(now)) {
                Log("throwdiag: counter_observed slot=1 id=%llu seq=%d age_ms=%llu before=%u after=%u evidence=slot_counter physical_vector=unknown expected_landing=unknown actual_landing=unknown",
                    press.id, press.seq, press.Age(now), cloneThrowsSeen_, ht);
            } else {
                Log("throwdiag: counter_unattributed slot=1 id=%llu seq=%d age_ms=%llu before=%u after=%u",
                    press.id, press.seq, press.Active() ? press.Age(now) : 0ull, cloneThrowsSeen_, ht);
            }
            logThrowObservation(press, ht <= cloneThrowsSeen_ ? "counter_reset" :
                press.InWindow(now) ? "counter_observed" : "counter_late");
            if (ht > cloneThrowsSeen_) combatReplay_.ThrowSeen();
            cloneThrowsSeen_ = ht; combatThrowPressAt_ = 0;
        }
        if (combatThrowPressAt_ && now - combatThrowPressAt_ > 1500) {
            Log("throw rx: no attributed clone launch after 1500 ms");
            if (const auto press = throwDiag_.Take(); press.Active()) {
                Log("throwdiag: timeout slot=1 id=%llu seq=%d age_ms=%llu evidence=no_attributed_counter",
                    press.id, press.seq, press.Age(now));
                logThrowObservation(press, "timeout");
            }
            combatThrowPressAt_ = 0;
        }
        if (her.reloading && !lastCloneCombat_.reloading && combatReloadAskedAt_) { Log("combat: clone reloading, %llu ms after the reload was asked", now - combatReloadAskedAt_); combatReloadAskedAt_ = 0; }
        if (a.meleeUntil > now && a.meleeUntil != lastMeleeUntil_) {
            lastMeleeUntil_ = a.meleeUntil; combatMeleeAskedAt_ = now;
            Log("combatsync: X for a partner blow #%u (she holds %016llx%s)", unsigned(pw.meleeSeq), (unsigned long long)her.weapon, her.switching ? ", still switching" : "");
        }
        if (her.state == kStateMelee && lastCloneCombat_.state != kStateMelee)
            Log("combat: clone is in Melee, %llu ms after it was asked, action %016llx", combatMeleeAskedAt_ ? now - combatMeleeAskedAt_ : 0ull, (unsigned long long)MeleeActionOf(p1));
        if (her.switching != lastCloneCombat_.switching || her.weapon != lastCloneCombat_.weapon || her.reloading != lastCloneCombat_.reloading || her.state != lastCloneCombat_.state || (combatLog_ && her != lastCloneCombat_))
            Log("combat: clone %s", CombatText(her).c_str());
        lastCloneCombat_ = her;
        {
            static uint32_t camSaid = 0, nullSaid = 0; uint32_t cams = 0, nulls = 0; BlowCameraCounts(cams, nulls);
            if ((cams && !camSaid) || nulls > nullSaid + 200 || (nulls && !nullSaid)) { camSaid = cams; nullSaid = nulls; Log("blowcamera: left out for the clone %u times, no place known %u times", cams, nulls); }
        }
        {
            SoloClone c; c.state = her.state; c.weapon = her.weapon; c.clip = her.clip; c.reloading = her.reloading; c.pairFoe = pair_.Foe();
            if (her.state == kStateMelee) c.action = MeleeActionOf(p1);
            c.bag = bagHolds_; c.healMoved = healReplay_.On() && healReplay_.Moved(); c.faults = pairFaults_ + meleeFaults_; c.shots = cloneShots_;
c.hits = cloneHits_;
            TraceCloneBlow(her.state, c.action);
            std::lock_guard lk(combatMu_); soloClone_ = c;
        }
        SetCloneAimHeld(cloneCombatAim_.load() && (combatAimMode_ == 1 || (combatAimMode_ == 0 && !front)));
        bool topUp = her.weapon && her.total >= 0 && her.clip >= 0 && her.total - her.clip < 10 && now - lastAmmoTopUp_ > 3000;
        FillCloneFighter(p0, p1, offPos_, offRot_);
        pair_.Watch(now, her.state);
        clonePaired_ = pair_.Paired() && her.state == kStateMelee;
        cloneHolding_ = HoldsSomebody(her.state);
        if ((clonePaired_ || cloneHolding_) && !HoldsSomebody(own.state)) promptHide_[0].until = now + 150;
        WatchBlowView(now, p0, (her.state == kStateMelee || cloneHolding_) && own.state != kStateMelee && !HoldsSomebody(own.state));
        HideClonePrompts(p1, her.state != kStateMelee && !cloneHolding_);
        for (int i = 0; i < 2; ++i) if (PromptHide& h = promptHide_[i]; h.asked && (now >= h.until || h.asked >= 300)) {
            static int rows = 0; const unsigned asked = h.asked.exchange(0), frames = h.frames.exchange(0), on = h.on.exchange(0);
            if (rows++ < 60) Log("hideprompt: %s: asked in %u frames, on in %u of %u", i ? "blow" : "hold", asked, on, frames);
        }
        HideBlowPrompt(now, own.state, p0, p1);
        if (clonePaired_) { a.draw = 0; a.holster = false; }   // not in the middle of a move with somebody
        TickHeal(now, p1, her);
        if (const int way = ladderAsk_.exchange(0)) AskLadder(p1, way);
        if (const int way = doorAsk_.exchange(0); way == 1 || way == 2) AskDoor(p1, way);
        if (healReplay_.On()) { a.draw = 0; a.holster = false; }
        if (holdRelease_.Update(now, fresh ? partnerState_.load() : 0, her.state)) {
            static const uintptr_t end = NativeByName("player-end-meatshield");
            uint64_t argv[8] = {}, ret[4] = {};
            SetPlayerOverride(p1);
            const int ran = end ? SafeNative(end, 0, argv, ret) : 0;
            SetPlayerOverride(0);
            Log("meleepair: the partner let go of theirs, the clone lets go too: %s", ran ? "asked" : "FAILED");
        }
        if (a.meleeStart) {
            const auto what = CloneBlow(now, p0, p1, a.meleeStart, pw.meleeSeq);
            using Do = MeleePair::Do;
            p0 = PlayerProcess(0); p1 = PlayerProcess(1);
            if (what == Do::Pair || what == Do::Drop || what == Do::Already || !p0 || !p1) { combatReplay_.MeleeAnswer(now, true); if (what == Do::Pair || what == Do::Already) combatMeleeAskedAt_ = now; a.meleeStart = 0; }
            else if (what == Do::Wait || what == Do::Place) { combatReplay_.MeleeAnswer(now, false); a.meleeStart = 0; }
            else if (what == Do::Opener) a.meleeStart = CombatFnv("player-code-openers");
            if (!p0 || !p1) return;
        }
        if (a.meleeStart) {
            bool asHer = false;
            // Not by name while she is putting one weapon away for another: the last thing in the host's v4 log is a blow
            // started like that (she held a pistol, the partner's hands were empty) and 66 ms later the game's own blow
            // camera read a null (+0xEDD0BF). Refused here, it is asked again every 50 ms like any refusal.
            const bool between = her.switching && her.weapon != pw.weapon;
            int took = between ? 0 : StartMeleeAction(p1, a.meleeStart, asHer);
            // The exact blow refused: the list our own attack button asks for (test 7), the game picks her swing itself.
            static constexpr uint64_t kOpeners = CombatFnv("player-code-openers");
            bool opener = false;
            // The halves of a blow have no stand-in: another swing would cut the one she is in.
            const bool half = meleehits::Lands(a.meleeStart) || meleehits::Begins(a.meleeStart);
            if (took == 0 && !her.switching && !half) { took = StartMeleeAction(p1, kOpeners, asHer); opener = took == 1; }
            // The game may have waited inside, and moved them meanwhile.
            p0 = PlayerProcess(0); p1 = PlayerProcess(1);
            if (!p0 || !p1) { if (took >= 0) combatReplay_.MeleeAnswer(now, took == 1); return; }
            if (took == -2) ++meleeFaults_;
            if (opener) Log("combatsync: exact blow refused, her own opening blow TAKEN instead");
            if (took >= 0) combatReplay_.MeleeAnswer(now, took == 1 || meleehits::Lands(a.meleeStart));
            if (took == 1) combatMeleeAskedAt_ = now;
            if (took == -2 || took != combatMeleeTook_ || a.meleeStart != combatMeleeName_) {   // asked again every 50 ms while refused
                combatMeleeTook_ = took; combatMeleeName_ = a.meleeStart;
                Log("combatsync: clone melee action %016llx for blow #%u (she holds %016llx%s, state %016llx, her attack %016llx): %s", (unsigned long long)a.meleeStart, unsigned(pw.meleeSeq),
                    (unsigned long long)her.weapon, her.switching ? ", still switching" : "", (unsigned long long)her.state, (unsigned long long)MeleeActionOf(p1),
                    took == 1 ? "TAKEN" : took == 0 ? "refused by the game" : took == -2 ? (asHer ? "FAULT (as her)" : "FAULT (as us)") : "not available");
                const auto n0 = Read<uintptr_t>(p0 + 0x80), n1 = Read<uintptr_t>(p1 + 0x80);
                Log("combatsync: handles own %p node %llx id %u, clone %p node %llx id %u -> %llx", reinterpret_cast<void*>(p0), (unsigned long long)n0.value_or(0), Read<uint32_t>(p0 + 0x94).value_or(0),
                    reinterpret_cast<void*>(p1), (unsigned long long)n1.value_or(0), Read<uint32_t>(p1 + 0x94).value_or(0), (unsigned long long)(n1 && *n1 ? Read<uintptr_t>(*n1 + 8).value_or(0) : 0));
            }
        }
        if (a.draw || a.holster || a.selectGrenade || a.setClip >= 0 || a.reload || a.fire || topUp) {
            SetPlayerOverride(p1);
            if (a.draw) {
                bool has = (CombatNative(0xC9C980, 1, a.draw) & 0xFF) != 0;                   // player-has-weapon?
                if (!has) CombatNative(0xC8F870, 3, a.draw, 60, 0);                            // give-player-weapon (lands on her next update)
                bool ok = false; CombatNative(0xC96EF0, 1, a.draw, 0, 0, &ok);                 // player-draw-weapon-by-name
                combatDrawAsked_ = a.draw; combatDrawAskedAt_ = now;
                Log("combatsync: drawing %016llx on the clone (she held %016llx)%s: %s", static_cast<unsigned long long>(a.draw), static_cast<unsigned long long>(her.weapon), has ? "" : ", gave it first", ok ? "asked" : "FAULT");
            }
            if (a.holster) { bool ok = false; CombatNative(0xC900F0, 1, 0, 0, 0, &ok); Log("combatsync: holstering the clone's %016llx: %s", static_cast<unsigned long long>(her.weapon), ok ? "asked" : "FAULT"); }   // holster-player-weapon
            if (a.selectGrenade) {
                bool has = (CombatNative(0xC9C980, 1, a.selectGrenade) & 0xFF) != 0;
                if (!has) CombatNative(0xC8F870, 3, a.selectGrenade, 3, 0);
                bool ok = false; CombatNative(0xCA1BB0, 1, a.selectGrenade, 0, 0, &ok);        // player-select-grenade
                Log("combatsync: clone selects throwable %016llx%s: %s", static_cast<unsigned long long>(a.selectGrenade), has ? "" : " (gave 3)", ok ? "asked" : "FAULT");
            }
            if (a.setClip >= 0) {
                CombatNative(0xCA8A40, 2, static_cast<uint64_t>(a.setClip), 0);                // set-player-weapon-clip-ammo (count, 0 = in hand)
                if (combatLog_) Log("combatsync: clone clip %d -> %d (partner %d, shots owed %d)", her.clip, a.setClip, pw.clip, combatReplay_.PendingShots());
            }
            // Spare rounds for her reloads (a reload takes them from her reserve).
            if (topUp) {
                // give-player-weapon adds no rounds to a weapon she has (live 10-21: reserve stayed 1).
                lastAmmoTopUp_ = now; CombatNative(0xC885E0, 1, 30);                       // set-player-weapon-reserve-ammo (count; in hand)
                Log("combatsync: clone reserve %d, set to 30 for %016llx", her.total - her.clip, static_cast<unsigned long long>(her.weapon));
            }
            if (a.reload) { bool ok = false; CombatNative(0xCA15F0, 0, 0, 0, 0, &ok); combatReloadAskedAt_ = now; Log("combatsync: clone reload (clip %d, partner %d): %s", her.clip, pw.clip, ok ? "asked" : "FAULT"); }   // player-reload
            if (a.fire) { CombatNative(0xC987F0); combatShotAskedAt_ = now; Log("combatsync: clone fires at her reticle (engine)"); }   // player-fire-weapon-at-reticle
            SetPlayerOverride(0);
        }
        // One line per new press (10:14 live: a press still held after her round left was logged again, and the
        // next "fired" was timed from it).
        bool newPress = a.throwByX || (a.triggerUntil > now && a.triggerUntil != lastTriggerUntil_);
        lastTriggerUntil_ = a.triggerUntil;
        if (newPress && her.clip >= 0) { combatShotAskedAt_ = now; Log("combatsync: RT for a partner shot (clip %d, owed %d)", her.clip, combatReplay_.PendingShots()); }
        else if (newPress) {
            combatThrowPressAt_ = now;
            // Reuse the same two command-time samples as the existing log, not physical flight direction.
            const float aimYaw = cloneAimYaw_.load(), aimPitch = cloneAimPitch_.load();
            Log("RC1 throw: %s grenade %016llx aim %d yaw %.3f pitch %.3f", a.throwByX ? "X" : "RT", static_cast<unsigned long long>(pw.grenade), int(a.aim), aimYaw, aimPitch);
            if (const auto older = throwDiag_.Take(); older.Active()) {
                Log("throwdiag: superseded slot=1 id=%llu seq=%d age_ms=%llu", older.id, older.seq, older.Age(now));
                logThrowObservation(older, "superseded");
            }
            const auto press = throwDiag_.Begin(now, a.throwPressed ? static_cast<int>(pw.throwSeq) : -1,
                throwDiagSnapshot(), throwHooks_);
            Log("throwdiag: press slot=1 id=%llu seq=%d command_yaw_rad=%.3f command_pitch_rad=%.3f held_view=%d held_yaw_rad=%.3f held_pitch_rad=%.3f",
                press.id, press.seq, aimYaw, aimPitch, int(a.holdView), a.view.yaw, a.view.pitch);
        }
        if (combatShotAskedAt_ && now - combatShotAskedAt_ > 2000) { Log("combat: clone did not fire within 2 s of the trigger (clip %d)", her.clip); combatShotAskedAt_ = 0; }
        if (combatReloadAskedAt_ && now - combatReloadAskedAt_ > 2000) { Log("combat: clone did not start reloading within 2 s"); combatReloadAskedAt_ = 0; }
    });
}

// Her pose while they aim. Test 18: her aim direction was theirs, up and down too, but her body stayed level. The game
// gives a player's camera by index; hers has none and answers "no rotation", so what is worked out from it is level.
bool GameBridge::TickAimCamera(uintptr_t her, bool aiming, float yaw, float pitch) {
    const auto at = her ? Read<Vec3>(her + offPos_) : std::nullopt;
    const bool want = cloneAimCamera_ && aiming && at;
    if (cloneAimCamera_ && !CamLocatorHookInstall(BuildRva(0x1B1A020))) { cloneAimCamera_ = false; Log("aimcamera: not available in this build"); return false; }
    AimTrace(aimDiag_ && cloneAimCamera_ && (aiming || aiming_.load()));
    if (float q[4]; cloneAimCamera_ && OwnCameraRotation(q)) {
        const float ay = aimYaw_.load(), ap = aimPitch_.load();
        const Vec3 aim{std::cos(ap) * std::sin(ay), std::sin(ap), std::cos(ap) * std::cos(ay)};
        if (const int looks = CameraLooks(q, aim); looks && looks != cameraLooks_) {
            const Vec3 z = LocatorZ(q);
            Log("aimcamera: our camera looks along its %s (z %.2f %.2f %.2f, aim %.2f %.2f %.2f)", looks > 0 ? "+Z" : "-Z", z.x, z.y, z.z, aim.x, aim.y, aim.z);
            cameraLooks_ = looks;
        }
    }
    const bool on = want && cameraLooks_;
    if (on) {
        const int stance = PlayerStanceOf(her); const float eye = stance == 2 ? 0.4f : stance == 1 ? 1.05f : 1.55f;
        float loc[8]; AimLocatorFor({at->x, at->y + eye, at->z}, yaw, pitch, cameraLooks_ < 0, loc); SetCloneCameraLocator(true, loc);
    } else if (aimCameraOn_) { float z[8] = {}; SetCloneCameraLocator(false, z); }
    if (on != aimCameraOn_) { aimCameraOn_ = on; Log("aimcamera: %s, answers so far %u", on ? "on" : "off", CloneCameraAnswers()); }
    if (!cloneAimCamera_ || !aimDiag_) return on;
    const auto now = GetTickCount64();
    if (now - aimAskAt_ > 200) { static int n = 0; aimAskAt_ = now; AimTraceLog(++n % 25 == 0); }
    if ((aiming || aiming_.load()) && !aimPoseQueued_ && now - aimPoseAt_ > 400) { aimPoseAt_ = now; MeasureAimPose(yaw, pitch); }
    return on;
}

// The slope of the arms of both bodies, from the game's own joint positions: whether she follows, in numbers.
void GameBridge::MeasureAimPose(float yaw, float pitch) {
    aimPoseQueued_ = true;
    RunInScriptContext([this, yaw, pitch] {
        aimPoseQueued_ = false;
        static const uintptr_t joint = NativeByName("get-joint-position");
        static int bad = 0;
        if (!joint || bad > 5) return;
        std::string out;
        for (const char* who : {"player", "player-2"}) {
            Vec3 at[4]; bool have = true;
            const char* const names[4] = {"r_shoulder", "r_wrist", "l_wrist", "spined"};
            for (int i = 0; i < 4 && have; ++i) {
                uint64_t argv[8] = {Fnv1a(who), Fnv1a(names[i])}, ret[4] = {};
                const auto v = SafeNative(joint, 2, argv, ret) && ret[0] ? Read<Vec3>(ret[0]) : std::nullopt;
                if (v && SpotSane(*v)) at[i] = *v;
                else { have = false; char b[96]; snprintf(b, sizeof b, " %s: no %s (%llx)", who, names[i], static_cast<unsigned long long>(ret[0])); out += b; }
            }
            if (!have) continue;
            char b[160]; snprintf(b, sizeof b, " %s arm %.2f, left hand %.2f, right hand %.2f m above chest;", who, Slope(at[0], at[1]), Slope(at[0], at[2]), at[1].y - at[3].y); out += b;
        }
        if (out.find("no ") != std::string::npos) ++bad;
        char l0[1024], l1[1024]; AnimLayersOf(PlayerProcess(0), l0, sizeof l0); AnimLayersOf(PlayerProcess(1), l1, sizeof l1);
        static std::string last; std::string layers = std::string(" own") + l0 + " | clone" + l1;
        Log("aimpose: own pitch %.2f, hers asked %.2f (yaw %.2f), camera %s:%s", aimPitch_.load(), pitch, yaw, aimCameraOn_ ? "on" : "off", out.c_str());
        if (layers != last) { last = layers; Log("aimlayers:%s", layers.c_str()); }
    });
}

// clonedrive: the other player's world stick drives player 1 through joypad slot 3. The slot
// stick is rotated into the clone camera's frame; that rotation (theta) is measured each tick
// from what the engine made of the last stick (Player+19632 +0xD0/+0xD8).
// A player's place in the world: what its BoundFrame says (+0x100: parent pos +0x10, parent rot +0x20, own place +0x30).
// Standing on the level the parent is zero and this is the plain +0x130; in a jump or on something that moves, the plain
// value is measured from there and meant nothing on the other PC (2026-10-20: "root (-1.94 -0.55 -0.07)").
std::optional<FramePlace> GameBridge::FrameOf(uintptr_t p) const {
    if (!p || offPos_ != 0x130) return std::nullopt;
    struct Raw { float pp[4], pr[4], at[4]; };
    static_assert(sizeof(Raw) == 48);
    const auto r = Read<Raw>(p + offPos_ - 0x20);
    if (!r) return std::nullopt;
    FramePlace f{{r->pp[0], r->pp[1], r->pp[2]}, {r->pr[0], r->pr[1], r->pr[2], r->pr[3]}, {r->at[0], r->at[1], r->at[2]}};
    return f.Sane() ? std::optional(f) : std::nullopt;
}
std::optional<Vec3> GameBridge::PlaceOf(uintptr_t p) const {
    if (const auto f = FrameOf(p)) return f->World();
    return Read<Vec3>(p + offPos_);
}
static bool FindTraversalFollow(uint64_t state) {
    const auto* t = FindTraversal(state);
    return t && t->kind != Traversal::Dodge;
}

// Right after a player's own update, every frame, on a game job. Ours: note the place and the moment for the other PC.
// Hers: move her a little towards where the partner is. The place is the one the game keeps for her (as her heading,
// which has been written here since 11-02), so her next step starts from it; the ground under her stays the game's.
void GameBridge::AfterUpdate(uintptr_t player, int index) { if (g_updateBridge) g_updateBridge->OnAfterUpdate(player, index); }
void GameBridge::OnAfterUpdate(uintptr_t player, int index) {
    if (index == 0) WatchPrompts();
    const uint64_t now = FrameMs();
    const auto frame = FrameOf(player);
    if (!frame) return;
    const Vec3 at = frame->World();
    if (index == 0) {
        std::lock_guard lk(ownPlaceMu_);
        ownPlace_ = at; ownPlaceYaw_ = frame->ParentYaw(); ownPlaceAt_ = now;
        return;
    }
    const float dt = glideAt_ && now > glideAt_ ? static_cast<float>(now - glideAt_) / 1000.f : 0.f;
    glideAt_ = now;
    if (glideStep_.x != 0 || glideStep_.z != 0) {   // did the last step hold? (what she walked herself counts too: only a guide)
        const float d = std::hypot(glideStep_.x, glideStep_.z);
        const float went = ((at.x - glideFrom_.x) * glideStep_.x + (at.z - glideFrom_.z) * glideStep_.z) / d;
        glideKept_ = glideKept_.load() + std::clamp(went, 0.f, d); glideAsked_ = glideAsked_.load() + d;
        glideStep_ = {};
    }
    glideDt_ = dt;
    if (glideWay_.load() != PlaceProbe::Before) GlideWrite(player, *frame, now);
}
void GameBridge::BeforeUpdate(uintptr_t player, int) {
    auto* b = g_updateBridge;
    if (!b || b->glideWay_.load() != PlaceProbe::Before) return;
    if (const auto frame = b->FrameOf(player)) b->GlideWrite(player, *frame, FrameMs());
}
// One small step towards the partner's place, in the way PlaceProbe asks for.
void GameBridge::GlideWrite(uintptr_t player, const FramePlace& frame, uint64_t now) {
    const uint8_t way = glideWay_.load();
    if (way == PlaceProbe::None || GetTickCount64() >= glideUntil_.load() || glideDt_ <= 0 || glideDt_ > 0.5f) { glide_.on = false; return; }
    std::optional<TrackSpot> want;
    { std::lock_guard lk(cloneMu_); want = track_.At(now); }
    if (!want) return;
    const Vec3 at = frame.World();
    const Vec3 step = glide_.Next({want->pos.x - at.x, 0, want->pos.z - at.z}, want->speed, glideDt_);
    if (step.x == 0 && step.z == 0) return;
    const Vec3 mine = frame.LocalStep(step);
    const Vec3 to{frame.local.x + mine.x, frame.local.y + mine.y, frame.local.z + mine.z};
    if (!SafeWrite(player + offPos_, &to, sizeof to)) return;
    if (way == PlaceProbe::Saved) {   // the frame her Move update keeps (+0x2E40, a copy of +0x100): only while it is that copy
        const uintptr_t saved = player + 0x2E40 + (offPos_ - 0x100);
        if (const auto v = Read<Vec3>(saved); v && Distance(*v, frame.local) < 0.5f) SafeWrite(saved, &to, sizeof to);
    }
    glideFrom_ = at; glideStep_ = step;
    glidePushed_ = glidePushed_.load() + std::hypot(step.x, step.z); ++glideFrames_;
}

// player-set-is-sprinting takes no argument and acts on GetPlayer() (its code was read in the v4 logs).
void GameBridge::QueueCloneSprint() {
    if (sprintQueued_.exchange(true)) return;
    RunInScriptContext([this] {
        sprintQueued_ = false;
        static const uintptr_t set = NativeByName("player-set-is-sprinting");
        const uintptr_t p = PlayerProcess(1);
        if (!p || !set) return;
        uint64_t argv[8] = {}, ret[4] = {};
        SetPlayerOverride(p);
        const bool ok = SafeNative(set, 0, argv, ret) != 0;
        SetPlayerOverride(0);
        static bool said = false; if (!ok && !said) { said = true; Log("sprint: the native faulted on her"); }
    });
}

void GameBridge::TickCloneDrive() {
    static bool thetaSeeded = false;
    if (!thetaSeeded) {
        thetaSeeded = true;
        wchar_t v[32] = {};
        if (GetEnvironmentVariableW(L"TLOU2COOP_THETA", v, 32)) { cloneTheta_ = static_cast<float>(_wtof(v)); thetaCal_.MarkSettled(); Log("clonetheta: %.2f kept from before the reload (settled)", cloneTheta_); }
    }
    if (const uintptr_t at = placeWatchAt_.exchange(0)) PlaceWatchStart(at);
    if (const int why = armWatchWant_.exchange(0)) { Log("placewatch: our arm, %s", why == 1 ? "while it reaches" : "a while after, to compare"); PlaceWatchStart(armWatchAt_[0], armWatchAt_[1], why == 1); }
    PlaceWatchTick();
    if (!cloneDrive_ || cloneDriveQueued_.exchange(true)) return;
    RunOnGameFiber([this] {
        cloneDriveQueued_ = false;
        if (!cloneDrive_) return;
        // Partner in another section (section sync): their spots are not in this level. Driving or snapping her
        // there would throw her out of the world (10-20 07:20 crash), so she stands still, hidden (dllmain).
        if (helping_.load()) { SetCloneFacing(false, 0, 0); SetCloneWorldStick(false, 0, 0); lastDrive_ = GetTickCount64(); }   // the scene's animation has her
        if (cloneApart_.load() || helping_.load()) { glideUntil_ = 0; SetCloneRawStick(false, 0, 0); SetCloneFaceDir(PlayerProcess(1), false, 0, 1); return; }
        if (const auto t0 = GetTickCount64(); true) { if (t0 - lastDrive_ > 1500) arriving_ = true; lastDrive_ = t0; }
        uintptr_t p = PlayerProcess(1), slot = JoypadSlot(3);
        ThrowView driveView{cloneAimYaw_.load(), cloneAimPitch_.load()};
        bool throwView = false; std::optional<Vec3> throwFrom;
        {
            std::lock_guard lk(combatMu_);
            if (heldRelease_) { driveView = *heldRelease_; throwView = true; }
            if ((throwView || (partnerCombat_.flags & (kCombatAim | kCombatAimThrow | kCombatReleaseCue))) && GetTickCount64() - partnerFromAt_ < 700) throwFrom = partnerFrom_;
        }
        // Only with traversal copying on (her jumps need landing probes); off by default until seen live.
        if (p && !mirrorActive_ && cloneTraversal_ && cloneKickJumpProbes_) { if (!KickCloneJumpProbes(p) && !kickProbeFailLogged_) { kickProbeFailLogged_ = true; Log("clonejump: kicking her jump probes faulted; leaving them"); cloneKickJumpProbes_ = false; } }
        // Player 1's camera (CameraAnswer, off by default): a camera behind her along the partner's camera yaw.
        if (p && cloneCameraAnswer_) {
            if (auto cpos = PlaceOf(p); cpos && CamLocatorHookInstall(BuildRva(0x1B1A020))) {
                float loc[8]; CameraLocatorFor(*cpos, driveView.yaw, loc); SetCloneCameraLocator(true, loc);
                if (GetTickCount64() - lastCamAnswerLog_ > 5000) { lastCamAnswerLog_ = GetTickCount64(); Log("camanswer: player 1 camera yaw %.2f, answers so far %u", driveView.yaw, CloneCameraAnswers()); }
            }
        } else if (!aimCameraOn_) { float z[8] = {}; SetCloneCameraLocator(false, z); }
        const bool cameraAims = !cloneCameraAnswer_ && TickAimCamera(p, throwView || cloneAimingFlag_.load() || cloneCombatAim_.load(), driveView.yaw, driveView.pitch);
        if (uint32_t cf = CamAssistFaults(); cf != lastCamFaults_) { lastCamFaults_ = cf; Log("camera assist: caught fault #%u (camera on a removed clone; frame skipped)", cf); }
        // Jump research (2026-10-19): log each anim state change of both players, to find the jump/vault ids.
        if (cloneAnimLog_) for (int i = 0; i < 2; ++i) {
            uint64_t st = AnimStateOf(PlayerProcess(i));
            if (st != lastAnimState_[i]) { lastAnimState_[i] = st; Log("animstate: player %d %016llx", i, static_cast<unsigned long long>(st)); }
            char lay[1024];
            AnimLayersOf(PlayerProcess(i), lay, sizeof(lay));
            if (lastAnimLayers_[i] != lay) { lastAnimLayers_[i] = lay; Log("animlayers: player %d%s", i, lay); }
        }
        if (cloneAnimLog_) if (auto p0 = PlayerProcess(0)) if (auto pos = Read<Vec3>(p0 + offPos_)) {
            unsigned long long tm = GetTickCount64();
            if (lastYAt_ && tm > lastYAt_) {
                float vy = (pos->y - lastY_) * 1000.f / static_cast<float>(tm - lastYAt_);
                if (std::fabs(vy) > 1.0f && tm - lastVyLog_ > 150) { lastVyLog_ = tm; Log("animstate: player 0 vertical %.2f m/s at y %.2f", vy, pos->y); }
            }
            lastY_ = pos->y; lastYAt_ = tm;
        }
        if (!p || !slot) {
            static ULONGLONG missingAt = 0;
            ULONGLONG now = GetTickCount64();
            if (now - missingAt >= 2000) { missingAt = now; Log("P2.5 motion: missing player=%d slot=%d", p ? 0 : 1, slot ? 0 : 1); }
            return;
        }
        auto wx = Read<float>(p + 19632 + 0xD0), wz = Read<float>(p + 19632 + 0xD8);
        // Measure only once the stick has been steady for a few ticks: the engine's world stick lags
        // a frame or two, and measuring against a fresh stick made theta swing (10:29 log).
        if (std::fabs(lastStickX_ - prevStickX_) < 0.03f && std::fabs(lastStickY_ - prevStickY_) < 0.03f) ++steadyTicks_;
        else steadyTicks_ = 0;
        prevStickX_ = lastStickX_; prevStickY_ = lastStickY_;
        // Calibrate from her real motion ([clone] ThetaFromMotion, default): over >= 0.4 s of one
        // steady command, compare where she went with where we asked her to go.
        // Not while a story scene runs nearby (12:21: the measurement that walked theta off came during one).
        if (cloneThetaFromMotion_ && !cameraAims && !plotScripted_ && plotAp_ == 0) {   // core ThetaCalibrator (tuned in TestThetaCalibratorReplay)
            if (auto cpos = PlaceOf(p)) {
                thetaCal_.theta = cloneTheta_;
                unsigned long long tm = GetTickCount64();
                if (thetaCal_.Update(tm, lastStickX_, lastStickY_, lastCmdX_, lastCmdZ_, cpos->x, cpos->z, cloneFixAt_ <= tm ? cloneFixAt_ : tm)) {
                    cloneTheta_ = thetaCal_.theta;
                    // Keep what was learned across mod reloads (her camera, and so the mapping, stays put).
                    wchar_t v[32]; swprintf(v, 32, L"%.4f", cloneTheta_); SetEnvironmentVariableW(L"TLOU2COOP_THETA", v);
                    if (tm - lastThetaLog_ > 2000) { lastThetaLog_ = tm; Log("clonetheta: asked %.2f %.2f, moved %.2f %.2f m -> theta %.2f -> %.2f", thetaCal_.lastAskX, thetaCal_.lastAskZ, thetaCal_.lastMovedX, thetaCal_.lastMovedZ, thetaCal_.lastBefore, cloneTheta_); }
                }
            }
        }
        if (!cloneThetaFromMotion_ && steadyTicks_ >= 3 && wx && wz && (lastStickX_ * lastStickX_ + lastStickY_ * lastStickY_) > 0.04f && (*wx * *wx + *wz * *wz) > 0.01f) {
            float meas = StickTheta(lastStickX_, lastStickY_, *wx, *wz);
            float d = std::remainder(meas - cloneTheta_, 6.2831853f);
            cloneTheta_ = std::remainder(cloneTheta_ + 0.5f * d, 6.2831853f);
        }
        float mx = cloneMoveX_, mz = cloneMoveZ_;
        if (GetTickCount64() - cloneMoveAt_ > 500) mx = mz = 0;   // no news from the other PC: stand still
        if (!(std::fabs(mx) <= 2.f && std::fabs(mz) <= 2.f)) mx = mz = 0;   // garbage while their game loads (11-02: -687, 1.3e33)
        // Their stick is held while their body has not moved for 1 s (11-02 09:27: PC B's Dina stood still with a stale
        // world stick of 0.47 for 57 s; PC A's clone walked one way, 138 deg off her body). Stand still then; a walk
        // that really starts sets their moving flag within 0.5 s.
        {
            bool tmovNow; { std::lock_guard lk(cloneMu_); tmovNow = cloneTargetMoving_; }
            ULONGLONG tq = GetTickCount64();
            if (tmovNow || !cloneHasTarget_) cloneNotMovingAt_ = 0;
            else if (!cloneNotMovingAt_) cloneNotMovingAt_ = tq;
            if (mx == 0 && mz == 0) cloneStickOnAt_ = 0; else if (!cloneStickOnAt_) cloneStickOnAt_ = tq;
            // From the later of "body stopped" and "stick came on": a walk that starts after a long stand is not stale.
            unsigned long long since = cloneNotMovingAt_ ? std::max(cloneNotMovingAt_, cloneStickOnAt_) : 0;
            if ((mx != 0 || mz != 0) && since && tq - since > 1000) {
                if (tq - lastStaleStickLog_ > 5000) { lastStaleStickLog_ = tq; Log("clonedrive: their stick %.2f %.2f held but their body stood still %llu ms: ignored", mx, mz, tq - since); }
                mx = mz = 0;
            }
        }
        // Catch-up ([clone] CatchUp): while the other player moves, pull her stick toward their
        // reported spot and sprint when she is 0.8 m+ behind (core CloneCatchUp, unit-tested).
        bool catchSprint = false;
        if (cloneCatchUp_ && mx == 0 && mz == 0 && GetTickCount64() - cloneMoveAt_ < 500) {   // they stopped: arrive
            Vec3 tgt; bool have;
            { std::lock_guard lk(cloneMu_); tgt = cloneTarget_; have = cloneHasTarget_; }
            if (have) if (auto cp = PlaceOf(p)) ArriveStick(tgt.x - cp->x, tgt.z - cp->z, mx, mz, 0.35f, 15.f);
        }
        if (cloneCatchUp_ && (mx != 0 || mz != 0)) {
            Vec3 tgt; bool have, tmov;
            { std::lock_guard lk(cloneMu_); tgt = cloneTarget_; have = cloneHasTarget_; tmov = cloneTargetMoving_; }
            if (have && tmov) if (auto cp = PlaceOf(p)) catchSprint = CloneCatchUp(mx, mz, tgt.x - cp->x, tgt.z - cp->z, 0.5f, 0.3f, mx, mz);
        }
        if (bagHolds_) { mx = mz = 0; catchSprint = false; }   // a step would take the bag from her
        // A door the partner opens: she goes there and presses the button herself (core/doorsync.h).
        bool doorPress = false, doorBusy = false;
        const uint64_t stateNow = PlayerStateOf(p);
        if (cloneDoors_ && !mirrorActive_) if (const auto cp = PlaceOf(p)) {
            DoorFollow::Out d; Vec3 spot; float yaw; int presses;
            { std::lock_guard lk(cloneMu_); d = door_.Update(GetTickCount64(), stateNow, *cp); spot = door_.Spot(); yaw = door_.Yaw(); presses = door_.Presses(); }
            using Say = DoorFollow::Out::Say;
            if (d.say == Say::Asked) Log("door: the partner opens one at %.2f %.2f %.2f (yaw %.2f), the clone is %.2f m from there", spot.x, spot.y, spot.z, yaw, Distance(spot, *cp));
            if (d.say == Say::Opened) Log("door: the clone is opening it too, after %d presses", presses);
            if (d.say == Say::GaveUp) Log("door: the clone could not open it: %d presses, she is %.2f m from the spot, her state %016llx", presses, Distance(spot, *cp), static_cast<unsigned long long>(stateNow));
            if (d.place) { cloneFixAt_ = GetTickCount64(); sprint_.Moved(); const bool ok = engineTeleport(p, spot, yaw); Log("door: put her where the partner stood: %s", ok ? "sent" : "FAILED"); }
            if (d.ask) doorAsk_ = d.ask;
            doorPress = d.press; doorBusy = d.busy || stateNow == kStateDoor;
        }
        if (GetTickCount64() < openHold_) {   // at a drawer the partner opens (TickOpen)
            doorBusy = true; Vec3 spot; float yaw; { std::lock_guard lk(cloneMu_); spot = openSpot_; yaw = openYaw_; }
            if (openPlace_.exchange(false)) { cloneFixAt_ = GetTickCount64(); sprint_.Moved(); Log("open: put her where the partner stood: %s", engineTeleport(p, spot, yaw) ? "sent" : "FAILED"); }
        }
        if (doorBusy || clonePaired_.load()) { mx = mz = 0; catchSprint = false; }
        // A jump over something, a ladder: from where the partner did it (core/movefollow.h).
        MoveFollow::Out mv;
        if (cloneTraversal_ && !mirrorActive_ && !doorBusy && !clonePaired_.load() && !cloneHolding_.load()) if (const auto cp = PlaceOf(p)) {
            const auto q = Read<Quat>(p + offRot_);
            Vec3 spot; float yaw; int presses, again; const char* name;
            { std::lock_guard lk(cloneMu_); mv = move_.Update(GetTickCount64(), stateNow, *cp, q ? YawFromQuat(*q) : 0.f); spot = move_.Spot(); yaw = move_.Yaw(); presses = move_.Presses(); name = move_.Name(); again = move_.Again(); }
            if (mv.on) { mx = mv.x; mz = mv.z; catchSprint = false; }
            if (mv.ask) ladderAsk_ = mv.ask;
            if (mv.say == MoveFollow::Say::Began) Log("movefollow: %s %s, she is %.2f m from its start (height %.2f)", again ? "she came off at the wrong end; once more the" : "the partner's", name, std::hypot(spot.x - cp->x, spot.z - cp->z), spot.y - cp->y);
            if (mv.say == MoveFollow::Say::Done) Log("movefollow: she does the %s, after %d presses", name, presses);
            if (mv.say == MoveFollow::Say::GaveUp) Log("movefollow: no %s: %d presses, she is %.2f m from its start, her state %016llx", name, presses, std::hypot(spot.x - cp->x, spot.z - cp->z), static_cast<unsigned long long>(stateNow));
            if (mv.place) { cloneFixAt_ = GetTickCount64(); sprint_.Moved(); Log("movefollow: put at the start of the %s: %s", name, engineTeleport(p, spot, yaw) ? "sent" : "FAILED"); }
        }
        // Sprint (core/sprintfollow.h): theirs from how fast their place moves.
        SprintFollow::Out run;
        if (cloneSprint_) if (const auto cp = PlaceOf(p)) {
            std::optional<TrackSpot> to; { std::lock_guard lk(cloneMu_); to = track_.At(FrameMs()); }
            partnerSpeed_ += 0.25f * ((to ? to->speed : 0.f) - partnerSpeed_);
            const float len = std::hypot(cloneMoveX_.load(), cloneMoveZ_.load());
            const float behind = to && len > 0.1f ? ((to->pos.x - cp->x) * cloneMoveX_ + (to->pos.z - cp->z) * cloneMoveZ_) / len : 0.f;
            const bool legs = mx * mx + mz * mz > 0.1f && PlayerStanceOf(p) == 0 && (stateNow == kStateMove || !stateNow) && !cloneCombatAim_.load() && !cloneAimingFlag_.load();
            run = sprint_.Update(GetTickCount64(), partnerSpeed_, behind, legs, *cp);
            if (run.native) QueueCloneSprint();
            if (run.want && len > 0.1f) { const float k = std::hypot(mx, mz); if (k > 0.1f && k < 1.f) { mx /= k; mz /= k; } }   // a full stick to sprint
            if (run.want && sprintWaySaid_ != sprint_.Current()) { sprintWaySaid_ = sprint_.Current(); sprintProvenSaid_ = false; Log("sprint: the partner runs at %.1f m/s, she does %.1f; trying %s", partnerSpeed_, sprint_.Speed(), SprintWayName(sprintWaySaid_)); }
            if (sprint_.Proven() && !sprintProvenSaid_) { sprintProvenSaid_ = true; Log("sprint: %s works on her: %.1f m/s (partner %.1f)", SprintWayName(sprint_.Current()), sprint_.Speed(), partnerSpeed_); }
            if (const bool rest = sprint_.Resting(GetTickCount64()); rest != sprintRestSaid_) { sprintRestSaid_ = rest; if (rest) Log("sprint: none of the ways made her run, she jogs for now"); }
        }
        if (cloneWorldStick_) { ActiveUpdateHookInstall(BuildRva(0xAD61E0)); SetCloneWorldStick(true, mx, mz); }
        float sx = 0, sy = 0;
        lastCmdX_ = mx; lastCmdZ_ = mz;
        if (mx * mx + mz * mz > 1e-4f) lastCmdMoveAt_ = GetTickCount64();
        // With a camera of her own, "up" on her stick is where it looks.
        const float theta = cameraAims ? StickTheta(0.f, 1.f, std::sin(driveView.yaw), std::cos(driveView.yaw)) : cloneTheta_;
        if (mx * mx + mz * mz > 0.0025f) StickForWorld(mx, mz, theta, sx, sy);
        // Slot 3 is filled from a raw pad every frame (sub_141397A40 -> sub_14158F710); the hook
        // swaps the other player's stick in at that copy (writes from outside were overwritten).
        // Facing ([clone] FaceSync, 2026-10-19): she walked the right way but faced the wrong way
        // (user). Her body turns with her idle camera, so set her rotation to the other player's
        // facing (their body yaw; while aiming, their aim yaw), written around her own update each frame.
        // Aiming and standing (11-02 10:32 puppet test): her aim controller keeps turning her body back to this PC's own
        // camera heading (-0.91 in every run), so a turn lasted one second. Write her rotation after each of her own
        // updates, like FaceSync does, while she aims without a stick: nothing is sent to the game, so no state reset.
        // Strafing partner: the facing force makes her SPIN while she walks (she 2.67 -> 1.40 -> 0.18 -> ... at
        // ~2.5 rad/s, host body +-2.9, 10:45): while walking the controller treats the forced direction relative to
        // her heading. So the force is off by default; [clone] StrafeWrite writes her rotation after each of her own updates
        // instead (the AimHold mechanism) while they strafe.
        bool strafeWrite = false;
        float strafeYaw = 0.f;
        if (cloneStrafeWrite_ && !mv.on) {   // on a ladder her heading is the ladder's
            // From the first frame their stick says strafe (their moving flag lags ~0.4 s behind it), and kept 0.3 s after
            // it drops, so a stop/start or a 90 degree leg change never lets her own walk facing spin her (11-02 10:54).
            float ty; { std::lock_guard lk(cloneMu_); ty = cloneTargetYaw_; }
            ULONGLONG tq = GetTickCount64();
            if (IsStrafing(ty, mx, mz)) strafeWriteUntil_ = tq + 300;
            if (tq < strafeWriteUntil_) { strafeWrite = true; strafeYaw = ty; }
        }
        bool aimHold = cloneAimHold_ && (cloneAimingFlag_.load() || cloneCombatAim_.load() || (cloneHeld_.load() & 0x200)) && mx * mx + mz * mz < 0.0025f;
        if ((cloneFaceSync_ || aimHold || strafeWrite) && offRot_ && cloneHasTarget_) {
            float want; { std::lock_guard lk(cloneMu_); want = cloneTargetYaw_; }
            if (strafeWrite) want = strafeYaw;
            if (cloneAimingFlag_.load() || cloneCombatAim_.load() || (cloneHeld_.load() & 0x200)) want = driveView.yaw;
            ActiveUpdateHookInstall(BuildRva(0xAD61E0));
            SetCloneFacing(true, want, offRot_);
        } else SetCloneFacing(false, 0, 0);
        // Mouse and keyboard on the other PC (user 09:18): their raw pad holds no trigger bits, so
        // take aiming and firing from the state flags (player-is-aiming? / player-is-firing?).
        uint64_t flagHeld = (cloneAimingFlag_.load() ? 0x200ull : 0) | (cloneFiringFlag_.load() ? 0x2000ull : 0);
        uint64_t held = FreshHeld((cloneHeld_.load() | flagHeld) & cloneButtonMask_, GetTickCount64() - cloneMoveAt_.load());   // none on stale news
        // Combat sync (TickCombat, core/combatsync.h): aim (LT), shots and throws (RT) and melee (X) come from the
        // partner's engine state, whatever their device; their raw LT / RT / X would press twice or, from a
        // keyboard, not at all (the firing flag held RT ~1 s per shot). Unmasked: the replay is the gate.
        if (cloneCombat_) {
            unsigned long long tc = GetTickCount64();
            held &= ~0x2240ull;
            if (cloneCombatAim_.load()) held |= 0x200;
            if (tc < cloneTriggerUntil_.load()) held |= 0x2000;
            if (tc < cloneMeleeUntil_.load()) held |= 0x40;
            if (tc < cloneHealUntil_.load()) held |= cloneHealX_.load() ? 0x40 : 0x2000;
        } else if (cloneWeaponActions_) {
            // Weapon actions (core/weaponsync.h), the fallback with combat sync off ([clone] Combat = false; both on
            // would press RT and draw twice): the partner's aim and fire from their state flags pass whatever
            // [clone] Buttons says (her hits do nothing here: core/combat.h), plus the throw (RT) and melee (X)
            // presses. Her weapon follows theirs, checked twice a second.
            held |= FreshHeld(flagHeld, GetTickCount64() - cloneMoveAt_.load());
            held |= weaponPress_.Held(GetTickCount64(), PlayerStateOf(p));
            if (GetTickCount64() - equipAt_ > 500) { equipAt_ = GetTickCount64(); QueueCloneEquip(); }
        }
        if (GetTickCount64() < cloneJumpUntil_) held |= 0x20;
        // No catch-up sprint: holding LB stopped her stick input (engine world 0, drift 2.7 m, 11:43 A/B: catch-up
        // on mean 1.32 m vs off 0.25 m). The steering pull alone is kept. [clone] CatchUpSprint to try again.
        if (catchSprint && cloneCatchUpSprint_) held |= 0x100;
        if (cloneSprint_) { held &= ~0x100ull; if (run.button) held |= 0x100; }
        if (cloneStanceSync_) {
            held &= ~0x80ull;   // B (crouch/prone) comes from the stance sync below, not the other pad
            unsigned long long now = GetTickCount64();
            int want = cloneWantStance_.load(), have = PlayerStanceOf(p);
            bool fresh = now - cloneMoveAt_ < 1000;
            const bool quiet = now < quietBUntil_ || now < openHold_ || clonePaired_.load() || cloneHolding_.load();
            if (quiet) { stanceBUntil_ = 0; stanceNextAt_ = std::max(stanceNextAt_, now + 300); }
            if (!quiet && now >= stanceBUntil_ && now >= stanceNextAt_ && fresh && want >= 0 && have >= 0 && want != have) {
                // Tap toggles stand <-> crouch and gets up from prone to crouch; a long hold goes prone.
                unsigned ms = want == 2 ? 1000 : 150;
                stanceBUntil_ = now + ms; stanceNextAt_ = now + ms + 1200;
                Log("clonestance: clone %d, other player %d: holding B %u ms", have, want, ms);
            }
            if (now < stanceBUntil_) held |= 0x80;
        }
        // Gated by her own state (traversal.h): no jump press while she is already in the air, B (let go)
        // only while she hangs on the ledge too. After the stance sync, which clears B from the other pad.
        if (uint64_t tb = cloneTraversal_ && !mirrorActive_ ? traversal_.Held(GetTickCount64(), PlayerStateOf(p)) : 0; tb && !(cloneHeld_.load() & tb)) held |= tb;
        if (doorBusy) held &= ~0x1F0ull;   // nothing else in the middle of a door
        if (cloneHolding_.load() || clonePaired_.load()) held &= ~0x1F0ull;   // nor with somebody in her hands: these let go or kill
        if (doorPress) held |= 0x10;
        held |= mv.press;
        // Aim turn: while the other player aims (LT), turn the clone's camera with her right stick
        // until her facing matches theirs (a player aiming faces the camera). Sign: [clone] AimSign.
        float rx = 0.f;
        // Aim override (camera-aim-override-direction's sub_1407FAAD0(index, a, b) in degrees; two
        // entries, one per camera manager; sub_1407FA650(index) clears it): point camera 1, the
        // clone's, along the other player's aim. Read back her own aim for the log.
        // A quick throw looks where the partner looked without raising her aim (LT).
        bool aimNow = (held & 0x200) != 0 || cloneAimingFlag_.load() || throwView;
        // Aim without a camera: answer player 1's aim queries with the other player's aim, from her eyes.
        // Not aiming: the same answer with the other player's body facing, level. She walks in strafe
        // mode, facing her camera's look direction; with no live camera 1 that was a fixed, wrong
        // direction (user 09:14: right way, wrong facing). Writing her rotation instead stopped her
        // stick input (engine world 0 from 09:15), so FaceSync is off by default.
        {
            // Only while aiming: answering always did not turn her (user 09:18), and her look should
            // stay the game's own otherwise.
            float ay = driveView.yaw, ap = driveView.pitch;
            float dx = std::cos(ap) * std::sin(ay), dy = std::sin(ap), dz = std::cos(ap) * std::cos(ay);
            if (auto cp = PlaceOf(p); (aimNow || cloneLookAnswer_) && cp) {
                // Throwing: the ray starts where the partner's did, so it meets the level where theirs did.
                const bool tooFar = throwFrom && Distance(*throwFrom, *cp) > 12.f;
                const Vec3 eye = throwFrom && !tooFar ? *throwFrom : Vec3{cp->x, cp->y + 1.55f, cp->z};
                SetCloneAim(true, dx, dy, dz, eye.x, eye.y, eye.z);
                if (const int kind = throwFrom ? tooFar ? 2 : 1 : 0; kind != throwFromLogged_) {
                    throwFromLogged_ = kind;
                    if (kind) Log("throwfrom: clone's ray starts %s (%.2f %.2f %.2f, she is at %.2f %.2f %.2f)", tooFar ? "at her own eyes, the partner's is too far" : "where the partner's does", throwFrom->x, throwFrom->y, throwFrom->z, cp->x, cp->y, cp->z);
                }
            }
            else SetCloneAim(false, 0, 0, 1, 0, 0, 0);
        }
        if (cloneAimOverride_ && aimNow) {
            // Static read (2026-10-19): the override builds Euler(arg0 about X = pitch, arg1 about Y = yaw)
            // with sub_14217F530 order 0 and turns +Z with it. Its blocks are Rx rows (1,0,0)(0,c,s)(0,-s,c)
            // and Ry rows (c,0,-s)(0,1,0)(s,0,c): with row vectors +Z goes to (sin yaw, -sin pitch, ..), so our
            // yaw (atan2(x, z)) keeps its sign and our pitch (up positive) flips. AimYawSign / AimPitchSign
            // cover the other convention if the live read-back disagrees.
            float yawD = cloneAimYawSign_ * driveView.yaw * 57.29578f, pitchD = cloneAimPitchSign_ * driveView.pitch * 57.29578f;
            using AimDirFn = void (*)(unsigned, float, float);
            if (cloneAimOrder_ == 0) reinterpret_cast<AimDirFn>(BuildRva(0x7FAAD0))(1, pitchD, yawD);
            else reinterpret_cast<AimDirFn>(BuildRva(0x7FAAD0))(1, yawD, pitchD);
            cloneAimSet_ = true;
            unsigned long long tl = GetTickCount64();
            if (tl - lastAimLog_ > 1000) {
                lastAimLog_ = tl;
                RunInScriptContext([this, driveView] {   // natives need the script context
                    uintptr_t cp = PlayerProcess(1);
                    if (!cp) return;
                    SetPlayerOverride(cp);
                    uint64_t a[8] = {}, r[4] = {};
                    float gy = 0, gp = 0;
                    if (SafeNative(BuildRva(0x407A70), 0, a, r) && r[0]) if (auto d = Read<Vec3>(r[0])) { gy = std::atan2(d->x, d->z); gp = std::atan2(d->y, std::sqrt(d->x * d->x + d->z * d->z)); }
                    SetPlayerOverride(0);
                    Log("cloneaim: want yaw %.2f pitch %.2f, clone aims yaw %.2f pitch %.2f (aim queries answered: %u)", driveView.yaw, driveView.pitch, gy, gp, CloneAimHits());
                });
            }
        } else if (cloneAimSet_) {
            reinterpret_cast<void (*)(unsigned)>(BuildRva(0x7FA650))(1);
            cloneAimSet_ = false;
        }
        // Right stick turns her camera, and her aiming body follows it (no teleport: a teleport knocked her out of the
        // aim state and redrew the weapon 10-20 times a second, owner 11-02 10:26). With the aim override on, her aim
        // vector is already right; the stick only brings her body round to their aim yaw. If the error grows while the
        // stick is pushed, the sign is wrong for this camera and flips itself (logged).
        if (aimNow && cloneHasTarget_ && offRot_ && (!cloneAimOverride_ || cloneAimStick_)) {
            float want; { std::lock_guard lk(cloneMu_); want = cloneTargetYaw_; }
            if (cloneAimOverride_) want = driveView.yaw;
            if (auto q = Read<Quat>(p + offRot_)) {
                float err = std::remainder(want - YawFromQuat(*q), 6.2831853f);
                if (std::fabs(err) > 0.05f) rx = std::clamp(aimStickSign_ * err * (cloneAimOverride_ ? 2.5f : 1.5f), -1.f, 1.f);
                unsigned long long tl = GetTickCount64();
                if (tl - aimSignCheckAt_ >= 600) {
                    if (aimSignCheckAt_ && std::fabs(lastAimSignErr_) > 0.2f && std::fabs(rx) > 0.3f && std::fabs(err) > std::fabs(lastAimSignErr_) + 0.1f) {
                        aimStickSign_ = -aimStickSign_;
                        Log("cloneaim: error grew %.2f -> %.2f with the stick pushed, stick sign now %+.0f", lastAimSignErr_, err, aimStickSign_);
                    }
                    aimSignCheckAt_ = tl; lastAimSignErr_ = err;
                }
                if (tl - lastAimStickLog_ > 1000) { lastAimStickLog_ = tl; Log("cloneaim: facing error %.2f rad, right stick %.2f (sign %+.0f)", err, rx, aimStickSign_); }
            }
        } else aimSignCheckAt_ = 0;
        if (!CloneGuarded()) held &= 0x1B0;   // jump, crouch, sprint, a door
        if (RawCopyHookInstall(BuildRva(0x158F710))) { SetCloneRawStick(true, sx, sy); SetCloneRawRightStick(rx, 0.f); SetCloneRawButtons(held); }
        auto src = Read<uint8_t>(slot + 0x14C);
        uint8_t zero = 0;
        if (src && *src != 0) SafeWrite(slot + 0x14C, &zero, 1);   // back to raw pad 0 (a live pad) as the base
        lastStickX_ = sx; lastStickY_ = sy;
        // Position sync: the clone walks on the other player's stick, so she drifts (walls,
        // slopes, frame timing). Snap her to the other player's real spot when she is more than
        // 4 m off, or more than 1.5 m off once they have stood still for 1 s. At most every 2 s.
        {
            Vec3 tgt; float tyaw; bool tmov, have;
            { std::lock_guard lk(cloneMu_); tgt = cloneTarget_; tyaw = cloneTargetYaw_; tmov = cloneTargetMoving_; have = cloneHasTarget_; }
            ULONGLONG tn = GetTickCount64();
            if (tmov) cloneStillSince_ = 0; else if (!cloneStillSince_) cloneStillSince_ = tn;
            auto cp = PlaceOf(p);
            // Measurement (2026-10-19): the clone's distance from the other player's reported spot, every
            // 0.5 s while they move, to size the walking error before any prediction work.
            // Collision measurement (11-02): own player and her clone, 2 Hz while within 5 m; `collisiontest` keeps the minimum for 10 s.
            if (cp) if (uintptr_t p0c = PlayerProcess(0)) if (auto me = PlaceOf(p0c)) {
                float dd = Distance(*me, *cp);
                if (dd < 5.f && tn - lastClosePosLog_ > 500) {
                    lastClosePosLog_ = tn;
                    Log("clonepos: own (%.2f %.2f %.2f) partner (%.2f %.2f %.2f) dist %.2f", me->x, me->y, me->z, cp->x, cp->y, cp->z, dd);
                }
                if (collTestUntil_) {
                    if (dd < collMin_) collMin_ = dd;
                    if (tn >= collTestUntil_) { collTestUntil_ = 0; Log("collisiontest: minimum distance %.2f m over 10 s (< 0.4 = not solid)", collMin_); }
                }
            }
            if (have && cp && tmov && tn - lastErrLog_ > 500) {
                lastErrLog_ = tn;
                Log("clonedrift: %.2f m behind the reported spot (moving)", Distance(*cp, tgt));
            }
            // Facing (owner 10-19: "doesnt represent what direction she is looking"). Log her body yaw against
            // the other player's body yaw and camera yaw each second. Standing ([clone] StandTurn): turn her to
            // their camera yaw (owner after 11:58: "She does now face the right direction", a teleport, no turn
            // animation) through the game's teleport (same spot), not a raw rotation write. [clone] StandTurnTo =
            // body turns her to their body yaw instead (in the real game only moving turns the body).
            if (have && cp && offRot_) if (auto q = Read<Quat>(p + offRot_)) {
                // Camera target: led by its turn rate (YawLead, clonedrive.h) so her game-driven turn does not trail a
                // mouse-looking partner (owner 05:2x: "late"); [clone] FaceLead s, 0 = no lead.
                // Her own walk (owner 07:2x, "rotation delayed 2-3 s"): her engine world stick is the walk the game is
                // actually doing. While it is idle she faces by force, whatever the partner does: 40-54 % of their
                // stick samples never reached her engine (10-19 and 10-20 logs), and in those moments she swung to a
                // fixed heading for seconds while they walked. Partner moving -> their body yaw, standing -> camera.
                bool herWalk = wx && wz && (*wx * *wx + *wz * *wz) > 0.0025f;
                if (herWalk) herWalkAt_ = tn;
                bool herIdle = tn - herWalkAt_ > 150;
                bool faceBody = cloneStandTurnToBody_ || tmov;
                float look = faceBody ? tyaw : cloneAimYaw_.load();
                if (!faceBody && cloneFaceLead_ > 0.f) { std::lock_guard lk(cloneMu_); yawLead_.leadS = cloneFaceLead_; look = yawLead_.Predict(tn); }
                float mine = YawFromQuat(*q), err = std::remainder(look - mine, 6.2831853f);
                // Standing means: they stood 0.5 s and she got no stick (their move or her arrive walk) for 0.8 s.
                // 12:00 log: turns fired mid-walk on their stop/start flicker, and each one cut her walk short.
                bool still = cloneStillSince_ && tn - cloneStillSince_ > 500 && tn - lastCmdMoveAt_ > 800;
                // Only while standing: walking, her own locomotion already faces their body yaw (12:06: within 0.1),
                // and forcing it then cost drift (12:20: mean 0.66 m vs 0.22 m).
                SetFaceForceStored(cloneFaceStored_);
                if (cloneFaceForce_) FaceCtlHookInstall(BuildRva(0xC31230), BuildRva(0x40FC87E), BuildRva(0x40FC880), BuildRva(0xC34C80));
                else FaceCtlHookRemove();   // off = not hooked at all (12:5x test: is the hook itself the fault?)
                // Not while this PC's own player walks: the force leaks into player 0's turning (13:1x, PC B:
                // its own body stayed at 0.6-0.9 while walking 2.40; with the hook removed it turned). The
                // leak path is not found yet (not nested, not GetPlayer); both standing is where it matters.
                bool localMoving = false;
                if (uintptr_t p0 = PlayerProcess(0)) if (auto lx = Read<float>(p0 + 19632 + 0xD0), lz = Read<float>(p0 + 19632 + 0xD8); lx && lz) localMoving = *lx * *lx + *lz * *lz > 0.0025f;
                if (localMoving) localMoveAt_ = tn;
                // Force while she is not walking herself (herIdle; was: they stood 0.5 s and she had no stick for
                // 0.8 s, which held every turn back by 0.5-0.8 s and never covered a walk that did not take).
                // The globals mode keeps the old pause while this PC's player walks; stored mode sets no global.
                // Strafing partner (10-ish 11-02: their body yaw stayed 2.38 while the stick walked four ways; her own walk
                // faced her walk direction, up to 2.45 rad off): while they move and their body is more than 0.6 rad off
                // their walk direction, force her facing to their body yaw while she walks too.
                bool strafing = false;
                if (cloneStrafeForce_ && tmov && cloneFaceStored_ && !herIdle && (mx * mx + mz * mz) > 0.04f) {
                    float walkDir = std::atan2(mx, mz);
                    strafing = IsStrafing(tyaw, mx, mz);
                    if (strafing && tn - lastStrafeLog_ > 500) { lastStrafeLog_ = tn; Log("cloneface: partner strafes (body %.2f, walk %.2f): facing forced while she walks; she %.2f, her stick %.2f %.2f, weapon-drawn %d, herIdle %d, faceOn %d, hold %d/turn %d/stick %d", tyaw, walkDir, YawFromQuat(*q), wx ? *wx : 0.f, wz ? *wz : 0.f, cloneCombatAim_.load() ? 1 : 0, herIdle ? 1 : 0, cloneFaceForce_ ? 1 : 0, cloneAimHold_ ? 1 : 0, cloneAimTurn_ ? 1 : 0, cloneAimStick_ ? 1 : 0); }
                }
                bool faceNow = cloneFaceForce_ && (herIdle || strafing) && (cloneFaceStored_ || tn - localMoveAt_ > 500);
                SetCloneFaceDir(p, faceNow, std::sin(look), std::cos(look));
                // Aiming partner (11-02 10:09 puppet test): the aim override points her arms and aim queries along their
                // aim, but her body stayed at its old heading (2.44 rad off) until the aim ended, because the aim
                // controller ignores the facing force. Turn her body to their aim yaw in short teleport steps (same spot,
                // the game's own teleport) every 80 ms: ~2.5 rad/s, smooth enough, no pose change of the arms.
                // Single-shot version (the stepping one reset her aim state 10-20 times a second): one same-spot turn to
                // their aim yaw when the aim starts and her body is > 0.5 rad off, another only if it is > 0.8 rad off
                // again later, at least 1.5 s apart.
                {
                    bool aimEdge = aimNow && !aimPrevNow_;
                    aimPrevNow_ = aimNow;
                    if (cloneAimTurn_ && aimNow && tn - cloneFixAt_ > 300 && tn - lastAimTurnAt_ >= 1500) {
                        float aimErr = std::remainder(cloneAimYaw_.load() - mine, 6.2831853f);
                        if (std::fabs(aimErr) > (aimEdge || !aimTurnedThisAim_ ? 0.5f : 0.8f)) {
                            lastAimTurnAt_ = tn; aimTurnedThisAim_ = true;
                            bool ok = engineTeleport(p, *cp, cloneAimYaw_.load());
                            Log("cloneface: aiming, one turn of the body %.2f -> %.2f (error %.2f): %s", mine, cloneAimYaw_.load(), aimErr, ok ? "sent" : "FAILED");
                        }
                    }
                    if (!aimNow) aimTurnedThisAim_ = false;
                }
                // Game-driven facing ([clone] FaceForce): her movement controller's desired facing = target.
                // Target = their body yaw (12:19: with the camera yaw she strafed while their body turned to walk).

                // facetrace on: every 100 ms while she is off the target, to time the delay (owner 10-20:
                // "she turns around smoothly ... but it is delayed").
                if (faceTrace_ && tn - lastFaceTrace_ >= 100 && (std::fabs(err) > 0.05f || tn - lastFaceTrace_ < 300)) {
                    if (std::fabs(look - lastTraceLook_) > 0.03f) { lastLookMoveAt_ = tn; lastTraceLook_ = look; }
                    lastFaceTrace_ = tn;
                    Log("facetrace: target %.2f clone %.2f error %.2f, target last moved %llu ms ago, %s, she %s, force %d", look, mine, err, tn - lastLookMoveAt_, still ? "standing" : "moving", herIdle ? "idle" : "walks", faceNow ? 1 : 0);
                }
                if (tn - lastFaceYawLog_ > 1000) {
                    lastFaceYawLog_ = tn;
                    uint32_t c1 = 0, co = 0; TakeFaceCtlCounts(c1, co);
                    Log("cloneface: controller updates: clone %u, others %u, force %s; player 0 %p, player 1 %p;%s", c1, co, cloneFaceForce_ ? "on" : "off",
                        reinterpret_cast<void*>(PlayerProcess(0)), reinterpret_cast<void*>(p), FaceCtlSeen().c_str());
                    Log("cloneface: clone yaw %.2f, other body %.2f, other camera %.2f (error %.2f), %s, aim queries answered %u", mine, tyaw, cloneAimYaw_.load(), err, still ? "standing" : "moving", CloneAimHits());
                }
                // Smooth ([clone] StandTurnStep rad, 0 = one snap): start past 0.35 rad, then step at most
                // StandTurnStep every 80 ms until within 0.05 rad (a snap every 1.5 s read as jerky).
                float step = cloneStandTurnStep_;
                if (!still || std::fabs(err) < 0.05f) standTurning_ = false;
                else if (std::fabs(err) > (step > 0 ? 0.12f : 0.35f)) standTurning_ = true;   // stepping: follow closely
                if (cloneStandTurn_ && !cloneFaceForce_ && !mv.on && standTurning_ && tn - cloneFixAt_ > 1000 && tn - lastStandTurn_ >= (step > 0 ? cloneStandTurnMs_ : 1500u)) {
                    lastStandTurn_ = tn;
                    float to = step > 0 && std::fabs(err) > step ? mine + (err > 0 ? step : -step) : look;
                    bool ok = engineTeleport(p, *cp, to);
                    if (!ok || step <= 0 || tn - lastStandTurnLog_ > 1000) { lastStandTurnLog_ = tn; Log("cloneface: standing turn %.2f -> %.2f (target %.2f): %s", mine, to, look, ok ? "sent" : "FAILED"); }
                    if (step <= 0) standTurning_ = false;
                }
            }
            // Broken clone (10-20 07:20, PC B): thrown to the world origin and falling, 213-477 m off. The 2 s snap
            // spacing let her fall out of the world. Far drift or a spot at the origin snaps at once (every 250 ms
            // at most), and never to a partner spot at the origin (CloneSpotBroken, clonedrive.h).
            // [clone] Smooth: her place follows theirs every frame (AfterUpdate, core/glide.h). Not while a story scene moves
            // people, while she holds her bag, or in a state that is tied to the level (jump, ledge, ladder, rope, slide).
            // But not mid-jump (10-20 10:07:54, PC A, owner's own jump): during the Jump/Fall states the player's
            // position field reads in the jump's own frame (root (-1.94 -0.55 -0.07) while the eyes were at
            // (-67 -5 -203), first-person log). Snapping on that reading is what threw her at 07:20: the snap wrote
            // world coordinates into the jump frame. No snap and no "broken" call while she is in the air.
            // A real jump lands within ~1.5 s; still airborne after that means she is falling out of the world
            // (07:20 again), and then the snap is needed, so the hold ends there.
            uint64_t herState = PlayerStateOf(p);
            bool airborne = herState == kStateJump || herState == kStateFall;
            if (!airborne) airborneSince_ = 0; else if (!airborneSince_) airborneSince_ = tn;
            if (airborne && tn - airborneSince_ < 1500) jumpGraceUntil_ = tn + 500;   // + a moment after landing
            bool broken = have && cp && tn >= jumpGraceUntil_ && CloneSpotBroken(*cp, tgt);
            const bool tied = airborne || doorBusy || mv.on || clonePaired_.load() || herState == kStateDoor || FindTraversalFollow(herState) ||
                              partnerState_.load() == tstate::Rope || partnerState_.load() == tstate::ClimbUp;   // nor put beside a partner who hangs in the air: she fell (23:26:57)
            const bool glide = cloneSmooth_ && have && cp && !broken && !tied && tn >= jumpGraceUntil_ && !plotScripted_ && plotAp_ == 0 && !bagHolds_ &&
                               GetTickCount64() - cloneMoveAt_ < 700 && WorldSpotUsable(tgt, &*cp) && !NearOrigin(tgt);
            glideUntil_ = glide ? tn + 250 : 0;
            std::optional<TrackSpot> shown;
            if (cloneSmooth_) { std::lock_guard lk(cloneMu_); shown = track_.At(FrameMs()); }
            if (glide && shown) {
                const Vec3 err{shown->pos.x - cp->x, shown->pos.y - cp->y, shown->pos.z - cp->z};
                const float flat = std::hypot(err.x, err.z);
                glideWorst_ = std::max(glideWorst_, flat); glideSum_ += flat; ++glideCount_;
                const bool quiet = !tmov && shown->speed < 0.05f && tn - lastCmdMoveAt_ > 500 && tn - cloneFixAt_ > 1000 && herState == kStateMove;
                glideWay_ = probe_.Update(tn, flat, quiet);
                if (probe_.News()) {
                    Log("glide: writing her place %s: gap left after her update %.0f %%, before it %.0f %%, with her saved frame %.0f %%", probe_.Failed() ? "did not hold in any way" : PlaceWayName(probe_.Chosen()),
                        100 * probe_.Left(PlaceProbe::After), 100 * probe_.Left(PlaceProbe::Before), 100 * probe_.Left(PlaceProbe::Saved));
                    if (probe_.Failed() && !placeWatched_) { placeWatched_ = true; placeWatchAt_ = p + offPos_; }
                }
                bool unseen = false;
                if (const uintptr_t p0 = PlayerProcess(0)) if (const auto me = PlaceOf(p0)) unseen = OutOfView(*me, aimYaw_.load(), *cp) && OutOfView(*me, aimYaw_.load(), tgt);
                if (const Snap why = snapRule_.Check(tn, err, unseen, !tmov && shown->speed < 0.05f); why != Snap::None) {
                    cloneFixAt_ = tn; sprint_.Moved();
                    const bool ok = engineTeleport(p, tgt, tyaw);
                    Log("glide: %s, %.1f m off (height %.1f), her state %016llx: teleported: %s", SnapName(why), flat, err.y, static_cast<unsigned long long>(herState), ok ? "sent" : "FAILED");
                }
            } else { snapRule_.Reset(); glideWay_ = PlaceProbe::None; }
            if (tn - glideLogAt_ > 5000) {
                if (glideCount_ && (glideWorst_ > 0.1f || glidePushed_.load() > 0.1f))
                    Log("glide: 5 s: %.2f m off on average, %.2f m at most; moved her %.2f m in %u frames, %.0f %% of it held", glideSum_ / glideCount_, glideWorst_, glidePushed_.load(), glideFrames_.load(), glideKept_.load() / std::max(0.01f, glideAsked_.load()) * 100.f);
                glideLogAt_ = tn; glideSum_ = glideWorst_ = 0; glideCount_ = 0; glidePushed_ = glideKept_ = glideAsked_ = 0; glideFrames_ = 0;
            }
            // She was put beside our own player when she was made: now straight to where the partner really is, once.
            if (arriving_ && have && cp && !tied && !plotScripted_ && !bagHolds_ && tn - cloneMoveAt_ < 700 && WorldSpotUsable(tgt, &*cp) && !NearOrigin(tgt)) {
                arriving_ = false;
                if (const float d = Distance(*cp, tgt); d > 0.8f) {
                    cloneFixAt_ = tn; sprint_.Moved(); snapRule_.Reset();
                    const bool ok = engineTeleport(p, tgt, tyaw);
                    Log("clonedrive: she starts to follow, put where the partner is (%.1f m away): %s", d, ok ? "sent" : "FAILED");
                }
            }
            if (have && cp && tn >= jumpGraceUntil_ && WorldSpotUsable(tgt, &*cp) && !NearOrigin(tgt) && tn > cloneFixAt_ && tn - cloneFixAt_ > (broken ? 250u : 2000u)) {
                float d = Distance(*cp, tgt);
                if (broken) { cloneFixAt_ = tn; bool ok = engineTeleport(p, tgt, tyaw); Log("clonedrive: broken spot (%.0f m off, at %.1f %.1f %.1f, target y %.1f), snapped at once: %s", d, cp->x, cp->y, cp->z, tgt.y, ok ? "sent" : "FAILED"); }
                else if (!glide) {
                bool still = cloneStillSince_ && tn - cloneStillSince_ > 1000;
                // In the air, on a ledge or at a door her own animation is taking her there: a jump up to 4 m off is normal.
                if (d > (mv.rope || herState == tstate::ClimbUp ? 60.f : tied ? 8.f : 4.f) || (still && !tied && d > 1.5f)) {
                    cloneFixAt_ = tn; sprint_.Moved();
                    bool ok = engineTeleport(p, tgt, tyaw);
                    Log("clonedrive: drift %.1f m%s (her y %.1f, target y %.1f), snapped to the other player's spot: %s", d, still ? " (standing)" : "", cp->y, tgt.y, ok ? "sent" : "FAILED");
                }
                }
            }
        }
        ULONGLONG t = GetTickCount64();
        // "engine world" is her stick as the engine took it, read at the top of this tick, i.e. before this tick's
        // stick was written. The first tick of a walk therefore always read 0, which looked like a lost stick
        // (10-20 review: 179 of 179 walk starts; real drops inside a walk 5-18 %). Log once it has been on 100 ms.
        // Diagnostic only: sample actual displacement and raw-copy progress, excluding snap intervals.
        static ULONGLONG sampleAt = 0, sampleFix = 0;
        static uintptr_t samplePlayer = 0;
        static Vec3 samplePos{};
        static uint32_t sampleCopies = 0;
        if (t - sampleAt >= 1000) {
            auto pos = PlaceOf(p);
            uint32_t copies = CloneRawHits();
            bool valid = pos && sampleAt && samplePlayer == p && t - sampleAt <= 2500 && sampleFix == cloneFixAt_;
            float speed = valid ? std::hypot(pos->x - samplePos.x, pos->z - samplePos.z) * 1000.f / static_cast<float>(t - sampleAt) : -1.f;
            Log("P2.5 motion: remote %.2f %.2f requested %.2f %.2f raw %.2f %.2f engine %.2f %.2f speed %.2f copies %u worldOverride %d active:%s", cloneMoveX_.load(), cloneMoveZ_.load(), mx, mz, sx, sy, wx ? *wx : 0.f, wz ? *wz : 0.f, speed, copies - sampleCopies, cloneWorldStick_ ? 1 : 0, ActiveUpdateCounts().c_str());
            sampleAt = t; sampleFix = cloneFixAt_; samplePlayer = pos ? p : 0; if (pos) samplePos = *pos; sampleCopies = copies;
        }
        bool stickOn = sx != 0 || sy != 0;
        if (!stickOn) stickOnAt_ = 0; else if (!stickOnAt_) stickOnAt_ = t;
        if (stickOn && t - stickOnAt_ >= 100 && t - lastCloneLog_ > 500) {
            lastCloneLog_ = t;
            Log("clonedrive: want %.2f %.2f, theta %.2f, stick %.2f %.2f, engine world %.2f %.2f (stick on %llu ms), slot copies %u, game in front %d", mx, mz, cloneTheta_, sx, sy, wx ? *wx : 0.f, wz ? *wz : 0.f, t - stickOnAt_, CloneRawHits(), GameWindowFocused() ? 1 : 0);
        }
    }, true);
}

// P2.10: only world-stick locomotion, no raw pad, facing, combat or position correction.
void GameBridge::TickDinaMotion() {
    if (cloneDriveQueued_.exchange(true)) return;
    RunOnGameFiber([this] {
        cloneDriveQueued_ = false;
        if (!cloneDrive_) return;
        uintptr_t p = PlayerProcess(1);
        if (!dinaMotion_.load() || !p || cloneApart_.load() || helping_.load() || !clonePackages_.Ready()) {
            SetCloneWorldStick(false, 0, 0); SetCloneRawStick(false, 0, 0); return;
        }
        float x = cloneMoveX_.load(), z = cloneMoveZ_.load();
        if (GetTickCount64() - cloneMoveAt_.load() > 500 || !std::isfinite(x) || !std::isfinite(z)) x = z = 0;
        float len = std::hypot(x, z);
        if (!std::isfinite(len)) x = z = 0;
        else if (len > 1.f) { x /= len; z /= len; }
        uintptr_t slot = JoypadSlot(3);
        float sx = 0, sy = 0;
        if (x*x + z*z > 0.0025f) StickForWorld(x, z, cloneTheta_, sx, sy);
        bool raw = slot && RawCopyHookInstall(BuildRva(0x158F710));
        SetCloneRawRightStick(0, 0); SetCloneRawButtons(0);
        SetCloneRawStick(raw, sx, sy);
        if (raw) {
            auto src = Read<uint8_t>(slot + 0x14C);
            uint8_t zero = 0;
            if (src && *src != 0) SafeWrite(slot + 0x14C, &zero, 1);
        }
        SetCloneWorldStick(true, x, z);
        static ULONGLONG last = 0;
        auto now = GetTickCount64();
        if (now - last >= 1000) {
            last = now;
            auto pos = Read<Vec3>(p + offPos_);
            static uint32_t prevCopies = 0;
            uint32_t copies = CloneRawHits();
            auto wx = Read<float>(p + 19632 + 0xD0), wz = Read<float>(p + 19632 + 0xD8);
            Log("P2.11 motion: world %.2f %.2f raw %.2f %.2f hook %d slot %d copies %u engine %.2f %.2f pos %.2f %.2f %.2f active:%s", x, z, sx, sy, int(raw), int(slot != 0), copies - prevCopies, wx ? *wx : 0.f, wz ? *wz : 0.f,
                pos ? pos->x : 0.f, pos ? pos->y : 0.f, pos ? pos->z : 0.f, ActiveUpdateCounts().c_str());
            prevCopies = copies;
        }
    }, true);
}

void GameBridge::TickPadMirror() {
    if (!padMirror_ || padMirrorQueued_.exchange(true)) return;
    RunOnGameFiber([this] {
        padMirrorQueued_ = false;
        uintptr_t a = JoypadSlot(2), b = JoypadSlot(3);
        if (!a || !b) return;
        static uint8_t buf[0x2570];
        SIZE_T n = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), buf, sizeof(buf), &n) && n == sizeof(buf))
            WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(b), buf, sizeof(buf), &n);
    }, true);
}

void GameBridge::QueuePlayerTable() {
    RunOnGameFiber([] {
        uintptr_t tab = BuildRva(0x411A510);
        std::string out;
        for (int i = 0; i < 4; ++i) {
            auto p = Read<uintptr_t>(tab + 16ull * i);
            auto id = Read<uint32_t>(tab + 16ull * i + 8);
            uintptr_t proc = p && *p ? *p : 0;   // the entry is a handle node: process at node+8
            auto pr = proc ? Read<uintptr_t>(proc + 8) : std::nullopt;
            char b[160];
            snprintf(b, sizeof(b), " [%d] node %p id %u proc %p", i, reinterpret_cast<void*>(proc), id ? *id : 0, reinterpret_cast<void*>(pr ? *pr : 0));
            out += b;
        }
        Log("players:%s", out.c_str());
    }, true);
}

void GameBridge::QueueSpawnPlayer(unsigned index, const std::string& art, bool testDinaInit, std::optional<CloneSlot> expected) {
    const auto ticket = clonePackages_.Ticket();
    const auto packages = testDinaInit && expected ? clonePkgs_ : std::vector<std::string>{};
    spawnPending_ = true;
    RunInScriptContext([this, index, art, testDinaInit, expected, ticket, packages] {
        struct Done { std::atomic<bool>& f; ~Done() { f = false; } } done{spawnPending_};
        if (expected && (!FreshPeerPosition(GetTickCount64(), peerPositionAt_) || deferSetup_ || index != 1 || !expected->readable || expected->Live() ||
                         ReadCloneSlot() != *expected || !PlayerProcess(0) || cloneApart_)) {
            Log("clone: spawn cancelled on fiber, slot or section changed");
            return;
        }
        if (expected && testDinaInit &&
            (ticket != clonePackages_.Ticket() || !ActorPackagesReady(packages))) {
            clonePackages_.Complete(ticket, false);
            Log("clone: Dina preload changed on game fiber, spawn cancelled");
            return;
        }
        static uint8_t info[0x2080 + 64];
        int ci = SafeBuildSpawnInfo(info);
        if (ci < 0) { Log("spawnplayer: spawn info failed (%d, fault 0x%08lX)", ci, g_faultCode); return; }
        if (testDinaInit) {
            const auto spawn = BuildRva(0xDC1440);
            const auto base = MainModule().base;
            if (index != 1 || art != "dina-player" || spawn != base + 0xDC4860 || PlayerProcess(1) || (!expected && PlayerSlotHeld(1)) || !SpawnInitHookInstall(base + 0xDC1D20)) {
                Log("P2.8: init override refused (build, prologue or slot)"); return;
            }
        }
        alignas(16) uint8_t out[32] = {};
        if (!UserIdHookInstall(BuildRva(0x133EC60))) { Log("spawnplayer: no SetUserId hook, not spawning (it would assert)"); return; }
        CamPickHookInstall(BuildRva(0xC5A3B0));
        LevelListenerHooksInstall(BuildRva(0x1A4D870), BuildRva(0x1A4E210));
        if (!CamAssistHookInstall(BuildRva(0x8215E0))) { Log("spawnplayer: no camera-assist hook, not spawning (input would crash it)"); return; }
        if (!CloneGuarded()) Log("spawnplayer: no command group guard, she will only move (no weapon buttons)");
        SetUserIdFix(Fnv1a("player-" + std::to_string(index + 1)));
        Log("P2.3: entering engine spawn index %u art %s checkpoint char %d", index, art.c_str(), ci);
        SetDinaSpawnOverride(testDinaInit);
        int ok = SafeSpawnPlayer(BuildRva(0xDC1440), out, index, art.c_str(), info);
        SetDinaSpawnOverride(false);
        SetUserIdFix(0);
        uint64_t h0, h1; std::memcpy(&h0, out, 8); std::memcpy(&h1, out + 8, 8);
        Log("spawnplayer: index %u art '%s' (char %d) -> %s, out %016llx %016llx", index, art.c_str(), ci, ok ? "returned" : "FAULT", static_cast<unsigned long long>(h0), static_cast<unsigned long long>(h1));
        QueuePlayerTable();
    });
}

void GameBridge::QueueSpawnInfoReport() {
    RunInScriptContext([this] {
        if (!PlayerProcess(0)) { Log("P2.6 spawninfo: no local player"); return; }
        uint8_t raw[0x2080] = {};
        int ci = -1;
        int ok = SafeInspectSpawnInfo(raw, &ci);
        Log("P2.6 spawninfo: checkpoint char %d read %d", ci, ok);
        if (ok != 1) return;
        // Report the header and stable tail separately; inventory occupies +64..+0x707.
        for (unsigned off = 0; off < sizeof(raw); off += 64) {
            if (off >= 64 && off < 0x740) continue;
            char hex[129] = {};
            const char* digits = "0123456789abcdef";
            for (unsigned j = 0; j < 64; ++j) {
                hex[2*j] = digits[raw[off+j] >> 4];
                hex[2*j+1] = digits[raw[off+j] & 15];
            }
            Log("P2.6 spawninfo +%04x %s", off, hex);
        }
        Log("P2.6 spawninfo: end");
    });
}

void GameBridge::QueueCharacterInfo(unsigned index) {
    RunInScriptContext([this, index] {
        uintptr_t p = PlayerProcess(index);
        if (!p) { Log("P2.6 characterinfo: player %u absent", index); return; }
        auto sk = Read<uint32_t>(p + 0x1A8);
        auto look = Read<uint64_t>(p + 384);
        auto base = Read<uint64_t>(p + 21032);
        const char* kind = "unknown";
        if (sk && look && *sk == 0xaa644c88u && (*look == 0xc7b0f9ad15cf8832ull || *look == 0x712c65c6c3e102bfull)) kind = "Ellie reference";
        if (sk && look && *sk == 0x5810a940u && *look == 0x57e7ad8e62d36813ull) kind = "Dina reference";
        Log("P2.6 characterinfo: player %u %s skeleton %08x look %016llx base %016llx", index, kind,
            sk ? *sk : 0u, static_cast<unsigned long long>(look ? *look : 0), static_cast<unsigned long long>(base ? *base : 0));
        QueueCloneBody(index);
    });
}

void GameBridge::QueueLookState() {
    RunOnGameFiber([this] {
        uintptr_t pl = follow(player_);
        if (!pl) return;
        auto u64 = [&](uint32_t o) { auto v = Read<uint64_t>(pl + o); return v ? static_cast<unsigned long long>(*v) : 0ull; };
        auto u8 = [&](uint32_t o) { auto v = Read<uint8_t>(pl + o); return v ? *v : 0; };
        Log("lookstate: current %016llx base %016llx pending %016llx keep %d locked %d", u64(384), u64(21032), u64(21040), u8(21048), u8(21049));
    }, true);
}

void GameBridge::CancelLookSwap() {
    if (lookJob_) lookJob_->active = false;
    lookJob_.reset();
}

void GameBridge::PollLookSwap() {
    auto job = lookJob_;
    if (!job) return;
    if (!job->active || deferSetup_) { CancelLookSwap(); return; }
    if (job->resetQueued || job->queued.exchange(true)) return;
    RunInScriptContext([this, job] {
        struct Done { std::atomic<bool>& flag; ~Done() { flag = false; } } done{job->queued};
        if (!job->active) return;
        const auto now = GetTickCount64();
        auto& guard = job->guard;
        const auto slot = ReadCloneSlot(0);
        if (deferSetup_ || !slot.Live() || !guard.Matches(slot.node, slot.id, taskChangeAt_) ||
            slot.process != follow(player_)) {
            Log("look: cancelled on player or task change");
            job->active = false;
            return;
        }
        if (now < guard.next) return;
        auto pending = Read<uint64_t>(slot.process + 21040);
        auto current = Read<uint64_t>(slot.process + 384);
        auto locked = Read<uint8_t>(slot.process + 21049);
        const bool applied = !guard.accepted || job->look != "dina-player" ||
            (current && *current == 0x57e7ad8e62d36813ull);
        const bool ready = pending && !*pending && current && *current && locked && !*locked &&
            applied && !InCinematic() && ActorPackagesReady(job->packages);
        if (!job->active) return;
        using Step = LookGuard::Step;
        switch (guard.Poll(now, ready, current.value_or(0))) {
        case Step::Wait: return;
        case Step::Cancel:
            Log("look: cancelled timeout or changed appearance, current %016llx pending %016llx",
                (unsigned long long)current.value_or(0), (unsigned long long)pending.value_or(0));
            job->active = false;
            return;
        case Step::Request: {
            uint64_t argv[8] = {Fnv1a(job->look)}, ret[4] = {};
            if (SafeNative(BuildRva(0xCA1880), 1, argv, ret) && ret[0]) {
                guard.Accepted(now);
                Log("look: player-request-set-look-id '%s' accepted", job->look.c_str());
            }
            return;
        }
        case Step::Show: {
            uint64_t argv[8] = {Fnv1a("player"), 1}, ret[4] = {};
            const bool ok = SafeNative(BuildRva(0xD54D00), 2, argv, ret);
            if (!ok) job->active = false;
            Log("look: verified %016llx, show meshes %s", (unsigned long long)guard.applied, ok ? "sent" : "failed");
            return;
        }
        case Step::Reset:
            if (!engineTeleport_ || !offRot_) { job->active = false; return; }
            job->resetQueued = true;
            break;
        }
        RunOnGameFiber([this, job, slot, epoch = guard.task, look = guard.applied, now] {
            if (!job->active.exchange(false) || GetTickCount64() - now >= 1000 ||
                deferSetup_ || taskChangeAt_ != epoch || InCinematic() ||
                ReadCloneSlot(0) != slot || follow(player_) != slot.process) return;
            auto pos = Read<Vec3>(slot.process + offPos_);
            auto q = Read<Quat>(slot.process + offRot_);
            if (Read<uint64_t>(slot.process + 384) != look ||
                Read<uint64_t>(slot.process + 21040) != 0 ||
                Read<uint8_t>(slot.process + 21049) != 0 ||
                !pos || !SpotSane(*pos) || !q || !std::isfinite(YawFromQuat(*q))) return;
            pos->y += 0.1f;
            Log("look: reset teleport to own spot %s",
                engineTeleport(slot.process, *pos, YawFromQuat(*q)) ? "sent" : "FAILED");
        }, true);
    });
}

// Companion off (design 2026-10-14): the partner plays a real player with the companion's
// look, so the story companion NPC is hidden on this PC. Her AI stays on so story scripts
// that wait for or talk to her keep working. Every call re-applies (processes relocate):
//   set-all-meshes-visible <npc> #f        rva 0xD54D00
//   npc-disable-character-collider <npc>   rva 0x631C70 (player walks through her)
//   player-ignore-object-collision <npc>   rva 0xC9CC10
// On: meshes visible, collider on (rva 0x632E20), player ignore cleared.
void GameBridge::QueueCompanionHidden(bool hidden, bool keepAi) {
    RunOnGameFiber([this, hidden, keepAi] {
        uintptr_t b = findBuddyOnFiber();
        if (!b) { Log("companion: no buddy"); return; }
        std::string name = ProcessName(b);
        if (name.empty() || name == "?") return;
        RunInScriptContext([name, hidden] {
            uint64_t ret[4] = {};
            uint64_t vis[8] = {Fnv1a(name), hidden ? 0ull : 1ull};
            SafeNative(BuildRva(0xD54D00), 2, vis, ret);
            uint64_t one[8] = {Fnv1a(name)};
            SafeNative(BuildRva(hidden ? 0x631C70 : 0x632E20), 1, one, ret);
            uint64_t ign[8] = {hidden ? Fnv1a(name) : 0ull};
            SafeNative(BuildRva(0xC9CC10), 1, ign, ret);
        });
        QueueShowCompanion(!hidden, 1.2f, companionLogged_ && companionHidden_ == hidden);
        if (!companionLogged_ || companionHidden_ != hidden) {
            // Passive while hidden: her AI kept fighting on the partner's PC and started
            // combat there (2026-10-15 18:43). AI off (npc-set-script-mode), perception off
            // (npc-disable-perception 0x632260 / enable 0x633300), unseen by enemies
            // (set-object-invisible-to-ai 0x423490, set-invisible-to-npcs 0x421FF0),
            // weapon holstered (npc-holster-weapon 0x63A8E0).
            // keepAi (clone mode on the host): the story still drives her (scripts wait for her to
            // arrive or to finish a move), so only her looks and her part in fights go away.
            SetNpcAi(name, !hidden || keepAi);
            RunInScriptContext([name, hidden] {
                uint64_t ret[4] = {};
                uint64_t one[8] = {Fnv1a(name)};
                SafeNative(BuildRva(hidden ? 0x632260 : 0x633300), 1, one, ret);
                uint64_t inv[8] = {Fnv1a(name), hidden ? 1ull : 0ull};
                SafeNative(BuildRva(0x423490), 2, inv, ret);
                SafeNative(BuildRva(0x421FF0), 2, inv, ret);
                uint64_t hol[8] = {Fnv1a(name), 0, 0};   // takes at least 3 args
                if (hidden) SafeNative(BuildRva(0x63A8E0), 3, hol, ret);
            });
            Log("companion: '%s' %s", name.c_str(), hidden ? "hidden and passive (AI off, no perception, invisible to AI, no collision)" : "shown (AI on)");
        }
        companionLogged_ = true;
        companionHidden_ = hidden;
    }, true);
}

// character-get-vox-name (native rva 0x626CF0) returns Character+2128 (char*), the name the
// dialogue system uses for that character's lines. Read-only report for player and buddy.
// c-spawn-npc-with-look (native rva 0x626710): <spawner> <name-or-0> <look>. Same checks as
// c-spawn-npc (valid spawner, not already spawned unless a multispawner), then spawns with
// the given look. For the remote partner's body on this PC (e.g. host's Ellie on the
// partner's screen). Heavy call: runs in the task-update phase like c-spawn-npc.
namespace {
// Spawner world locator (rva 0x1BBE450): copies the spawner's local locator (spawner+0: pos
// vec4, quat at +0x10) and applies its parent (spawner+144 parent spawner, or +136 owning
// Level). c-spawn-npc-with-look (rva 0x626710) spawns there.
using SpawnerLocatorFn = void (*)(uintptr_t spawner, float* out);
bool SafeSpawnerLocator(uintptr_t spawner, float* out) {
    __try { reinterpret_cast<SpawnerLocatorFn>(BuildRva(0x1BBE450))(spawner, out); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

// Spawn at a chosen spot: `body` spawns made at the spawner's own far-off spot came out dead
// (2026-10-15). Moves the spawner's local position so its world position lands on `at`
// (assumes the parent transform has no rotation; logged if the result misses).
bool GameBridge::MoveSpawnerTo(const std::string& spawner, const Vec3& at) {
    uint64_t argv[8] = {Fnv1a(spawner)};
    uint64_t ret[4] = {};
    if (!SafeNative(BuildRva(0xD45850), 1, argv, ret) || !ret[0]) { Log("spawnat: no spawner '%s'", spawner.c_str()); return false; }
    uintptr_t sp = ret[0];
    alignas(32) float world[8] = {};
    auto local = Read<Vec3>(sp);
    if (!local || !SafeSpawnerLocator(sp, world)) { Log("spawnat: '%s' locator unreadable", spawner.c_str()); return false; }
    float nl[3] = {at.x - (world[0] - local->x), at.y - (world[1] - local->y), at.z - (world[2] - local->z)};
    SafeWrite(sp, nl, sizeof(nl));
    alignas(32) float check[8] = {};
    SafeSpawnerLocator(sp, check);
    float miss = Distance(Vec3{check[0], check[1], check[2]}, at);
    Log("spawnat: '%s' world %.2f %.2f %.2f -> %.2f %.2f %.2f (miss %.2f m)", spawner.c_str(), world[0], world[1], world[2], check[0], check[1], check[2], miss);
    return miss < 0.5f;
}

void GameBridge::QueueSpawnWithLook(const std::string& spawner, const std::string& look, bool nearPlayer) {
    RunInScriptContext([this, spawner, look, nearPlayer] {
        if (nearPlayer) {   // 2 m to the player's right, on the player's height
            uintptr_t pl = follow(player_);
            auto me = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
            auto q = pl ? Read<Quat>(pl + offRot_) : std::nullopt;
            float yaw = q ? YawFromQuat(*q) : 0.f;
            if (me) MoveSpawnerTo(spawner, {me->x + std::cos(yaw) * 2.f, me->y, me->z - std::sin(yaw) * 2.f});
        }
        uint64_t argv[8] = {Fnv1a(spawner), 0, Fnv1a(look)};
        uint64_t ret[4] = {};
        bool ok = SafeNative(BuildRva(0x626710), 3, argv, ret);
        Log("spawnlook: '%s' with look '%s' ok=%d ret=%llx", spawner.c_str(), look.c_str(), ok, static_cast<unsigned long long>(ret[0]));
    });
}

// Remote partner's body (verified 2026-10-15): a plain Watchtower NPC spawner wearing the
// partner's player look walks on move-to (the theater Ellie's boss archetype never did).
// Spawns it, then makes it friendly (set-object-faction <npc> 7, rva 0x422FB0, Dina's
// faction) and hands it to DrivePuppet, which turns its AI off on takeover and walks or
// teleports it to the remote player's position.
void GameBridge::QueueRemoteBody(const std::string& spawner, const std::string& look) {
    QueueSpawnWithLook(spawner, look, true);   // at the player: spawned at its own far-off spot it died
    RunInScriptContext([spawner] {
        uint64_t argv[8] = {Fnv1a(spawner), 7};
        uint64_t ret[4] = {};
        SafeNative(BuildRva(0x422FB0), 2, argv, ret);
    });
    SetPuppetSpawner(spawner);
    remoteBodySpawner_ = spawner;
    puppetAiOff_ = false;   // force a fresh takeover (AI off) on the next DrivePuppet tick
    Log("body: '%s' wearing '%s' is now the remote body", spawner.c_str(), look.c_str());
}

// Clone mode replaces the NPC stand-in: an earlier remote body (a militia NPC wearing the other
// player's look) stayed in the world as a second Ellie on PC B (13:57). Hide it and keep it out
// of everything (no collider, no perception, unseen by AI); its AI stays off from the takeover.
void GameBridge::DropRemoteBody(const std::string& spawner) {
    std::string name = spawner.empty() ? remoteBodySpawner_ : spawner;
    if (name.empty()) return;
    remoteBodySpawner_.clear();
    RunInScriptContext([name] {
        uint64_t ret[4] = {};
        uint64_t vis[8] = {Fnv1a(name), 0};
        SafeNative(BuildRva(0xD54D00), 2, vis, ret);           // visible off
        uint64_t one[8] = {Fnv1a(name)};
        SafeNative(BuildRva(0x631C70), 1, one, ret);           // collider off
        SafeNative(BuildRva(0x632260), 1, one, ret);           // perception off
        uint64_t inv[8] = {Fnv1a(name), 1};
        SafeNative(BuildRva(0x423490), 2, inv, ret);           // invisible to AI
    });
    Log("body: '%s' (NPC stand-in) hidden, clone mode drives the other player now", name.c_str());
}

// Pick a spawner for the remote body: a plain human enemy (militia and the like walk on
// move orders; the theater boss Ellie and Buddy-class spawners did not, and Buddy + player
// look crashed), not spawned yet, no birth error (+128 bit 3), nearest to the player.
// Spawner +0x30 = name, +0x78 = archetype name (strings read as in DumpSpawners).
std::string GameBridge::PickBodySpawner() {
    static const char* kWant[] = {"militia", "wlf", "scar", "seraphite", "rattler", "soldier", "human"};
    static const char* kSkip[] = {"infected", "runner", "clicker", "stalker", "shambler", "bloater", "dog", "boss",
                                  "buddy", "ellie", "dina", "jesse", "tommy", "abby", "lev", "yara", "joel", "owen",
                                  "manny", "mel", "camera", "dummy", "vox-", "horse"};
    static const char* kSkipName[] = {"buddy", "ellie", "dina", "jesse", "tommy", "abby", "-lev-", "yara", "joel",
                                      "owen", "manny", "-mel-", "camera", "dummy", "vox-", "horse", "clicker",
                                      "runner", "stalker", "shambler-den", "bloater", "dog"};
    uintptr_t pl = follow(player_);
    auto me = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
    std::string best;
    float bestD = 1e9f;
    for (auto& [sid, level] : readLevels()) {
        auto tab = Read<uintptr_t>(level + 256);
        if (!tab || !*tab) continue;
        auto arr = Read<uintptr_t>(*tab + 8);
        auto cnt = Read<int32_t>(*tab + 16);
        if (!arr || !*arr || !cnt || *cnt <= 0 || *cnt > 20000) continue;
        for (int32_t i = 0; i < *cnt; ++i) {
            auto sp = Read<uintptr_t>(*arr + 8ull * i);
            if (!sp || !*sp) continue;
            auto np = Read<uintptr_t>(*sp + 0x30);
            std::string name = np && *np ? TextAt(*np) : std::string();
            if (name.rfind("npc-", 0) != 0 || badBodySpawners_.count(name)) continue;
            // Match the archetype (+0x78, e.g. militia-female-08-gasmask, =infected-shambler=),
            // not every string: the level name in "npc-wat-infected-tunnels-militia-4" hid every
            // human spawner in the infected tunnels (2026-10-17), so PC B got no host body.
            auto ap = Read<uintptr_t>(*sp + 0x78);
            std::string arch = Lower(ap && *ap ? TextAt(*ap) : std::string());
            if (arch.empty()) arch = Lower(StringsIn(*sp, 0x180));
            bool want = false, skip = false;
            for (auto w : kWant) if (arch.find(w) != std::string::npos) want = true;
            for (auto k : kSkip) if (arch.find(k) != std::string::npos) skip = true;
            for (auto k : kSkipName) if (Lower(name).find(k) != std::string::npos) skip = true;
            if (!want || skip) continue;
            if (auto f = Read<uint8_t>(*sp + 128); !f || (*f & 8)) continue;
            if (auto hid = Read<uint32_t>(*sp + 104); hid && *hid) continue;   // spawned before
            alignas(32) float w[8] = {};
            float d = me && SafeSpawnerLocator(*sp, w) ? Distance(Vec3{w[0], w[1], w[2]}, *me) : 1e8f;
            if (d < bestD) { bestD = d; best = name; }
        }
    }
    // Fallback: a companion spawner (cdina-..., archetype "dina"): always a live, friendly buddy.
    // The infected tunnels have only corpse militia (every one spawned dead, PC B 2026-10-18).
    bool fallback = false;
    if (best.empty()) {
        for (auto& [sid, level] : readLevels()) {
            auto tab = Read<uintptr_t>(level + 256);
            if (!tab || !*tab) continue;
            auto arr = Read<uintptr_t>(*tab + 8);
            auto cnt = Read<int32_t>(*tab + 16);
            if (!arr || !*arr || !cnt || *cnt <= 0 || *cnt > 20000) continue;
            for (int32_t i = 0; i < *cnt; ++i) {
                auto sp = Read<uintptr_t>(*arr + 8ull * i);
                if (!sp || !*sp) continue;
                auto np = Read<uintptr_t>(*sp + 0x30);
                std::string name = np && *np ? TextAt(*np) : std::string();
                if (name.size() < 3 || name[0] != 'c' || name.rfind("cc-", 0) == 0 || badBodySpawners_.count(name)) continue;
                auto ap = Read<uintptr_t>(*sp + 0x78);
                std::string arch = Lower(ap && *ap ? TextAt(*ap) : std::string());
                static const char* kBuddies[] = {"dina", "jesse", "tommy", "lev", "yara", "joel", "manny", "owen", "mel"};
                bool buddy = false;
                for (auto b : kBuddies) if (arch == b) buddy = true;
                if (!buddy || name.find(arch) != 1) continue;   // c<archetype>-...
                if (auto hid = Read<uint32_t>(*sp + 104); hid && *hid) continue;   // spawned (the story one)
                alignas(32) float w[8] = {};
                float d = me && SafeSpawnerLocator(*sp, w) ? Distance(Vec3{w[0], w[1], w[2]}, *me) : 1e8f;
                if (d < bestD) { bestD = d; best = name; fallback = true; }
            }
        }
    }
    Log("autobody: picked '%s' (%.0f m away%s)", best.c_str(), best.empty() ? 0.f : bestD, fallback ? ", companion spawner" : "");
    return best;
}

// A spawned NPC's process name is its spawner name, and the dialog speaker lookup
// (sub_141B05470) resolves it: "speakermap dina npc-wat-bank-militia-8" made Dina's lines
// play from that body (log 2026-10-15 18:08).
void GameBridge::MapHostSpeech(const std::string& bodySpawner) {
    for (const auto& who : hostSpeakers_) {
        SetSpeakerMap(Fnv1a(who), Fnv1a(bodySpawner));
        Log("autobody: '%s' dialogue now plays from '%s'", who.c_str(), bodySpawner.c_str());
    }
}

void GameBridge::RunPickBody() { RunInScriptContext([this] { PickBodySpawner(); }); }

// Keep a live remote body: if the current one is missing or dead, spawn a new one beside
// the player wearing `look`. Spawners that gave a dead or missing body are not used again.
void GameBridge::QueueAutoBody(const std::string& look) {
    if (autoBodyBusy_) return;
    autoBodyBusy_ = true;
    RunInScriptContext([this, look] {
        autoBodyBusy_ = false;
        auto aliveNpc = [this](const std::string& sp) {
            uint64_t argv[8] = {Fnv1a(sp)};
            uint64_t ret[4] = {};
            return spawnedProcessOnFiber(sp) && SafeNative(BuildRva(0x62D110), 1, argv, ret) && (ret[0] & 0xFF);
        };
        // After a mod reload: take back the body the last instance spawned (named in
        // body.txt) instead of spawning another one; the old ones piled up (2026-10-15).
        if (puppetSpawner_.empty() && !bodyFileChecked_ && !bodyFile_.empty()) {
            bodyFileChecked_ = true;
            std::string prev;
            if (FILE* f = _wfopen(bodyFile_.c_str(), L"rb")) {
                char buf[256] = {};
                size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                fclose(f);
                prev = Trim(std::string(buf, n));
            }
            if (!prev.empty() && aliveNpc(prev)) {
                Log("autobody: reusing '%s' from the last session", prev.c_str());
                SetPuppetSpawner(prev);
                MapHostSpeech(prev);
                puppetAiOff_ = false;
                return;
            }
        }
        if (!puppetSpawner_.empty()) {
            uint64_t argv[8] = {Fnv1a(puppetSpawner_)};
            uint64_t ret[4] = {};
            bool alive = spawnedProcessOnFiber(puppetSpawner_) && SafeNative(BuildRva(0x62D110), 1, argv, ret) && (ret[0] & 0xFF);
            if (alive) return;
            if (GetTickCount64() - autoBodyAt_ < 5000) return;   // a fresh spawn may not report alive yet
            Log("autobody: '%s' is gone or dead, picking another", puppetSpawner_.c_str());
            badBodySpawners_.insert(puppetSpawner_);
            SetPuppetSpawner("");
        }
        // After a reload or a long wait, try again from scratch: a checkpoint load despawns the body,
        // and the old try count left PC B with no body at all (2026-10-18 07:03).
        if (autoBodyTries_ > 8 && GetTickCount64() - autoBodyAt_ > 30000) { autoBodyTries_ = 0; Log("autobody: retrying"); }
        if (++autoBodyTries_ > 8) { if (autoBodyTries_ == 9) Log("autobody: giving up after 8 spawns"); return; }
        std::string sp = PickBodySpawner();
        if (sp.empty()) return;
        autoBodyAt_ = GetTickCount64();
        QueueRemoteBody(sp, look);
        MapHostSpeech(sp);
        if (!bodyFile_.empty())
            if (FILE* f = _wfopen(bodyFile_.c_str(), L"wb")) { fwrite(sp.data(), 1, sp.size(), f); fclose(f); }
    });
}

// ---- M6 enemy sync (2026-10-15) -------------------------------------------------
// Natives (rva): get-object-health 0x40F7A0 and set-object-health 0x4230A0 (float as raw
// bits), npc-alive? 0x62D110, npc-kill 0x63D260. Verified live on a spawned militia NPC:
// 100 -> set 40 -> read 40; npc-kill made it dead (its spawner handle then goes empty).
namespace {
float NativeFloat(uint32_t rva, uint64_t sid) {
    uint64_t argv[8] = {sid};
    uint64_t ret[4] = {};
    if (!SafeNative(BuildRva(rva), 1, argv, ret)) return -1.f;
    float f; uint32_t bits = static_cast<uint32_t>(ret[0]); std::memcpy(&f, &bits, 4);
    return f;
}
// 0x40FB50 in the old exe is not in the table of this one, so it was never read; by its name it is.
float NativeMaxHealth(uint64_t sid) {
    static const uintptr_t fn = NativeByName("get-object-max-health");
    uint64_t argv[8] = {sid}, ret[4] = {};
    if (!SafeNative(fn, 1, argv, ret)) return -1.f;
    float f; const uint32_t bits = static_cast<uint32_t>(ret[0]); std::memcpy(&f, &bits, 4);
    return f;
}
bool NativeAlive(uint64_t sid) {
    uint64_t argv[8] = {sid};
    uint64_t ret[4] = {};
    return SafeNative(BuildRva(0x62D110), 1, argv, ret) && (ret[0] & 0xFF);
}
void NativeSetHealth(uint64_t sid, float h) {
    uint32_t bits; std::memcpy(&bits, &h, 4);
    uint64_t argv[8] = {sid, bits};
    uint64_t ret[4] = {};
    SafeNative(BuildRva(0x4230A0), 2, argv, ret);
}
bool NativeInCombat(uint64_t sid) {   // npc-in-combat? (rva 0x63AC80)
    uint64_t argv[8] = {sid};
    uint64_t ret[4] = {};
    return SafeNative(BuildRva(0x63AC80), 1, argv, ret) && (ret[0] & 0xFF);
}
// npc-make-aware-of <npc> <target> <level> (rva 0x63DDD0). Level 3 put a militia NPC in
// combat with demeanor 2 (npc-get-awareness then read 3); a 4th arg faulted (2026-10-15).
void NativeMakeAware(uint64_t sid, uint64_t target) {
    uint64_t argv[8] = {sid, target, 3};
    uint64_t ret[4] = {};
    SafeNative(BuildRva(0x63DDD0), 3, argv, ret);
}
void NativeDie(uint64_t sid) {
    static const uintptr_t die = NativeByName("npc-die");
    uint64_t argv[8] = {sid}, ret[4] = {};
    if (die) SafeNative(die, 1, argv, ret);
}
void NativeKill(uint64_t sid) {
    uint64_t argv[8] = {sid};
    uint64_t ret[4] = {};
    SafeNative(BuildRva(0x63D260), 1, argv, ret);
}
} // namespace

// c-spawn-npc <spawner> (rva 0x626240): fails by itself if the spawner already has a
// live NPC ("not a multispawner and object already spawned"). Retried at most every 10 s.
namespace {
void NativeSpawnNpc(uint64_t sid) {
    uint64_t argv[8] = {sid, 0, 0};
    uint64_t ret[4] = {};
    SafeNative(BuildRva(0x626240), 3, argv, ret);
}
} // namespace

constexpr unsigned long long kFireGuardMs = 1500;

bool GameBridge::FireGuardHp(uint64_t sid, float* hp) {
    std::lock_guard lk(fireGuardMu_);
    auto g = fireGuard_.find(sid);
    if (g == fireGuard_.end()) return false;
    if (GetTickCount64() - g->second.first > kFireGuardMs) { fireGuard_.erase(g); return false; }
    *hp = g->second.second;
    return true;
}

void GameBridge::SetFireGuardHp(uint64_t sid, float hp) {
    std::lock_guard lk(fireGuardMu_);
    auto g = fireGuard_.find(sid);
    if (g != fireGuard_.end()) g->second.second = hp;
}

// npc-fire-at-object <npc> <target> <a> <b> <c> (rva 0x634350) queues a shot at the target
// whatever way she faces (seen live 2026-10-17: Dina's tracer went to the player, no damage
// to the player). npc-fire-weapon <npc> <n> <flag> (rva 0x6346A0) fires where her gun points
// (live: muzzle flash, dust at her feet with the pistol lowered).
// What the partner's weapon does, on the stand-in: the natives below were tried by hand on 1.6 (2026-12-13) and do
// what they say: npc-request-firearm draws a gun, npc-request-melee-weapon the melee weapon, npc-reload-weapon reloads.
void GameBridge::MirrorNpcCombat(const std::string& npc, uint8_t slot, const CombatWire& w) {
    const NpcCombatActions a = npcCombat_[slot].Update(w);
    auto call = [&npc](const char* native, const char* what) {
        RunInScriptContext([npc, native, what] {
            uint64_t argv[8] = {Fnv1a(npc)};
            uint64_t ret[4] = {};
            const uintptr_t fn = NativeByName(native);
            const int ran = fn ? SafeNative(fn, 1, argv, ret) : 0;
            Log("puppet: partner %s -> %s on '%s' (%s)", what, native, npc.c_str(), !fn ? "native not found" : ran ? "ran" : "FAULTED");
        });
    };
    if (a.drawFirearm) call("npc-request-firearm", "holds a firearm");
    if (a.drawMelee) call("npc-request-melee-weapon", "holds a melee weapon");
    if (a.reload) call("npc-reload-weapon", "reloads");
    if (a.swing) Log("puppet: partner swings a melee weapon (not mirrored yet)");
}

void GameBridge::MirrorShots(const std::string& npc, uint64_t target, int n) {
    RunInScriptContext([this, npc, target, n] {
        uint64_t ret[4] = {};
        bool atTarget = target && NativeAlive(target);
        if (atTarget) {
            guardHp(target, NativeFloat(0x40F7A0, target));
            uint64_t argv[8] = {Fnv1a(npc), target, 1, 1, 0, 0};
            SafeNative(BuildRva(0x634350), 6, argv, ret);
        } else {
            uint64_t argv[8] = {Fnv1a(npc), 1, 0};
            SafeNative(BuildRva(0x6346A0), 3, argv, ret);
        }
        ULONGLONG t = GetTickCount64();
        if (t - lastShotLog_ > 1000) {
            lastShotLog_ = t;
            Log("shots: '%s' fires %d shot(s) %s %016llx", npc.c_str(), n, atTarget ? "at" : "ahead, target", static_cast<unsigned long long>(target));
        }
    });
}

void GameBridge::QueueEnemySnapshot(bool partner, Session::DamageOrigin origin) {
    if (partner && !origin) return;
    if (enemySnapBusy_.exchange(true)) return;
    RunInScriptContext([this, partner, origin, ticket = enemyScene_.Now(), epoch = hostEnemyEpoch_.Last()] {
        if (!enemyScene_.Usable(ticket, GetTickCount64())) { enemySnapBusy_ = false; return; }
        if (enemies_.Enter(ticket.scene)) { deaths_.Clear(); deathProcs_.clear(); std::lock_guard lk(fireGuardMu_); dying_.clear(); }
        // Undo damage a mirrored shot did here; the shooter's PC reports its own hit.
        std::vector<std::pair<uint64_t, float>> guarded;
        {
            std::lock_guard lk(fireGuardMu_);
            for (auto it = fireGuard_.begin(); it != fireGuard_.end();) {
                if (GetTickCount64() - it->second.first > kFireGuardMs) it = fireGuard_.erase(it);
                else { guarded.push_back({it->first, it->second.second}); ++it; }
            }
        }
        for (auto& [gsid, ghp] : guarded) {
            if (!NativeAlive(gsid)) continue;
            float h = NativeFloat(0x40F7A0, gsid);
            if (h < ghp - 0.5f) { NativeSetHealth(gsid, ghp); Log("shots: mirrored shot hit %016llx, health %.1f -> %.1f restored", static_cast<unsigned long long>(gsid), h, ghp); }
        }
        std::vector<EnemyState> out;
        const uintptr_t mine = PlayerProcess(0), theirs = PlayerProcess(1);
        const auto me = mine ? Read<Vec3>(mine + offPos_) : std::nullopt;
        const auto they = theirs ? Read<Vec3>(theirs + offPos_) : std::nullopt;
        if (!me) { enemySnapBusy_ = false; return; }   // loading: nobody to measure from, and an enemy missed now would count as dead
        std::map<uintptr_t, uint64_t> procs;
        std::map<uint64_t, uintptr_t> before;
        { std::lock_guard lk(fireGuardMu_); for (const auto& [p, sid] : enemyProcs_) before[sid] = p; }
        for (auto& [lsid, level] : readLevels()) {
            auto tab = Read<uintptr_t>(level + 256);
            if (!tab || !*tab) continue;
            auto arr = Read<uintptr_t>(*tab + 8);
            auto cnt = Read<int32_t>(*tab + 16);
            if (!arr || !*arr || !cnt || *cnt <= 0 || *cnt > 20000) continue;
            for (int32_t i = 0; i < *cnt; ++i) {
                auto sp = Read<uintptr_t>(*arr + 8ull * i);
                if (!sp || !*sp) continue;
                auto np = Read<uintptr_t>(*sp + 0x30);
                std::string name = np && *np ? TextAt(*np) : std::string();
                if (name.rfind("npc-", 0) != 0 || name == puppetSpawner_) continue;
                uint64_t sid = Fnv1a(name);
                auto hid = Read<uint32_t>(*sp + 104);
                bool spawned = hid && *hid;
                auto known = enemies_.alive.find(sid);
                if (!spawned && known == enemies_.alive.end()) continue;   // never spawned
                bool alive = spawned && NativeAlive(sid);
                EnemyState e{sid, 0.f, kEnemyDead};
                if (alive) {
                    enemies_.SawAlive(sid);
                    e.flags = NativeInCombat(sid) ? kEnemyCombat : 0;
                    e.health = NativeFloat(0x40F7A0, sid);
                    if (const uintptr_t p = enemyProcess(sid)) {
                        procs[p] = sid;
                        const auto at = Read<Vec3>(p + offPos_);
                        const auto q = Read<Quat>(p + offRot_);
                        if (at && q && EnemyPlace::Finite(*at)) {
                            enemies_.SawAlive(sid, *at);
                            e.pos = *at; e.yaw = YawFromQuat(*q); e.flags |= kEnemyPlaced;
                            if (they && enemies_.place.PartnerOwns(sid, Distance(*at, *me), Distance(*at, *they))) e.flags |= kEnemyPartnerOwns;
                        }
                    }
                } else if (known == enemies_.alive.end()) continue;          // spawned dead/corpse, never seen alive
                else if (partner) continue;                                  // ApplyEnemyStates tells the host
                else {
                    if (known->second && !enemies_.orderedDead.count(sid) && before.count(sid)) WatchBody(sid, before[sid], "killed here");
                    known->second = false;
                    if (!enemies_.orderedDead.count(sid) && !enemies_.Died(sid, *me)) continue;   // its area was unloaded, it did not die
                    if (const auto at = enemies_.lastSeen.find(sid); at != enemies_.lastSeen.end()) { e.pos = at->second; e.flags |= kEnemyPlaced; }
                }
                out.push_back(e);
            }
        }
        { std::lock_guard lk(fireGuardMu_); enemyProcs_ = std::move(procs); if (!partner) ownDealt_.clear(); }
        if (partner) {
            if (enemies_.hostKnown.empty()) { enemySnapBusy_ = false; return; }   // wait for the host's list
            int n = 0;
            for (const auto& e : out)
                if (!(e.flags & kEnemyDead) && !enemies_.hostKnown.count(e.sid) && enemies_.spawnReported.insert(e.sid).second) {
                    damageOut_.Push(origin, {e.sid, 0.f, kReportSpawned, epoch}, ticket.scene);
                    ++n;
                }
            if (n) Log("enemies: %d enemies alive here that the host never listed, reported", n);
        } else {
            std::lock_guard lk(enemyMu_);
            enemyOut_ = std::move(out);
            enemyOutTicket_ = ticket;
        }
        enemySnapBusy_ = false;
    });
}

std::vector<EnemyState> GameBridge::TakeEnemyOut(uint32_t& epoch) {
    std::lock_guard lk(enemyMu_);
    auto out = std::exchange(enemyOut_, {});
    epoch = enemyOutTicket_.epoch;
    if (!enemyScene_.Usable(enemyOutTicket_, GetTickCount64())) out.clear();
    return out;
}

void GameBridge::NewEnemyScene(const char* why, bool settle) {
    enemyScene_.NewScene(GetTickCount64(), settle);
    Log("enemies: new scene %u (%s), earlier hits and lists no longer count", enemyScene_.Now().scene, why);
}

void GameBridge::ApplyEnemyStates(const std::vector<EnemyState>& v, uint32_t epoch, Session::DamageOrigin origin) {
    if (!origin) return;
    switch (hostEnemyEpoch_.Accept(epoch)) {
    case HostEnemyEpoch::Take::Stale: return;
    case HostEnemyEpoch::Take::Changed: NewEnemyScene("the host's changed", false); break;
    case HostEnemyEpoch::Take::Same: break;
    }
    RunInScriptContext([this, v, epoch, origin, ticket = enemyScene_.Now()] {
        if (!enemyScene_.Usable(ticket, GetTickCount64())) return;
        if (enemies_.Enter(ticket.scene)) { deaths_.Clear(); deathProcs_.clear(); std::lock_guard lk(fireGuardMu_); dying_.clear(); }
        int set = 0, killed = 0, reported = 0;
        const uintptr_t mine = PlayerProcess(0);
        const auto me = mine ? Read<Vec3>(mine + offPos_) : std::nullopt;
        if (!me) return;
        const uint64_t now = GetTickCount64();
        std::vector<EnemyState> places;
        for (const auto& e : v) {
            if (!std::isfinite(e.health)) continue;
            enemies_.hostKnown.insert(e.sid);
            bool alive = NativeAlive(e.sid);
            if (e.flags & kEnemyDead) enemies_.HostSaysDead(e.sid, now); else enemies_.HostSaysAlive(e.sid, now);
            // Alive on the host and not here: it died here and the host has to hear of it, or it never spawned here.
            if (!alive && !(e.flags & kEnemyDead)) {
                const bool hostNear = !(e.flags & kEnemyPlaced) || Distance(e.pos, *me) <= EnemyTables::kUnloadM;
                switch (enemies_.OnMissing(e.sid, now, *me, hostNear)) {
                case EnemyTables::Missing::ReportKill:
                {
                    EnemyDamage d{e.sid, 0.f, kReportKilled, epoch};
                    if (const auto at = enemies_.lastSeen.find(e.sid); at != enemies_.lastSeen.end()) { d.pos = at->second; d.flags |= kReportPlaced; }
                    damageOut_.Push(origin, d, ticket.scene);
                    Log("enemies: %016llx died here, telling the host", static_cast<unsigned long long>(e.sid));
                    if (!enemies_.killedHere.count(e.sid) && !deathProcs_.count(e.sid)) {
                        uintptr_t proc = 0;
                        { std::lock_guard lk(fireGuardMu_); for (const auto& [p, sid] : enemyProcs_) if (sid == e.sid) proc = p; }
                        WatchBody(e.sid, proc, "killed here");
                    }
                }
                    break;
                case EnemyTables::Missing::Spawn:
                    NativeSpawnNpc(e.sid);
                    Log("enemies: %016llx is alive on the host but not here, spawned it", static_cast<unsigned long long>(e.sid));
                    break;
                case EnemyTables::Missing::Wait: break;
                }
                continue;
            }
            if (e.flags & kEnemyDead) {
                if (alive && enemies_.killedHere.insert(e.sid).second) { startDeath(e.sid, (e.flags & kEnemyPlaced) ? std::optional<Vec3>(e.pos) : std::nullopt); ++killed; }
                continue;
            }
            if (!alive) continue;
            enemies_.SawAlive(e.sid);
            if (const uintptr_t p = enemyProcess(e.sid)) {
                { std::lock_guard lk(fireGuardMu_); enemyProcs_[p] = e.sid; }
                const auto at = Read<Vec3>(p + offPos_);
                const auto q = Read<Quat>(p + offRot_);
                if (at && q && EnemyPlace::Finite(*at)) {
                    enemies_.SawAlive(e.sid, *at);
                    if (e.flags & kEnemyPartnerOwns) places.push_back({e.sid, 0.f, kEnemyPlaced, *at, YawFromQuat(*q)});
                    else bringEnemy(e.sid, e, *me);
                }
            }
            // Alerts both ways: the host saw combat -> this enemy hunts the host's body here;
            // it is in combat only here -> it spotted the partner, tell the host.
            bool combatHere = NativeInCombat(e.sid);
            bool hostCombat = (e.flags & kEnemyCombat) != 0;
            // Once per real alert (AlertLatch). In clone mode the host's body here is the clone,
            // process user id 'player-2'; otherwise the NPC stand-in.
            auto act = enemies_.alerts.Update(e.sid, combatHere, hostCombat);
            if (act != AlertLatch::Act::None) {
                if (act == AlertLatch::Act::HuntHostBody) {
                    std::string body = cloneDrive_ ? std::string("player-2") : (puppetSpawner_.empty() ? std::string("player") : puppetSpawner_);
                    NativeMakeAware(e.sid, Fnv1a(body));
                    Log("enemies: %016llx alerted by the host, now hunting '%s'", static_cast<unsigned long long>(e.sid), body.c_str());
                } else {
                    damageOut_.Push(origin, {e.sid, 0.f, kReportAlert, epoch}, ticket.scene);
                    Log("enemies: %016llx spotted us, alert sent to the host", static_cast<unsigned long long>(e.sid));
                }
            }
            float h = NativeFloat(0x40F7A0, e.sid);
            float guardHp;
            const bool mirrored = FireGuardHp(e.sid, &guardHp);
            const auto step = enemies_.OnHostHealth(e.sid, h, e.health, mirrored, now, takeOwnDealt(e.sid));
            if (mirrored && step.act == EnemyTables::Health::Report) NativeSetHealth(e.sid, enemies_.BaseHp(e.sid));
            if (step.act == EnemyTables::Health::SetHere) { NativeSetHealth(e.sid, step.value); ++set; }
            else if (step.act == EnemyTables::Health::Report) { damageOut_.Push(origin, {e.sid, step.value, 0, epoch}, ticket.scene); ++reported; }
        }
        if (!places.empty()) { std::lock_guard lk(enemyMu_); placesOut_ = std::move(places); placesEpoch_ = epoch; }
        if (set || killed || reported) Log("enemies: %zu states, %d health set, %d killed, %d hits reported", v.size(), set, killed, reported);
    });
}

void GameBridge::ApplyEnemyDamage(const EnemyDamage& d) {
    const EnemyTicket ticket = enemyScene_.Now();
    if (!EnemyReportUsable(d, ticket.epoch)) {
        Log("enemies: ignored a report on %016llx (%.1f, flags %u) from epoch %u, now %u", static_cast<unsigned long long>(d.sid), d.amount, d.flags, d.epoch, ticket.epoch);
        return;
    }
    RunInScriptContext([this, d, ticket] {
        if (!enemyScene_.Usable(ticket, GetTickCount64())) {
            Log("enemies: dropped a queued report on %016llx, the scene or the peers changed", static_cast<unsigned long long>(d.sid));
            return;
        }
        if (enemies_.Enter(ticket.scene)) { deaths_.Clear(); deathProcs_.clear(); std::lock_guard lk(fireGuardMu_); dying_.clear(); }
        if (d.flags & kReportSpawned) {
            // Alive on the partner, missing here: spawn it so the host owns it from now on.
            // Never respawn one the host has seen alive (it died or was removed here).
            if (!NativeAlive(d.sid) && enemies_.MaySpawnForPartner(d.sid, GetTickCount64())) {
                NativeSpawnNpc(d.sid);
                Log("enemies: %016llx exists on the partner's PC, spawned it here", static_cast<unsigned long long>(d.sid));
            }
            return;
        }
        if (d.flags & kReportKilled) {
            const bool alive = NativeAlive(d.sid);
            enemies_.PartnerKilled(d.sid);
            if (alive) startDeath(d.sid, (d.flags & kReportPlaced) ? std::optional<Vec3>(d.pos) : std::nullopt);
            Log("enemies: the partner killed %016llx%s", static_cast<unsigned long long>(d.sid), alive ? ", killed here too" : ", it was not alive here");
            return;
        }
        if (!NativeAlive(d.sid)) return;
        if (d.flags & kReportAlert) {
            // The partner's stand-in here is the buddy (their character's companion).
            // Clone mode: the partner's body here is the clone ('player-2'); the companion is hidden
            // and invisible to AI, so an enemy told to hunt her never entered combat and the partner
            // kept re-reporting (HANDOFF item 6).
            uintptr_t buddy = cloneDrive_ ? 0 : findBuddyOnFiber();
            std::string who = cloneDrive_ ? std::string("player-2") : (buddy ? ProcessName(buddy) : std::string());
            if (!who.empty() && who != "?" && !NativeInCombat(d.sid)) {
                NativeMakeAware(d.sid, Fnv1a(who));
                Log("enemies: partner was spotted by %016llx, now hunting '%s'", static_cast<unsigned long long>(d.sid), who.c_str());
            }
            if (d.amount <= 0.f) return;
        }
        float h = NativeFloat(0x40F7A0, d.sid);
        float guardHp;
        bool guarded = FireGuardHp(d.sid, &guardHp);
        if (guarded) h = guardHp;   // ignore what the buddy's mirrored shot did here
        float n = h - d.amount;
        if (guarded) SetFireGuardHp(d.sid, n);
        if (n <= 0.f) { enemies_.PartnerKilled(d.sid); startDeath(d.sid); } else NativeSetHealth(d.sid, n);
        Log("enemies: partner hit %016llx for %.1f (%.1f -> %.1f%s)", static_cast<unsigned long long>(d.sid), d.amount, h, n, n <= 0.f ? ", killed" : "");
    });
}

// It died on the other PC: here too, and its body stays (core/enemydeath.h). The body is looked at 4 s later, for the log.
void GameBridge::startDeath(uint64_t sid, std::optional<Vec3> at) {
    const uint64_t now = GetTickCount64();
    const uintptr_t p = enemyProcess(sid), mine = PlayerProcess(0);
    const auto here = p ? Read<Vec3>(p + offPos_) : std::nullopt;
    const auto me = mine ? Read<Vec3>(mine + offPos_) : std::nullopt;
    unsigned wait = 0;
    // Where it died there, so that both see the same body in the same place. Not onto our own player, nor out of reach.
    if (at && here && me && EnemyPlace::Finite(*at) && EnemyPlace::Finite(*here) && !deaths_.Open(sid) && !MeleeBusy(sid)) {
        const float off = Distance(*here, *at);
        if (off > 0.8f && Distance(*at, *me) > 0.9f && Distance(*at, *me) < enemies_.place.reachM) {
            const auto q = Read<Quat>(p + offRot_);
            const bool ok = PlaceEnemy(sid, *at, q ? YawFromQuat(*q) : 0.f);
            if (ok) wait = 120;
            Log("enemies: %016llx died %.1f m from our copy, the copy goes there first: %s", static_cast<unsigned long long>(sid), off, ok ? "sent" : "FAILED");
        }
    }
    { std::lock_guard lk(fireGuardMu_); dying_.insert(sid); }
    deaths_.Ask(sid, now, wait);
    WatchBody(sid, p, "killed by the partner");
    stepDeaths();
}
// The body is looked at 4 s after the death, for the log: ours are the control for the partner's.
void GameBridge::WatchBody(uint64_t sid, uintptr_t proc, const char* whose) {
    Body b; b.proc = proc; b.id = proc ? Read<uint32_t>(proc + 0x94).value_or(0) : 0; b.at = GetTickCount64() + 4000; b.whose = whose;
    if (proc) b.pos = Read<Vec3>(proc + offPos_).value_or(Vec3{});
    deathProcs_[sid] = b;
}
void GameBridge::stepDeaths() {   // script context
    const uint64_t now = GetTickCount64();
    deaths_.Each([&](uint64_t sid) {
        switch (deaths_.Step(sid, now, NativeAlive(sid), MeleeBusy(sid))) {
        case EnemyDeaths::Do::Die: NativeDie(sid); break;
        case EnemyDeaths::Do::Kill: NativeKill(sid); Log("enemies: %016llx did not die by npc-die, npc-kill used", static_cast<unsigned long long>(sid)); break;
        case EnemyDeaths::Do::Done: Log("enemies: %016llx is dead here too", static_cast<unsigned long long>(sid)); break;
        case EnemyDeaths::Do::None: break;
        }
        if (!deaths_.Open(sid)) { std::lock_guard lk(fireGuardMu_); dying_.erase(sid); }
    });
    for (auto it = deathProcs_.begin(); it != deathProcs_.end();) {
        auto& b = it->second;
        if (deaths_.Open(it->first)) b.at = now + 4000;
        if (now < b.at) { ++it; continue; }
        const bool same = b.proc && b.id && Read<uint32_t>(b.proc + 0x94).value_or(0) == b.id;
        const auto pos = same ? Read<Vec3>(b.proc + offPos_) : std::nullopt;
        Log("body: 4 s after %016llx was %s: %s, spawner %s; it was at %.1f %.1f %.1f, now %.1f %.1f %.1f", static_cast<unsigned long long>(it->first), b.whose,
            !b.proc ? "object not known" : same ? "its object is still there" : "its object is gone", enemyProcess(it->first) ? "still names one" : "names none",
            b.pos.x, b.pos.y, b.pos.z, pos ? pos->x : 0, pos ? pos->y : 0, pos ? pos->z : 0);
        it = deathProcs_.erase(it);
    }
}

bool GameBridge::PlaceEnemy(uint64_t sid, const Vec3& at, float yaw) {
    const uintptr_t p = enemyProcess(sid);
    if (!p || !f_.puppet || !EnemyPlace::Finite(at) || !std::isfinite(yaw)) return false;
    alignas(16) float locator[8] = {at.x, at.y, at.z, 1.f, 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f)};
    return CallNpcTeleport(p, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
}

uintptr_t GameBridge::enemyProcess(uint64_t sid) {
    uint64_t argv[8] = {sid}, ret[4] = {};
    if (!SafeNative(BuildRva(0xD45850), 1, argv, ret) || !ret[0]) return 0;
    const auto node = Read<uintptr_t>(ret[0] + 96);
    const auto hid = Read<uint32_t>(ret[0] + 104);
    if (!node || !*node || !hid || !*hid) return 0;
    const auto p = Read<uintptr_t>(*node + 8);
    if (!p || !*p) return 0;
    const auto id = Read<uint32_t>(*p + 148);
    return id && *id == *hid ? *p : 0;
}

// Bring our copy of an enemy to where the PC that owns it has it (core/enemyplace.h), with the game's own Npc::Teleport.
void GameBridge::bringEnemy(uint64_t sid, const EnemyState& e, const Vec3& me) {
    if (MeleeBusy(sid) || deaths_.Open(sid)) return;   // in somebody's hands, or about to fall where it stands
    if (!enemyPlaces_ || !f_.puppet || !(e.flags & kEnemyPlaced) || !std::isfinite(e.yaw)) return;
    const uintptr_t p = enemyProcess(sid);
    const auto here = p ? Read<Vec3>(p + offPos_) : std::nullopt;
    const uintptr_t theirs = PlayerProcess(1);
    const auto they = theirs ? Read<Vec3>(theirs + offPos_) : std::nullopt;
    if (!here || !enemies_.place.Bring(sid, GetTickCount64(), *here, e.pos, me, they && Distance(*they, e.pos) < 3.5f)) return;
    alignas(16) float locator[8] = {e.pos.x, e.pos.y, e.pos.z, 1.f, 0.f, std::sin(e.yaw * 0.5f), 0.f, std::cos(e.yaw * 0.5f)};
    const bool ok = CallNpcTeleport(p, npcTeleportSlot_, fnBindingDefault_, fnBoundFrameCtor_, locator);
    Log("enemyplace: %016llx stood %.1f m from the other PC's, %s (%.1f %.1f %.1f)", static_cast<unsigned long long>(sid), Distance(*here, e.pos),
        ok ? "brought over" : "FAILED", e.pos.x, e.pos.y, e.pos.z);
}

void GameBridge::ApplyPartnerPlaces(const std::vector<EnemyState>& v, uint32_t epoch) {
    if (epoch != enemyScene_.Now().epoch) return;
    RunInScriptContext([this, v, ticket = enemyScene_.Now()] {
        if (!enemyScene_.Usable(ticket, GetTickCount64())) return;
        if (enemies_.Enter(ticket.scene)) { deaths_.Clear(); deathProcs_.clear(); std::lock_guard lk(fireGuardMu_); dying_.clear(); }
        const uintptr_t mine = PlayerProcess(0);
        const auto me = mine ? Read<Vec3>(mine + offPos_) : std::nullopt;
        if (!me) return;
        for (const auto& e : v)
            if (enemies_.place.PartnerOwns(e.sid) && !enemies_.orderedDead.count(e.sid) && NativeAlive(e.sid)) bringEnemy(e.sid, e, *me);
    });
}

std::vector<EnemyState> GameBridge::TakePlacesOut(uint32_t& epoch) {
    std::lock_guard lk(enemyMu_);
    epoch = placesEpoch_;
    return std::exchange(placesOut_, {});
}

void GameBridge::guardHp(uint64_t sid, float hp) {
    const auto now = GetTickCount64();
    std::lock_guard lk(fireGuardMu_);
    auto g = fireGuard_.find(sid);
    // Keep the older guard while it lasts: its health is from before both hits.
    if (g == fireGuard_.end() || now - g->second.first > kFireGuardMs) fireGuard_[sid] = {now, hp};
    else g->second.first = now;
}

float GameBridge::takeOwnDealt(uint64_t sid) {
    std::lock_guard lk(fireGuardMu_);
    auto o = ownDealt_.find(sid);
    if (o == ownDealt_.end()) return 0.f;
    const float v = o->second;
    ownDealt_.erase(o);
    return v;
}

// The clone's blow or bullet reaches our copy of the enemy, so it flinches, bleeds and turns here too; then its health is
// put back, because the shooter's own PC sends what the hit really took. It gets all its health for the blow, so that the
// copy never kills one the real hit left standing. Our own hits are measured, so none is lost beside a copied one.
uint64_t GameBridge::OnEnemyAttack(uint64_t info, uint64_t target, const char* name, bool clone, bool posted, uint32_t kind, AttackPassFn pass) {
    uint64_t sid = 0;
    { std::lock_guard lk(fireGuardMu_); auto p = enemyProcs_.find(target); if (p != enemyProcs_.end()) sid = p->second; }
    const bool npc = std::strncmp(name, "npc-", 4) == 0;
    if (!npc || !sid) {
        if (!npc) return clone ? 0 : pass(info, target);
        sid = Fnv1a(name);
    }
    const float before = NativeFloat(0x40F7A0, sid);
    if (!(before > 0.f)) return pass(info, target);   // a body, or not readable: nothing to keep
    const bool say = !posted && hitLogs_.fetch_add(1) < 400;
    if (clone && !posted && kind == kAttackMelee) { cloneHitSid_ = sid; cloneHitAt_ = GetTickCount64(); ++cloneHits_; }
    if (!clone) {
        const uint64_t r = pass(info, target);
        if (posted) return r;
        const float after = NativeFloat(0x40F7A0, sid), took = before - (after > 0.f ? after : 0.f);
        if (took > 0.f) {
            std::lock_guard lk(fireGuardMu_);
            ownDealt_[sid] += took;
            if (auto g = fireGuard_.find(sid); g != fireGuard_.end()) g->second.second -= took;
        }
        if (say) Log("enemyhit: ours on '%s', kind %u, health %.1f -> %.1f", name, kind, before, after);
        return r;
    }
    if (posted || (kind != kAttackBullet && kind != kAttackMelee)) {   // fire and bursts work on it for a while
        guardHp(sid, before);
        const uint64_t r = pass(info, target);
        if (say) Log("enemyhit: copied on '%s', kind %u, health %.1f kept", name, kind, before);
        return r;
    }
    {   // Already dead on the shooter's PC: this very blow ends it here too, the way the game does it.
        bool dying; { std::lock_guard lk(fireGuardMu_); dying = dying_.count(sid) != 0; }
        if (dying) {
            NativeSetHealth(sid, 1.f);
            const uint64_t r = pass(info, target);
            if (say) Log("enemyhit: copied on '%s', kind %u, it is dead on the other PC: %s", name, kind, NativeFloat(0x40F7A0, sid) > 0.f ? "still up" : "falls by this blow");
            return r;
        }
    }
    // A finisher the game chose for her by itself: the partner did none, so on their PC this enemy lives (2026-12-25 15:19:05).
    if (kind == kAttackMelee) if (const uintptr_t her = PlayerProcess(1)) {
        const uint64_t doing = MeleeActionOf(her);
        if (meleehits::Ends(doing) && doing != partnerBlows_[0] && doing != partnerBlows_[1] && doing != partnerBlows_[2]) {
            if (say) Log("enemyhit: on '%s' left out, the finisher %016llx is the game's own idea, not the partner's", name, (unsigned long long)doing);
            return 0;
        }
    }
    const float full = NativeMaxHealth(sid);
    const bool raised = std::isfinite(full) && full > before + 0.5f;
    if (raised) NativeSetHealth(sid, full);
    const uint64_t r = pass(info, target);
    const float after = NativeFloat(0x40F7A0, sid), base = raised ? full : before;
    if (after > 0.f && std::fabs(after - before) > 0.01f) NativeSetHealth(sid, before);
    if (after > base - 0.5f) guardHp(sid, before);   // nothing taken yet: it may still come
    if (say) Log("enemyhit: copied on '%s', kind %u, health %.1f, the copy left %.1f of %.1f%s", name, kind, before, after, base, after > 0.f ? ", put back" : ", DEAD");
    return r;
}

void GameBridge::OnCloneBurn(uint64_t player, uint64_t event, uint64_t info, CloneBurnPassFn pass) {
    static const uint64_t sid = Fnv1a("player-2");
    const float full = NativeMaxHealth(sid);
    if (!(full > 1.f)) return;   // not readable: better not burnt than dead
    NativeSetHealth(sid, full);
    pass(player, event, info);
    NativeSetHealth(sid, full);
}

// npcstate: why one body walks and another doesn't. Logs faction (get-object-faction,
// rva 0x40F700), script mode (0x6382C0), current behavior (0x635FE0), demeanor (0x636130),
// position. A faction >= 0 is set first (set-object-faction, rva 0x422FB0).
void GameBridge::QueueNpcState(const std::string& name, int faction) {
    RunInScriptContext([this, name, faction] {
        uint64_t ret[4] = {};
        if (faction >= 0) {
            uint64_t a[8] = {Fnv1a(name), static_cast<uint64_t>(faction)};
            SafeNative(BuildRva(0x422FB0), 2, a, ret);
        }
        uint64_t r[5][4] = {};
        const uint32_t rvas[5] = {0x40F700, 0x6382C0, 0x635FE0, 0x636130, 0x62D110};   // last: npc-alive?
        for (int i = 0; i < 5; ++i) {
            uint64_t a[8] = {Fnv1a(name)};
            SafeNative(BuildRva(rvas[i]), 1, a, r[i]);
        }
        uintptr_t p = spawnedProcessOnFiber(name);
        auto pos = p ? Read<Vec3>(p + offPos_) : std::nullopt;
        Log("npcstate: %s faction %lld, script mode %lld, behavior %llx, demeanor %lld, alive %lld, process %p pos %.2f %.2f %.2f%s",
            name.c_str(), static_cast<long long>(r[0][0]), static_cast<long long>(r[1][0]),
            static_cast<unsigned long long>(r[2][0]), static_cast<long long>(r[3][0]), static_cast<long long>(r[4][0] & 0xFF), reinterpret_cast<void*>(p),
            pos ? pos->x : 0.f, pos ? pos->y : 0.f, pos ? pos->z : 0.f, faction >= 0 ? " (faction set)" : "");
    });
}

// Process trees (ProcessMgr = EngineComponents[19]): root at mgr+416, top-level trees at
// mgr+440.. (+448 is the default tree spawned NPCs go into; +728/+824/+832 are others).
// GetParentProcess = sub_14133D550. ProcessMgr::RequestChangeParentNextFrame(mgr, pid,
// tree) at rva 0x1447EB0 moves a process to another tree on the next frame (the tree
// must not be a plain process).
// treeof: report which top-level tree a spawner's NPC (or the buddy) sits under.
// reparent: request a move of that NPC under the tree at mgr+<off> (default 448).
// The theater-level NPC Ellie stays frozen in Watchtower; most likely her tree (her
// spawner's level) isn't updated there. 2026-10-14, not run yet.
void GameBridge::QueueTreeOf(const std::string& spawner, int moveToOff) {
    RunOnGameFiber([this, spawner, moveToOff] {
        auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
        if (!mgr || !*mgr) return;
        uintptr_t p = spawner.empty() || spawner == "buddy" ? findBuddyOnFiber() : spawnedProcessOnFiber(spawner);
        if (!p) { Log("treeof: no process for '%s'", spawner.c_str()); return; }
        using ParentFn = uintptr_t (*)(uintptr_t);
        auto parentOf = reinterpret_cast<ParentFn>(BuildRva(0x133D550));
        std::string chain;
        uintptr_t cur = p, top = 0;
        for (int i = 0; i < 16 && cur; ++i) {
            uintptr_t par = parentOf(cur);
            int which = -1;
            for (int off = 416; off <= 840; off += 8) { auto t = Read<uintptr_t>(*mgr + off); if (t && *t && *t == par) { which = off; break; } }
            char b[48]; snprintf(b, sizeof(b), " -> %llx%s", static_cast<unsigned long long>(par), which >= 0 ? (std::string("[mgr+") + std::to_string(which) + "]").c_str() : "");
            chain += b;
            if (which == 416) break;
            if (which >= 0) top = par;
            cur = par;
        }
        auto pid = Read<uint32_t>(p + 0x94);
        Log("treeof %s (pid %u):%s", spawner.empty() ? "buddy" : spawner.c_str(), pid ? *pid : 0, chain.c_str());
        if (moveToOff > 0 && pid) {
            auto tree = Read<uintptr_t>(*mgr + moveToOff);
            if (!tree || !*tree) { Log("reparent: no tree at mgr+%d", moveToOff); return; }
            using ReqFn = void (*)(uintptr_t, uint32_t, uintptr_t);
            reinterpret_cast<ReqFn>(BuildRva(0x1447EB0))(*mgr, *pid, *tree);
            Log("reparent: requested pid %u -> tree mgr+%d (%llx)", *pid, moveToOff, static_cast<unsigned long long>(*tree));
        }
    }, true);
}

// Re-home a spawned NPC to another loaded Level. The spawn function ends with
// process->vtable[+280](level) (spawner+0x88 = owning Level, or a level named by the
// spawner property 0x474CA443B8FFDEF7). That setter (Npc: sub_141AF7190 ->
// sub_14133B990) unregisters the process from its old Level (Process+168) and registers
// it as a dependent of the new one. NPCs owned by aef-script stay frozen in Watchtower
// while a Watchtower-spawned Dina walks, so moving NPC Ellie to wat-const should wake
// her. Static RE 2026-10-15; not run yet.
void GameBridge::QueueRehome(const std::string& spawner, const std::string& levelName) {
    RunOnGameFiber([this, spawner, levelName] {
        uintptr_t p = spawnedProcessOnFiber(spawner);
        if (!p) { Log("rehome: no process for '%s'", spawner.c_str()); return; }
        uintptr_t level = 0;
        for (auto& [sid, lv] : readLevels()) {
            char name[96] = {};
            auto np = Read<uintptr_t>(lv + 0x48);
            for (int i = 0; np && *np && i < 95; ++i) { auto c = Read<char>(*np + i); if (!c || !*c) break; name[i] = *c; }
            if (levelName == name) { level = lv; break; }
        }
        if (!level) { Log("rehome: level '%s' not loaded", levelName.c_str()); return; }
        auto oldLevel = Read<uintptr_t>(p + 168);
        auto vt = Read<uintptr_t>(p);
        auto fn = vt ? Read<uintptr_t>(*vt + 280) : std::nullopt;
        if (!fn || !*fn) return;
        using SetLevelFn = void (*)(uintptr_t, uintptr_t);
        reinterpret_cast<SetLevelFn>(*fn)(p, level);
        auto newLevel = Read<uintptr_t>(p + 168);
        Log("rehome: '%s' level %llx -> %llx (%s)", spawner.c_str(), static_cast<unsigned long long>(oldLevel ? *oldLevel : 0),
            static_cast<unsigned long long>(newLevel ? *newLevel : 0), levelName.c_str());
    }, true);
}

void GameBridge::QueueVoxNames() {
    RunOnGameFiber([this] {
        auto name = [](uintptr_t p) -> std::string {
            auto s = p ? Read<uintptr_t>(p + 2128) : std::nullopt;
            if (!s || !*s) return "(none)";
            char buf[64] = {};
            for (int i = 0; i < 63; ++i) { auto c = Read<char>(*s + i); if (!c || !*c) break; buf[i] = *c; }
            return buf;
        };
        uintptr_t pl = follow(player_), b = findBuddyOnFiber();
        Log("vox: player '%s' (%s), buddy '%s' (%s)", name(pl).c_str(), pl ? ProcessName(pl).c_str() : "-",
            name(b).c_str(), b ? ProcessName(b).c_str() : "-");
    }, true);
}

void GameBridge::QueueShowCompanion(bool visible, float radius, bool quiet) {
    RunOnGameFiber([this, visible, radius, quiet]() mutable {
        uintptr_t b = findBuddyOnFiber();
        uintptr_t walk = BuildRva(0x1448C10);
        auto mgr = componentTable_ ? Read<uintptr_t>(componentTable_ + 19 * 8) : std::nullopt;
        if (!b || !walk || !mgr || !*mgr) return;
        auto bp = Read<Vec3>(b + offPos_);
        if (!bp) return;
        // Showing keeps the old radius walk. Hiding goes by owner (OwnerHide below), so the player's and the
        // clone's own cloth and gear are never caught, however close Dina stands.
        if (!visible) radius = 0.f;
        int body = SafeSetObjectVisible(b, visible);
        std::string names;
        int n = 0;
        for (uint32_t off : {512u, 528u}) {
            auto r = Read<uintptr_t>(*mgr + off);
            if (!r || !*r) continue;
            if (radius <= 0.f) break;
            WalkState a{visible, 0, 0, *bp, radius, 0, &names, false, nullptr, nullptr};
            a.ids = nullptr;
            SafeWalk(walk, *mgr, *r, &a);
            n += a.count;
        }
        if (!visible) {
            OwnerHide oh{};
            std::string hidNames;
            oh.names = &hidNames;
            oh.cache = &attachOwner_;
            oh.has[0] = true; oh.pos[0] = *bp;
            uintptr_t pl = follow(player_), p1 = PlayerProcess(1);
            auto pp = pl ? Read<Vec3>(pl + offPos_) : std::nullopt;
            auto cp = p1 ? Read<Vec3>(p1 + offPos_) : std::nullopt;
            if (pp) { oh.has[1] = true; oh.pos[1] = *pp; }
            if (cp) { oh.has[2] = true; oh.pos[2] = *cp; }
            if (attachOwner_.size() > 4096) attachOwner_.clear();
            if (pp) {   // without the player's spot we cannot tell whose gear it is: hide nothing
                for (uint32_t off : {512u, 528u}) {
                    auto r = Read<uintptr_t>(*mgr + off);
                    if (!r || !*r) continue;
                    SafeWalk(walk, *mgr, *r, nullptr, &OwnerHideVisitor, reinterpret_cast<uintptr_t>(&oh));
                }
            }
            n = oh.hid;
            if (oh.sig != hideSig_ || !quiet) {
                hideSig_ = oh.sig;
                Log("hidecompanion: owner walk: %d seen, %d hidden as Dina's, %d kept (player/clone), %d too close to tell:%s",
                    oh.seen, oh.hid, oh.kept, oh.skipped, hidNames.c_str());
            }
            quiet = true;   // the line above replaces the old one
        }
        // Her own prop inventory, if NPCs keep one at the same offset as the player.
        auto inv = Read<uintptr_t>(b + 11264);
        int props = 0;
        for (uint32_t i = 0; inv && *inv && i < 32; ++i) {
            uintptr_t obj = SafePropObject(*inv, i);
            if (obj == ~uintptr_t(0)) break;
            if (obj && SafeSetObjectVisible(obj, visible) == 1) { ++props; names += " prop:" + ProcessName(obj); }
        }
        if (!quiet) Log("%s: body %d, %d nearby attachables, %d props:%s", visible ? "showcompanion" : "hidecompanion", body, n, props, names.c_str());
    }, true);
}

void GameBridge::QueuePlayerVisible(bool visible, bool quiet) {
    RunOnGameFiber([this, visible, quiet] {
        uintptr_t pl = follow(player_);
        if (!pl || !BuildRva(0x1AFD810)) return;
        int body = SafeSetObjectVisible(pl, visible);
        int props = 0;
        std::string names;
        auto inv = Read<uintptr_t>(pl + 11264);
        for (uint32_t i = 0; inv && *inv && i < 32; ++i) {
            uintptr_t obj = SafePropObject(*inv, i);
            if (obj == ~uintptr_t(0)) break;
            if (!obj) continue;
            if (SafeSetObjectVisible(obj, visible) == 1) { ++props; if (names.size() < 300) names += " " + ProcessName(obj); }
        }
        // Weapons: set-all-character-weapons-visible (rva 0x41FF10) player <bool> -2 -2 -2 -2.
        uint64_t argv[8] = {Fnv1a("player"), visible ? 1ull : 0ull, ~1ull, ~1ull, ~1ull, ~1ull};
        uint64_t ret[4] = {};
        SafeNative(BuildRva(0x41FF10), 6, argv, ret);
        // Everything in the player's process subtree (flashlight, holstered weapons, other
        // attachables): ProcessMgr (EngineComponents[19]) tree walk, rva 0x1448C10, the
        // walker kill-all-attachables uses (rva 0xD4BA80).
        int kids = WalkSubtreeSetVisible(pl, visible, quiet);
        if (!quiet) Log("visible: player %s (body %d, %d props:%s; %d attachments)", visible ? "shown" : "hidden", body, props,
            names.c_str(), kids);
    }, true);
}

void GameBridge::Shutdown() { SetAttackHandlers(nullptr, nullptr); FiberHookRemove(); }

bool GameBridge::GameWindowFocused() const {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

} // namespace coop
