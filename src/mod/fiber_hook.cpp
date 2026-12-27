#include <intrin.h>
#include "core/regionstub.h"
#include "core/reach.h"
#include "core/wishhold.h"
#include "core/combatsync.h"
#include "core/fiberlocal.h"
#include "core/throwstep.h"
#include "core/throwcompare.h"
#include "core/throwroutines.h"
#include <cmath>
#include <intrin.h>
#include "mod/fiber_hook.h"
#include "mod/anim_copy.h"
#include "mod/glass.h"
#include "mod/log.h"
#include "mod/code_patch.h"
#include "core/throwid.h"
#include "core/throwowner.h"
#include "core/throwland.h"
#include "core/throwcontact.h"
#include "core/throwsite.h"
#include "mod/sigscan.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <set>
#include <vector>
#include <deque>
#include <map>
#include <mutex>
#ifdef _MSC_VER
#include <intrin.h>
#define COOP_RETURN_ADDRESS() _ReturnAddress()
#else
#define COOP_RETURN_ADDRESS() __builtin_return_address(0)
#endif

namespace coop {

namespace {
using IsDebugFn = bool (*)();
using SlotHasFn = bool (*)(int);
using SlotGetFn = void (*)(int, uint64_t*);

uintptr_t g_target = 0, g_handle = 0;
IsDebugFn g_isDebug = nullptr;
SlotHasFn g_slotHas = nullptr;
SlotGetFn g_slotGet = nullptr;
uint8_t g_saved[14];
std::atomic<bool> g_installed{false};
std::atomic<int> g_inside{0};

std::mutex g_mu;
// where: 0 any GetPlayer() caller, 1 task-update phase, 2 inside a script native call
struct Task { std::function<void()> fn; bool heavy; int where; };
std::deque<Task> g_queue;
std::atomic<bool> g_pending{false};
std::atomic<bool> g_scriptPending{false};
std::atomic<bool> g_draining{false};

uintptr_t CallTarget(uintptr_t call) {   // E8 rel32
    int32_t rel; std::memcpy(&rel, reinterpret_cast<void*>(call + 1), 4);
    return call + 5 + rel;
}

// The running fiber, or the thread where there is none: the key of FiberLocal. Not inlined: a fiber may have changed
// threads since the caller last looked.
__declspec(noinline) uintptr_t RunningFiber() {
    const auto* teb = NtCurrentTeb();
    const auto fd = reinterpret_cast<uintptr_t>(reinterpret_cast<const NT_TIB*>(teb)->FiberData);
    return fd > 0x10000 ? fd : reinterpret_cast<uintptr_t>(teb);
}
bool OnGameFiber() {
    auto fd = reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->FiberData);
    return fd > 0x10000;
}

// Stack headroom of the calling fiber: rsp minus the reserved stack bottom
// (TEB DeallocationStack, offset 0x1478 on x64, swapped per fiber by Windows).
size_t StackHeadroom() {
    volatile char marker = 0;
    auto bottom = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uint8_t*>(NtCurrentTeb()) + 0x1478);
    auto here = reinterpret_cast<uintptr_t>(&marker);
    return (bottom && here > bottom) ? here - bottom : 0;
}

// Heavy calls (spawning) need a deep stack. Running them on a private stack hung the
// job system (2026-10-11), so instead wait for a GetPlayer() caller that has room.
constexpr size_t kHeavyHeadroom = 480u << 10;   // fiber stacks are ~512 KB; max seen 508 KB
constexpr size_t kLightHeadroom = 64u << 10;
std::atomic<size_t> g_maxRoom{0}, g_minRoom{~size_t(0)};
std::atomic<size_t> g_siteMaxRoom[3] = {0, 0, 0};   // best headroom seen per Drain site (0 GetPlayer, 1 task update, 2 script)
std::atomic<unsigned> g_drains{0}, g_ran{0};

// GetPlayer() override for the running fiber: script natives that act on "the player" (give-player-weapon
// and friends) call GetPlayer(); pointing it at player 1 for one call makes them act on the clone.
FiberLocal<uintptr_t> g_playerOverride;
// Our work runs wherever the game happens to be, also inside something it does for player 1, and there GetPlayer()
// answers with her. Our own weapon, clip and aim then read as the clone's (both v4 logs: f1f32e33a0373a25 clip 2/14 for
// us and for her at once, every 50 ms or so), which made shots, draws and blows that nobody did. While our work runs,
// "the player" is this PC's own unless SetPlayerOverride says otherwise.
std::atomic<uintptr_t (*)()> g_ownPlayerSource{nullptr};
std::atomic<uintptr_t> g_drainFiber{0}, g_drainOwn{0};
struct OwnPlayerScope {
    uintptr_t fiber = RunningFiber(), before = g_playerOverride.Get(fiber, 0);
    OwnPlayerScope() {
        const auto source = g_ownPlayerSource.load();
        const uintptr_t own = source ? source() : 0;
        if (!own || !g_playerOverride.Set(fiber, own)) return;
        g_drainOwn = own; g_drainFiber = fiber;
    }
    ~OwnPlayerScope() {
        g_drainFiber = 0; g_drainOwn = 0;
        if (before) g_playerOverride.Set(fiber, before); else g_playerOverride.Clear(fiber);
    }
};

void Drain(int site) {   // site: 0 GetPlayer, 1 task update, 2 script native
    bool expected = false;
    if (!g_draining.compare_exchange_strong(expected, true)) return;
    const size_t room = StackHeadroom();
    ++g_drains;
    if (room > g_maxRoom) g_maxRoom = room;
    if (room < g_minRoom) g_minRoom = room;
    if (site >= 0 && site < 3 && room > g_siteMaxRoom[site]) g_siteMaxRoom[site] = room;
    for (;;) {
        std::function<void()> fn;
        {
            std::lock_guard lk(g_mu);
            if (g_queue.empty()) { g_pending = false; g_scriptPending = false; break; }
            // Heavy tasks (spawns, script natives) only run in the task-graph update phase,
            // where scripts normally call them: from arbitrary jobs, spawning tripped an
            // engine assert in a hash table another job was changing (crash 5).
            // Take the first task THIS call can run. A task that has to wait for another
            // site or for more stack must not block the ones behind it: with a strict front
            // check one stuck heavy task kept every later task (the F10 teleport) queued forever.
            auto it = g_queue.begin();
            for (; it != g_queue.end(); ++it) {
                const Task& t = *it;
                if (t.where == 2 && site != 2) continue;          // needs a live script context
                if (t.where == 1 && site == 0) continue;
                if (t.heavy && room < kHeavyHeadroom) continue;
                if (!t.heavy && room < kLightHeadroom) continue;
                break;
            }
            if (it == g_queue.end()) break;
            fn = std::move(it->fn);
            g_queue.erase(it);
        }
        { OwnPlayerScope own; fn(); }
        ++g_ran;
    }
    g_draining = false;
}

// Same behaviour as the game's GetPlayer() at rva 0xDA8A80.
extern "C" uintptr_t HookedGetPlayer() {
    if (g_playerOverride.Used()) if (const uintptr_t p = g_playerOverride.Get(RunningFiber(), 0)) return p;
    ++g_inside;
    if (g_pending && OnGameFiber()) Drain(0);
    uintptr_t result = 0;
    uint64_t v = 0;
    if (g_isDebug() && g_slotHas(14) && (g_slotGet(14, &v), v)) {
        result = v;
    } else {
        uintptr_t h = *reinterpret_cast<uintptr_t*>(g_handle);
        uint32_t id = *reinterpret_cast<uint32_t*>(g_handle + 8);
        if (h && id) {
            uintptr_t p = *reinterpret_cast<uintptr_t*>(h + 8);
            if (p && *reinterpret_cast<uint32_t*>(p + 0x94) == id) {
                *reinterpret_cast<uint8_t*>(p + 0x32) = 1;
                result = p;
            }
        }
    }
    --g_inside;
    return result;
}
// GameTaskGraphMgr::Update (rva 0x1B6FB00): runs once per frame in game-logic order.
// Its first 15 bytes are position-independent (mov rax,rsp; 3x mov [rax+x],reg).
constexpr size_t kPhaseStolen = 15;
uintptr_t g_phaseTarget = 0;
uint8_t g_phaseSaved[kPhaseStolen];
uint8_t* g_phaseTramp = nullptr;
std::atomic<bool> g_phaseInstalled{false};
using PhaseFn = bool (*)(void*);

std::atomic<void (*)()> g_frameTask{nullptr};
extern "C" bool HookedTaskUpdate(void* self) {
    ++g_inside;
    if (g_pending && OnGameFiber()) Drain(1);
    if (const auto fn = g_frameTask.load(); fn && OnGameFiber()) fn();
    bool r = reinterpret_cast<PhaseFn>(g_phaseTramp)(self);
    --g_inside;
    return r;
}
// NativeObject::Invoke (rva 0x160F950): the script VM calls every native through it, with the
// calling state script on the SsContext stack. Prologue: 7 pushes + sub rsp,40h = 15 bytes.
uintptr_t g_nativeTarget = 0;
uint8_t g_nativeSaved[15];
uint8_t* g_nativeTramp = nullptr;
std::atomic<bool> g_nativeInstalled{false};
using InvokeFn = char (*)(void*, void*, unsigned, void*, void*);
using SsContextFn = uintptr_t (*)();
SsContextFn g_ssContext = nullptr;   // rva 0x1D91F80
// SsContext layout (ss-context.cpp): +896 current stack index; entry i at +8+56*i is the group instance,
// +16+56*i the thread instance. True only if `c` has that shape: a wrong guess must read as "no".
bool LooksLikeSsContext(uintptr_t c, int32_t* idxOut) {
    __try {
        const int32_t idx = *reinterpret_cast<const int32_t*>(c + 896);
        if (idx < -1 || idx >= 16) return false;
        if (idx >= 0) {
            const uintptr_t grp = *reinterpret_cast<const uintptr_t*>(c + 8 + 56ull * idx);
            const uintptr_t thr = *reinterpret_cast<const uintptr_t*>(c + 16 + 56ull * idx);
            if (!grp || !thr) return false;
        }
        *idxOut = idx;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::atomic<uint32_t> g_ctxShaped{0}, g_ctxOdd{0};   // fiberstats: how often the call's ctx argument looked like an SsContext
// A state script is running when the SsContext stack index is >= 0. The context comes from its getter (rva
// 0x1D91F80 in the April 2025 exe); on another build, where that is not known, from the `ctx` argument of
// NativeObject::Invoke, but only when it has the SsContext shape.
bool InStateScript(void* callCtx) {
    int32_t idx = -2;
    if (g_ssContext) {
        uintptr_t ctx = g_ssContext();
        return ctx && *reinterpret_cast<int32_t*>(ctx + 896) >= 0;
    }
    if (!callCtx || !LooksLikeSsContext(reinterpret_cast<uintptr_t>(callCtx), &idx)) {
        if (++g_ctxOdd == 1) Log("script hook: the call's ctx argument (%p) does not look like an SsContext", callCtx);
        return false;
    }
    if (++g_ctxShaped == 1) Log("script hook: the call's ctx argument looks like an SsContext (stack index %d)", idx);
    return idx >= 0;
}

// Companion trace (2026-10-18): which script natives the level scripts call on one object
// (first argument == g_traceSid, e.g. 'dina'), so the companion's plot-area assistance can be
// mapped. Lock-free table of native objects with call counts; dumped by NativeTraceDump.
namespace {
std::atomic<uint64_t> g_traceSid{0};
constexpr int kTraceSlots = 256;
std::atomic<uintptr_t> g_traceObj[kTraceSlots];
std::atomic<uint32_t> g_traceCount[kTraceSlots];
void TraceNative(void* self, void* argv, unsigned argc) {
    uint64_t sid = g_traceSid.load(std::memory_order_relaxed);
    if (!sid || argc == 0 || !argv) return;
    uint64_t a0 = 0;
    __try { a0 = *reinterpret_cast<uint64_t*>(argv); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (a0 != sid) return;
    uintptr_t obj = reinterpret_cast<uintptr_t>(self);
    for (int i = 0; i < kTraceSlots; ++i) {
        uintptr_t cur = g_traceObj[i].load(std::memory_order_relaxed);
        if (cur == obj) { ++g_traceCount[i]; return; }
        if (cur == 0) {
            uintptr_t z = 0;
            if (g_traceObj[i].compare_exchange_strong(z, obj) || g_traceObj[i].load() == obj) { ++g_traceCount[i]; return; }
        }
    }
}
} // namespace
} // namespace (anonymous): the two below are public
void NativeTraceStart(uint64_t sid) { for (int i = 0; i < kTraceSlots; ++i) { g_traceObj[i] = 0; g_traceCount[i] = 0; } g_traceSid = sid; }
std::vector<std::pair<uintptr_t, uint32_t>> NativeTraceDump() {
    std::vector<std::pair<uintptr_t, uint32_t>> out;
    for (int i = 0; i < kTraceSlots; ++i) if (uintptr_t o = g_traceObj[i].load()) out.push_back({o, g_traceCount[i].load()});
    return out;
}
namespace {

// One script that opens something for the partner: see ScriptFor in fiber_hook.h.
using WhereFn = uintptr_t (*)();
std::atomic<WhereFn> g_forScript{nullptr}, g_forClone{nullptr};
std::atomic<unsigned long long> g_forUntil{0};
std::atomic<unsigned> g_forCalls{0};
struct ForSlot { std::atomic<uintptr_t> native{0}; std::atomic<unsigned> times{0}; std::atomic<bool> named{false}; };
ForSlot g_forSeen[192];
std::atomic<uintptr_t> g_scriptAsker{0};
// The scripts the call comes from, as the game itself asks (0xD4F06A compares it with a process's own before removing that process).
struct Askers { uintptr_t v[3] = {}; bool Has(uintptr_t s) const { return s && (v[0] == s || v[1] == s || v[2] == s); } };
Askers WhoAsks(void* callCtx) {
    Askers a; const uintptr_t ctx = g_ssContext ? g_ssContext() : reinterpret_cast<uintptr_t>(callCtx);
    int32_t idx = -1;
    if (!ctx || !LooksLikeSsContext(ctx, &idx) || idx < 0) return a;
    __try { if (const auto ask = reinterpret_cast<uintptr_t (*)(uintptr_t, int)>(g_scriptAsker.load()); ask) a.v[0] = ask(ctx, -1);
        a.v[1] = *reinterpret_cast<const uintptr_t*>(ctx + 8 + 56ull * idx); a.v[2] = *reinterpret_cast<const uintptr_t*>(ctx + 16 + 56ull * idx); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return a;
}
std::atomic<uintptr_t> g_forAnimate{0};
constexpr struct { const char* name; PadAsk ask; } kPadNatives[] = {{"joypad-command-active?", PadAsk::Button}, {"get-joypad-stick-intensity", PadAsk::Stick}, {"joypad-stick-deflected-towards-object?", PadAsk::Towards}, {"interactable-draw-icon", PadAsk::Icon}, {"joypad-disable-all-commands-except", PadAsk::Block}};
std::atomic<uintptr_t> g_forPad[std::size(kPadNatives)]{}; std::atomic<bool> g_forLeave{false}; std::atomic<char> g_forAnswer{1};
// The settings of an animation: a list of places, 16 bytes apart. Just made by the script for this one call, so they are changed where they are.
void SettingsForHer(const uint64_t* v) {
    __try {
        const auto* list = *reinterpret_cast<AnimSetting** const*>(v[2]); if (!list) return;
        for (int i = 0; i < 12; ++i) { AnimSetting* const s = list[i]; if (!s || (i && s != list[i - 1] + 1)) break; ForHer(*s); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool CopyValues(void* argv, unsigned argc, uint64_t* own) {
    __try { return SpeakOfClone(static_cast<const uint64_t*>(argv), argc, own, 24); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void NoteFor(uintptr_t native, bool named) {
    ++g_forCalls;
    for (auto& s : g_forSeen) {
        uintptr_t none = 0;
        if (s.native.load() == native || s.native.compare_exchange_strong(none, native) || none == native) { ++s.times; if (named) s.named = true; return; }
    }
}
char InvokeFor(void* self, void* argv, unsigned argc, void* out, void* ctx) {
    const auto call = [&](void* v) { return reinterpret_cast<InvokeFn>(g_nativeTramp)(self, v, argc, out, ctx); };
    const WhereFn where = g_forClone.load(); const uintptr_t clone = where ? where() : 0; if (!clone) return call(argv);
    uint64_t own[24]; const bool named = CopyValues(argv, argc, own); const auto native = reinterpret_cast<uintptr_t>(self);
    NoteFor(native, named);
    for (size_t i = 0; i < std::size(kPadNatives); ++i) if (g_forPad[i].load(std::memory_order_relaxed) == native) { if (out) *static_cast<uint64_t*>(out) = PadAnswer(kPadNatives[i].ask, g_forLeave); return g_forAnswer; }
    if (native == g_forAnimate.load(std::memory_order_relaxed) && argc >= 3 && argc <= 24 && own[2] > 0x10000) SettingsForHer(own);
    const uintptr_t fiber = RunningFiber(), before = g_playerOverride.Get(fiber, 0);
    g_playerOverride.Set(fiber, clone);
    const char r = call(named ? own : argv); g_forAnswer = r;
    if (before) g_playerOverride.Set(fiber, before); else g_playerOverride.Clear(fiber);
    return r;
}

extern "C" char HookedNativeInvoke(void* self, void* argv, unsigned argc, void* out, void* ctx) {
    ++g_inside;
    TraceNative(self, argv, argc);
    if (g_scriptPending && OnGameFiber() && InStateScript(ctx)) Drain(2);
    const WhereFn of = g_forScript.load(std::memory_order_relaxed); const uintptr_t script = of && InStateScript(ctx) ? of() : 0;
    const char r = script && GetTickCount64() < g_forUntil.load() && WhoAsks(ctx).Has(script) ? InvokeFor(self, argv, argc, out, ctx) : reinterpret_cast<InvokeFn>(g_nativeTramp)(self, argv, argc, out, ctx);
    --g_inside;
    return r;
}

} // namespace
// Trampolines live in one executable pool per process that outlives a DLL instance (a named file
// mapping), one 128-byte slot per hooked address. A hot reload re-hooks the same addresses and gets
// the same slots back, so trampolines no longer pile up (one 64 KB VirtualAlloc reservation per hook
// per reload before, 2026-10-19 leak audit). Rewriting a slot writes the same bytes, which is safe
// even if a game thread is still inside it.
namespace {
constexpr size_t kTrampSlot = 128, kTrampPool = 64 * 1024;
uint8_t* g_trampPool = nullptr;
} // namespace
uint8_t* TrampolineSlot(uintptr_t target) {
    if (!g_trampPool) {
        // One view for the whole process: its address is kept in a process environment variable,
        // so a reloaded instance reuses the view instead of mapping another (and leaving a handle).
        wchar_t env[32] = {};
        if (GetEnvironmentVariableW(L"TLOU2COOP_TRAMP", env, 32)) {
            auto a = static_cast<uintptr_t>(wcstoull(env, nullptr, 16));
            MEMORY_BASIC_INFORMATION mb{};
            if (a && VirtualQuery(reinterpret_cast<void*>(a), &mb, sizeof(mb)) == sizeof(mb) && mb.State == MEM_COMMIT && mb.Type == MEM_MAPPED)
                g_trampPool = reinterpret_cast<uint8_t*>(a);
        }
    }
    if (!g_trampPool) {
        wchar_t name[64]; swprintf(name, 64, L"Local\\TLOU2Coop.Tramp.%lu", GetCurrentProcessId());
        HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, 0, static_cast<DWORD>(kTrampPool), name);
        if (!m) return nullptr;
        g_trampPool = static_cast<uint8_t*>(MapViewOfFile(m, FILE_MAP_ALL_ACCESS | FILE_MAP_EXECUTE, 0, 0, kTrampPool));
        CloseHandle(m);   // the view keeps the mapping alive; never unmapped (game threads may run in it)
        if (!g_trampPool) return nullptr;
        wchar_t v[32]; swprintf(v, 32, L"%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_trampPool)));
        SetEnvironmentVariableW(L"TLOU2COOP_TRAMP", v);
    }
    for (size_t off = 0; off + kTrampSlot <= kTrampPool; off += kTrampSlot) {
        auto* slotTarget = reinterpret_cast<uintptr_t*>(g_trampPool + off);
        if (*slotTarget == target) return g_trampPool + off + 8;
        if (*slotTarget == 0) { *slotTarget = target; return g_trampPool + off + 8; }
    }
    return nullptr;
}
size_t TrampolineSlotsUsed() {
    if (!g_trampPool) return 0;
    size_t n = 0;
    for (size_t off = 0; off + kTrampSlot <= kTrampPool; off += kTrampSlot) if (*reinterpret_cast<uintptr_t*>(g_trampPool + off)) ++n;
    return n;
}
namespace {
bool InstallTrampoline(uintptr_t target, const uint8_t* expect, size_t stolen, void* hook, uint8_t* saved, uint8_t*& tramp) {
    if (!target) return false;   // BuildRva() is 0 on a game build the fixed addresses don't belong to: never read address 0
    if (std::memcmp(reinterpret_cast<void*>(target), expect, stolen) != 0) return false;
    tramp = TrampolineSlot(target);
    if (!tramp) return false;
    std::memcpy(tramp, reinterpret_cast<void*>(target), stolen);
    uint8_t back[14] = {0xFF, 0x25, 0, 0, 0, 0};
    uintptr_t ret = target + stolen;
    std::memcpy(back + 6, &ret, 8);
    std::memcpy(tramp + stolen, back, sizeof(back));
    uint8_t jmp[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    auto h = reinterpret_cast<uintptr_t>(hook);
    std::memcpy(jmp + 2, &h, 8);
    std::memcpy(saved, reinterpret_cast<void*>(target), stolen);
    return WriteCodeSafely(reinterpret_cast<void*>(target), jmp, sizeof(jmp));   // threads may be running these bytes (code_patch.h)
}

void RemoveTrampoline(uintptr_t target, const uint8_t* saved, size_t stolen) {
    WriteCodeSafely(reinterpret_cast<void*>(target), saved, stolen);   // threads may be running these bytes (code_patch.h)
}
} // namespace

bool ScriptHookInstall(uintptr_t nativeInvoke, uintptr_t ssContextGetter) {
    g_ssContext = reinterpret_cast<SsContextFn>(ssContextGetter);
    if (g_nativeInstalled || !nativeInvoke) return g_nativeInstalled;
    static const uint8_t expect[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40};
    if (!InstallTrampoline(nativeInvoke, expect, sizeof(expect), reinterpret_cast<void*>(&HookedNativeInvoke), g_nativeSaved, g_nativeTramp)) {
        Log("script hook: NativeObject::Invoke prologue changed, not hooking");
        return false;
    }
    g_nativeTarget = nativeInvoke;
    g_nativeInstalled = true;
    Log("script hook: NativeObject::Invoke hooked");
    return true;
}

// Player bump sender (rva 0xB3C330): (ctrl, npc, a3, a4, a5); returns 1 when nothing
// is bumped. It sends the "bump" event that makes the NPC step out of the player's way.
namespace {
using BumpFn = char (*)(void*, uintptr_t, void*, void*, void*);
uint8_t g_bumpSaved[13];
uint8_t* g_bumpTramp = nullptr;
uintptr_t g_bumpTarget = 0;
bool g_bumpInstalled = false;
std::atomic<uint32_t> g_noBumpId{0};
std::atomic<uint64_t> g_bumpsSkipped{0};
char HookedBump(void* ctrl, uintptr_t npc, void* a3, void* a4, void* a5) {
    uint32_t id = g_noBumpId.load();
    if (id && npc && *reinterpret_cast<const uint32_t*>(npc + 0x94) == id) { ++g_bumpsSkipped; return 1; }
    return reinterpret_cast<BumpFn>(g_bumpTramp)(ctrl, npc, a3, a4, a5);
}
} // namespace

// Engine print functions (variadic, args spilled to home space):
//   rva 0x156B280  script/error print ("Request queue is full. Can't load '%s'.")
//   rva 0x1240C70  debug TTY print
// The hook formats the message into the mod log when enabled, then calls the original.
// MSVC x64 va_list is a char* to 8-byte slots, so the 7 register/stack args are copied
// into an array and handed to vsnprintf (floats are duplicated in GPRs for varargs).
namespace {
using PrintFn = void (*)(const char*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
struct PrintHook { uintptr_t target = 0; uint8_t saved[15] = {}; uint8_t* tramp = nullptr; bool on = false; const char* tag = ""; };
PrintHook g_print[2];
std::atomic<int> g_printMode{0};   // 0 off, 1 filtered, 2 all
std::string g_printFilter;
std::mutex g_printMu;
thread_local bool t_inPrint = false;
void FormatSafe(char* buf, size_t n, const char* fmt, const uint64_t* args) {
    __try { _vsnprintf_s(buf, n, _TRUNCATE, fmt, reinterpret_cast<va_list>(const_cast<uint64_t*>(args))); }
    __except (EXCEPTION_EXECUTE_HANDLER) { strncpy_s(buf, n, fmt, _TRUNCATE); }
}
void EmitPrint(int which, const char* fmt, const uint64_t* args) {
    if (!g_printMode.load() || t_inPrint || !fmt) return;
    t_inPrint = true;
    char buf[1024];
    FormatSafe(buf, sizeof(buf), fmt, args);
    bool show = g_printMode.load() == 2;
    if (!show) { std::lock_guard lk(g_printMu); show = g_printFilter.empty() || std::strstr(buf, g_printFilter.c_str()); }
    if (show) {
        size_t n = std::strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        if (n) Log("engine[%s]: %s", g_print[which].tag, buf);
    }
    t_inPrint = false;
}
void HookedPrint0(const char* fmt, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
    uint64_t args[7] = {a, b, c, d, e, f, g};
    EmitPrint(0, fmt, args);
    reinterpret_cast<PrintFn>(g_print[0].tramp)(fmt, a, b, c, d, e, f, g);
}
void HookedPrint1(const char* fmt, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g) {
    uint64_t args[7] = {a, b, c, d, e, f, g};
    EmitPrint(1, fmt, args);
    reinterpret_cast<PrintFn>(g_print[1].tramp)(fmt, a, b, c, d, e, f, g);
}
} // namespace

bool PrintHookInstall(uintptr_t scriptPrint, uintptr_t ttyPrint) {
    // mov r11,rsp; mov [r11+8],rcx; mov [r11+10h],rdx; mov [r11+18h],r8
    static const uint8_t e0[15] = {0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x4B, 0x08, 0x49, 0x89, 0x53, 0x10, 0x4D, 0x89, 0x43, 0x18};
    // mov [rsp+8],rcx; mov [rsp+10h],rdx; mov [rsp+18h],r8
    static const uint8_t e1[15] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x4C, 0x89, 0x44, 0x24, 0x18};
    const uint8_t* ex[2] = {e0, e1};
    uintptr_t tg[2] = {scriptPrint, ttyPrint};
    void* hk[2] = {reinterpret_cast<void*>(&HookedPrint0), reinterpret_cast<void*>(&HookedPrint1)};
    const char* tags[2] = {"script", "tty"};
    int ok = 0;
    for (int i = 0; i < 2; ++i) {
        if (g_print[i].on || !tg[i]) continue;
        g_print[i].tag = tags[i];
        if (InstallTrampoline(tg[i], ex[i], 15, hk[i], g_print[i].saved, g_print[i].tramp)) {
            g_print[i].target = tg[i]; g_print[i].on = true; ++ok;
        } else {
            Log("print hook: %s prologue changed, not hooking", tags[i]);
        }
    }
    Log("print hook: %d of 2 engine print functions hooked", ok);
    return ok > 0;
}
void SetEngineLog(int mode, const std::string& filter) {
    { std::lock_guard lk(g_printMu); g_printFilter = filter; }
    g_printMode = mode;
}

// DialogManager::RequestDialog (rva 0x316C50):
//   (mgr, StringId64 dialog, int count, const StringId64 speakers[], FactDictionary*, ConversationHandle*, ctx, u8)
// Speakers are process names (e.g. "dina"); they become facts and pick the actor each
// line plays from. The hook logs requests and rewrites speakers through a remap table, so
// on the partner's PC "dina" can be voiced by their own player and the host's character
// by the body that represents the host.
namespace {
using DialogFn = uint64_t (*)(void*, uint64_t, int, const uint64_t*, void*, void*, void*, uint8_t);
uint8_t g_dlgSaved[15];
uint8_t* g_dlgTramp = nullptr;
uintptr_t g_dlgTarget = 0;
bool g_dlgInstalled = false;
std::mutex g_dlgMu;
std::vector<std::pair<uint64_t, uint64_t>> g_speakerMap;   // from -> to
std::atomic<bool> g_dlgLog{true};
std::string SidName(uint64_t sid) {
    static const char* known[] = {"player", "ellie", "dina", "jesse", "joel", "tommy", "lev", "yara", "abby", "manny",
                                  "mel", "owen", "nora", "jordan", "isaac", "maria", "jj", "dina-npc", "ellie-npc", "buddy"};
    for (const char* k : known) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (const char* c = k; *c; ++c) { h ^= static_cast<uint8_t>(*c); h *= 0x100000001b3ull; }
        if (h == sid) return k;
    }
    char b[24]; snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(sid)); return b;
}
uint64_t HookedRequestDialog(void* mgr, uint64_t dialog, int count, const uint64_t* speakers, void* facts, void* conv, void* ctx, uint8_t flag) {
    uint64_t local[8] = {};
    int n = count < 0 ? 0 : count > 7 ? 7 : count;
    std::string before, after;
    {
        std::lock_guard lk(g_dlgMu);
        for (int i = 0; i < n; ++i) {
            uint64_t s = speakers ? speakers[i] : 0;
            uint64_t t = s;
            for (auto& [from, to] : g_speakerMap) if (from == s) { t = to; break; }
            local[i] = t;
            before += " " + SidName(s);
            after += " " + SidName(t);
        }
    }
    if (g_dlgLog) Log("dialog: %s speakers%s%s%s", SidName(dialog).c_str(), before.c_str(), before == after ? "" : " ->", before == after ? "" : after.c_str());
    return reinterpret_cast<DialogFn>(g_dlgTramp)(mgr, dialog, count, n ? local : speakers, facts, conv, ctx, flag);
}
} // namespace

bool DialogHookInstall(uintptr_t target) {
    if (g_dlgInstalled || !target) return g_dlgInstalled;
    // mov [rsp+10h],rbx; mov [rsp+18h],rsi; mov [rsp+20h],rdi
    static const uint8_t expect[15] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedRequestDialog), g_dlgSaved, g_dlgTramp)) {
        Log("dialog hook: prologue changed, not hooking");
        return false;
    }
    g_dlgTarget = target;
    g_dlgInstalled = true;
    Log("dialog hook: DialogManager::RequestDialog hooked");
    return true;
}
// Every RequestDialog overload (the speaker-array ones, the FactDictionary one used by
// scripted conversations, the speaker-selector one) ends in sub_1403172A0(mgr, dialog,
// FactDictionary* facts, ...), which picks the speaking actors from the facts whose keys
// are the 7 speaker slots (qword_142B049E0). FactDictionary: +0 entries (24 bytes each:
// u64 key, 16-byte BoxedValue with the u64 value first), +16 count, +32 lock (sub_1412432F0
// lock / sub_141243A50 unlock, as overload 0x316C50 uses). Remapping the speaker values
// here covers every path; the 0x316C50 hook only saw one of them.
namespace {
using FactsFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint8_t);
using LockFn = void (*)(void*);
uint8_t g_factsSaved[14];
uint8_t* g_factsTramp = nullptr;
uintptr_t g_factsTarget = 0, g_factsLock = 0, g_factsUnlock = 0;
bool g_factsInstalled = false;
uint64_t g_speakerKeys[7] = {};
// Raw walk of the entries; no C++ objects here so __try is allowed.
int RemapSpeakerFacts(uint64_t facts, const std::pair<uint64_t, uint64_t>* map, size_t nmap, uint64_t* seen, uint64_t* now) {
    int n = 0;
    __try {
        uint8_t* e = *reinterpret_cast<uint8_t**>(facts);
        uint64_t cnt = *reinterpret_cast<uint64_t*>(facts + 16);
        for (uint64_t i = 0; e && i < cnt && i < 64; ++i, e += 24) {
            uint64_t key = *reinterpret_cast<uint64_t*>(e);
            int slot = -1;
            for (int k = 0; k < 7; ++k) if (g_speakerKeys[k] == key) slot = k;
            if (slot < 0) continue;
            uint64_t& v = *reinterpret_cast<uint64_t*>(e + 8);
            seen[slot] = v;
            for (size_t m = 0; m < nmap; ++m) if (map[m].first == v) { v = map[m].second; break; }
            now[slot] = v;
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return n;
}
uintptr_t g_factsSpeaker = 0;   // sub_140313FB0(int slot, FactDictionary*) -> Process*
using SpeakerFn = uintptr_t (*)(int, uint64_t);
using ProcNameFn = const char* (*)(uintptr_t);
// Process name via vtable +40 (Process::GetName); raw calls only, so __try is allowed.
bool SpeakerActorRaw(uint64_t facts, uintptr_t* proc, char* name, size_t cap) {
    __try {
        *proc = reinterpret_cast<SpeakerFn>(g_factsSpeaker)(0, facts);
        if (*proc) {
            const char* n = (*reinterpret_cast<ProcNameFn**>(*proc))[5](*proc);
            for (size_t i = 0; n && i + 1 < cap && n[i]; ++i) { name[i] = n[i]; name[i + 1] = 0; }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::string SpeakerActorName(uint64_t facts) {
    uintptr_t proc = 0; char name[64] = {};
    if (!SpeakerActorRaw(facts, &proc, name, sizeof(name))) return "(fault)";
    if (!proc) return "(none)";
    char b[112]; snprintf(b, sizeof(b), "'%s' %p", name, reinterpret_cast<void*>(proc));
    return b;
}
uint64_t HookedDialogFacts(uint64_t mgr, uint64_t dialog, uint64_t facts, uint64_t a4, uint64_t a5, uint8_t a6) {
    if (facts) {
        std::vector<std::pair<uint64_t, uint64_t>> map;
        { std::lock_guard lk(g_dlgMu); map = g_speakerMap; }
        uint64_t seen[7] = {}, now[7] = {};
        reinterpret_cast<LockFn>(g_factsLock)(reinterpret_cast<void*>(facts + 32));
        int n = RemapSpeakerFacts(facts, map.data(), map.size(), seen, now);
        reinterpret_cast<LockFn>(g_factsUnlock)(reinterpret_cast<void*>(facts + 32));
        if (g_dlgLog) {
            std::string s;
            for (int k = 0; k < 7; ++k) if (seen[k]) s += " " + std::to_string(k) + "=" + SidName(seen[k]) + (now[k] != seen[k] ? "->" + SidName(now[k]) : "");
            // The actor the line plays from: sub_140313FB0(slot, facts) reads the slot's fact
            // and looks the name up with sub_141B05470 (process by name), as sub_1403172A0
            // and the vox request do. Logged as proof the remap reaches the actor.
            std::string actor = g_factsSpeaker ? SpeakerActorName(facts) : std::string();
            Log("dialog: %s speakers%s%s%s%s", SidName(dialog).c_str(), s.c_str(), n < 0 ? " (fault)" : "",
                actor.empty() ? "" : ", plays from ", actor.c_str());
        }
    }
    return reinterpret_cast<FactsFn>(g_factsTramp)(mgr, dialog, facts, a4, a5, a6);
}
} // namespace

// Barks and callouts don't go through DialogManager: an actor's own VoxController queues a
// RequestedVox in sub_140331A80(VoxController*, VoxParams*), and the line plays on the
// controller's owner (handle at +80 node / +88 id, process at node+8, id at process+148).
// So the facts remap misses them. This hook remembers each owner's controller by name and,
// when the speaker map sends that owner elsewhere (dina -> player), queues the request on
// the target's controller instead (once the target has been seen speaking).
namespace {
using VoxReqFn = uint64_t (*)(uint64_t, uint64_t);
uint8_t g_voxSaved[14];
uint8_t* g_voxTramp = nullptr;
uintptr_t g_voxTarget = 0;
bool g_voxInstalled = false;
std::map<uint64_t, uint64_t> g_voxCtrl;   // fnv(lower(owner name)) -> VoxController*
bool VoxOwnerRaw(uint64_t ctrl, char* name, size_t cap) {
    __try {
        uint64_t node = *reinterpret_cast<uint64_t*>(ctrl + 80);
        uint32_t id = *reinterpret_cast<uint32_t*>(ctrl + 88);
        if (!node || !id) return false;
        uint64_t proc = *reinterpret_cast<uint64_t*>(node + 8);
        if (!proc || *reinterpret_cast<uint32_t*>(proc + 148) != id) return false;
        const char* n = (*reinterpret_cast<ProcNameFn**>(proc))[5](proc);
        name[0] = 0;
        for (size_t i = 0; n && i + 1 < cap && n[i]; ++i) { name[i] = static_cast<char>(tolower(static_cast<unsigned char>(n[i]))); name[i + 1] = 0; }
        return name[0] != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t Fnv(const char* s) { uint64_t h = 0xcbf29ce484222325ull; for (; *s; ++s) { h ^= static_cast<uint8_t>(*s); h *= 0x100000001b3ull; } return h; }
uint64_t HookedVoxRequest(uint64_t ctrl, uint64_t params) {
    char owner[64];
    uint64_t use = ctrl;
    if (ctrl && VoxOwnerRaw(ctrl, owner, sizeof(owner))) {
        uint64_t sid = Fnv(owner);
        uint64_t to = 0;
        {
            std::lock_guard lk(g_dlgMu);
            bool fresh = g_voxCtrl.find(sid) == g_voxCtrl.end() || g_voxCtrl[sid] != ctrl;
            g_voxCtrl[sid] = ctrl;
            if (fresh && g_dlgLog) Log("vox: '%s' controller %p", owner, reinterpret_cast<void*>(ctrl));
            for (auto& [from, dst] : g_speakerMap) if (from == sid) { to = dst; break; }
            if (to) {
                auto it = g_voxCtrl.find(to);
                if (it != g_voxCtrl.end()) use = it->second;
            }
        }
        if (to) {
            char tname[64];
            // The cached controller must still belong to the target (processes relocate).
            if (use == ctrl || !VoxOwnerRaw(use, tname, sizeof(tname)) || Fnv(tname) != to) {
                if (g_dlgLog) Log("vox: '%s' bark kept (target %s has no live controller yet)", owner, SidName(to).c_str());
                use = ctrl;
            } else if (g_dlgLog) {
                Log("vox: '%s' bark -> '%s'", owner, tname);
            }
        }
    }
    return reinterpret_cast<VoxReqFn>(g_voxTramp)(use, params);
}
} // namespace

// M7 (static RE 2026-10-15): GameSave::RememberCheckpoint (sub_141200770) writes every
// checkpoint; GameRestartCheckpoint(bool, bool) (sub_14105F4E0) restarts from one (pause
// menu, death, task-restart-from-continue). Log-only for now: they count calls, which the
// main loop turns into CheckpointWritten / CheckpointRestart messages.
namespace {
// Forward 12 integer args: the callers of RememberCheckpoint also pass arguments on the
// stack ([rsp+20h] and up, seen at 0x1410427F7), and a 4-arg hook dropped them. The 19:15
// crash (null+0x224 in the job system) followed a checkpoint with the 4-arg version.
// Integer/pointer args only: none of the first four is a float.
using Fwd12 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
uint8_t g_cpSaved[14], g_rsSaved[15];
uint8_t* g_cpTramp = nullptr;
uint8_t* g_rsTramp = nullptr;
uintptr_t g_cpTarget = 0, g_rsTarget = 0;
bool g_cpInstalled = false, g_rsInstalled = false;
std::atomic<uint32_t> g_cpCount{0}, g_rsCount{0};
uint64_t HookedRememberCheckpoint(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                                  uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12) {
    uint64_t r = reinterpret_cast<Fwd12>(g_cpTramp)(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
    ++g_cpCount;   // logged from the main loop, not here: keep the save path untouched
    return r;
}
// GameRestartEncounter(bool, bool) (sub_14105F8F0): the second restart path (pause menu "Restart
// Encounter", native task-restart-encounter 0x4274D0). Static RE 2026-10-19: GameRestartCheckpoint's
// only callers are the menu message-box handlers, the save-slot load (sub_1403678F0) and the native
// task-restart-from-continue; the encounter restart did not reach our hook, so it counts here too.
uint8_t* g_reTramp = nullptr;
uint8_t g_reSaved[16];
uintptr_t g_reTarget = 0;
uint64_t HookedRestartEncounter(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                                uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12) {
    ++g_rsCount;
    return reinterpret_cast<Fwd12>(g_reTramp)(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
}
uint64_t HookedRestartCheckpoint(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                                 uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12) {
    ++g_rsCount;
    return reinterpret_cast<Fwd12>(g_rsTramp)(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
}
} // namespace

bool CheckpointHooksInstall(uintptr_t remember, uintptr_t restart) {
    // mov [rsp+10h],rbx; push rbp; push rsi; push rdi; push r12; push r13; push r14
    static const uint8_t cpExpect[14] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
    // mov [rsp+18h],rdi; push rbp; push r14; push r15; lea rbp,[rsp-47h]
    static const uint8_t rsExpect[15] = {0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9};
    if (!g_cpInstalled && remember) {
        if (InstallTrampoline(remember, cpExpect, sizeof(cpExpect), reinterpret_cast<void*>(&HookedRememberCheckpoint), g_cpSaved, g_cpTramp)) {
            g_cpTarget = remember; g_cpInstalled = true; Log("checkpoint hook: GameSave::RememberCheckpoint hooked");
        } else Log("checkpoint hook: RememberCheckpoint prologue changed, not hooking");
    }
    if (!g_rsInstalled && restart) {
        if (InstallTrampoline(restart, rsExpect, sizeof(rsExpect), reinterpret_cast<void*>(&HookedRestartCheckpoint), g_rsSaved, g_rsTramp)) {
            g_rsTarget = restart; g_rsInstalled = true; Log("checkpoint hook: GameRestartCheckpoint hooked");
        } else Log("checkpoint hook: GameRestartCheckpoint prologue changed, not hooking");
    }
    return g_cpInstalled && g_rsInstalled;
}
bool RestartEncounterHookInstall(uintptr_t target) {
    if (g_reTarget) return true;
    // mov [rsp+10h],rbx; push rbp; push rdi; push r14; sub rsp,90h
    static const uint8_t expect[16] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x57, 0x41, 0x56, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedRestartEncounter), g_reSaved, g_reTramp)) {
        Log("checkpoint hook: GameRestartEncounter prologue changed, not hooking"); return false;
    }
    g_reTarget = target;
    Log("checkpoint hook: GameRestartEncounter hooked (counts as a restart)");
    return true;
}
uint32_t CheckpointWrites() { return g_cpCount.load(); }
uint32_t CheckpointRestarts() { return g_rsCount.load(); }

// Demeanor override (2026-10-17): in the infected tunnels a level script kept the puppet
// companion crouched; npc-set-demeanor read back 3 half a second after setting 0. Both engine
// setters (forced sub_141D4A120, normal sub_141D51060; Npc*, demeanor, blend) are hooked: for
// the puppet NPC the demeanor the partner's stance asks for wins. Their prologue ends in a
// RIP-relative load (mov rax,[rip+d], the stack cookie), so the trampoline rebuilds it.
namespace {
using DemFn = uint64_t (*)(uint64_t npc, int dem, uint32_t blend);
uint8_t* g_demTramp[2] = {};
uint8_t g_demSaved[2][15];
uintptr_t g_demTarget[2] = {};
std::atomic<uintptr_t> g_demNpc{0};
std::atomic<int> g_demWant{-1};
std::atomic<uint32_t> g_demOverrides{0};
std::atomic<uintptr_t> g_demLastCaller{0};
std::atomic<int> g_demGameAsked{-1};   // what the game last asked for on the puppet NPC
uint64_t DemCommon(int i, uint64_t npc, int dem, uint32_t blend, uintptr_t caller) {
    int want = g_demWant.load();
    if (npc && npc == g_demNpc.load()) g_demGameAsked = dem;
    if (want >= 0 && npc && npc == g_demNpc.load() && dem != want) {
        ++g_demOverrides;
        g_demLastCaller = caller;
        dem = want;
    }
    return reinterpret_cast<DemFn>(g_demTramp[i])(npc, dem, blend);
}
uint64_t HookedDemForce(uint64_t npc, int dem, uint32_t blend) { return DemCommon(0, npc, dem, blend, reinterpret_cast<uintptr_t>(_ReturnAddress())); }
uint64_t HookedDemNormal(uint64_t npc, int dem, uint32_t blend) { return DemCommon(1, npc, dem, blend, reinterpret_cast<uintptr_t>(_ReturnAddress())); }

// Steals `prefixLen` plain bytes plus the mov rax,[rip+disp32] after them, and rebuilds that
// load from the absolute address. Fills tramp/saved; returns the stolen length (0 = mismatch).
size_t InstallRipMovTrampolineEx(uintptr_t target, const uint8_t* prefix, size_t prefixLen, void* hook, uint8_t*& tramp, uint8_t* saved) {
    if (!target) return 0;   // unknown game build (see InstallTrampoline)
    auto* t = reinterpret_cast<uint8_t*>(target);
    static const uint8_t movRip[3] = {0x48, 0x8B, 0x05};
    if (std::memcmp(t, prefix, prefixLen) != 0 || std::memcmp(t + prefixLen, movRip, 3) != 0) return 0;
    size_t stolen = prefixLen + 7;
    int32_t disp; std::memcpy(&disp, t + prefixLen + 3, 4);
    uintptr_t abs = target + stolen + disp;
    uint8_t* tr = TrampolineSlot(target);
    if (!tr) return 0;
    size_t k = 0;
    std::memcpy(tr, t, prefixLen); k = prefixLen;
    tr[k++] = 0x48; tr[k++] = 0xB8; std::memcpy(tr + k, &abs, 8); k += 8;   // mov rax, abs
    tr[k++] = 0x48; tr[k++] = 0x8B; tr[k++] = 0x00;                   // mov rax, [rax]
    uint8_t back[14] = {0xFF, 0x25, 0, 0, 0, 0};
    uintptr_t ret = target + stolen;
    std::memcpy(back + 6, &ret, 8);
    std::memcpy(tr + k, back, sizeof(back));
    std::memcpy(saved, t, stolen);
    uint8_t jmp[24];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0x48; jmp[1] = 0xB8;
    auto h = reinterpret_cast<uintptr_t>(hook);
    std::memcpy(jmp + 2, &h, 8);
    jmp[10] = 0xFF; jmp[11] = 0xE0;
    tramp = tr;
    WriteCodeSafely(t, jmp, stolen);   // threads may be running these bytes (code_patch.h)
    return stolen;
}

bool InstallRipMovTrampoline(int i, uintptr_t target, uint8_t subImm, void* hook) {
    const uint8_t prefix[8] = {0x40, 0x53, 0x55, 0x57, 0x48, 0x83, 0xEC, subImm};   // push rbx/rbp/rdi; sub rsp,imm8
    if (!InstallRipMovTrampolineEx(target, prefix, sizeof(prefix), hook, g_demTramp[i], g_demSaved[i])) return false;
    g_demTarget[i] = target;
    return true;
}

// Process::SetUserId (sub_14133EC60; process, id, ?, id). Player::Init gives a player with
// index > 0 the id 0 (only index 0 has an entry, 'player'), which asserts "Invalid user id"
// (crash 2026-10-17 18:06). While g_userIdFix is set, an id of 0 becomes that id instead.
using SetUidFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);
uint8_t* g_uidTramp = nullptr;
uint8_t g_uidSaved[17];
uintptr_t g_uidTarget = 0;
std::atomic<uint64_t> g_userIdFix{0};
uint64_t HookedSetUserId(uint64_t proc, uint64_t id, uint64_t a3, uint64_t id2) {
    uint64_t fix = g_userIdFix.load();
    if (fix && id == 0) { id = fix; id2 = fix; }
    return reinterpret_cast<SetUidFn>(g_uidTramp)(proc, id, a3, id2);
}
} // namespace

bool DemeanorHooksInstall(uintptr_t forced, uintptr_t normal) {
    bool a = g_demTarget[0] || InstallRipMovTrampoline(0, forced, 0x40, reinterpret_cast<void*>(&HookedDemForce));
    bool b = g_demTarget[1] || InstallRipMovTrampoline(1, normal, 0x30, reinterpret_cast<void*>(&HookedDemNormal));
    Log("demeanor hooks: forced %s, normal %s", a ? "hooked" : "prologue changed", b ? "hooked" : "prologue changed");
    return a && b;
}
void DemeanorHooksRemove() {
    for (int i = 0; i < 2; ++i) if (g_demTarget[i]) { RemoveTrampoline(g_demTarget[i], g_demSaved[i], 15); g_demTarget[i] = 0; }
}
// Player::Active::Update (0xAD61E0, this = state, player = *(this+8)): counts calls per player,
// to see whether a spawned second player is updated at all (2026-10-18).
namespace {
using ActFn = uint64_t (*)(uint64_t);
uint8_t* g_actTramp = nullptr;
uint8_t g_actSaved[15];
uintptr_t g_actTarget = 0;
std::atomic<uintptr_t> g_actPlayer[4];
std::atomic<uint32_t> g_actCount[4];
std::atomic<bool> g_cloneStickOn{false};
std::atomic<float> g_cloneStickX{0}, g_cloneStickZ{0};
std::atomic<bool> g_cloneAimHeld{false};   // combat sync: her NdPlayerJoypad aim bytes (SetCloneAimHeld)
} // namespace
// The player whose Player::Active::Update is running on this fiber (-1 outside one).
static FiberLocal<int> g_updatingPlayer;
static FiberLocal<int> g_statePlayer;   // the same for a whole state update (HookedMoveUpdate)
static int UpdatingPlayer() { return g_updatingPlayer.Used() ? g_updatingPlayer.Get(RunningFiber(), -1) : -1; }
static void SetUpdatingPlayer(int index) { if (index < 0) g_updatingPlayer.Clear(RunningFiber()); else g_updatingPlayer.Set(RunningFiber(), index); }
namespace {
// Clone facing, written right after player 1's own update every frame (2026-10-19): writes from
// our tick landed between frames and the engine turned her back each frame (jitter, user 09:22).
std::atomic<bool> g_faceOn{false};
std::atomic<float> g_faceYaw{0};
std::atomic<uint32_t> g_faceRotOff{0};
std::atomic<void (*)(uintptr_t, int)> g_afterUpdate{nullptr}, g_beforeUpdate{nullptr};
// The wanted heading comes in steps (one per packet), so she goes to it over a few frames instead of in jumps
// (2026-12-23): two thirds of the way in 50 ms, starting from where her own update left her when it was let go for a while.
void WriteCloneFacing(uintptr_t pl) {
    uint32_t off = g_faceRotOff.load();
    if (!off) return;
    static float shown = 0; static uint64_t shownAt = 0;   // her update runs once a frame, on one job at a time
    const uint64_t now = GetTickCount64();
    float y = g_faceYaw.load();
    __try {
        if (now - shownAt > 200) { const float* r = reinterpret_cast<const float*>(pl + off); shown = std::atan2(2.f * (r[3] * r[1] + r[0] * r[2]), 1.f - 2.f * (r[0] * r[0] + r[1] * r[1])); shownAt = now > 33 ? now - 33 : 0; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    const float turn = std::remainder(y - shown, 6.2831853f);
    if (std::isfinite(turn) && std::isfinite(shown)) { shown = std::remainder(shown + turn * (1.f - std::exp(-static_cast<float>(now - shownAt) / 50.f)), 6.2831853f); y = shown; }
    else shown = y;
    shownAt = now;
    float q[4] = {0.f, std::sin(y * 0.5f), 0.f, std::cos(y * 0.5f)};
    __try { std::memcpy(reinterpret_cast<void*>(pl + off), q, sizeof(q)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
uint64_t HookedActiveUpdate(uint64_t self) {
    uintptr_t pl = 0;
    __try { pl = *reinterpret_cast<uintptr_t*>(self + 8); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    // Clone drive: the other player's world stick goes straight into player 1's NdPlayerJoypad
    // world stick (Player+19632 +0xD0, x y z) right before its update reads it.
    if (pl && g_cloneStickOn.load()) {
        __try {
            if (*reinterpret_cast<int*>(pl + 21800) == 1) {
                float* w = reinterpret_cast<float*>(pl + 19632 + 0xD0);
                w[0] = g_cloneStickX.load(); w[1] = 0.f; w[2] = g_cloneStickZ.load();
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    // Combat sync: her aim as the joypad update leaves it (sub_140BE59F0: +662 aim wanted from the "aim" action,
    // +660 aim held, +661 last frame's), written like the world stick. Her LT never reached them while the game
    // was behind other windows (10-21 08:15, aim byte 0); the action query sub_141D96F20 bails on a global input
    // check (component 2 vfunc +24), likely that.
    if (pl && g_cloneAimHeld.load()) {
        __try {
            if (*reinterpret_cast<int*>(pl + 21800) == 1) {
                uint8_t* j = reinterpret_cast<uint8_t*>(pl + 19632);
                j[661] = j[660]; j[662] = 1; j[660] = 1;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    for (int i = 0; i < 4; ++i) {
        uintptr_t cur = g_actPlayer[i].load();
        if (cur == pl) { ++g_actCount[i]; break; }
        if (cur == 0) { uintptr_t z = 0; if (g_actPlayer[i].compare_exchange_strong(z, pl) || g_actPlayer[i].load() == pl) { ++g_actCount[i]; break; } }
    }
    int idx = -1;
    if (pl) { __try { idx = *reinterpret_cast<int*>(pl + 21800); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    const int prev = UpdatingPlayer();
    SetUpdatingPlayer(idx);
    if (idx == 1) if (auto fn = g_beforeUpdate.load()) fn(pl, idx);
    // Her heading only after her update: writing before it too stopped her stick input (engine world 0, 09:36).
    uint64_t r = reinterpret_cast<ActFn>(g_actTramp)(self);
    if (idx == 1 && g_faceOn.load()) WriteCloneFacing(pl);   // after: what is drawn this frame
    if (idx == 0 || idx == 1) if (auto fn = g_afterUpdate.load()) fn(pl, idx);
    SetUpdatingPlayer(prev);
    return r;
}
} // namespace

bool ActiveUpdateHookInstall(uintptr_t target) {
    if (g_actTarget) return true;
    // mov [rsp+10h],rbx; mov [rsp+18h],rsi; mov [rsp+20h],rdi
    static const uint8_t expect[15] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedActiveUpdate), g_actSaved, g_actTramp)) {
        Log("active hook: prologue changed, not hooking");
        return false;
    }
    g_actTarget = target;
    Log("active hook: Player::Active::Update hooked");
    return true;
}
// The Move state's update (+0xC211B0 of the 1.6 exe, this = state, player = *(this+8)). Whatever it does, it ends by calling
// Active::Update, also when it leaves early (+0xC23EC0); while held, only that call is made.
namespace {
constexpr uint32_t kMoveUpdate=0xC211B0, kMoveTail=0xC23EC0;
uint8_t* g_moveTramp=nullptr; uint8_t g_moveSaved[14]; uintptr_t g_moveTarget=0;
std::atomic<unsigned long long> g_moveHoldUntil{0};
std::atomic<int> g_moveTrace{0};
std::atomic<uint32_t> g_moveHeld{0};
struct QueueRow { std::atomic<bool> ready{false}; uint64_t at=0; int pending=0, n=0; struct { uint64_t table, owner, id; int status, layer; } a[4]; };
QueueRow g_queueRows[64];
template<class T> T Peek(uintptr_t at) { return *reinterpret_cast<const T*>(at); }
void NoteQueue(uintptr_t player) {   // reads only
    if (g_moveTrace.load()<=0) return;
    for (auto& r:g_queueRows) {
        if (r.ready.load()) continue;
        --g_moveTrace;
        r.at=GetTickCount64(); r.n=0;
        __try {
            const auto ctl=Peek<uintptr_t>(player+0x2F58), list=Peek<uintptr_t>(Peek<uintptr_t>(ctl+0x120)+0x120);
            r.pending=Peek<int>(ctl+0x110);
            for (auto a=Peek<uintptr_t>(list); a && a!=list-8 && r.n<4; a=Peek<uintptr_t>(a+8))
                r.a[r.n++]={Peek<uint64_t>(a),Peek<uint64_t>(a+0x30)-(Peek<uint64_t>(a+0x30)==ctl?ctl:0),Peek<uint64_t>(a+0x50),Peek<int>(a+0x18),Peek<int>(a+0x1C)};
        } __except (EXCEPTION_EXECUTE_HANDLER) { r.pending=-99; }
        r.ready=true; return;
    }
}
int MovePlayer(uint64_t self, uintptr_t& player) {
    __try { player=Peek<uintptr_t>(self+8); return Peek<int>(player+21800); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void SetStatePlayer(int index) { if (index < 0) g_statePlayer.Clear(RunningFiber()); else g_statePlayer.Set(RunningFiber(), index); }
uint64_t HookedMoveUpdate(uint64_t self) {
    uintptr_t player=0; const int index=MovePlayer(self,player);
    if (index==1 && GetTickCount64()<g_moveHoldUntil.load()) { ++g_moveHeld; NoteQueue(player); return HookedActiveUpdate(self); }
    if (index!=1) return reinterpret_cast<ActFn>(g_moveTramp)(self);
    SetStatePlayer(1);   // for the notes on command groups
    const uint64_t r=reinterpret_cast<ActFn>(g_moveTramp)(self);
    SetStatePlayer(-1);
    return r;
}
} // namespace
bool MoveHoldInstall() {
    if (g_moveTarget) return true;
    // mov rax,rsp; mov [rax+10h],rbx; mov [rax+18h],rsi; push rdi; push r12
    static const uint8_t expect[14]={0x48,0x8B,0xC4,0x48,0x89,0x58,0x10,0x48,0x89,0x70,0x18,0x57,0x41,0x54};
    static const uint8_t tail[4]={0x49,0x8B,0xCE,0xE8};   // mov rcx,r14; call Active::Update
    const auto image=MainModule(); const uintptr_t at=image.base+kMoveUpdate, end=image.base+kMoveTail;
    if (kMoveTail+16>=image.size || !g_actTarget) return false;
    const auto code=Read<std::array<uint8_t,14>>(at); const auto last=Read<std::array<uint8_t,4>>(end); const auto d=Read<int32_t>(end+4);
    if (!code || std::memcmp(code->data(),expect,14) || !last || std::memcmp(last->data(),tail,4) || !d || end+8+*d!=g_actTarget ||
        !InstallTrampoline(at,expect,sizeof expect,reinterpret_cast<void*>(&HookedMoveUpdate),g_moveSaved,g_moveTramp)) {
        Log("move hold: not the known code, not hooked"); return false;
    }
    g_moveTarget=at; Log("move hold: Move update hooked"); return true;
}
void MoveHold(unsigned long long until) { g_moveHoldUntil=until; }
void MoveHoldTrace(int frames) { g_moveTrace=frames; }
void MoveHoldLog() {
    const auto base=MainModule().base;
    for (auto& r:g_queueRows) {
        if (!r.ready.load()) continue;
        std::string s;
        for (int i=0;i<r.n;++i) { char b[160]; snprintf(b,sizeof b," [+0x%llx status %d layer %d %s %016llx]",(unsigned long long)(r.a[i].table-base),r.a[i].status,r.a[i].layer,r.a[i].owner?"other's":"bag's",(unsigned long long)r.a[i].id); s+=b; }
        Log("bagqueue: at %llu frames held %u pending %d actions %d%s",(unsigned long long)r.at,g_moveHeld.load(),r.pending,r.n,s.c_str());
        r.ready=false;
    }
}
void SetCloneWorldStick(bool on, float x, float z) { g_cloneStickX = x; g_cloneStickZ = z; g_cloneStickOn = on; }
void SetCloneAimHeld(bool on) { g_cloneAimHeld = on; }
void SetAfterUpdate(void (*fn)(uintptr_t, int)) { g_afterUpdate = fn; }
void SetBeforeUpdate(void (*fn)(uintptr_t, int)) { g_beforeUpdate = fn; }

std::string ActiveUpdateCounts() {
    std::string out;
    for (int i = 0; i < 4; ++i) {
        uintptr_t p = g_actPlayer[i].exchange(0);
        uint32_t n = g_actCount[i].exchange(0);
        if (!p) continue;
        char b[64]; snprintf(b, sizeof(b), " %p:%u", reinterpret_cast<void*>(p), n);
        out += b;
    }
    return out.empty() ? std::string(" none") : out;
}

// CameraControlStrafe::UpdateCameraAssist (0x8215E0; const Player*, ...): with a pad driving
// it, the second player ran it and crashed on null+0x80 (pad-mirror test, 2026-10-18 07:39).
// That camera belongs to player 0; skip it for any player whose index (+21800) is not 0.
namespace {
uint8_t* g_camTramp = nullptr;
uint8_t g_camSaved[18];
uintptr_t g_camTarget = 0;
std::atomic<uint32_t> g_camSkips{0};
std::atomic<uint32_t> g_camFaults{0};
uint64_t HookedCamAssist(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                         uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12) {
    int idx = 0;
    __try { idx = a1 ? *reinterpret_cast<int*>(a1 + 21800) : 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (idx != 0) { ++g_camSkips; return 0; }
    // PC B 10-20 07:20:35: after the game removed a clone that fell out of the world, player 0's camera assist
    // still followed her and read a null player (AV in sub_14133D450 via the locator, stack through 0x821A57).
    // Skip this frame's assist instead of taking the game down; the clone is respawned right after.
    __try {
        return reinterpret_cast<Fwd12>(g_camTramp)(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        ++g_camFaults;
        return 0;
    }
}
} // namespace

bool CamAssistHookInstall(uintptr_t target) {
    if (g_camTarget) return true;
    // mov rax,rsp; mov [rax+20h],rbx; push rbp/rsi/rdi/r12/r13/r14/r15
    static const uint8_t expect[18] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedCamAssist), g_camSaved, g_camTramp)) {
        Log("camassist hook: prologue changed, not hooking");
        return false;
    }
    g_camTarget = target;
    Log("camassist hook: CameraControlStrafe::UpdateCameraAssist hooked (player 0 only)");
    return true;
}
uint32_t CamAssistSkips() { return g_camSkips.load(); }
uint32_t CamAssistFaults() { return g_camFaults.load(); }

// Player state camera pick (sub_140C5A3B0, vtable method; this = state, out = camera id hash). It
// reads a camera controller at this+224 that player 1 does not have: the clone going prone
// crashed on a null read there (12:06, crawl on PC A). A zero id is a normal answer of this
// function (it returns 0 itself when the controller says so), so give 0 when there is none.
namespace {
using CamPickFn = uint64_t* (*)(uint64_t self, uint64_t* out);
uint8_t* g_pickTramp = nullptr;
uint8_t g_pickSaved[12];
uintptr_t g_pickTarget = 0;
std::atomic<uint32_t> g_pickSkips{0};
uint64_t* HookedCamPick(uint64_t self, uint64_t* out) {
    uint64_t ctl = 1;
    __try { ctl = self ? *reinterpret_cast<uint64_t*>(self + 224) : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { ctl = 0; }
    if (!ctl) { ++g_pickSkips; if (out) *out = 0; return out; }
    return reinterpret_cast<CamPickFn>(g_pickTramp)(self, out);
}
} // namespace

bool CamPickHookInstall(uintptr_t target) {
    if (g_pickTarget) return true;
    // mov [rsp+20h],rbx; push rbp/rsi/rdi; sub rsp,60h
    static const uint8_t expect[12] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x60};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedCamPick), g_pickSaved, g_pickTramp)) {
        Log("campick hook: prologue changed, not hooking");
        return false;
    }
    g_pickTarget = target;
    Log("campick hook: player state camera pick guarded (no controller -> no camera)");
    return true;
}
uint32_t CamPickSkips() { return g_pickSkips.load(); }

// LevelMgr level-loaded listeners: an intrusive list (node +8 next, +16 prev; sentinel at
// LevelMgr+0x481568). sub_141A4D870 links a node at the head, sub_141A4E210 unlinks it and zeroes
// next/prev. A singleton process links one static node (0x1437FF478) in its Init; spawning player 1
// ran that Init a second time, the node got linked twice (next = itself) and the next level load
// spun forever in LevelMgr::OnLoadLevel (hang 12:42:55, live dump; then "device removed" crash).
// Guards: do not link a node that is already in the list; do not unlink a node that is not linked.
namespace {
using ListenFn = uint64_t (*)(uint64_t mgr, uint64_t node);
uint8_t* g_addTramp = nullptr; uint8_t* g_remTramp = nullptr;
uint8_t g_addSaved[13], g_remSaved[12];
uintptr_t g_addTarget = 0, g_remTarget = 0;
std::atomic<uint32_t> g_addSkips{0}, g_remSkips{0};
uint64_t HookedListenAdd(uint64_t mgr, uint64_t node) {
    bool linked = false;
    __try {
        uint64_t sent = mgr + 0x481568, n = *reinterpret_cast<uint64_t*>(sent + 8);
        for (int i = 0; n && n != sent && i < 100000; ++i, n = *reinterpret_cast<uint64_t*>(n + 8))
            if (n == node) { linked = true; break; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (linked) { if (++g_addSkips <= 5) Log("level listener: node %016llx already linked, not linking again", static_cast<unsigned long long>(node)); return 0; }
    return reinterpret_cast<ListenFn>(g_addTramp)(mgr, node);
}
uint64_t HookedListenRemove(uint64_t mgr, uint64_t node) {
    uint64_t next = 0, prev = 0;
    __try { next = *reinterpret_cast<uint64_t*>(node + 8); prev = *reinterpret_cast<uint64_t*>(node + 16); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (!next || !prev) { if (++g_remSkips <= 5) Log("level listener: node %016llx not linked, not unlinking", static_cast<unsigned long long>(node)); return 0; }
    return reinterpret_cast<ListenFn>(g_remTramp)(mgr, node);
}
} // namespace

bool LevelListenerHooksInstall(uintptr_t add, uintptr_t remove) {
    if (g_addTarget) return true;
    // lea r8,[rdx+8]; xor eax,eax; test r8,r8; cmovz rdx,rax
    static const uint8_t addExpect[13] = {0x4C, 0x8D, 0x42, 0x08, 0x33, 0xC0, 0x4D, 0x85, 0xC0, 0x48, 0x0F, 0x44, 0xD0};
    // mov rcx,[rdx+8]; mov rax,[rdx+10h]; mov [rcx+10h],rax
    static const uint8_t remExpect[12] = {0x48, 0x8B, 0x4A, 0x08, 0x48, 0x8B, 0x42, 0x10, 0x48, 0x89, 0x41, 0x10};
    if (!InstallTrampoline(add, addExpect, sizeof(addExpect), reinterpret_cast<void*>(&HookedListenAdd), g_addSaved, g_addTramp)) {
        Log("level listener hooks: add prologue changed, not hooking"); return false;
    }
    g_addTarget = add;
    if (InstallTrampoline(remove, remExpect, sizeof(remExpect), reinterpret_cast<void*>(&HookedListenRemove), g_remSaved, g_remTramp)) g_remTarget = remove;
    Log("level listener hooks: double link / unlink guarded (add %d, remove %d)", 1, g_remTarget ? 1 : 0);
    return true;
}
// NearbyEdgeMgr (character subsystem, nearby-edge-mgr.cpp): each frame it gathers the traversal edges near its
// character into a list in short-lived frame memory (allocator 20, SubsystemPreProcessUpdate rva 0xA84010) and
// swaps it in at +0xF0 (SubsystemUpdate rva 0xA842A0). PC A crashed 10-21 07:47 in NotifyFeatureDbLogout
// (rva 0xA83F30) while a pause-menu load unloaded the level with the clone alive: a manager's +0xF0 list held
// reused frame memory (items pointer 0xc1400000c2c00000, two floats). Loads that removed the clone first never
// crashed. Before the logout walks a list it is checked; one that cannot be a list is dropped (the next update
// swaps a fresh one in) and logged with the manager's owner process (sub_141C129D0).
namespace {
using EdgeLogoutFn = void (*)(uint64_t mgr, uint64_t db);
using EdgeOwnerFn = uint64_t (*)(uint64_t mgr);
uint8_t* g_edgeTramp = nullptr;
uint8_t g_edgeSaved[15];
uintptr_t g_edgeTarget = 0;
EdgeOwnerFn g_edgeOwner = nullptr;
std::atomic<uint32_t> g_edgeDrops{0};
// List: +0 count (u32), +8 items (64 bytes each).
bool EdgeListReadable(uint64_t list) {
    __try {
        uint32_t n = *reinterpret_cast<volatile uint32_t*>(list);
        if (n == 0) return true;
        uint64_t items = *reinterpret_cast<volatile uint64_t*>(list + 8);
        if (n > 65536 || !items) return false;
        volatile uint64_t first = *reinterpret_cast<volatile uint64_t*>(items);
        volatile uint64_t last = *reinterpret_cast<volatile uint64_t*>(items + (static_cast<uint64_t>(n) - 1) * 64 + 56);
        (void)first; (void)last;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t EdgeOwner(uint64_t mgr) {
    __try { return g_edgeOwner ? g_edgeOwner(mgr) : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void HookedEdgeLogout(uint64_t mgr, uint64_t db) {
    uint64_t list = 0;
    __try { list = *reinterpret_cast<volatile uint64_t*>(mgr + 0xF0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (list && !EdgeListReadable(list)) {
        *reinterpret_cast<uint64_t*>(mgr + 0xF0) = 0;
        if (++g_edgeDrops <= 10) Log("edge logout: dropped a broken nearby-edge list %016llx (manager %016llx, owner process %016llx)",
            static_cast<unsigned long long>(list), static_cast<unsigned long long>(mgr), static_cast<unsigned long long>(EdgeOwner(mgr)));
    }
    reinterpret_cast<EdgeLogoutFn>(g_edgeTramp)(mgr, db);
}
} // namespace

// Game load requests (sub_141B6F4D0 on the game-flow object 0x149334570, a2 = mode; called by task play,
// checkpoint and encounter restarts, menu loads). A load respawns player 0, and the game asserts when that
// happens with a player 1 alive (rva 0x12541C4: PC B 10-21 07:14:55, PC A 07:53:39 after a pause-menu load).
// Our own section jump removed the clone first; a menu load did not. The callback removes her at the request.
namespace {
using LoadRequestFn = uint64_t (*)(uint64_t flow, uint64_t mode, uint64_t a3, uint64_t a4);
uint8_t* g_lrTramp = nullptr;
uint8_t g_lrSaved[15];
uintptr_t g_lrTarget = 0;
std::atomic<void (*)(unsigned)> g_lrCallback{nullptr};
uint64_t HookedLoadRequest(uint64_t flow, uint64_t mode, uint64_t a3, uint64_t a4) {
    if (auto cb = g_lrCallback.load()) cb(static_cast<unsigned>(mode));
    return reinterpret_cast<LoadRequestFn>(g_lrTramp)(flow, mode, a3, a4);
}
} // namespace

bool LoadRequestHookInstall(uintptr_t target, void (*onRequest)(unsigned mode)) {
    g_lrCallback = onRequest;
    if (g_lrTarget) return true;
    // mov rax,rsp; mov [rax+10h],rbx; mov [rax+18h],rbp; mov [rax+20h],rsi
    static const uint8_t expect[15] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedLoadRequest), g_lrSaved, g_lrTramp)) {
        Log("load request hook: prologue changed, not hooking"); return false;
    }
    g_lrTarget = target;
    Log("load request hook: the clone is removed when the game starts a load");
    return true;
}

bool EdgeLogoutHookInstall(uintptr_t target, uintptr_t ownerOf) {
    if (g_edgeTarget) return true;
    // mov [rsp+8],rbx; mov [rsp+10h],rsi; push rdi; sub rsp,30h
    static const uint8_t expect[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};
    g_edgeOwner = reinterpret_cast<EdgeOwnerFn>(ownerOf);
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedEdgeLogout), g_edgeSaved, g_edgeTramp)) {
        Log("edge logout hook: prologue changed, not hooking"); return false;
    }
    g_edgeTarget = target;
    Log("edge logout hook: nearby-edge lists checked before a level logout walks them");
    return true;
}
// ActionCommandManager command groups (the global manager, sub_1415B6F10): every player's state
// update pushes (sub_1415B6C90) or pops (sub_1415B6D70) groups on it each frame, refcounted. A
// second player's pops drove a count below zero and the game asserted in GroupStack::Pop (Y
// button crash, 2026-10-18 07:50). The groups drive player 0's button prompts, so player 1's
// pushes and pops are skipped. Player 1 is told by UpdatingPlayer() (Player::Active::Update hook).
namespace {
using GroupFn = uint64_t (*)(uint64_t mgr, uint64_t group, uint64_t a3, uint64_t a4);
uint8_t* g_pushTramp = nullptr; uint8_t* g_popTramp = nullptr;
uint8_t g_pushSaved[14], g_popSaved[12];
uintptr_t g_pushTarget = 0, g_popTarget = 0;
std::atomic<uint32_t> g_groupSkips{0};
uintptr_t g_popJump = 0;   // GroupStack::Pop, the pop wrapper's jump target
std::string CodePlace(uintptr_t a);
// Whose push or pop it most likely is, only to be written down: what is left out is still decided by UpdatingPlayer() alone,
// because a push and its pop must be judged alike or a group stays on for good. Work done for one of the two by name comes first (natives run inside whatever the game is doing); then
// the state update, which runs a good part before it gets to Active::Update (HookedMoveUpdate); then Active::Update itself.
int GroupPlayer() {
    if (g_playerOverride.Used()) if (const uintptr_t p = g_playerOverride.Get(RunningFiber(), 0)) return Read<int>(p + 21800).value_or(0);
    if (g_statePlayer.Used()) if (const int i = g_statePlayer.Get(RunningFiber(), -1); i >= 0) return i;
    return UpdatingPlayer();
}
// What stays pushed: 0 ours, 1 carried out although it was most likely hers, 2 left out. What a note leaves behind shows here.
struct GroupRow { std::atomic<uint64_t> id{0}; std::atomic<int> net[3]{}; } g_groups[96];
void NoteGroup(uint64_t id, int who, int by) {
    if (id) for (auto& g : g_groups) { uint64_t z = 0; if (g.id.load() == id || g.id.compare_exchange_strong(z, id) || z == id) { g.net[who] += by; return; } }
}
uint64_t HookedGroupPush(uint64_t mgr, uint64_t group, uint64_t a3, uint64_t a4) {
    const bool out = UpdatingPlayer() > 0;
    NoteGroup(group, out ? 2 : GroupPlayer() > 0, 1);
    if (out) { ++g_groupSkips; return 0; }
    return reinterpret_cast<GroupFn>(g_pushTramp)(mgr, group, a3, a4);
}
uint64_t HookedGroupPop(uint64_t mgr, uint64_t group, uint64_t a3, uint64_t a4) {
    const bool out = UpdatingPlayer() > 0;
    NoteGroup(group, out ? 2 : GroupPlayer() > 0, -1);
    if (out) { ++g_groupSkips; return 0; }
    // The original is `add rcx,88h; jmp GroupStack::Pop` (a relative jump, not copyable): call Pop directly.
    return reinterpret_cast<GroupFn>(g_popJump)(mgr + 0x88, group, a3, a4);
}
} // namespace

bool CommandGroupHooksInstall(uintptr_t push, uintptr_t pop) {
    if (g_pushTarget) return true;
    static bool refused = false;   // asked for every tick while a clone is driven: say it once
    if (refused || !push || !pop) return false;
    refused = true;   // unknown game build (see InstallTrampoline)
    // movsxd r10,[rcx+4888h]; lea r11,[rcx+88h]
    static const uint8_t pushExpect[14] = {0x4C, 0x63, 0x91, 0x88, 0x48, 0x00, 0x00, 0x4C, 0x8D, 0x99, 0x88, 0x00, 0x00, 0x00};
    // add rcx,88h; jmp rel32 (only the first 7 bytes are fixed)
    static const uint8_t popHead[7] = {0x48, 0x81, 0xC1, 0x88, 0x00, 0x00, 0x00};
    if (std::memcmp(reinterpret_cast<void*>(pop), popHead, sizeof(popHead)) != 0 || reinterpret_cast<uint8_t*>(pop)[7] != 0xE9) {
        Log("command group hooks: pop prologue changed, not hooking"); return false;
    }
    if (std::memcmp(reinterpret_cast<void*>(push), pushExpect, sizeof(pushExpect)) != 0) {
        Log("command group hooks: push prologue changed, not hooking"); return false;
    }
    // Pop first: a skipped push with a live pop is the very assert this prevents.
    int32_t rel; std::memcpy(&rel, reinterpret_cast<void*>(pop + 8), 4);
    g_popJump = pop + 12 + rel;
    uint8_t popExpect[12]; std::memcpy(popExpect, reinterpret_cast<void*>(pop), 12);
    if (InstallTrampoline(pop, popExpect, sizeof(popExpect), reinterpret_cast<void*>(&HookedGroupPop), g_popSaved, g_popTramp)) g_popTarget = pop;
    if (g_popTarget && InstallTrampoline(push, pushExpect, sizeof(pushExpect), reinterpret_cast<void*>(&HookedGroupPush), g_pushSaved, g_pushTramp)) g_pushTarget = push;
    refused = !g_pushTarget;
    Log("command group hooks: player 1's command group push/pop %s", g_pushTarget ? "skipped" : "NOT both hooked");
    return g_pushTarget != 0;
}
uint32_t CommandGroupSkips() { return g_groupSkips.load(); }
std::string CommandGroupsOn() {
    std::string out; char b[64];
    for (auto& g : g_groups) if (const uint64_t id = g.id.load()) if (const int o = g.net[0], h = g.net[1], l = g.net[2]; o > 0 || h > 0 || l > 0) { snprintf(b, sizeof b, " %016llx:%d/%d/%d", static_cast<unsigned long long>(id), o, h, l); out += b; }
    return out;
}

// ProcessPickup::PickedUp::Enter (sub_14088FBF0; state, pickup process at state+8): an item
// pickup was taken here. Log-only sync for now (M6 pickups): the process goes to the main loop,
// which names it and tells the other PC; the other PC reports whether it has that pickup too.
namespace {
using PickedFn = uint64_t (*)(uint64_t state, uint64_t a2);
uint8_t* g_pickTramp2 = nullptr;
uint8_t g_pickSaved2[14];
uintptr_t g_pickTarget2 = 0;
std::mutex g_pickMu;
std::vector<PickedUp> g_picked; std::atomic<uint32_t> g_pickedCount{0};
uintptr_t ReadStateProcess(uint64_t state) {
    __try { return *reinterpret_cast<uintptr_t*>(state + 8); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void NameOfPicked(uintptr_t proc, char (&out)[96]) {
    __try {
        const char* n = reinterpret_cast<const char* (*)(uintptr_t)>(*reinterpret_cast<uintptr_t*>(*reinterpret_cast<uintptr_t*>(proc) + 40))(proc);
        for (int i = 0; n && i < 95 && n[i] > 0x20 && n[i] < 0x7F; ++i) out[i] = n[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
uint64_t HookedPickedUp(uint64_t state, uint64_t a2) {
    ++g_pickedCount;
    PickedUp p{};
    if (const uintptr_t proc = ReadStateProcess(state)) NameOfPicked(proc, p.name);
    { std::lock_guard lk(g_pickMu); if (g_picked.size() < 64) g_picked.push_back(p); }
    return reinterpret_cast<PickedFn>(g_pickTramp2)(state, a2);
}
} // namespace
bool PickupHookInstall(uintptr_t target) {
    if (g_pickTarget2) return true;
    // mov [rsp+8],rbx; push rdi; sub rsp,60h; mov rbx,[rcx+8]
    static const uint8_t expect[14] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0x59, 0x08};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedPickedUp), g_pickSaved2, g_pickTramp2)) {
        Log("pickup hook: prologue changed, not hooking"); return false;
    }
    g_pickTarget2 = target;
    Log("pickup hook: ProcessPickup::PickedUp::Enter hooked (log-only sync)");
    return true;
}
uint32_t PickedUpCount() { return g_pickedCount; }
std::vector<PickedUp> TakePickedUp() { std::lock_guard lk(g_pickMu); return std::exchange(g_picked, {}); }

// Friendly fire and the clone's hits (core/combat.h). Every attack is an "attack" event with an
// AttackInfo: SendAttack (sub_1403921E0) and PostAttack (sub_140392070) take (AttackInfo*, target
// Process*); Player::HandleAttackEvent (sub_140B7AF30; player, event, AttackInfo*) receives them for
// players. The attacker is the AttackInfo's handle at +8 {node, id} (node+8 = process, valid while
// process+148 == id), else the process sending it (sub_14133D360), as both senders resolve it.
// A process is a Player when its type id (+72) is 0x333DC56DDFFD8EA0; its index is at +21800.
namespace {
using SendAttackFn = uint64_t (*)(uint64_t info, uint64_t target);
using HandleAttackFn = void (*)(uint64_t player, uint64_t event, uint64_t info);
using CurProcFn = uintptr_t (*)();
constexpr uint64_t kPlayerTypeId = 0x333DC56DDFFD8EA0ull;
uint8_t* g_atkTramp[3] = {};
uint8_t g_atkSaved0[15], g_atkSaved1[15], g_atkSaved2[16];
uintptr_t g_atkTarget[3] = {};
CurProcFn g_curProc = nullptr;
std::atomic<bool> g_atkOn{false};
std::atomic<bool> g_atkLogAll{false};
std::atomic<bool> g_ruleFriendly{false}, g_ruleCloneTakes{false}, g_ruleCloneDeals{false};
std::atomic<uint32_t> g_atkCounts[6] = {};   // by AttackVerdict
std::atomic<bool> g_ruleMirror{false}, g_ruleFlames{false}, g_cloneBurning{false};
std::atomic<unsigned long long> g_ownBurnAt{0};
std::atomic<EnemyAttackFn> g_enemyAttack{nullptr};
std::atomic<CloneBurnFn> g_cloneBurn{nullptr};
std::mutex g_atkMu;
AttackRing<64> g_atkRing;

uintptr_t AttackerOf(uint64_t info) {
    __try {
        uintptr_t node = *reinterpret_cast<uintptr_t*>(info + 8);
        uint32_t id = *reinterpret_cast<uint32_t*>(info + 16);
        if (node && id) {
            uintptr_t p = *reinterpret_cast<uintptr_t*>(node + 8);
            if (p && *reinterpret_cast<uint32_t*>(p + 148) == id) return p;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 0;
}
int PlayerIndexOfProc(uintptr_t p, uint64_t* typeOut) {
    if (!p) return -1;
    __try {
        uint64_t type = *reinterpret_cast<uint64_t*>(p + 72);
        if (typeOut) *typeOut = type;
        if (type != kPlayerTypeId) return -1;
        int i = *reinterpret_cast<int*>(p + 21800);
        return i >= 0 && i < 4 ? i : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
uint32_t AttackTypeOf(uint64_t info) {
    __try { return *reinterpret_cast<uint32_t*>(info + 24); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0xFFFFFFFF; }
}
// The process's name through its own GetName (vtable +40). Both ends are alive while the attack is under way; by the
// time of the log a thrown bottle or a bullet's process is gone, and asking it then ran garbage (live 2026-12-23).
void NameOfProc(uintptr_t p, char (&out)[64]) {
    out[0] = 0;
    if (!p) return;
    __try {
        const char* n = reinterpret_cast<const char* (*)(uintptr_t)>((*reinterpret_cast<uintptr_t**>(p))[5])(p);
        size_t i = 0;
        for (; n && n[i] && i < sizeof(out) - 1; ++i) out[i] = n[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
struct Judged { AttackVerdict verdict = AttackVerdict::Allow; int attacker = -1, victim = -1; uint32_t kind = ~0u; char name[64] = {}; };
Judged JudgeHere(int hook, uint64_t info, uintptr_t victimProc, bool senderFallback) {
    if (!g_atkOn.load() || !info) return {};
    uintptr_t atk = AttackerOf(info);
    if (!atk && senderFallback && g_curProc) atk = g_curProc();
    AttackRecord a;
    a.hook = static_cast<uint8_t>(hook);
    a.attackerProc = atk; a.victimProc = victimProc;
    a.attacker = static_cast<int8_t>(PlayerIndexOfProc(atk, &a.attackerType));
    a.victim = static_cast<int8_t>(PlayerIndexOfProc(victimProc, nullptr));
    a.type = AttackTypeOf(info);
    CombatRules r{g_ruleFriendly.load(), g_ruleCloneTakes.load(), g_ruleCloneDeals.load(), g_ruleMirror.load(), g_ruleFlames.load(), g_cloneBurning.load()};
    a.verdict = JudgeAttack(r, a.victim, a.attacker, a.type);
    if (hook == 2 && a.victim == 0 && a.type == kAttackFlame && a.verdict == AttackVerdict::Allow) g_ownBurnAt = GetTickCount64();
    const bool worth = g_atkLogAll.load() || AttackWorthLogging(a);
    if (worth || a.attacker >= 0) { NameOfProc(victimProc, a.victimName); if (worth) NameOfProc(atk, a.attackerName); }
    ++g_atkCounts[static_cast<int>(a.verdict)];
    if (worth) { std::lock_guard lk(g_atkMu); g_atkRing.Push(a); }
    Judged j{a.verdict, a.attacker, a.victim, a.type};
    std::memcpy(j.name, a.victimName, sizeof(j.name));
    return j;
}
uint64_t PassAttack(int hook, uint64_t info, uint64_t target) {
    const auto pass = reinterpret_cast<SendAttackFn>(g_atkTramp[hook]);
    const Judged j = JudgeHere(hook, info, target, true);
    const bool mirror = j.verdict == AttackVerdict::MirrorCloneAttacker;
    if (j.verdict != AttackVerdict::Allow && j.verdict != AttackVerdict::BurnClone && !mirror) return 0;   // "not handled", as Event::Send says for no target
    const auto enemy = g_enemyAttack.load();
    if (enemy && j.victim < 0 && (mirror || j.attacker == 0)) return enemy(info, target, j.name, mirror, hook == 1, j.kind, pass);
    return mirror ? 0 : pass(info, target);
}
uint64_t HookedSendAttack(uint64_t info, uint64_t target) { return PassAttack(0, info, target); }
uint64_t HookedPostAttack(uint64_t info, uint64_t target) { return PassAttack(1, info, target); }
void HookedHandleAttack(uint64_t player, uint64_t event, uint64_t info) {
    // The receiver: the attack already left its sender (the attacker fallback would be wrong here).
    const auto pass = reinterpret_cast<HandleAttackFn>(g_atkTramp[2]);
    const AttackVerdict v = JudgeHere(2, info, player, false).verdict;
    if (v == AttackVerdict::Allow) { pass(player, event, info); return; }
    if (v == AttackVerdict::BurnClone) if (const auto burn = g_cloneBurn.load()) burn(player, event, info, pass);
}
} // namespace
bool AttackHooksInstall(uintptr_t sendAttack, uintptr_t postAttack, uintptr_t handleAttack, uintptr_t curProc) {
    g_curProc = reinterpret_cast<CurProcFn>(curProc);
    // mov [rsp+18h],rbx; push rbp; push rsi; push rdi; sub rsp,180h
    static const uint8_t ex0[15] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x01, 0x00, 0x00};
    // mov [rsp+10h],rbx; mov [rsp+18h],rbp; mov [rsp+20h],rsi
    static const uint8_t ex1[15] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20};
    // mov [rsp+20h],rbx; push rbp; push rsi; push rdi; push r12; push r13; push r14; push r15
    static const uint8_t ex2[16] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
    const uintptr_t tg[3] = {sendAttack, postAttack, handleAttack};
    const uint8_t* ex[3] = {ex0, ex1, ex2};
    const size_t n[3] = {sizeof(ex0), sizeof(ex1), sizeof(ex2)};
    uint8_t* sv[3] = {g_atkSaved0, g_atkSaved1, g_atkSaved2};
    void* hk[3] = {reinterpret_cast<void*>(&HookedSendAttack), reinterpret_cast<void*>(&HookedPostAttack), reinterpret_cast<void*>(&HookedHandleAttack)};
    const char* names[3] = {"SendAttack", "PostAttack", "Player::HandleAttackEvent"};
    int ok = 0;
    for (int i = 0; i < 3; ++i) {
        if (g_atkTarget[i]) { ++ok; continue; }
        if (!tg[i]) continue;
        if (InstallTrampoline(tg[i], ex[i], n[i], hk[i], sv[i], g_atkTramp[i])) { g_atkTarget[i] = tg[i]; ++ok; }
        else Log("attack hook: %s prologue changed, not hooking", names[i]);
    }
    g_atkOn = ok > 0;
    Log("attack hooks: %d of 3 hooked (friendly fire and the clone's hits judged per attack)", ok);
    return ok == 3;
}
void SetCombatRules(const CombatRules& r) { g_ruleFriendly = r.friendlyFire; g_ruleCloneTakes = r.cloneTakesDamage; g_ruleCloneDeals = r.cloneDealsDamage; g_ruleMirror = r.mirrorEnemyHits; g_ruleFlames = r.friendlyFlames; }
void SetAttackHandlers(EnemyAttackFn enemy, CloneBurnFn burn) { g_enemyAttack = enemy; g_cloneBurn = burn; }
bool OwnPlayerBurning(unsigned long long now) { const auto at = g_ownBurnAt.load(); return at && now - at < 700; }
void SetCloneBurning(bool on) { g_cloneBurning = on; }
void SetAttackLogAll(bool on) { g_atkLogAll = on; }
std::vector<AttackRecord> TakeAttackRecords(uint32_t* droppedOut) {
    std::vector<AttackRecord> out;
    std::lock_guard lk(g_atkMu);
    AttackRecord a;
    while (g_atkRing.Pop(a)) out.push_back(a);
    if (droppedOut) { *droppedOut = g_atkRing.dropped; g_atkRing.dropped = 0; }
    return out;
}
void AttackCounts(uint32_t out[6]) { for (int i = 0; i < 6; ++i) out[i] = g_atkCounts[i].load(); }

// Own throws (core/weaponsync.h): FastGrenadeController::Release (sub_140B8D9A0; ctl+280 = the player; it sends
// grenade-player-aim/arc/blindfire-thrown) and the throw-object launch (sub_140D1E150, called from
// PlayerThrowObjectController::ThrowAction; it emits the thrown ProjectileProcess). Each counts a throw for the
// player whose update runs it (UpdatingPlayer()), or else the grenade controller's player. One throw that passes
// through both within 300 ms counts once.
namespace {
using ReleaseFn = uint64_t (*)(uint64_t ctl, float a2);   // its second argument comes in xmm1
using LaunchFn = uint64_t (*)(uint64_t self, uint64_t a2);
uint8_t* g_relTramp = nullptr; uint8_t* g_lchTramp = nullptr;
uint8_t g_relSaved[12], g_lchSaved[12];
uintptr_t g_relTarget = 0, g_lchTarget = 0;
std::atomic<uint32_t> g_throws[2] = {};
std::atomic<unsigned long long> g_lastThrowAt[2] = {};
std::atomic<uint32_t> g_throwHits[2] = {};   // per hook, research
std::atomic<uint32_t> g_throwContextHits[2][3] = {}; // diagnostic only: kind x slot0/slot1/unresolved
std::atomic<unsigned> g_throwIdEpoch{0};
std::atomic<bool> g_flightOnly{false};
std::atomic<uintptr_t> g_throwRefResume{0};
std::atomic<uintptr_t> g_throwEmitResume{0};
uintptr_t g_throwEmitTarget=0;
uint8_t g_throwEmitSaved[kThrowEmitEntry.size()]={}, *g_throwEmitTramp=nullptr;
struct EmitFrame { unsigned epoch=0; ThrowRef held{}; EmitWindow captures{}; };
FiberLocal<EmitFrame*> g_emitFrames;   // per fiber: a launch may go on in another thread
std::atomic<unsigned> g_throwEmitUnpaired{0};
std::atomic<unsigned> g_throwEmitInFlight{0};
ContactWindow g_throwContact;
std::atomic<uintptr_t> g_throwContactBase{0},g_throwContactText{0},g_throwContactEnd{0};
uint64_t g_throwContactSalt=0; // mod worker only
unsigned g_throwContactLogged=0; // mod worker only
PhysImage g_throwPhysImage{}; // published before the active epoch, read-only until next capture
std::array<PhysIdentity,4> g_throwPhysSeen{}; // worker only

void InspectEmitPhysics(EmitRecord& e,const ThrowRef& held) {
    auto read=&SafeRead;
    if (!e.lease || TrackValidate(e.lease,read)!=TrackRead::Ok) return;
    const auto table=PhysVtable(g_throwPhysImage,e.lease.process,read);
    if (!table || TrackValidate(e.lease,read)!=TrackRead::Ok) return;
    e.phys.emitted=table;
    if (held.state==ThrowRefState::Valid)
        e.phys.held=PhysVtable(g_throwPhysImage,held.process,read);
    const auto p=ReadThrowProcess(g_handle,false,read);
    if (p.state==ThrowRefState::Valid)
        e.phys.player=PhysVtable(g_throwPhysImage,p.process,read);
}

void DumpThrowPhysics(unsigned event,const PhysIdentity& id) {
    Log("throwid: physics_type event=%u emitted_vtable=+0x%x held_vtable=+0x%x player_vtable=+0x%x",
        event,id.emitted,id.held,id.player);
    if (!id.emitted) return;
    PhysIdentity* slot=nullptr;
    for (auto& row:g_throwPhysSeen) {
        if (row.emitted==id.emitted) return;
        if (!slot && !row.emitted) slot=&row;
    }
    if (!slot) { Log("throwid: physics_skip event=%u reason=type_capacity",event); return; }
    *slot=id;
    const auto& im=g_throwPhysImage;
    const auto emitted=PhysReadTable(im,id.emitted,SafeRead);
    const auto held=PhysReadTable(im,id.held,SafeRead);
    const auto player=PhysReadTable(im,id.player,SafeRead);
    Log("throwid: physics_table event=%u entries=%u held_entries=%u player_entries=%u prefix_only=1",
        event,static_cast<unsigned>(emitted.size),static_cast<unsigned>(held.size),static_cast<unsigned>(player.size));
    const auto name=PhysTypeName(im,id.emitted,SafeRead);
    if (name[0]) Log("throwid: physics_rtti event=%u msvc_type=%s",event,name.data());
    struct Method { uint32_t begin=0,end=0,index=0; unsigned cues=0; };
    std::array<Method,PhysTable::kMax> methods{};
    size_t methodCount=0;
    std::array<uint8_t,768> code{};
    for (size_t i=0;i<emitted.size;++i) {
        const auto rva=emitted.slots[i];
        unsigned shares=0;
        if (rva==PhysSharedAt(held,i)) shares|=1;
        if (rva==PhysSharedAt(player,i)) shares|=2;
        if (i%16==0 || !shares)
            Log("throwid: physics_slot event=%u slot=%u target=+0x%x same_slot_mask=%u",
                event,static_cast<unsigned>(i),rva,shares);
        if (shares || std::any_of(methods.begin(),methods.begin()+methodCount,
                                   [&](const Method& m) { return m.begin==rva; })) continue;
        const auto addr=im.base+rva;
        DWORD64 owner=0;
        const auto fn=RtlLookupFunctionEntry(addr,&owner,nullptr);
        if (!fn || owner!=im.base || fn->BeginAddress!=rva || fn->EndAddress<=rva) continue;
        const size_t length=std::min<size_t>(code.size(),fn->EndAddress-rva);
        if (!im.Code(addr,length) || !SafeRead(addr,code.data(),length)) continue;
        methods[methodCount++]={rva,fn->EndAddress,static_cast<uint32_t>(i),PhysScore(std::span(code.data(),length))};
    }
    std::sort(methods.begin(),methods.begin()+methodCount,[](const Method& a,const Method& b) {
        if (a.cues!=b.cues) return a.cues>b.cues;
        return a.index<b.index;
    });
    // Keep the report bounded. A cue is not an identification of the method.
    for (size_t i=0;i<std::min<size_t>(methodCount,18);++i) {
        const auto& m=methods[i];
        const size_t n=std::min<size_t>(code.size(),m.end-m.begin);
        if (!SafeRead(im.base+m.begin,code.data(),n)) continue;
        static constexpr char hexDigits[]="0123456789abcdef";
        constexpr size_t kChunk=192;
        for (size_t off=0;off<n;off+=kChunk) {
            const auto count=std::min(kChunk,n-off);
            char hex[kChunk*2+1]{};
            for (size_t j=0;j<count;++j) {
                hex[2*j]=hexDigits[code[off+j]>>4]; hex[2*j+1]=hexDigits[code[off+j]&15];
            }
            Log("throwid: physics_method event=%u slot=%u rva=+0x%x function_bytes=%u sample_bytes=%u offset=%u n=%u cues=%u hex=%s",
                event,m.index,m.begin,m.end-m.begin,static_cast<unsigned>(n),static_cast<unsigned>(off),
                static_cast<unsigned>(count),m.cues,hex);
        }
    }
}

void ArmThrowContact(unsigned epoch,const EmitRecord& e) {
    if (e.lease && g_throwIdEpoch.load()==epoch) g_throwContact.Arm(e.lease,e.at);
}

void ObserveThrowContact(unsigned epoch,uintptr_t resume,uint64_t sid,
                         const void* sender,const void* to,const ContactArgs& args) {
    const auto until=g_throwContact.Until();
    if (!until || !sid) return;
    const auto now=GetTickCount64();
    if (now>=until) return;
    const auto text=g_throwContactText.load(std::memory_order_relaxed);
    const auto end=g_throwContactEnd.load(std::memory_order_relaxed);
    const auto base=g_throwContactBase.load(std::memory_order_relaxed);
    if (!base || resume<text || resume>=end || resume<base || resume-base>UINT32_MAX) return;
    auto read=&SafeRead;
    const auto from=ReadContactKey(reinterpret_cast<uintptr_t>(sender),read);
    const auto dest=ReadContactKey(reinterpret_cast<uintptr_t>(to),read);
    if (g_throwIdEpoch.load()==epoch)
        g_throwContact.Observe(now,static_cast<uint32_t>(resume-base),sid,from,dest,read,args);
}

void DrainThrowContact(bool end) {
    g_throwContact.Drain([&](const ContactRecord& row) {
        ++g_throwContactLogged;
        static constexpr const char* roles[]{"none","sender","recipient","both"};
        static constexpr const char* states[]{"ok","unreadable","stale","moving_read","invalid_xyz"};
        Log("throwid: contact_event record=%u id_token=%016llx sid=%016llx resume_rva=+0x%x role=%s age_ms=%llu xyz=%s contact=unverified",
            row.number,(unsigned long long)ThrowIdToken(row.id,g_throwContactSalt),(unsigned long long)row.sid,
            row.rva,roles[row.role],(unsigned long long)row.sinceEmit,states[static_cast<unsigned>(row.check)]);
        if (row.check==TrackRead::Ok)
            Log("throwid: contact_xyz record=%u pos=%.4f,%.4f,%.4f source=proc_130_candidate contact=unverified",
                row.number,row.position.x,row.position.y,row.position.z);
        if (row.inspect) for (size_t i=0;i<row.args.size();++i) {
            const auto& a=row.args[i];
            static constexpr const char* desc[]{"missing","unreadable","descriptor","frame_unreadable","frame_invalid","frame_read"};
            Log("throwid: contact_arg record=%u index=%u state=%s tag=%u shape=%u",
                row.number,static_cast<unsigned>(i+1),desc[a.state],a.tag,a.shape);
            if (a.state==PayloadArg::FrameRead)
                Log("throwid: contact_frame record=%u index=%u xyz=%.4f,%.4f,%.4f space=unknown contact=unverified",
                    row.number,static_cast<unsigned>(i+1),a.frame.x,a.frame.y,a.frame.z);
        }
    });
    if (end) {
        const auto pending=g_throwContact.Reserved()-g_throwContactLogged;
        Log("throwid: contact_end leases=%u missed_leases=%u events=%u dropped=%u pending=%u",
            g_throwContact.Leases(),g_throwContact.MissedLeases(),g_throwContactLogged,g_throwContact.Dropped(),pending);
    }
}
struct EmitFlight {
    EmitFlight() { ++g_throwEmitInFlight; ++g_inside; }
    ~EmitFlight() { --g_inside; --g_throwEmitInFlight; }
};
ThrowCompareQueue g_throwCompare;
std::atomic<unsigned> g_compareInFlight{0};
std::atomic<uintptr_t> g_compareResume{0};
uint8_t g_compareSaved[kThrowCompareEntry.size()]{}, *g_compareTramp=nullptr;
uintptr_t g_compareTarget=0;
unsigned g_compareLogged=0;
struct CompareFlight {
    CompareFlight() { ++g_compareInFlight; ++g_inside; }
    ~CompareFlight() { --g_inside; --g_compareInFlight; }
};
using CompareOriginal=unsigned char (*)(uintptr_t,uintptr_t,uintptr_t);
unsigned char HookedThrowCompare(uintptr_t self,uintptr_t point,uintptr_t scalar) {
    CompareFlight flight;
    const auto original=reinterpret_cast<CompareOriginal>(g_compareTramp);
    const auto epoch=g_throwIdEpoch.load();
    const auto resume=reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (!epoch || resume!=g_compareResume.load()) return original(self,point,scalar);
    const auto at=GetTickCount64();
    TrackLease lease;
    uint64_t age=0;
    auto read=&SafeRead;
    if (!g_throwContact.FindProcess(self,at,lease,age,read)) {
        g_throwCompare.Skip();
        return original(self,point,scalar);
    }
    const auto before=ReadThrowCompareSource(lease,read);
    const auto ok=original(self,point,scalar);
    if (g_throwIdEpoch.load()!=epoch) return ok;
    ThrowCompareRow row;
    row.id=lease.id; row.age=age; row.source=before.source; row.accepted=ok!=0;
    row.hasPreset=before.hasPreset; row.preset=before.preset;
    row.aliveAfter=TrackValidate(lease,read)==TrackRead::Ok;
    if (row.aliveAfter) {
        row.hasScalar=ReadThrowField(scalar,0,row.scalar,read) && std::isfinite(row.scalar);
        if (row.accepted && (row.source==CompareSource::Component || row.source==CompareSource::LaunchStored))
            row.hasCandidate=ReadThrowField(point,0,row.candidate,read) && TrackPlausible(row.candidate);
        if (TrackValidate(lease,read)!=TrackRead::Ok) {
            row.aliveAfter=false; row.hasScalar=false; row.hasCandidate=false;
        }
    }
    g_throwCompare.Add(row);
    return ok;
}
bool InstallThrowCompare(const ModuleRange& image) {
    if (g_compareTarget || g_compareInFlight.load()) return false;
    const PhysImage im{image.base,image.text,image.rdata,image.size,image.textSize,image.rdataSize};
    const auto call=image.base+kThrowCompareResume-5,entry=image.base+kThrowCompareRva;
    if (!im.Code(call,kThrowCompareCall.size()) || !im.Code(entry,kThrowCompareEntry.size())) return false;
    const auto origCall=Read<std::array<uint8_t,kThrowCompareCall.size()>>(call);
    if (!origCall || *origCall!=kThrowCompareCall) return false;
    if (!InstallTrampoline(entry,kThrowCompareEntry.data(),kThrowCompareEntry.size(),
            reinterpret_cast<void*>(&HookedThrowCompare),g_compareSaved,g_compareTramp)) return false;
    g_compareTarget=entry;
    g_compareResume.store(image.base+kThrowCompareResume);
    return true;
}
void RemoveThrowCompare() {
    if (!g_compareTarget) return;
    g_compareResume.store(0);
    std::array<uint8_t,12> expected{0x48,0xb8,0,0,0,0,0,0,0,0,0xff,0xe0};
    const auto address=reinterpret_cast<uintptr_t>(&HookedThrowCompare);
    std::memcpy(expected.data()+2,&address,sizeof(address));
    const auto current=Read<decltype(expected)>(g_compareTarget);
    const bool restored=current && *current==expected &&
        WriteCodeSafely(reinterpret_cast<void*>(g_compareTarget),g_compareSaved,sizeof(g_compareSaved));
    if (restored) {
        g_compareTarget=0;
        for (int i=0;i<100 && g_compareInFlight.load();++i) Sleep(10);
    }
    if (!restored || g_compareInFlight.load()) {
        HMODULE pinned=nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&HookedThrowCompare),&pinned);
        Log("throwcompare: restore incomplete; close game before replacing DLL");
    }
}
void DrainThrowCompare(bool end) {
    g_throwCompare.Drain([&](const ThrowCompareRow& row) {
        const auto n=++g_compareLogged;
        constexpr const char* names[]{"unknown","component_e10","launch_stored_1550","none"};
        Log("throwcompare: result row=%u id_token=%016llx age_ms=%llu source=%s accepted=%u alive_after=%u candidate=%u preset=%u scalar=%u first_contact=unknown",
            n,(unsigned long long)ThrowIdToken(row.id,g_throwContactSalt),(unsigned long long)row.age,
            names[static_cast<unsigned>(row.source)],unsigned(row.accepted),unsigned(row.aliveAfter),
            unsigned(row.hasCandidate),unsigned(row.hasPreset),unsigned(row.hasScalar));
        if (row.hasCandidate) Log("throwcompare: vector row=%u xyz=%.4f,%.4f,%.4f space=unverified",
            n,row.candidate.x,row.candidate.y,row.candidate.z);
        if (row.hasPreset) Log("throwcompare: launch_stored row=%u xyz=%.4f,%.4f,%.4f space=unverified",
            n,row.preset.x,row.preset.y,row.preset.z);
        if (row.hasScalar) Log("throwcompare: scalar row=%u value=%.6f units=unknown",n,row.scalar);
    });
    if (end) Log("throwcompare: end rows=%u skipped_unmatched=%u dropped=%u pending=%u",
        g_compareLogged,g_throwCompare.Skipped(),g_throwCompare.Dropped(),g_throwCompare.Reserved()-g_compareLogged);
}
ThrowStepQueue g_throwStep;
std::atomic<unsigned> g_stepInFlight{0},g_stepCandidates{0},g_stepUnmatched{0};
uint8_t g_stepSaved[kThrowStepEntry.size()]{},*g_stepTramp=nullptr;
uintptr_t g_stepTarget=0;
unsigned g_stepLogged=0,g_motionPairs=0,g_motionExpired=0;
struct StepGuard {
    StepGuard(){++g_stepInFlight;++g_inside;}
    ~StepGuard(){--g_inside;--g_stepInFlight;}
};
// Only RCX is consumed from caller registers by the sampled method. Preserve its
// opaque integer return and forward the other integer argument registers unchanged.
using StepFn=uintptr_t(*)(uintptr_t,uintptr_t,uintptr_t,uintptr_t);
uintptr_t HookedThrowStep(uintptr_t self,uintptr_t a,uintptr_t b,uintptr_t c) {
    StepGuard guard;
    const auto original=reinterpret_cast<StepFn>(g_stepTramp);
    const auto epoch=g_throwIdEpoch.load();
    if (!epoch || !g_throwContact.Until()) return original(self,a,b,c);
    const auto now=GetTickCount64();
    if (now>=g_throwContact.Until()) return original(self,a,b,c);
    ++g_stepCandidates;
    TrackLease lease;uint64_t age=0;
    if (!g_throwContact.FindProcess(self,now,lease,age,SafeRead)) {
        ++g_stepUnmatched;
        return original(self,a,b,c);
    }
    const auto before=ReadThrowStep(lease,SafeRead);
    const auto result=original(self,a,b,c);
    if (g_throwIdEpoch.load()==epoch && before.valid) {
        const auto after=ReadThrowStep(lease,SafeRead);
        g_throwStep.Add({lease.id,age,before,after});
    }
    return result;
}
bool InstallThrowStep(const ModuleRange& image) {
    if (g_stepTarget || g_stepInFlight.load()) return false;
    const PhysImage im{image.base,image.text,image.rdata,image.size,image.textSize,image.rdataSize};
    const auto entry=image.base+kThrowStepRva, tail=image.base+0x11ceac8;
    if (!im.Code(entry,kThrowStepEntry.size()) || !im.Code(tail,kThrowStepTailCall.size())) return false;
    const auto bytes=Read<std::array<uint8_t,kThrowStepTailCall.size()>>(tail);
    if (!bytes || *bytes!=kThrowStepTailCall) return false;
    const auto signature=[&](uint32_t rva,const auto& expected) {
        if (!im.Code(image.base+rva,expected.size())) return false;
        typename std::decay<decltype(expected)>::type actual{};
        return SafeRead(image.base+rva,actual.data(),actual.size()) && actual==expected;
    };
    if (!signature(kThrowMotionStart,kThrowMotionEntry) ||
        !signature(kThrowMotionVectorWrite,kThrowMotionVectorCode) ||
        !signature(kThrowMotionDistanceWrite,kThrowMotionDistanceCode)) return false;
    if (!InstallTrampoline(entry,kThrowStepEntry.data(),kThrowStepEntry.size(),
            reinterpret_cast<void*>(&HookedThrowStep),g_stepSaved,g_stepTramp)) return false;
    g_stepTarget=entry;
    return true;
}
void RemoveThrowStep() {
    if (!g_stepTarget) return;
    std::array<uint8_t,12> expected{0x48,0xb8,0,0,0,0,0,0,0,0,0xff,0xe0};
    const auto hook=reinterpret_cast<uintptr_t>(&HookedThrowStep);
    std::memcpy(expected.data()+2,&hook,sizeof(hook));
    const auto current=Read<decltype(expected)>(g_stepTarget);
    const bool restored=current && *current==expected &&
        WriteCodeSafely(reinterpret_cast<void*>(g_stepTarget),g_stepSaved,sizeof(g_stepSaved));
    if (restored) {
        g_stepTarget=0;
        for (int i=0;i<100 && g_stepInFlight.load();++i) Sleep(10);
    }
    if (!restored || g_stepInFlight.load()) {
        HMODULE pinned=nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&HookedThrowStep),&pinned);
        Log("throwstep: restore incomplete; restart before replacing DLL");
    }
}
void DrainThrowStep(bool end) {
    g_throwStep.Drain([](const ThrowStepRecord& row) {
        const auto n=++g_stepLogged;
        auto print=[&](const char* phase,const ThrowStepSnapshot& s) {
            if (!s.valid) {
                Log("throwstep: row=%u phase=%s valid=0 first_contact=unknown",n,phase);
                return;
            }
            Log("throwstep: row=%u phase=%s id_token=%016llx age_ms=%llu flags=%02x state_b30=%02x component_e10=%02x first_contact=unknown",
                n,phase,(unsigned long long)ThrowIdToken(row.id,g_throwContactSalt),(unsigned long long)row.age,
                unsigned(s.flags),unsigned(s.state),unsigned(s.component));
            if (s.hasPoint) Log("throwstep: pos row=%u phase=%s xyz=%.4f,%.4f,%.4f source=proc_130_candidate",
                n,phase,s.point.x,s.point.y,s.point.z);
            if (s.hasMotion) Log("throwstep: vector row=%u phase=%s xyz=%.4f,%.4f,%.4f meaning=unverified",
                n,phase,s.motion.x,s.motion.y,s.motion.z);
        };
        print("before",row.before); print("after",row.after);
        const auto token=(unsigned long long)ThrowIdToken(row.id,g_throwContactSalt);
        const auto delta=ThrowMotionPosDelta(row);
        g_motionPairs+=unsigned(delta>=0);
        g_motionExpired+=unsigned(!row.after.valid);
        for (const bool after:{false,true}) {
            const auto& snap=after?row.after:row.before;
            const auto& r=snap.native;
            const auto* phase=after?"after":"before";
            if (!snap.valid) {
                Log("throwmotion: state row=%u phase=%s id_token=%016llx available=0 reason=reference_invalid",
                    n,phase,token);
                continue;
            }
            Log("throwmotion: state row=%u phase=%s id_token=%016llx age_ms=%llu pos=%u motion=%u clock=%u travel=%u first_contact=unknown",
                n,phase,token,(unsigned long long)row.age,
                unsigned(r.hasPos),unsigned(r.hasVector),unsigned(r.hasClock),unsigned(r.hasTravel));
            if (r.hasPos) Log("throwmotion: pos row=%u phase=%s xyz=%.4f,%.4f,%.4f source=600_candidate",
                n,phase,r.pos.x,r.pos.y,r.pos.z);
            if (r.hasVector) Log("throwmotion: vector row=%u phase=%s xyz=%.4f,%.4f,%.4f source=5f0_candidate",
                n,phase,r.vector.x,r.vector.y,r.vector.z);
            if (r.hasClock || r.hasTravel)
                Log("throwmotion: progress row=%u phase=%s clock_5b0=%.6f travel_5b4=%.6f units=unverified",
                    n,phase,r.clock,r.travel);
        }
        if (delta>=0) Log("throwmotion: delta row=%u id_token=%016llx delta_600=%.6f contact=unknown",n,token,delta);
    });
    if (end) Log("throwstep: end matched=%u candidate_calls=%u unmatched=%u dropped=%u pending=%u",
        g_stepLogged,g_stepCandidates.load(),g_stepUnmatched.load(),g_throwStep.Dropped(),g_throwStep.Reserved()-g_stepLogged);
    if (end) Log("throwmotion: end comparable_pairs=%u after_reference_invalid=%u first_contact=unknown",
        g_motionPairs,g_motionExpired);
}
struct ScopedEmitFrame {
    EmitFrame* before=nullptr;
    bool on=false;
    explicit ScopedEmitFrame(EmitFrame& f, bool enabled) {
        if (!enabled) return;
        before=g_emitFrames.Get(RunningFiber(),nullptr);
        on=!before && g_emitFrames.Set(RunningFiber(),&f);   // one inside another on a fiber is ambiguous: the outer stays
    }
    ~ScopedEmitFrame() { if (on) g_emitFrames.Clear(RunningFiber()); }
    bool Active() const { return on; }
};
using EmitDispatch = void* (*)(void*,const void*,uint64_t,const void*,
                                const void*,const void*,const void*,const void*);
void* HookedThrowEmit(void* result,const void* sender,uint64_t sid,const void* to,
                      const void* a0,const void* a1,const void* a2,const void* a3) {
    EmitFlight flight;
    const auto epoch=g_throwIdEpoch.load(std::memory_order_relaxed);
    const auto resume=reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (epoch && IsThrowEmit(g_throwEmitResume.load(std::memory_order_relaxed),resume,sid)) {
        EmitFrame* frame=g_emitFrames.Get(RunningFiber(),nullptr);
        if (frame && frame->epoch==epoch) {
            const auto at=GetTickCount64();
            auto e=InspectThrowEmit(reinterpret_cast<uintptr_t>(to),g_handle,frame->held,SafeRead);
            e.at=at;
            // Live comparison skips the old large method report and its launch-time reads.
            if (!g_flightOnly.load(std::memory_order_relaxed)) ArmThrowContact(epoch,e);
            frame->captures.Push(e);
        } else ++g_throwEmitUnpaired;
    } else if (epoch && !g_flightOnly.load(std::memory_order_relaxed)) {
        ObserveThrowContact(epoch,resume,sid,sender,to,{
            reinterpret_cast<uintptr_t>(a0),reinterpret_cast<uintptr_t>(a1),
            reinterpret_cast<uintptr_t>(a2),reinterpret_cast<uintptr_t>(a3)});
    }
    return reinterpret_cast<EmitDispatch>(g_throwEmitTramp)(result,sender,sid,to,a0,a1,a2,a3);
}

bool InstallThrowEmit(const ModuleRange& image) {
    if (g_throwEmitTarget || g_throwEmitInFlight.load()) return false;
    auto textHas=[&](uint32_t rva,size_t n) {
        if (image.text<=image.base || rva>=image.size || n>image.size-rva) return false;
        const auto addr=image.base+rva;
        return addr>=image.text && addr-image.text<image.textSize && n<=image.textSize-(addr-image.text);
    };
    constexpr uint32_t argsRva=0xd21c64, callRva=0xd21cc4;
    if (!textHas(argsRva,kThrowEmitArgs.size()) || !textHas(callRva,kThrowEmitCall.size()) ||
        !textHas(kThrowEmitDispatch,kThrowEmitEntry.size())) return false;
    const auto args=Read<std::array<uint8_t,kThrowEmitArgs.size()>>(image.base+argsRva);
    const auto call=Read<std::array<uint8_t,kThrowEmitCall.size()>>(image.base+callRva);
    const uintptr_t dst=image.base+kThrowEmitDispatch;
    const auto entry=Read<std::array<uint8_t,kThrowEmitEntry.size()>>(dst);
    if (!args || *args!=kThrowEmitArgs || !call || *call!=kThrowEmitCall ||
        !entry || *entry!=kThrowEmitEntry) return false;
    if (!InstallTrampoline(dst,kThrowEmitEntry.data(),kThrowEmitEntry.size(),
            reinterpret_cast<void*>(&HookedThrowEmit),g_throwEmitSaved,g_throwEmitTramp)) return false;
    g_throwEmitTarget=dst;
    g_throwEmitResume.store(image.base+kThrowEmitResume);
    return true;
}

void RemoveThrowEmit() {
    if (!g_throwEmitTarget) return;
    g_throwEmitResume.store(0);
    // Do not overwrite a hook another component installed after ours.
    std::array<uint8_t,12> expected{0x48,0xb8,0,0,0,0,0,0,0,0,0xff,0xe0};
    const auto address=reinterpret_cast<uintptr_t>(&HookedThrowEmit);
    std::memcpy(expected.data()+2,&address,sizeof(address));
    const auto current=Read<decltype(expected)>(g_throwEmitTarget);
    if (!current || *current!=expected ||
        !WriteCodeSafely(reinterpret_cast<void*>(g_throwEmitTarget),g_throwEmitSaved,sizeof(g_throwEmitSaved))) {
        HMODULE pinned=nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&HookedThrowEmit),&pinned);
        Log("throwid: dispatcher restore failed; close game before replacing DLL");
        return;
    }
    g_throwEmitTarget=0;
    for (int i=0; i<100 && g_throwEmitInFlight.load(); ++i) Sleep(10);
    if (g_throwEmitInFlight.load()) {
        HMODULE pinned=nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&HookedThrowEmit),&pinned);
        Log("throwid: dispatcher still returning; close game before replacing DLL");
    }
}
unsigned g_throwIdNextEpoch = 0; // writer and reset serialized by the diagnostic mutex
std::mutex g_throwIdMu;
ThrowIdWindow g_throwIdWindow;
TrackWindow g_throwTrack;  // only accessed by the mod worker during drain
std::atomic<unsigned> g_throwIdBusy{0};
void ObserveThrowId(unsigned epoch, ThrowIdRecord row) {
    if (!epoch) return;
    std::unique_lock lock(g_throwIdMu, std::try_to_lock);
    if (!lock.owns_lock()) { g_throwIdBusy.fetch_add(1, std::memory_order_relaxed); return; }
    if (g_throwIdEpoch.load() == epoch) g_throwIdWindow.Push(row);
}
void CountThrow(int idx, int hook) {
    ++g_throwHits[hook];
    g_throwContextHits[hook][idx >= 0 && idx < 2 ? idx : 2].fetch_add(1, std::memory_order_relaxed);
    if (idx < 0 || idx > 1) return;
    unsigned long long now = GetTickCount64();
    if (now - g_lastThrowAt[idx].load() < 300) return;
    g_lastThrowAt[idx] = now;
    ++g_throws[idx];
}
uint64_t HookedRelease(uint64_t ctl, float a2) {
    int idx = UpdatingPlayer();
    if (idx < 0) { uintptr_t pl = 0; __try { pl = *reinterpret_cast<uintptr_t*>(ctl + 280); } __except (EXCEPTION_EXECUTE_HANDLER) {} idx = PlayerIndexOfProc(pl, nullptr); }
    CountThrow(idx, 0);
    const unsigned epoch = g_throwIdEpoch.load(std::memory_order_relaxed);
    const auto at = epoch ? GetTickCount64() : 0;
    const uint64_t result = reinterpret_cast<ReleaseFn>(g_relTramp)(ctl, a2);
    if (epoch) ObserveThrowId(epoch, {ThrowIdKind::Release, idx, at, ctl, 0, result});
    return result;
}
// Whose launch (core/throwowner.h). The players' handles come from the mod's own thread every tick; their processes move
// in memory, so they are resolved here.
std::atomic<uint64_t> g_cloneSid{0};   // what scripts call her
std::atomic<uintptr_t> g_throwNode[2]{};
std::atomic<uint32_t> g_throwPid[2]{};
struct LaunchNote {
    std::atomic<int> state{0};   // 0 free, 1 being written, 2 to be logged
    int owner=-1;
    ThrowOwnerEvidence e{};
    uint64_t at=0;
    uint8_t self[0x200]{}, arg[0x200]{};
    bool selfRead=false, argRead=false;
    void* calls[16]{};
};
LaunchNote g_launchNotes[8];
std::atomic<bool> g_throwProbe{false};
int OwnerOfLaunch(uintptr_t self, uintptr_t arg, ThrowOwnerEvidence& e) {
    uintptr_t node[2]{}, proc[2]{};
    for (int i=0;i<2;++i) {
        node[i]=g_throwNode[i].load();
        uint32_t id=0;
        if (!node[i] || !SafeRead(node[i]+8,&proc[i],8) || !proc[i] || !SafeRead(proc[i]+0x94,&id,4) || id!=g_throwPid[i].load()) node[i]=proc[i]=0;
    }
    const auto named=[&](uintptr_t at,size_t size)->uint8_t {
        uintptr_t w[0x80]{}; uint8_t m=0;
        if (at<0x10000 || size>sizeof w || !SafeRead(at,w,size)) return 0;
        for (size_t i=0;i<size/8;++i) for (int k=0;k<2;++k) if (proc[k] && (w[i]==proc[k] || w[i]==node[k])) m|=1<<k;
        return m;
    };
    e.self=named(self,0x100); e.arg=named(arg,0x80);
    auto read=&SafeRead;
    if (const auto held=ReadThrowProcess(self+0x20,false,read); held.state==ThrowRefState::Valid) {
        e.held=named(held.process,0x400);
        float h[3]{}, p[3]{};
        if (SafeRead(held.process+0x130,h,sizeof h)) for (int k=0;k<2;++k)
            if (proc[k] && SafeRead(proc[k]+0x130,p,sizeof p) && std::fabs(h[1]-p[1])<3) e.distance[k]=std::hypot(h[0]-p[0],h[2]-p[2]);
    }
    return ThrowOwner(e);
}
// Where a throw goes (core/throwland.h). The launch computes the object's first speed and gives it to the object through
// one function (+0x11C8B00: object, speed). There, inside our own launch, the speed is read and sent; inside the clone's
// it is replaced by the one that takes her object to the same point. The function serves every projectile: outside a
// launch of ours or hers nothing is touched.
struct LaunchScope { int owner=-1; bool arc=false; std::optional<Vec3> target, arcFrom, arcSpeed; std::optional<ThrowLanding> to; };
FiberLocal<LaunchScope*> g_launchScopes;
struct LandNote {
    std::atomic<int> state{0};   // 0 free, 1 being written, 2 to be logged
    int owner=0, how=0; bool arc=false, targeted=false;
    Vec3 from{}, was{}, now{}, target{}; ThrowLanding to{};
};
LandNote g_landNotes[8];
std::mutex g_landMu;
std::optional<ThrowLanding> g_ownLanding, g_partnerLanding;
uint64_t g_ownLandingAt=0, g_partnerLandingAt=0; int g_partnerLandingSeen=-1; uint8_t g_ownLandingN=0;
void CloneAimFlat(float& dx,float& dz);
constexpr uint32_t kThrowSpeedRva=0x11C8B00, kLocatorRva=0x133DB30;
using SpeedFn=uint64_t (*)(uint64_t object,float* speed);
using LocatorFn=float* (*)(uint64_t locator,float* out);
uintptr_t g_speedTarget=0; uint8_t g_speedSaved[15]={}, *g_speedTramp=nullptr;
std::atomic<uintptr_t> g_locatorFn{0};
uint64_t HookedThrowSpeed(uint64_t object,float* speed) {
    LaunchScope* s=g_launchScopes.Get(RunningFiber(),nullptr);
    Vec3 from{}, v{};
    if (s && SafeRead(object+0x130,&from,sizeof from) && SafeRead(reinterpret_cast<uintptr_t>(speed),&v,sizeof v)) {
        std::optional<Vec3> next; std::optional<ThrowLanding> to; int how=0;
        if (s->owner==0) {
            float floor=NAN; uintptr_t p=0;
            if (const auto node=g_throwNode[0].load(); node && SafeRead(node+8,&p,8) && p) SafeRead(p+0x134,&floor,4);
            // Aimed, the object is taken onto the arc that was drawn: that one says where it lands.
            to=s->arc && s->arcFrom && s->arcSpeed ? LandingOf(*s->arcFrom,*s->arcSpeed,s->target,floor) : LandingOf(from,v,s->target,floor);
            if (to) {
                std::lock_guard lock(g_landMu);
                to->n=++g_ownLandingN; g_ownLanding=to; g_ownLandingAt=GetTickCount64();
            }
        } else if (s->owner==1) {
            to=s->to;
            if (to) { next=SpeedTo(from,*to); how=1; }
            if (!next) { float dx=0,dz=0; CloneAimFlat(dx,dz); next=SpeedAlong(v,dx,dz); how=next?2:0; }
            if (next) SafeWrite(reinterpret_cast<uintptr_t>(speed),&*next,sizeof *next);
        }
        for (auto& n:g_landNotes) {
            int none=0; if (!n.state.compare_exchange_strong(none,1)) continue;
            n.owner=s->owner; n.how=how; n.arc=s->arc; n.targeted=s->target.has_value(); n.target=s->target.value_or(Vec3{});
            n.from=from; n.was=v; n.now=next.value_or(v); n.to=to.value_or(ThrowLanding{});
            n.state=2; break;
        }
    }
    return reinterpret_cast<SpeedFn>(g_speedTramp)(object,speed);
}
// Before the launch: which path it will take, the point it is meant for, and, for the clone, the drawn arc put right.
void PrepareLaunch(LaunchScope& s,uintptr_t self) {
    int mode=0; SafeRead(self+0x40,&mode,4); s.arc=mode==1;
    Vec3 a{}, b{};
    if (s.arc && SafeRead(self+0x60,&a,sizeof a) && SafeRead(self+0x70,&b,sizeof b)) { s.arcFrom=a; s.arcSpeed=b; }
    if (s.owner==0) {
        if (const auto fn=g_locatorFn.load()) {
            alignas(32) float out[8]{};
            reinterpret_cast<LocatorFn>(fn)(self+(s.arc?0x80:0x2B0),out);   // as the launch itself does a moment later
            if (const Vec3 t{out[0],out[1],out[2]}; ThrowFinite(t)) s.target=t;
        }
        return;
    }
    {
        std::lock_guard lock(g_landMu);
        if (g_partnerLanding && GetTickCount64()-g_partnerLandingAt<3000) s.to=g_partnerLanding;
        g_partnerLanding.reset();   // one throw each
    }
    if (!s.arcFrom) return;
    std::optional<Vec3> v;
    if (s.to) v=SpeedTo(*s.arcFrom,*s.to);
    if (!v) { float dx=0,dz=0; CloneAimFlat(dx,dz); v=SpeedAlong(*s.arcSpeed,dx,dz); }
    if (v) SafeWrite(self+0x70,&*v,sizeof *v);
}
void LogLandings() {
    for (auto& n:g_landNotes) {
        if (n.state.load()!=2) continue;
        if (n.owner==0) Log("throwland: own throw %u from %.2f %.2f %.2f at %.2f %.2f %.2f m/s, %s; game's target %s %.2f %.2f %.2f; goes to %.2f %.2f %.2f in %.2f s",
            unsigned(n.to.n),n.from.x,n.from.y,n.from.z,n.was.x,n.was.y,n.was.z,n.arc?"aimed":"not aimed",n.targeted?"":"unknown",n.target.x,n.target.y,n.target.z,n.to.at.x,n.to.at.y,n.to.at.z,n.to.time);
        else Log("throwland: clone's throw (%s) from %.2f %.2f %.2f: speed %.2f %.2f %.2f -> %.2f %.2f %.2f, %s %u: %.2f %.2f %.2f in %.2f s",
            n.arc?"aimed":"not aimed",n.from.x,n.from.y,n.from.z,n.was.x,n.was.y,n.was.z,n.now.x,n.now.y,n.now.z,
            n.how==1?"to the landing of their throw":n.how==2?"their launch did not arrive, only turned to their view":"left as it was",unsigned(n.to.n),n.to.at.x,n.to.at.y,n.to.at.z,n.to.time);
        n.state=0;
    }
}
void InstallThrowSpeed() {
    const auto image=MainModule();
    if (g_speedTarget || !g_lchTarget || !image.base || g_lchTarget!=image.base+kThrowRefLaunch) return;
    // mov [rsp+10h],rbx; mov [rsp+18h],rsi; mov [rsp+20h],rdi
    static const uint8_t exS[15]={0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x48,0x89,0x7C,0x24,0x20};
    // mov [rsp+18h],rbx; push rdi; sub rsp,50h
    static const std::array<uint8_t,10> exP={0x48,0x89,0x5C,0x24,0x18,0x57,0x48,0x83,0xEC,0x50};
    if (const auto b=Read<std::array<uint8_t,10>>(image.base+kLocatorRva); b && *b==exP) g_locatorFn=image.base+kLocatorRva;
    const auto now=Read<std::array<uint8_t,15>>(image.base+kThrowSpeedRva);
    if (now && !std::memcmp(now->data(),exS,sizeof exS) &&
        InstallTrampoline(image.base+kThrowSpeedRva,exS,sizeof exS,reinterpret_cast<void*>(&HookedThrowSpeed),g_speedSaved,g_speedTramp)) g_speedTarget=image.base+kThrowSpeedRva;
    Log("throwland: speed of thrown objects %s, target point %s",g_speedTarget?"hooked":"NOT hooked",g_locatorFn.load()?"known":"NOT known");
}
uint64_t HookedLaunch(uint64_t self, uint64_t a2) {
    ThrowOwnerEvidence evidence;
    int ctx = OwnerOfLaunch(self, a2, evidence);
    if (ctx < 0) ctx = UpdatingPlayer();
    if (g_throwProbe.load(std::memory_order_relaxed)) for (auto& n : g_launchNotes) {
        int none = 0;
        if (!n.state.compare_exchange_strong(none, 1)) continue;
        n.owner = ctx; n.e = evidence; n.at = GetTickCount64();
        n.selfRead = SafeRead(self, n.self, sizeof n.self); n.argRead = SafeRead(a2, n.arg, sizeof n.arg);
        std::memset(n.calls, 0, sizeof n.calls);
        RtlCaptureStackBackTrace(0, 16, n.calls, nullptr);
        n.state = 2;
        break;
    }
    CountThrow(ctx, 1);
    const unsigned epoch = g_throwIdEpoch.load(std::memory_order_relaxed);
    const auto at = epoch ? GetTickCount64() : 0;
    const auto resume = epoch ? reinterpret_cast<uintptr_t>(_ReturnAddress()) : 0;
    const bool sample = epoch && resume && resume == g_throwRefResume.load();
    auto before = sample ? SampleThrowRef(self, g_handle, SafeRead) : ThrowRef{};
    EmitFrame frame{epoch,before,{}};
    uint64_t result;
    bool active;
    {
        ScopedEmitFrame scope(frame,sample);
        active=scope.Active();
        LaunchScope launch; launch.owner=ctx;
        const uintptr_t fiber=RunningFiber();
        const bool mine=g_speedTarget && (ctx==0 || ctx==1) && !g_launchScopes.Get(fiber,nullptr);
        if (mine) PrepareLaunch(launch,self);
        const bool set=mine && g_launchScopes.Set(fiber,&launch);
        result=reinterpret_cast<LaunchFn>(g_lchTramp)(self,a2);
        if (set) g_launchScopes.Clear(fiber);
    }
    if (epoch && g_throwIdEpoch.load() == epoch) {
        auto after = sample ? SampleThrowRef(self, g_handle, SafeRead) : ThrowRef{};
        const bool comparable = ThrowRefsComparable(before, after), unchanged = SameThrowRef(before, after);
        before.process = after.process = 0;  // no new raw process pointers retained or logged
        ObserveThrowId(epoch, {ThrowIdKind::Launch, ctx, at, self, a2, result, 0, resume,
                               before, after, comparable, unchanged, frame.captures, active});
    }
    return result;
}
} // namespace
bool ThrowHooksInstall(uintptr_t release, uintptr_t launch) {
    // mov rax,rsp; mov [rax+10h],rbx; mov [rax+18h],rsi; push rdi
    static const uint8_t exR[12] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57};
    // mov rax,rsp; mov [rax+18h],rbx; push rbp; push rsi; push rdi; push r12
    static const uint8_t exL[12] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54};
    if (!g_relTarget && release) {
        if (InstallTrampoline(release, exR, sizeof(exR), reinterpret_cast<void*>(&HookedRelease), g_relSaved, g_relTramp)) g_relTarget = release;
        else Log("throw hook: FastGrenadeController::Release prologue changed, not hooking");
    }
    if (!g_lchTarget && launch) {
        if (InstallTrampoline(launch, exL, sizeof(exL), reinterpret_cast<void*>(&HookedLaunch), g_lchSaved, g_lchTramp)) g_lchTarget = launch;
        else Log("throw hook: throw-object launch prologue changed, not hooking");
    }
    InstallThrowSpeed();
    Log("throw hooks: grenade release %s, thrown-object launch %s", g_relTarget ? "hooked" : "NOT hooked", g_lchTarget ? "hooked" : "NOT hooked");
    return g_relTarget && g_lchTarget;
}
void ThrowRoutineReport(ThrowReport mode) {
    const bool candidate=mode==ThrowReport::Candidate;
    const bool source=mode==ThrowReport::Source;
    const bool step=mode==ThrowReport::Step;
    const bool window=candidate || source || step;
    const auto image=MainModule();
    const PhysImage im{image.base,image.text,image.rdata,image.size,image.textSize,image.rdataSize};
    const auto peOff=im.base && image.size>=sizeof(IMAGE_DOS_HEADER)
        ? Read<int32_t>(im.base+offsetof(IMAGE_DOS_HEADER,e_lfanew)) : std::nullopt;
    if (!peOff || *peOff<0 || size_t(*peOff)>im.imageSize ||
        im.imageSize-size_t(*peOff)<sizeof(IMAGE_NT_HEADERS)) {
        Log("throwpath: refused reason=invalid_pe");
        return;
    }
    const auto pe=Read<IMAGE_NT_HEADERS>(im.base+*peOff);
    if (!pe || pe->Signature!=IMAGE_NT_SIGNATURE ||
        pe->FileHeader.TimeDateStamp!=kThrowRefBuild ||
        pe->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
        pe->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        Log("throwpath: refused reason=build_mismatch");
        return;
    }
    constexpr std::array<uint8_t,16> gate{0xf6,0x81,0x20,0x15,0,0,1,0x48,0x8b,0xd9,0x0f,0x84,0xdf,3,0,0};
    constexpr std::array<uint8_t,11> component{0x48,0x8b,0x87,0x50,0x0f,0,0,0x48,0x8d,0x8f,0x50};
    constexpr std::array<uint8_t,5> spawn{0xe8,0x77,0x61,0,0};
    const auto match=[&]<size_t N>(uint32_t rva,const std::array<uint8_t,N>& expected) {
        if (!im.Code(im.base+rva,N)) return false;
        const auto observed=Read<std::array<uint8_t,N>>(im.base+rva);
        return observed && *observed==expected;
    };
    if (!match(0x11ce45b,gate) || !match(0x11bcf0c,component) || !match(0xd21b54,spawn)) {
        Log("throwpath: refused reason=signature_mismatch");
        return;
    }

    constexpr std::array<uint8_t,9> resultCall{0xe8,0xdf,0x62,0xff,0xff,0x84,0xc0,0x0f,0x84};
    constexpr std::array<uint8_t,8> descCall{0xe8,0xae,0x14,0x30,0,0x48,0x8b,0x86};
    constexpr std::array<uint8_t,9> dispatchCall{0xe8,0x60,0x49,0x3a,0,0x48,0x83,0xc7,0x18};
    if (candidate && (!match(0x11ce6bc,resultCall) || !match(0x11ce77d,descCall) || !match(0x11ce7eb,dispatchCall))) {
        Log("throwpath: refused reason=candidate_signature_mismatch");
        return;
    }

    constexpr std::array<uint8_t,5> sourceA{0xe8,0x91,0xf4,0xff,0xff};
    constexpr std::array<uint8_t,5> sourceB{0xe8,0x60,0xf4,0xff,0xff};
    constexpr std::array<uint8_t,5> sourceC{0xe8,0x36,0x37,0,0};
    if (source && (!match(0x11c4a0a,sourceA) || !match(0x11c4a7b,sourceB) || !match(0x11c4ba5,sourceC))) {
        Log("throwpath: refused reason=source_signature_mismatch");
        return;
    }
    if (step && !match(0x11ceac8,kThrowStepTailCall)) {
        Log("throwpath: refused reason=step_signature_mismatch");
        return;
    }
    Log("throwpath: begin probe=%s build=%08x read_only=1",
        step?"ThrowMotionCode":source?"ThrowSource":candidate?"ThrowCandidate":"ThrowRoutines",kThrowRefBuild);
    struct Region { uint32_t rva; size_t size; };
    std::array<Region,kThrowRoutines.size()> seen{};
    std::array<uint8_t,kThrowRoutineMax> bytes{};
    unsigned emitted=0,unavailable=0;
    constexpr std::array<ThrowRoutine,3> stepCode{{
        {"motion_solver",0x11b61f0,3072}, {"motion_bundle",0x11ba610,3072}, {"motion_apply",0x1dc9470,1536}
    }};
    const std::span<const ThrowRoutine> specs=step ? std::span<const ThrowRoutine>(stepCode)
        : source ? std::span<const ThrowRoutine>(kThrowSources) : candidate
        ? std::span<const ThrowRoutine>(kThrowCandidates) : std::span<const ThrowRoutine>(kThrowRoutines);
    for (const auto& spec:specs) {
        DWORD64 owner=0;
        const auto fn=im.Code(im.base+spec.seed) ? RtlLookupFunctionEntry(im.base+spec.seed,&owner,nullptr) : nullptr;
        const uint32_t unwindBegin=fn && owner==im.base ? fn->BeginAddress : 0;
        const uint32_t unwindEnd=fn && owner==im.base ? fn->EndAddress : 0;
        const uint32_t begin=window?spec.seed:unwindBegin;
        const auto size=window?ThrowCandidateSize(im,spec):ThrowRoutineSize(im,spec,unwindBegin,unwindEnd);
        if (window)
            Log("throwpath: window label=%s seed=+0x%x unwind_begin=+0x%x unwind_end=+0x%x window_bytes=%u function_boundary=unknown",
                spec.label,spec.seed,unwindBegin,unwindEnd,static_cast<unsigned>(size));
        const size_t range=window?size:(size?unwindEnd-begin:0);
        if (!size) {
            ++unavailable;
            Log("throwpath: unavailable label=%s seed=+0x%x reason=no_bounded_range",spec.label,spec.seed);
            continue;
        }
        if (std::any_of(seen.begin(),seen.begin()+emitted,[&](const Region& r){return r.rva==begin&&r.size>=size;})) {
            Log("throwpath: alias label=%s seed=+0x%x rva=+0x%x",spec.label,spec.seed,begin);
            continue;
        }
        if (!SafeRead(im.base+begin,bytes.data(),size)) {
            ++unavailable;
            Log("throwpath: unavailable label=%s seed=+0x%x reason=read_failed",spec.label,spec.seed);
            continue;
        }
        seen[emitted++]={begin,size};
        constexpr size_t chunk=192;
        constexpr char digits[]="0123456789abcdef";
        for (size_t offset=0;offset<size;offset+=chunk) {
            const auto count=std::min(chunk,size-offset);
            char hex[chunk*2+1]{};
            for (size_t j=0;j<count;++j) {
                const auto b=bytes[offset+j];
                hex[2*j]=digits[b>>4]; hex[2*j+1]=digits[b&15];
            }
            Log("throwpath: bytes label=%s rva=+0x%x range=%u captured=%u offset=%u n=%u hex=%s",
                spec.label,begin,static_cast<unsigned>(range),static_cast<unsigned>(size),static_cast<unsigned>(offset),
                static_cast<unsigned>(count),hex);
        }
    }
    Log("throwpath: end regions=%u unavailable=%u contact=unknown",emitted,unavailable);
}
namespace {
bool g_flightMode=false; // worker only
uint32_t g_flightNext=0;
unsigned g_flightEvent=0;
uint64_t g_flightFreshUntil=0;
FlightWire g_flightLatest{};
TrackWindow g_cloneTrack;          // the clone's own throws while flight capture is on
ThrowImpactFinder g_cloneFinder;
std::deque<ThrowImpact> g_cloneImpacts;
ThrowImpactFinder g_ownFinder;
std::deque<ThrowImpact> g_ownImpacts;
void LogFlight(const char* who,const TrackSample& row) {
    if (!g_throwProbe.load()) return;
    if (row.result==TrackResult::Point) Log("throwflight: %s %u at %llu ms %.3f %.3f %.3f",who,row.event,(unsigned long long)row.age,row.p.x,row.p.y,row.p.z);
    else Log("throwflight: %s %u ends at %llu ms after %u points (%d)",who,row.event,(unsigned long long)row.age,row.points,int(row.result));
}
void LogCloneTrack(const TrackSample& row) {
    LogFlight("clone",row);
    if (row.result!=TrackResult::Point || row.event!=g_cloneFinder.Launch()) return;
    if (auto hit=g_cloneFinder.Add(static_cast<uint32_t>(row.age),{row.p.x,row.p.y,row.p.z})) g_cloneImpacts.push_back(*hit);
}
void FlightEmit(unsigned event,uint64_t at,TrackPoint p) {
    g_flightEvent=event;
    if (!++g_flightNext) ++g_flightNext;
    const FlightXYZ v{p.x,p.y,p.z};
    g_flightLatest={0,g_flightNext,0,0,v,v};
    g_flightFreshUntil=at+250;
}
}
std::optional<FlightWire> ThrowFlightSample(uint64_t section,uint64_t now) {
    if (!g_flightMode || now>=g_flightFreshUntil) return {};
    auto sample=g_flightLatest;
    sample.section=section;
    return sample.Valid()?std::optional(sample):std::nullopt;
}
std::optional<ThrowImpact> TakeCloneImpact() {
    if (g_cloneImpacts.empty()) return {};
    auto i=g_cloneImpacts.front(); g_cloneImpacts.pop_front(); return i;
}
namespace {
void LogCode(const char* name,uintptr_t fn,size_t most) {
    const auto image=MainModule();
    DWORD64 owner=0;
    const auto* f=RtlLookupFunctionEntry(fn,&owner,nullptr);
    const size_t whole=f && owner==image.base && image.base+f->BeginAddress==fn ? f->EndAddress-f->BeginAddress : 0;
    const size_t size=std::min<size_t>(whole?whole:256,most);
    for (size_t at=0;at<size;at+=128) {
        uint8_t b[128]; const size_t n=std::min<size_t>(sizeof b,size-at);
        if (!SafeRead(fn+at,b,n)) { Log("nativecode: name=%s offset=%zu unreadable",name,at); break; }
        char hex[257]{};
        for (size_t i=0;i<n;++i) snprintf(hex+2*i,3,"%02x",b[i]);
        Log("nativecode: name=%s rva=+0x%llx size=%zu offset=%zu hex=%s",name,(unsigned long long)(fn-image.base),whole,at,hex);
    }
}
}
// What stopped the game, while `prueba` runs: every new place that raises an exception is kept with its callers, and
// the mod's own thread, which outlives the game's by a few seconds, writes it down. Faults the mod or the game
// handle show up too; the last ones before the log ends are the ones that matter.
namespace {
struct FaultNote { std::atomic<uintptr_t> at{0}; std::atomic<uint32_t> count{0}; std::atomic<bool> ready{false}; DWORD code=0,tid=0; uintptr_t data=0; uintptr_t calls[20]{}; };
FaultNote g_faultNotes[48];
void* g_faultWatch=nullptr;
void Callers(const CONTEXT& from,uintptr_t* out,size_t most) {
    __try {
        CONTEXT c=from;
        for (size_t i=0;i<most && c.Rip;++i) {
            DWORD64 base=0;
            auto* f=RtlLookupFunctionEntry(c.Rip,&base,nullptr);
            if (f) { void* h=nullptr; DWORD64 frame=0; RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,f,&c,&h,&frame,nullptr); }
            else { c.Rip=*reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp+=8; }
            out[i]=c.Rip;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
LONG CALLBACK FaultWatch(EXCEPTION_POINTERS* e) {
    const auto& r=*e->ExceptionRecord;
    // Not faults: C++ exceptions, thread names, debug output; and a full stack has no room for this.
    if (r.ExceptionCode==0xE06D7363 || (r.ExceptionCode>>29)==0x20474343u>>29 || r.ExceptionCode==0x406D1388 || r.ExceptionCode==0x40010006 ||
        r.ExceptionCode==0x4001000A || r.ExceptionCode==STATUS_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    const auto at=reinterpret_cast<uintptr_t>(r.ExceptionAddress);
    for (auto& n:g_faultNotes) {
        uintptr_t empty=0;
        const bool mine=n.at.compare_exchange_strong(empty,at?at:1);
        if (!mine && empty!=(at?at:1)) continue;
        ++n.count;
        if (mine) {
            n.code=r.ExceptionCode; n.tid=GetCurrentThreadId(); n.data=r.NumberParameters>1?r.ExceptionInformation[1]:0;
            Callers(*e->ContextRecord,n.calls,std::size(n.calls));
            n.ready=true;
        }
        break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
std::string CodePlace(uintptr_t a) {
    char b[80]; const auto image=MainModule();
    HMODULE m=nullptr; wchar_t path[MAX_PATH]{};
    if (a>=image.base && a<image.base+image.size) snprintf(b,sizeof b," +0x%llx",(unsigned long long)(a-image.base));
    else if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(a),&m) && GetModuleFileNameW(m,path,MAX_PATH)) {
        const wchar_t* n=wcsrchr(path,L'\\'); char file[40]{};
        for (size_t i=0;i+1<sizeof file && (n?n+1:path)[i];++i) file[i]=static_cast<char>((n?n+1:path)[i]);
        snprintf(b,sizeof b," %s+0x%llx",file,(unsigned long long)(a-reinterpret_cast<uintptr_t>(m)));
    } else snprintf(b,sizeof b," %llx",(unsigned long long)a);
    return b;
}
}
void FaultWatchStart() { if (!g_faultWatch) { g_faultWatch=AddVectoredExceptionHandler(1,FaultWatch); Log("faultwatch: %s",g_faultWatch?"on":"could not start"); } }
void FaultWatchStop() { if (g_faultWatch) { RemoveVectoredExceptionHandler(g_faultWatch); g_faultWatch=nullptr; } }
// A check of the game that failed (breakpoint 80000003): the words it was about to report, which it loads just before it.
static std::string AssertWords(uintptr_t at) {
    const auto image=MainModule(); uint8_t b[224]; std::string out;
    if (at<image.base+sizeof b || at>=image.base+image.size || !SafeRead(at-sizeof b,b,sizeof b)) return out;
    for (size_t i=0;i+7<=sizeof b;++i) {
        if ((b[i]&0xFB)!=0x48 || b[i+1]!=0x8D || (b[i+2]&0xC7)!=0x05) continue;   // lea r64, [rip+d]
        int32_t d; std::memcpy(&d,b+i+3,4);
        const uintptr_t t=at-sizeof b+i+7+d; char text[161]{};
        if (t<image.base || t+sizeof text>image.base+image.size || !SafeRead(t,text,sizeof text-1)) continue;
        size_t n=0; while (text[n]>=32 && text[n]<127) ++n;
        if (n>=4 && (!text[n])) { out+=" | "; out.append(text,n); }
    }
    return out;
}
void FaultWatchLog() {
    if (!g_faultWatch) return;
    for (auto& n:g_faultNotes) {
        if (!n.ready.exchange(false)) continue;
        std::string calls; for (auto c:n.calls) if (c) calls+=CodePlace(c);
        Log("faultwatch: code %08lx at%s data %llx thread %lu callers:%s",n.code,CodePlace(n.at).c_str(),(unsigned long long)n.data,n.tid,calls.c_str());
        if (n.code==0x80000003) Log("faultwatch: the game checked:%s",AssertWords(n.at).c_str());
    }
}
namespace {
uintptr_t g_meleeDecide=0;   // picks the melee move for a request (+0xE41B10 in 1.6), called by both our blow and the clone's
void LogRange(const char* name,uintptr_t at,size_t size) {
    const auto image=MainModule();
    for (size_t o=0;o<size;o+=128) {
        uint8_t b[128]; if (!SafeRead(at+o,b,sizeof b)) return;
        char hex[257]{}; for (size_t i=0;i<sizeof b;++i) snprintf(hex+2*i,3,"%02x",b[i]);
        Log("nativecode: name=%s rva=+0x%llx size=%zu offset=%zu hex=%s",name,(unsigned long long)(at-image.base),size,o,hex);
    }
}
}
// The throw of an object, from the call that decides it to the first moments of its flight: read only.
void CloneAimHookedAt(uintptr_t (&out)[2]);
void LogNativeCode(uintptr_t) {
    const auto image=MainModule();
    if (!g_lchTarget || g_lchTarget!=image.base+kThrowRefLaunch) { Log("nativecode: not the known throw code"); return; }
    std::set<uintptr_t> seen; std::vector<uintptr_t> callees;
    const auto dump=[&](const char* name,uintptr_t at,size_t most,bool follow) {
        DWORD64 base=0; const auto* f=RtlLookupFunctionEntry(at,&base,nullptr);
        if (!f || base!=image.base || !seen.insert(base+f->BeginAddress).second) return;
        const uintptr_t fn=base+f->BeginAddress; const size_t size=std::min<size_t>(f->EndAddress-f->BeginAddress,most);
        LogCode(name,fn,most);
        std::vector<uint8_t> b(size);
        if (!follow || size<5 || !SafeRead(fn,b.data(),size)) return;
        for (size_t i=0;i+5<=size;++i) if (b[i]==0xE8) {   // a call, if it lands on the start of a function
            int32_t d; std::memcpy(&d,&b[i+1],4); const uintptr_t to=fn+i+5+d;
            if (to<image.text || to>=image.text+image.textSize) continue;
            DWORD64 tb=0; const auto* t=RtlLookupFunctionEntry(to,&tb,nullptr);
            if (t && tb==image.base && tb+t->BeginAddress==to) callees.push_back(to);
        }
    };
    dump("throw-decides",image.base+kThrowRefResume,0x2000,true);
    dump("throw-launch",g_lchTarget,0x2000,true);
    dump("flight-step",image.base+kThrowStepRva,0x1000,false); dump("flight-motion",image.base+kThrowMotionStart,0x2000,false);
    int left=70;
    for (auto c:callees) { if (!left--) break; dump("throw-callee",c,0x500,false); }
    uintptr_t aim[2]{}; CloneAimHookedAt(aim);
    for (auto a:aim) if (a) dump("aim",a,0x800,false);
}
// Who takes Dina away. Tests 3, 5 and 12: her body and the wish to keep her 13 packages loaded went together, 100-300 ms
// after the spawn, and nothing in the log says who did it. Debug registers, armed before every spawn and until she is gone,
// note the callers of whatever drops the wish or kills her. Nothing in the game is changed.
// 0 her wish is removed (RemoveWantLoad); 1 the wish list lost her without it; 2 the call that kills a process, for hers;
// 3 her handle lost its process (armed once she exists; a move in memory writes there too and is not counted).
namespace {
uintptr_t KillFn() {
    const auto image=MainModule();
    const auto call=[&](uintptr_t at)->uintptr_t {
        const auto op=Read<uint8_t>(at); const auto d=Read<int32_t>(at+1);
        const uintptr_t to=op && *op==0xE8 && d?at+5+*d:0;
        return to>=image.text && to<image.text+image.textSize?to:0;
    };
    const uintptr_t native=NativeByName("kill-entity"), body=native?call(native+0x13):0;
    return body?call(body+0x134):0;
}
constexpr uint64_t kDinaSkel=CombatFnv("dina-player-skel");
bool TakeWant(const void* c,uint64_t* d) { d[1]=static_cast<const CONTEXT*>(c)->R8; return static_cast<const CONTEXT*>(c)->Rdx==kDinaSkel; }
std::atomic<uintptr_t> g_playerTable{0}, g_wishList{0}, g_wishEntry{0}, g_herNode{0};
// Runs in the exception handler: plain reads, guarded by RecordStack.
template<class T> T Raw(uintptr_t at) { return *reinterpret_cast<const T*>(at); }
bool TakeKill(const void* c,uint64_t* d) {
    const auto table=g_playerTable.load(), who=static_cast<uintptr_t>(static_cast<const CONTEXT*>(c)->Rcx);
    const auto id=who?Raw<uint32_t>(who+0x94):0u;   // seen with nobody there
    d[1]=id; return table && id && id==Raw<uint32_t>(table+16+8);
}
bool TakeList(const void*,uint64_t* d) {
    const auto list=g_wishList.load(), entry=g_wishEntry.load();
    const auto n=Raw<uint32_t>(list); const auto arr=Raw<uintptr_t>(list+8);
    for (uint32_t i=0;i<n && i<4096;++i) if (Raw<uintptr_t>(arr+8ull*i)==entry) return false;
    d[1]=n; return true;
}
bool TakeNode(const void*,uint64_t*) { return Raw<uintptr_t>(g_herNode.load()+8)==0; }
// LoadRegistry: wish lists at +0 and +168, each {u32 count, .., entry** at +8}; entry +8 = name id.
uintptr_t WantEntry(uintptr_t registry,uintptr_t* where=nullptr) {
    const auto reg=registry?Read<uintptr_t>(registry):std::nullopt;
    for (unsigned list:{0u,168u}) {
        const auto n=reg && *reg?Read<uint32_t>(*reg+list):std::nullopt; const auto arr=n?Read<uintptr_t>(*reg+list+8):std::nullopt;
        for (uint32_t i=0;arr && *arr && i<*n && i<4096;++i)
            if (const auto e=Read<uintptr_t>(*arr+8ull*i); e && *e && Read<uint64_t>(*e+8)==kDinaSkel) { if (where) *where=*reg+list; return *e; }
    }
    return 0;
}
const char* const kWatch[]={"her wish removed","her wish gone from the list","her kill called","her process gone"};
void WatchLog() {
    static std::set<uintptr_t> dumped;
    for (const auto& h:HwWatchStacks()) {
        const int kind=h.slot&3;
        std::string calls; for (auto c:h.callers) if (c) calls+=CodePlace(c);
        Log("watch: %s at%s thread %u callers:%s",kWatch[kind],CodePlace(h.at).c_str(),h.thread,calls.c_str());
        int left=8; const auto image=MainModule();
        for (auto c:h.callers) {
            DWORD64 base=0; const auto* f=c?RtlLookupFunctionEntry(c,&base,nullptr):nullptr;
            if (!f || base!=image.base) continue;
            if (dumped.insert(base+f->BeginAddress).second) LogCode("watch",base+f->BeginAddress,8192);
            if (!--left) break;
        }
    }
}
}
uint64_t MissingWishesSafe(uintptr_t registry,const uint64_t* sids,size_t n) {
    __try { return registry?MissingWishes(Raw<uintptr_t>(registry),sids,n):0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }   // unreadable: leave the list alone
}
// The region check is one call in the game's frame (+0x1B6DF0A calls +0x1AF6A70, which empties the list on a change). The
// two register restores after it are replaced by a jump here; they run in the stub, after ours.
namespace {
constexpr uint32_t kRegionCall=0x1B6DF0A, kRegionFn=0x1AF6A70;
constexpr uint8_t kRegionAfter[16]={0x48,0x8B,0xBC,0x24,0x60,0x01,0,0, 0x48,0x8B,0xB4,0x24,0x58,0x01,0,0};
uintptr_t g_regionTarget=0;
}
bool RegionHookInstall(void (*after)()) {
    if (g_regionTarget) return true;
    const auto image=MainModule(); const uintptr_t call=image.base+kRegionCall, at=call+5;
    const auto op=Read<uint8_t>(call); const auto d=Read<int32_t>(call+1); const auto code=Read<std::array<uint8_t,16>>(at);
    if (kRegionCall>=image.size || !op || *op!=0xE8 || !d || at+*d!=image.base+kRegionFn || !code || std::memcmp(code->data(),kRegionAfter,16)) {
        Log("region hook: another build of the game, not hooked"); return false;
    }
    uint8_t* slot=TrampolineSlot(at);
    if (!slot) return false;
    const auto stub=RegionStub(reinterpret_cast<uintptr_t>(after),at+16,kRegionAfter);
    std::memcpy(slot,stub.data(),stub.size());
    uint8_t jmp[14]={0xFF,0x25,0,0,0,0}; std::memcpy(jmp+6,&slot,8);
    if (!WriteCodeSafely(reinterpret_cast<void*>(at),jmp,sizeof jmp)) { Log("region hook: not written"); return false; }
    g_regionTarget=at; Log("region hook: installed"); return true;
}
namespace { bool g_deathWatch=false, g_deathSeen=false; unsigned long long g_deathSince=0; }
void DeathWatchArm(uintptr_t registry,uintptr_t removeWant,uintptr_t playerTable) {
    if (g_deathWatch) { HwWatchStop(); g_deathWatch=false; }
    FaultWatchStart();
    static bool once=false;
    if (!once) { once=true; LogCode("remove-want",removeWant,2048); }
    uintptr_t list=0; const auto entry=WantEntry(registry,&list); const auto kill=KillFn();
    if (!entry || !removeWant || !kill || list%4) { Log("watch: not armed (wish %d, remove %d, kill %d)",entry!=0,removeWant!=0,kill!=0); return; }
    g_playerTable=playerTable; g_wishList=list; g_wishEntry=entry; g_herNode=0;
    const auto slot=[](int kind,uintptr_t at,uint8_t len,bool run,bool (*take)(const void*,uint64_t*)) {
        HwWatchSlot s; s.addr=at; s.len=len; s.execute=run; s.writeOnly=true; s.stack=true; s.take=take; s.name=kWatch[kind]; return s;
    };
    std::string err;
    g_deathWatch=HwWatchArm({slot(0,removeWant,8,true,TakeWant),slot(1,list,4,false,TakeList),slot(2,kill,8,true,TakeKill)},err);
    g_deathSeen=false; g_deathSince=GetTickCount64();
    Log("watch: %s before the spawn (%s)",g_deathWatch?"armed":"NOT armed",err.c_str());
}
void DeathWatchFollow(uintptr_t node,bool present) {
    if (!g_deathWatch) return;
    if (present && !g_deathSeen && node) {
        g_deathSeen=true; g_herNode=node;
        HwWatchSlot s; s.addr=node+8; s.len=8; s.writeOnly=true; s.stack=true; s.take=TakeNode; s.name=kWatch[3];
        std::string err; const bool ok=HwWatchAdd(s,err); Log("watch: her handle %s (%s)",ok?"added":"NOT added",err.c_str());
    }
    WatchLog();
    // Gone, or never came: stop once the last hits are written down.
    if (!present && (g_deathSeen || GetTickCount64()-g_deathSince>10000)) {
        g_deathWatch=false; HwWatchStop(); WatchLog(); Log("watch: ended");
    }
}
bool ThrowIdBegin(bool flight) {
    if (!g_lchTarget) return false;
    std::lock_guard lock(g_throwIdMu);
    if (g_throwIdEpoch.load()) return false;
    const auto image = MainModule();
    if (!image.base || g_lchTarget < image.base || g_lchTarget - image.base != kThrowRefLaunch)
        return false;
    const auto peOff = Read<int32_t>(image.base + offsetof(IMAGE_DOS_HEADER, e_lfanew));
    if (!peOff || *peOff < 0 || size_t(*peOff) > image.size ||
        image.size - size_t(*peOff) < sizeof(IMAGE_NT_HEADERS)) return false;
    const auto pe = Read<IMAGE_NT_HEADERS>(image.base + *peOff);
    if (!pe || pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp != kThrowRefBuild)
        return false;
    const auto resume = image.base + kThrowRefResume;
    const auto site = InspectThrowSite(image.base, image.size, image.text, image.textSize,
                                       resume, g_lchTarget, SafeRead);
    const auto validation = Read<std::array<uint8_t, kThrowRefValidationCode.size()>>(image.base + kThrowRefValidation);
    if (site.state != ThrowSiteState::Direct || site.continuation != kThrowRefCallerCode ||
        !validation || *validation != kThrowRefValidationCode) return false;
    if (!InstallThrowEmit(image)) return false;
    if (!flight && !InstallThrowStep(image)) { RemoveThrowEmit(); return false; }
    if (flight && (g_stepTarget || g_stepInFlight.load())) { RemoveThrowEmit(); return false; }
    if (!flight) { g_throwStep.Reset(); g_stepLogged=0; g_stepCandidates=0; g_stepUnmatched=0;
        g_motionPairs=0; g_motionExpired=0; }
    g_flightMode=flight;
    g_flightOnly.store(flight,std::memory_order_relaxed);
    g_flightEvent=0;
    g_flightFreshUntil=0;
    g_cloneTrack=TrackWindow{}; g_cloneFinder=ThrowImpactFinder{}; g_cloneImpacts.clear();
    g_ownFinder=ThrowImpactFinder{}; g_ownImpacts.clear();
    g_throwCompare.Reset();
    g_compareLogged=0;
    g_throwRefResume.store(resume);
    g_throwEmitUnpaired.store(0);
    if (!++g_throwIdNextEpoch) ++g_throwIdNextEpoch;
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    g_throwContactSalt=uint64_t(q.QuadPart)^GetTickCount64()^uint64_t(g_throwIdNextEpoch);
    g_throwIdWindow.Begin(g_throwContactSalt);
    // The prior dispatcher was restored; InstallThrowEmit refused any outstanding callbacks.
    // This capture's epoch is still off, so current passive wrapper entries cannot append.
    g_throwContact.Reset();
    g_throwContactLogged=0;
    g_throwContactBase.store(image.base);
    g_throwContactText.store(image.text);
    g_throwContactEnd.store(image.text+image.textSize);
    g_throwPhysImage={image.base,image.text,image.rdata,image.size,image.textSize,image.rdataSize};
    g_throwPhysSeen={};
    g_throwIdBusy.store(0, std::memory_order_relaxed);
    g_throwIdEpoch.store(g_throwIdNextEpoch);
    return true;
}
namespace {
void LogThrowTrack(const TrackSample& row) {
    if (g_flightMode) {
        LogFlight("own",row);
        if (row.result==TrackResult::Point && row.event==g_ownFinder.Launch())
            if (auto hit=g_ownFinder.Add(static_cast<uint32_t>(row.age),{row.p.x,row.p.y,row.p.z})) g_ownImpacts.push_back(*hit);
        if (row.event==g_flightEvent && row.result==TrackResult::Point && row.points<=128 && row.age<2500) {
            g_flightLatest.sample=static_cast<uint16_t>(row.points);
            g_flightLatest.age=static_cast<uint16_t>(row.age);
            g_flightLatest.p={row.p.x,row.p.y,row.p.z};
            g_flightFreshUntil=GetTickCount64()+250;
        }
        return; // expire the last sample naturally; end of reference is not a physical impact
    }
    if (row.result==TrackResult::Point) {
        Log("throwid: track event=%u sample=%u age_ms=%llu pos=%.4f,%.4f,%.4f source=proc_130_candidate contact=unknown",
            row.event,row.points,(unsigned long long)row.age,row.p.x,row.p.y,row.p.z);
        return;
    }
    static constexpr const char* why[]{"point","limit","reference_changed","read_failed","invalid_xyz","capacity","stopped","no_valid_lease"};
    Log("throwid: track_end event=%u samples=%u skipped=%u age_ms=%llu reason=%s contact=unknown",
        row.event,row.points,row.skipped,(unsigned long long)row.age,why[static_cast<unsigned>(row.result)]);
}
}
namespace {
// `prueba`: the thrown object itself, read three times in its first moments, own and hers, to find where the game keeps
// its speed (the path below gives the speed to look for).
struct ProbeRow { unsigned event=0; int who=0, left=0; TrackLease lease{}; uint64_t at=0, next=0; };
ProbeRow g_probeRows[4];
void ProbeProjectile(unsigned event,int who,const TrackLease& lease,uint64_t at) {
    if (!g_throwProbe.load()) return;
    for (auto& r:g_probeRows) if (!r.left) { r={event,who,3,lease,at,at}; return; }
}
void HexLog(const char* what,unsigned event,int who,uint64_t age,const uint8_t* b,size_t size) {
    for (size_t o=0;o<size;o+=128) {
        char hex[257]{}; const size_t n=std::min<size_t>(128,size-o);
        for (size_t i=0;i<n;++i) snprintf(hex+2*i,3,"%02x",b[o+i]);
        Log("throwbytes: %s event=%u who=%d age_ms=%llu offset=%zu hex=%s",what,event,who,(unsigned long long)age,o,hex);
    }
}
void ProbeDrain() {
    static std::set<uintptr_t> dumped;
    static unsigned notes=0;
    for (auto& n:g_launchNotes) {
        if (n.state.load()!=2) continue;
        std::string calls; for (auto* c:n.calls) if (c) calls+=CodePlace(reinterpret_cast<uintptr_t>(c));
        Log("throwowner: launch %u is player %d's; named in self %u arg %u object %u, hand to player 0 %.2f m, player 1 %.2f m; callers:%s",
            ++notes,n.owner,n.e.self,n.e.arg,n.e.held,n.e.distance[0],n.e.distance[1],calls.c_str());
        if (notes<=8) {
            if (n.selfRead) HexLog("launcher",notes,n.owner,0,n.self,sizeof n.self);
            if (n.argRead) HexLog("argument",notes,n.owner,0,n.arg,sizeof n.arg);
        }
        int left=8; const auto image=MainModule();
        for (auto* c:n.calls) {
            DWORD64 base=0; const auto* f=c?RtlLookupFunctionEntry(reinterpret_cast<uintptr_t>(c),&base,nullptr):nullptr;
            if (!f || base!=image.base) continue;
            if (dumped.insert(base+f->BeginAddress).second) LogCode("throwcaller",base+f->BeginAddress,8192);
            if (!--left) break;
        }
        n.state=0;
    }
    static unsigned rows=0;
    for (auto& r:g_probeRows) {
        const auto now=GetTickCount64();
        if (!r.left || now<r.next) continue;
        static uint8_t b[0x1800];
        auto read=&SafeRead;
        if (rows>=24 || TrackValidate(r.lease,read)!=TrackRead::Ok || !SafeRead(r.lease.process,b,sizeof b)) { r.left=0; continue; }
        ++rows; --r.left; r.next=now+100;
        HexLog("object",r.event,r.who,now-r.at,b,sizeof b);
    }
}
}
std::optional<ThrowImpact> TakeOwnImpact() {
    if (g_ownImpacts.empty()) return {};
    auto i=g_ownImpacts.front(); g_ownImpacts.pop_front(); return i;
}
void SetThrowPlayers(uintptr_t own,uintptr_t clone) {
    g_cloneSid=clone?Read<uint64_t>(clone+0xC0).value_or(0):0;
    int k=0;
    for (uintptr_t p:{own,clone}) {
        const auto node=p?Read<uintptr_t>(p+0x80):std::nullopt; const auto id=p?Read<uint32_t>(p+0x94):std::nullopt;
        g_throwNode[k]=node.value_or(0); g_throwPid[k]=id.value_or(0); ++k;
    }
}
std::optional<ThrowLanding> OwnThrowLanding(unsigned maxAgeMs) {
    LogLandings();
    std::lock_guard lock(g_landMu);
    return g_ownLanding && GetTickCount64()-g_ownLandingAt<maxAgeMs?g_ownLanding:std::nullopt;
}
void SetPartnerLanding(const ThrowLanding& l) {
    std::lock_guard lock(g_landMu);
    // Sent again and again for a second: taken once.
    if (g_partnerLandingSeen==l.n && GetTickCount64()-g_partnerLandingAt<3000) return;
    g_partnerLandingSeen=l.n; g_partnerLandingAt=GetTickCount64(); g_partnerLanding=l;
}
void ThrowProbe(bool on) { g_throwProbe=on; }
bool ThrowProbing() { return g_throwProbe.load(); }
void ThrowIdDrain(bool end) {
    if (end) g_throwIdEpoch.store(0);
    std::array<ThrowIdRecord, ThrowIdWindow::kCap> pending{};
    size_t n = 0;
    uint64_t salt = 0;
    unsigned dropped = 0;
    {
        std::lock_guard lock(g_throwIdMu);
        g_throwIdWindow.Drain([&](auto row, auto key) { pending[n++] = row; salt = key; });
        dropped = g_throwIdWindow.Dropped();
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& r = pending[i];
        if (g_flightMode) {
            if (!end && r.kind==ThrowIdKind::Launch && r.emitted.count==1 && !r.emitted.dropped) {
                const auto& e=r.emitted.rows[0];
                const auto now=GetTickCount64();
                if (e.lease && e.launchRead==TrackRead::Ok && e.at<=now && now-e.at<250 && r.context==1) {
                    ProbeProjectile(r.seq,1,e.lease,e.at);
                    g_cloneFinder.Start(r.seq);   // measured here, never sent
                    g_cloneFinder.Add(0,{e.atEmit.x,e.atEmit.y,e.atEmit.z});
                    g_cloneTrack.Arm(r.seq,e.at,e.lease,LogCloneTrack);
                    Log("throwsync: clone launch start=%.3f,%.3f,%.3f",e.atEmit.x,e.atEmit.y,e.atEmit.z);
                } else if (e.lease && e.launchRead==TrackRead::Ok && e.at<=now && now-e.at<250 && r.context==0) {
                    ProbeProjectile(r.seq,0,e.lease,e.at);
                    g_ownFinder.Start(r.seq);
                    g_ownFinder.Add(0,{e.atEmit.x,e.atEmit.y,e.atEmit.z});
                    Log("throwsync: own launch start=%.3f,%.3f,%.3f",e.atEmit.x,e.atEmit.y,e.atEmit.z);
                    FlightEmit(r.seq,e.at,e.atEmit);
                    g_throwTrack.Arm(r.seq,e.at,e.lease,LogThrowTrack);
                }
            }
            continue;
        }
        Log("throwid: event=%u kind=%s at_ms=%llu context=%d self_token=%016llx arg_token=%016llx arg_shape=%s return_token=%016llx return_shape=%s identity=unverified",
            r.seq, r.kind == ThrowIdKind::Launch ? "launch" : "release", (unsigned long long)r.at, r.context,
            (unsigned long long)ThrowIdToken(r.self, salt), (unsigned long long)ThrowIdToken(r.arg, salt),
            r.kind == ThrowIdKind::Launch ? ThrowIdShape(r.arg) : "not_captured",
            (unsigned long long)ThrowIdToken(r.result, salt), ThrowIdShape(r.result));
        if (r.kind != ThrowIdKind::Launch) continue;
        auto refLog = [&](const char* phase, const ThrowRef& ref) {
            const char* states[]{"skipped", "unreadable", "empty", "stale", "changed", "valid"};
            const char* players[]{"unknown", "yes", "no"};
            const char* type = ref.state != ThrowRefState::Valid || !ref.type ? "unknown" :
                ref.type == kPlayerTypeId ? "player" : "other";
            Log("throwid: ref event=%u phase=%s state=%s slot0=%s type=%s id_token=%016llx type_token=%016llx",
                r.seq, phase, states[static_cast<unsigned>(ref.state)], players[static_cast<unsigned>(ref.player)], type,
                (unsigned long long)ThrowIdToken(ref.id, salt),
                (unsigned long long)ThrowIdToken(ref.type, salt));
        };
        refLog("before", r.before);
        refLog("after", r.after);
        Log("throwid: ref_pair event=%u same_process_and_id=%s projectile=unverified", r.seq,
            !r.comparable ? "unknown" : r.unchanged ? "yes" : "no");
        Log("throwid: emit event=%u scope=%s count=%u dropped=%u",r.seq,r.emitScope ? "yes" : "no",
            r.emitted.count,r.emitted.dropped);
        for (unsigned j=0;j<r.emitted.count;++j) {
            const auto& e=r.emitted.rows[j];
            refLog("emit",e.ref);
            Log("throwid: emit_compare event=%u ordinal=%u held_ref=%s",r.seq,j+1,
                e.held==EmitMatch::Same ? "same" : e.held==EmitMatch::Different ? "different" : "unknown");
        }
        if (!end && r.emitted.count==1 && !r.emitted.dropped) {
            const auto& e=r.emitted.rows[0];

            if (e.launchRead==TrackRead::Ok)
                Log("throwid: track event=%u sample=emit age_ms=0 pos=%.4f,%.4f,%.4f source=proc_130_candidate contact=unknown",
                    r.seq,e.atEmit.x,e.atEmit.y,e.atEmit.z);
            g_throwTrack.Arm(r.seq,e.at,e.lease,LogThrowTrack);
        }
        const auto image = MainModule();
        const auto site = InspectThrowSite(image.base, image.size, image.text, image.textSize,
                                           r.resume, g_lchTarget, SafeRead);
        if (site.state == ThrowSiteState::Direct) {
            static constexpr char digits[] = "0123456789abcdef";
            char hex[kThrowContinuation * 2 + 1]{};
            for (size_t j = 0; j < site.continuation.size(); ++j) {
                hex[2 * j] = digits[site.continuation[j] >> 4];
                hex[2 * j + 1] = digits[site.continuation[j] & 0xf];
            }
            Log("throwid: site event=%u resume_rva=+0x%x direct_target=launch code_after=%s",
                r.seq, site.resumeRva, hex);
        } else if (site.state == ThrowSiteState::Outside) {
            Log("throwid: site event=%u outside_game_text", r.seq);
        } else {
            Log("throwid: site event=%u resume_rva=+0x%x direct_target=%s", r.seq, site.resumeRva,
                site.state == ThrowSiteState::Unreadable ? "unreadable" : "unverified");
        }
    }
    if (end) { RemoveThrowStep(); RemoveThrowEmit(); }
    if (!g_flightMode) { DrainThrowContact(end); DrainThrowStep(end); }
    if (end) {
        g_throwTrack.Stop(GetTickCount64(),LogThrowTrack);
        if (g_flightMode) { g_flightMode=false; g_flightFreshUntil=0; return; }
        Log("throwid: end dropped_capacity=%u dropped_busy=%u emit_unpaired=%u",
            dropped,g_throwIdBusy.load(),g_throwEmitUnpaired.load());
    } else {
        g_throwTrack.Poll(GetTickCount64(),SafeRead,LogThrowTrack);
        if (g_flightMode) g_cloneTrack.Poll(GetTickCount64(),SafeRead,LogCloneTrack);
        ProbeDrain();
    }
}
uint32_t PlayerThrows(int index) { return index >= 0 && index < 2 ? g_throws[index].load() : 0; }
void ThrowHookHits(uint32_t& release, uint32_t& launch) { release = g_throwHits[0].load(); launch = g_throwHits[1].load(); }
void ThrowContextHits(uint32_t (&out)[2][3]) {
    for (int kind = 0; kind < 2; ++kind)
        for (int ctx = 0; ctx < 3; ++ctx)
            out[kind][ctx] = g_throwContextHits[kind][ctx].load(std::memory_order_relaxed);
}

// Clone aim without a camera (2026-10-19). Player aim rays come from the player's camera manager
// (index Player+21800 / +21796) through sub_141B1AFB0 + unprojection; camera manager 1 has no live
// camera, so player 1's aim read back a constant direction and the aim override did nothing. Two
// aim queries are answered for player 1 from the other player's aim instead:
//   sub_140C6E800(aimComp, out): aim direction through the reticle (camera-get-dir-through-reticle)
//   sub_140C6F020(aimComp, out): aim ray, out+0 u16 0x101, out+0x10 origin, out+0x20 direction
// aimComp+0 is the player. Other players go to the game's own code.
namespace {
using AimFn = uint64_t (*)(uint64_t comp, uint64_t out);
uint8_t* g_aimDirTramp = nullptr; uint8_t* g_aimRayTramp = nullptr;
uint8_t g_aimDirSaved[13], g_aimRaySaved[13];
uintptr_t g_aimDirTarget = 0, g_aimRayTarget = 0;
std::atomic<bool> g_cloneAimOn{false};
std::atomic<float> g_aimDx{0}, g_aimDy{0}, g_aimDz{1}, g_eyeX{0}, g_eyeY{0}, g_eyeZ{0};
std::atomic<uint32_t> g_aimHits{0};
std::atomic<float> g_ownRay[6]{};   // start, direction
std::atomic<unsigned long long> g_ownRayAt{0};
void CloneAimFlat(float& dx,float& dz) { dx=g_aimDx.load(); dz=g_aimDz.load(); }
// Aim trace: who asks for a player's aim and camera while someone aims, ours against hers. What asks for ours and
// never for hers is where the slope of her arms gets lost. Read only.
enum AimAsk { kAskDir, kAskRay, kAskCam, kAskCam2 };
struct AimCaller { std::atomic<uint64_t> key{0}; std::atomic<uint32_t> n[2]{}; bool dumped = false; uint32_t logged[2]{}; };
AimCaller g_aimCallers[256];
std::atomic<bool> g_aimTrace{false};
void NoteAimCaller(AimAsk kind, uintptr_t from, int player) {
    if (!g_aimTrace.load(std::memory_order_relaxed) || player < 0 || player > 1 || !from) return;
    const uint64_t key = (uint64_t(kind) << 60) | from;
    for (size_t i = 0, at = (from * 0x9E3779B97F4A7C15ull) >> 56; i < std::size(g_aimCallers); ++i, at = (at + 1) & 255) {
        uint64_t empty = 0;
        if (g_aimCallers[at].key.compare_exchange_strong(empty, key) || empty == key) { ++g_aimCallers[at].n[player]; return; }
    }
}
int AimCompPlayerIndex(uint64_t comp) {
    __try { uintptr_t pl = *reinterpret_cast<uintptr_t*>(comp); return pl ? *reinterpret_cast<int*>(pl + 21800) : -1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
uint64_t HookedAimDir(uint64_t comp, uint64_t out) {
    NoteAimCaller(kAskDir, reinterpret_cast<uintptr_t>(_ReturnAddress()), AimCompPlayerIndex(comp));
    if (g_cloneAimOn.load() && out && AimCompPlayerIndex(comp) == 1) {
        float* o = reinterpret_cast<float*>(out);
        o[0] = g_aimDx.load(); o[1] = g_aimDy.load(); o[2] = g_aimDz.load(); o[3] = 0.f;
        ++g_aimHits;
        return out;
    }
    return reinterpret_cast<AimFn>(g_aimDirTramp)(comp, out);
}
uint64_t HookedAimRay(uint64_t comp, uint64_t out) {
    NoteAimCaller(kAskRay, reinterpret_cast<uintptr_t>(_ReturnAddress()), AimCompPlayerIndex(comp));
    if (g_cloneAimOn.load() && out && AimCompPlayerIndex(comp) == 1) {
        *reinterpret_cast<uint16_t*>(out) = 0x101;
        float* org = reinterpret_cast<float*>(out + 0x10);
        float* dir = reinterpret_cast<float*>(out + 0x20);
        org[0] = g_eyeX.load(); org[1] = g_eyeY.load(); org[2] = g_eyeZ.load(); org[3] = 1.f;
        dir[0] = g_aimDx.load(); dir[1] = g_aimDy.load(); dir[2] = g_aimDz.load(); dir[3] = 0.f;
        ++g_aimHits;
        return out;
    }
    const uint64_t r = reinterpret_cast<AimFn>(g_aimRayTramp)(comp, out);
    if (out && AimCompPlayerIndex(comp) == 0) {   // where our own ray starts, for her to throw at the same spot
        const float* o = reinterpret_cast<const float*>(out);
        for (int i = 0; i < 3; ++i) { g_ownRay[i] = o[4 + i]; g_ownRay[3 + i] = o[8 + i]; }
        g_ownRayAt = GetTickCount64();
    }
    return r;
}
} // namespace
bool CloneAimHooksInstall(uintptr_t dirFn, uintptr_t rayFn) {
    if (g_aimDirTarget) return true;
    // mov [rsp+18h],rbx; push rdi; sub rsp,440h (both functions)
    static const uint8_t expect[13] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x81, 0xEC, 0x40, 0x04, 0x00, 0x00};
    if (!InstallTrampoline(dirFn, expect, sizeof(expect), reinterpret_cast<void*>(&HookedAimDir), g_aimDirSaved, g_aimDirTramp)) {
        Log("clone aim hooks: prologue changed, not hooking"); return false;
    }
    g_aimDirTarget = dirFn;
    if (InstallTrampoline(rayFn, expect, sizeof(expect), reinterpret_cast<void*>(&HookedAimRay), g_aimRaySaved, g_aimRayTramp)) g_aimRayTarget = rayFn;
    Log("clone aim hooks: player 1's aim direction%s answered from the other player's aim", g_aimRayTarget ? " and aim ray" : "");
    return true;
}
void SetCloneAim(bool on, float dx, float dy, float dz, float ex, float ey, float ez) {
    g_aimDx = dx; g_aimDy = dy; g_aimDz = dz; g_eyeX = ex; g_eyeY = ey; g_eyeZ = ez; g_cloneAimOn = on;
}
void CloneAimHookedAt(uintptr_t (&out)[2]) { out[0] = g_aimRayTarget; out[1] = g_aimDirTarget; }
uint32_t CloneAimHits() { return g_aimHits.load(); }
void AimTrace(bool on) { g_aimTrace = on; }
// One new code dump per call, so writing it down never costs a visible pause.
void AimTraceLog(bool counts) {
    static const char* const kAsk[] = {"direction", "ray", "camera", "camera2"};
    const auto image = MainModule(); static std::set<uintptr_t> done; static int left = 45;
    if (counts) for (auto& c : g_aimCallers) if (const auto key = c.key.load()) {
        const uint32_t own = c.n[0].load(), hers = c.n[1].load();
        if (own == c.logged[0] && hers == c.logged[1]) continue;
        c.logged[0] = own; c.logged[1] = hers;
        Log("aimask: %s from%s own %u clone %u", kAsk[key >> 60], CodePlace(key & ~(15ull << 60)).c_str(), own, hers);
    }
    for (int pass = 0; pass < 2 && left > 0; ++pass) for (auto& c : g_aimCallers) {
        const auto key = c.key.load(); const uintptr_t from = key & ~(15ull << 60); const auto kind = key >> 60;
        if (!key || c.dumped || (pass == 0 && kind >= kAskCam)) continue;
        c.dumped = true;
        if (from < image.base || from >= image.base + image.size) continue;
        const uintptr_t rva = from - image.base;
        if (kind >= kAskCam && (rva < 0xA80000 || rva > 0xE80000)) continue;   // the player's own code; not HUD, sound or effects
        DWORD64 base = 0; const auto* f = RtlLookupFunctionEntry(from, &base, nullptr);
        if (!f || base != image.base || !done.insert(base + f->BeginAddress).second) continue;
        --left; LogCode("aimask", base + f->BeginAddress, 6144);
        return;
    }
}
// The start and direction of a bullet (exe 687DF976 +0x117E2A0): camera ray + recoil + random spread, start moved up to
// the muzzle; out: start, direction without the spread, direction. Seen live 2026-12-22: it asked for the aim ray twice
// for our two shots and twice for hers. The shooter is found as the function itself does (+0xDA5C20 with its 2nd argument).
namespace {
constexpr uint32_t kFireRay = 0x117E2A0, kFireRayOwner = 0xDA5C20;
using FireRayFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, float*, float*, float*);
uint8_t* g_fireRayTramp = nullptr; uint8_t g_fireRaySaved[14]; uintptr_t g_fireRayTarget = 0;
std::atomic<bool> g_exactShots{true};
ShotRayLog g_ownShotRays; ShotRayBook g_partnerShotRays;
std::mutex g_shotNoteMu; std::deque<CloneShotNote> g_shotNotes;
int FireRayShooter(uint64_t gun, uint64_t spec) {
    __try {
        if (*reinterpret_cast<int*>(spec + 0x8C) != 1 && *reinterpret_cast<int*>(spec + 0x90) != 1) return -1;   // not along a player's camera
        const uintptr_t pl = reinterpret_cast<uintptr_t (*)(uint64_t)>(g_fireRayTarget - kFireRay + kFireRayOwner)(gun);
        return pl ? *reinterpret_cast<int*>(pl + 21800) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool ReadLine(const float* start, const float* dir, float (&out)[6]) {
    __try { for (int i = 0; i < 3; ++i) { out[i] = start[i]; out[3 + i] = dir[i]; } return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool WriteLine(float* start, float* plain, float* dir, const float (&in)[6]) {
    __try { for (int i = 0; i < 3; ++i) { start[i] = in[i]; dir[i] = in[3 + i]; if (plain) plain[i] = in[3 + i]; } return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
uint64_t HookedFireRay(uint64_t a, uint64_t gun, uint64_t spec, uint64_t muzzle, uint64_t given, float* start, float* plain, float* dir) {
    const uint64_t r = reinterpret_cast<FireRayFn>(g_fireRayTramp)(a, gun, spec, muzzle, given, start, plain, dir);
    if (!start || !dir) return r;
    const int who = FireRayShooter(gun, spec);
    float l[6];
    if ((who != 0 && who != 1) || !ReadLine(start, dir, l)) return r;
    const Vec3 from{l[0], l[1], l[2]}, to{l[3], l[4], l[5]};
    const uint64_t now = GetTickCount64();
    if (who == 0) { g_ownShotRays.Note(now, from, to); return r; }
    CloneShotNote n; n.from = from; n.dir = to;
    if (g_exactShots.load()) if (const auto ray = g_partnerShotRays.Take(now)) {
        n.seq = ray->seq;
        n.fromOff = Distance(from, ray->from);
        n.degOff = std::acos(std::clamp(to.x * ray->dir.x + to.y * ray->dir.y + to.z * ray->dir.z, -1.f, 1.f)) * 57.29578f;
        if (n.fromOff < 15.f) {   // she stands far from them for a moment: her own aim, rather than a shot out of nowhere
            const float in[6] = {ray->from.x, ray->from.y, ray->from.z, ray->dir.x, ray->dir.y, ray->dir.z};
            n.replaced = WriteLine(start, plain, dir, in);
            if (n.replaced) { n.from = ray->from; n.dir = ray->dir; }
        }
    }
    std::lock_guard lk(g_shotNoteMu);
    if (g_shotNotes.size() < 32) g_shotNotes.push_back(n);
    return r;
}
} // namespace
bool FireRayHookInstall() {
    if (g_fireRayTarget) return true;
    // mov rax,rsp; push rbx; push rsi; push rdi; push r12; push r13; push r14; push r15
    static const uint8_t expect[14] = {0x48, 0x8B, 0xC4, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
    static const uint8_t ask[] = {0x49, 0x8B, 0xCD, 0xE8};   // mov rcx,r13; call Player from the gun's owner
    const auto image = MainModule(); const uintptr_t at = image.base + kFireRay, call = image.base + 0x117E339;
    if (kFireRay + 933 >= image.size) return false;
    const auto code = Read<std::array<uint8_t, 14>>(at); const auto c = Read<std::array<uint8_t, 4>>(call); const auto d = Read<int32_t>(call + 4);
    if (!code || std::memcmp(code->data(), expect, 14) || !c || std::memcmp(c->data(), ask, 4) || !d || call + 8 + *d != image.base + kFireRayOwner) {
        Log("shotray: not the known code, her shots follow the aim only"); return false;
    }
    g_fireRayTarget = at;   // before the jump is in: the hook uses it
    if (!InstallTrampoline(at, expect, sizeof expect, reinterpret_cast<void*>(&HookedFireRay), g_fireRaySaved, g_fireRayTramp)) { g_fireRayTarget = 0; Log("shotray: could not hook"); return false; }
    Log("shotray: the line of each bullet is read here and repeated by the clone");
    return true;
}
namespace {
void LogCodeAt(const char* name, uintptr_t inside, size_t most, std::set<uintptr_t>& done) {   // the whole function an address lies in
    const auto image = MainModule(); DWORD64 base = 0;
    const auto* f = inside >= image.base && inside < image.base + image.size ? RtlLookupFunctionEntry(inside, &base, nullptr) : nullptr;
    if (f && base == image.base && done.insert(base + f->BeginAddress).second) LogCode(name, base + f->BeginAddress, most);
}
}
void LogCodeOnce(const char* name, uintptr_t inside, size_t most) { static std::set<uintptr_t> done; LogCodeAt(name, inside, most, done); }   // script context
void SetFrameTask(void (*fn)()) { g_frameTask = fn; }
// Whether a native is one of the game's switches that take nothing and count for one frame, by its whole code: it must be
// player-block-melee-prompts byte for byte, but for the addresses, the name of the request and nothing else.
bool OneFrameSwitch(const char* name) {
    const uintptr_t known = NativeByName("player-block-melee-prompts"), at = NativeByName(name);
    const auto a = known ? Read<std::array<uint8_t, 123>>(known) : std::nullopt, b = at ? Read<std::array<uint8_t, 123>>(at) : std::nullopt;
    if (!a || !b || !PromptSwitch("player-block-melee-prompts")) return false;
    static constexpr struct { int from, n; } skip[] = {{0x11, 4}, {0x1B, 4}, {0x23, 4}, {0x3D, 8}, {0x5C, 4}, {0x67, 4}};
    for (int i = 0; i < 123; ++i) {
        bool out = false; for (const auto& s : skip) out |= i >= s.from && i < s.from + s.n;
        if (!out && (*a)[i] != (*b)[i]) return false;
    }
    return true;
}
// Whether a player's melee prompts are on: their controller's own answer (melee-prompts-on? is player+0x3108 ->vf[358](0,
// true), its code read in 881646d6). The clone's is "no" while she is not in a move: nobody presses anything for her here.
namespace {
constexpr size_t kPromptsSlot = 0x358;
std::atomic<uintptr_t> g_promptsAt{0}, g_promptsWas{0}, g_promptsHer{0};
std::atomic<unsigned long long> g_promptsHide{0}, g_promptsFree{0};
struct PromptsAsker { std::atomic<uintptr_t> from{0}; std::atomic<uint32_t> n{0}, on{0}; } g_promptsAskers[8];
uint64_t HookedPromptsOn(uintptr_t ctl, uintptr_t a, uintptr_t b, uintptr_t c) {
    ++g_inside;
    const uintptr_t from = reinterpret_cast<uintptr_t>(COOP_RETURN_ADDRESS());
    uint64_t r = reinterpret_cast<uint64_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t)>(g_promptsWas.load())(ctl, a, b, c);
    if (ctl && ctl == g_promptsHer.load()) {
        for (auto& k : g_promptsAskers) {
            uintptr_t z = 0;
            if (k.from.load() == from || k.from.compare_exchange_strong(z, from) || z == from) { ++k.n; if (r & 0xFF) ++k.on; break; }
        }
        const auto now = GetTickCount64();
        if (now < g_promptsHide.load() && now >= g_promptsFree.load()) r &= ~uint64_t(0xFF);
    }
    --g_inside;
    return r;
}
}
void ClonePromptsFree(unsigned ms) { g_promptsFree = GetTickCount64() + ms; }
void HideClonePrompts(uintptr_t clone, bool hide) {
    static bool tried = false;
    const auto image = MainModule();
    const auto inImage = [&](uintptr_t at) { return at >= image.base && at + 8 <= image.base + image.size; };
    const uintptr_t ctl = Read<uintptr_t>(clone + 0x3108).value_or(0);
    if (!std::exchange(tried, true)) {
        const uintptr_t native = NativeByName("melee-prompts-on?");
        const auto code = native ? Read<std::array<uint8_t, 75>>(native) : std::nullopt;
        static const uint8_t field[] = {0x48, 0x8B, 0x88, 0x08, 0x31, 0x00, 0x00}, call[] = {0xFF, 0x90, 0x58, 0x03, 0x00, 0x00};
        const bool known = code && std::search(code->begin(), code->end(), std::begin(field), std::end(field)) != code->end() && std::search(code->begin(), code->end(), std::begin(call), std::end(call)) != code->end();
        const uintptr_t vt = ctl ? Read<uintptr_t>(ctl).value_or(0) : 0;
        const uintptr_t was = known && inImage(vt + kPromptsSlot) ? Read<uintptr_t>(vt + kPromptsSlot).value_or(0) : 0;
        if (was >= image.text && was < image.text + image.textSize) {
            const uintptr_t mine = reinterpret_cast<uintptr_t>(&HookedPromptsOn);
            g_promptsWas = was;
            if (WriteCodeSafely(reinterpret_cast<void*>(vt + kPromptsSlot), &mine, 8)) g_promptsAt = vt + kPromptsSlot;
        }
        Log("cloneprompts: %s (code %d, +0x%llx)", g_promptsAt ? "her controller's answer is ours" : "not the known code, left alone", known ? 1 : 0, (unsigned long long)(was ? was - image.base : 0));
    }
    if (!g_promptsAt) return;
    g_promptsHer = ctl;
    g_promptsHide = hide ? GetTickCount64() + 300 : 0;
    static std::set<uintptr_t> done; static unsigned long long next = 0; static int rows = 0;
    if (const auto now = GetTickCount64(); now >= next && rows < 40) {   // who asks: the code that draws them is among these
        next = now + 5000;
        for (auto& k : g_promptsAskers) if (const uintptr_t from = k.from.load(); from && k.n) {
            ++rows; Log("cloneprompts: asked from +0x%llx %u times, on %u of them", (unsigned long long)(from - image.base), k.n.exchange(0), k.on.exchange(0));
            if (done.size() < 4) LogCodeAt("prompts-asker", from, 3072, done);
        }
    }
}
// The byte one of the two switches sets: lea rcx,[rip+d] at +0E of its native.
uintptr_t PromptSwitch(const char* native) {
    const uintptr_t at = NativeByName(native);
    const auto op = at ? Read<std::array<uint8_t, 3>>(at + 0xE) : std::nullopt; const auto d = at ? Read<int32_t>(at + 0x11) : std::nullopt;
    if (!op || !d || (*op)[0] != 0x48 || (*op)[1] != 0x8D || (*op)[2] != 0x0D) return 0;
    const uintptr_t to = at + 0x15 + *d; const auto image = MainModule();
    return to >= image.base && to < image.base + image.size ? to : 0;
}
// Who writes her place: armed for a moment when none of our ways of writing it held (core/glide.h PlaceProbe). Mod thread.
namespace { unsigned long long g_placeWatchUntil = 0; bool g_placeWatchCode = true; }
void PlaceWatchStart(uintptr_t place, uintptr_t second, bool code) {
    if (HwWatchArmed() || g_placeWatchUntil) return;
    HwWatchSlot s; s.addr = place; s.len = 8; s.writeOnly = true; s.name = second ? "the first" : "her place"; s.stack = true; g_placeWatchCode = code;
    std::string err; std::vector<HwWatchSlot> all{s}; if (second) { s.addr = second; s.name = "the second"; all.push_back(s); }
    if (HwWatchArm(all, err)) { g_placeWatchUntil = GetTickCount64() + 600; Log("placewatch: on for 600 ms"); }
    else Log("placewatch: not armed: %s", err.c_str());
}
void PlaceWatchTick() {
    if (!g_placeWatchUntil || GetTickCount64() < g_placeWatchUntil) return;
    g_placeWatchUntil = 0;
    const auto hits = HwWatchStacks();
    for (const auto& l : HwWatchReport()) Log("placewatch: %s", l.c_str());
    std::set<uintptr_t> done; int left = g_placeWatchCode ? 12 : 0;
    for (const auto& h : hits) {
        std::string calls; for (auto c : h.callers) if (c) calls += CodePlace(c);
        Log("placewatch: written at%s callers:%s", CodePlace(h.at).c_str(), calls.c_str());
        for (const uintptr_t at : {h.at, h.callers[0], h.callers[1]}) if (at && left > 0) { const size_t n = done.size(); LogCodeAt("placewatch", at, 4096, done); left -= done.size() != n; }
    }
}
// The game starts a scene's animation on a character with the event 'play-animation' (log d92a1464: event +0 its id, +28h a
// pointer to a block, +34h the type of that argument, 17h; block +0 the animation's name, +F0h the spot it is tied to). When the
// story's Dina gets one while armed, her own handler runs first and then the clone is sent the same block by the game's own
// send function, at once, because the block lives on the sender's stack. Sent from nobody, and without the script's name.
namespace {
constexpr size_t kEventSlot = 0xF0;
std::atomic<uintptr_t> g_relayAt{0}, g_relayWas{0}, g_relayNode{0};   // the clone's handle: the game moves characters in memory
std::atomic<uint32_t> g_relayDina{0}, g_relayClone{0};   // ids
std::atomic<unsigned long long> g_relayUntil{0};
std::atomic<uintptr_t> g_relaySend{0};
std::atomic<int> g_relaySent{0}; std::atomic<bool> g_relayBroke{false};
struct EventArg { uint64_t v; uint32_t pad, type; };
int SendPlayAnimation(uintptr_t fn, uintptr_t to, uint64_t id, uintptr_t block) {
    __try {
        alignas(16) uint8_t out[32] = {};
        alignas(16) uint64_t from[2] = {0, 0}, dest[2] = {*reinterpret_cast<uint64_t*>(to + 128), *reinterpret_cast<uint32_t*>(to + 148)};
        EventArg a1{block, 0, 0x17}, a2{}, a3{}, a4{};
        reinterpret_cast<void (*)(void*, void*, uint64_t, void*, void*, void*, void*, void*)>(fn)(out, from, id, dest, &a1, &a2, &a3, &a4);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void RelayAnimation(uintptr_t ev) {
    constexpr uint64_t id = 0x55359E1822896248ull;   // FNV-1a "play-animation"
    if (Read<uint64_t>(ev).value_or(0) != id) return;
    const uintptr_t node = g_relayNode.load(), at = node ? Read<uintptr_t>(node + 8).value_or(0) : 0;
    const uintptr_t clone = at && Read<uint32_t>(at + 148).value_or(0) == g_relayClone.load() ? at : 0, block = Read<uintptr_t>(ev + 0x28).value_or(0);
    const uint32_t type = Read<uint32_t>(ev + 0x34).value_or(0);
    const uint64_t anim = block ? Read<uint64_t>(block).value_or(0) : 0;
    if (!clone || type != 0x17 || !anim || g_relayBroke.load()) { Log("scenehelp: an animation of hers was not given to the clone (type %x, %016llx)", type, (unsigned long long)anim); return; }
    // +90h names the state script the animation belongs to (log feac64d3: ss-wat-freeway-checkpoint-boost-1). With it the clone
    // would be one more actor of that script, and after the help the story did not go on. Hers is a copy without that name.
    alignas(16) uint8_t own[0x180];
    const bool copied = SafeRead(block, own, sizeof own);
    uint64_t script = 0; if (copied) { std::memcpy(&script, own + 0x90, 8); std::memset(own + 0x90, 0, 8); }
    SetPlayerOverride(clone);
    const int ok = g_relaySend && copied ? SendPlayAnimation(g_relaySend, clone, id, reinterpret_cast<uintptr_t>(own)) : 0;
    SetPlayerOverride(0);
    if (ok) ++g_relaySent; else g_relayBroke = true;
    static int rows = 0;
    Log("scenehelp: %016llx given to the clone too, without its script %016llx: %s", (unsigned long long)anim, (unsigned long long)script, ok ? "sent" : "FAULT");
    if (rows++ < 4) {
        std::string hex; char b[24];
        for (int i = 0; i < 44; ++i) { snprintf(b, sizeof b, " %llx", (unsigned long long)Read<uint64_t>(block + i * 8).value_or(0)); hex += b; }
        Log("scenehelp: block:%s", hex.c_str());
    }
}
uint64_t HookedDinaEvent(uintptr_t self, uintptr_t ev, uint64_t c, uint64_t d) {
    ++g_inside;
    const uint64_t r = reinterpret_cast<uint64_t (*)(uintptr_t, uintptr_t, uint64_t, uint64_t)>(g_relayWas.load())(self, ev, c, d);
    if (self && GetTickCount64() < g_relayUntil.load() && Read<uint32_t>(self + 148).value_or(0) == g_relayDina.load()) RelayAnimation(ev);
    --g_inside;
    return r;
}
}
void SceneRelayArm(uintptr_t dina, uintptr_t clone, uintptr_t send) {
    g_relaySend = send;
    static bool tried = false;
    if (dina && !std::exchange(tried, true)) {
        const auto image = MainModule();
        const uintptr_t at = Read<uintptr_t>(dina).value_or(0) + kEventSlot;
        const uintptr_t was = at >= image.base && at + 8 <= image.base + image.size ? Read<uintptr_t>(at).value_or(0) : 0;
        if (was >= image.text && was < image.text + image.textSize) {
            const uintptr_t mine = reinterpret_cast<uintptr_t>(&HookedDinaEvent);
            g_relayWas = was;
            if (WriteCodeSafely(reinterpret_cast<void*>(at), &mine, 8)) g_relayAt = at;
        }
        Log("scenehelp: %s (+0x%llx)", g_relayAt ? "her animations are heard" : "not the known shape, left alone", (unsigned long long)(was ? was - image.base : 0));
    }
    const auto id = [](uintptr_t p) { return p ? Read<uint32_t>(p + 148).value_or(0) : 0u; };
    g_relayDina = id(dina); g_relayClone = id(clone); g_relayNode = clone ? Read<uintptr_t>(clone + 128).value_or(0) : 0; g_relayUntil = dina ? GetTickCount64() + 500 : 0;
}
int SceneRelayTake() {
    static bool told = false;
    if (g_relayBroke.load()) return std::exchange(told, true) ? 0 : -1;
    return g_relaySent.exchange(0);
}
void SetExactShots(bool on) { g_exactShots = on; }
ShotRayLog& OwnShotRays() { return g_ownShotRays; }
ShotRayBook& PartnerShotRays() { return g_partnerShotRays; }
bool TakeCloneShotNote(CloneShotNote& out) {
    std::lock_guard lk(g_shotNoteMu);
    if (g_shotNotes.empty()) return false;
    out = g_shotNotes.front(); g_shotNotes.pop_front(); return true;
}
bool OwnAimRay(float (&out)[6], unsigned maxAgeMs) {
    const auto at = g_ownRayAt.load();
    if (!at || GetTickCount64() - at > maxAgeMs) return false;
    for (int i = 0; i < 6; ++i) { out[i] = g_ownRay[i].load(); if (!std::isfinite(out[i])) return false; }
    return true;
}

std::string LevelListenerSkips() { return "add " + std::to_string(g_addSkips.load()) + ", remove " + std::to_string(g_remSkips.load()); }

// Raw pad -> joypad slot copy (sub_14158F710; slot, raw pad, slot index), run every frame for
// every slot by the slot filler (sub_141397A40). For slot 3 (player 1) the clone drive swaps in
// the other player's stick on a copy of the raw pad; its buttons are cleared (they drive shared
// action groups and crashed the game with two players, 07:50). Writes made from outside the
// frame were overwritten before the copy (10:21).
namespace {
using RawCopyFn = uint64_t (*)(uint64_t slot, uint64_t raw, uint64_t idx);
uint8_t* g_rawTramp = nullptr;
uint8_t g_rawSaved[18];
uintptr_t g_rawTarget = 0;
std::atomic<bool> g_rawOn{false};
std::atomic<float> g_rawX{0}, g_rawY{0}, g_rawRX{0}, g_rawRY{0};
std::atomic<uint64_t> g_rawHeld{0};
std::atomic<uint32_t> g_rawHits{0};
uint64_t HookedRawCopy(uint64_t slot, uint64_t raw, uint64_t idx) {
    // Slot 3 is the clone's: she never gets this PC's own raw pad. With the drive off (partner in another section,
    // link down) the copy is a neutral pad; it used to fall through to raw pad 0, so the hidden clone aimed, swung
    // and dodged with the host's own LT / X / LB (PC A 10-21 10:18, crash in FindMeleeMove at rva 0xE3E817 seconds after).
    if (static_cast<uint32_t>(idx) == 3 && raw && g_rawTarget) {
        bool on = g_rawOn.load();
        alignas(16) static thread_local uint8_t buf[0x540];
        bool ok = false;
        __try { std::memcpy(buf, reinterpret_cast<void*>(raw), sizeof(buf)); ok = true; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ok) {
            float x = on ? g_rawX.load() : 0.f, y = on ? g_rawY.load() : 0.f;
            for (int off : {0x00, 0x10}) { std::memcpy(buf + off, &x, 4); std::memcpy(buf + off + 4, &y, 4); }
            float rx = on ? g_rawRX.load() : 0.f, ry = on ? g_rawRY.load() : 0.f;   // right stick: the clone's camera (aim turn)
            for (int off : {0x08, 0x18}) std::memcpy(buf + off, &rx, 4);
            for (int off : {0x0C, 0x1C}) std::memcpy(buf + off, &ry, 4);
            // Button masks: +0x518 pressed this frame, +0x520 released, +0x528 held (sub_140399320).
            // Only the allowlisted bits the other PC holds (SetCloneRawButtons); edges from the last copy.
            static thread_local uint64_t prevHeld = 0;
            // Bit 63 is set on every live pad (padbits log, 10:52); keep the base pad's value.
            uint64_t base = 0; std::memcpy(&base, buf + 0x528, 8);
            uint64_t held = (on ? g_rawHeld.load() : 0) | (base & 0x8000000000000000ull);
            uint64_t pressed = held & ~prevHeld, released = prevHeld & ~held;
            std::memset(buf + 0x518, 0, 0x20);
            std::memcpy(buf + 0x518, &pressed, 8); std::memcpy(buf + 0x520, &released, 8); std::memcpy(buf + 0x528, &held, 8);
            // Triggers: analog at +0x4F0 (LT) / +0x4F4 (RT), digital bits 0x200 / 0x2000 in the masks
            // (measured with the virtual pad, 2026-10-19). The copy is raw pad 0, the host's own pad:
            // without this the host's triggers reached the clone.
            float lt = (held & 0x200) ? 1.f : 0.f, rt = (held & 0x2000) ? 1.f : 0.f;
            std::memcpy(buf + 0x4F0, &lt, 4); std::memcpy(buf + 0x4F4, &rt, 4);
            prevHeld = held;
            ++g_rawHits;
            return reinterpret_cast<RawCopyFn>(g_rawTramp)(slot, reinterpret_cast<uint64_t>(buf), idx);
        }
    }
    return reinterpret_cast<RawCopyFn>(g_rawTramp)(slot, raw, idx);
}
} // namespace

bool RawCopyHookInstall(uintptr_t target) {
    if (g_rawTarget) return true;
    // push rbx; push r13; sub rsp,178h; then mov rax,[rip+d] (stack cookie). In the 1.6 exe (687DF976) the same
    // function, with the same 42 instructions, has a 16-byte smaller frame: sub rsp,168h.
    static const uint8_t prefixApril[11] = {0x40, 0x53, 0x41, 0x55, 0x48, 0x81, 0xEC, 0x78, 0x01, 0x00, 0x00};
    static const uint8_t prefix16[11]    = {0x40, 0x53, 0x41, 0x55, 0x48, 0x81, 0xEC, 0x68, 0x01, 0x00, 0x00};
    size_t stolen = InstallRipMovTrampolineEx(target, prefixApril, sizeof(prefixApril), reinterpret_cast<void*>(&HookedRawCopy), g_rawTramp, g_rawSaved);
    if (stolen != 18)
        stolen = InstallRipMovTrampolineEx(target, prefix16, sizeof(prefix16), reinterpret_cast<void*>(&HookedRawCopy), g_rawTramp, g_rawSaved);
    if (stolen != 18) {
        Log("rawcopy hook: prologue changed, not hooking");
        return false;
    }
    g_rawTarget = target;
    Log("rawcopy hook: raw pad -> slot copy hooked (slot 3 = clone)");
    return true;
}
void SetCloneRawStick(bool on, float x, float y) { g_rawX = x; g_rawY = y; g_rawOn = on; }
void SetCloneRawRightStick(float x, float y) { g_rawRX = x; g_rawRY = y; }
void SetCloneRawButtons(uint64_t held) { g_rawHeld = held; }
void SetPlayerOverride(uintptr_t player) {
    if (!player) {
        const uintptr_t fiber = RunningFiber(), own = g_drainFiber.load() == fiber ? g_drainOwn.load() : 0;
        if (own) g_playerOverride.Set(fiber, own); else g_playerOverride.Clear(fiber);
        return;
    }
    __try { *reinterpret_cast<uint8_t*>(player + 0x32) = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}   // as GetPlayer() marks the one it hands out
    if (!g_playerOverride.Set(RunningFiber(), player)) Log("player override: no room, natives act on player 0");
}
void SetScriptAsker(uintptr_t fn) { g_scriptAsker = fn; }
void ScriptForEnd() { g_forScript = nullptr; }
void ScriptForLeave() { g_forLeave = true; }
// Whose hand is tied to what she opens (core/reach.h TieFor). Both functions run in the game's own job threads.
namespace {
struct ArmCode { uintptr_t rva; uint8_t head[15]; size_t whole, field; uint8_t reads[7]; const char* name; };
constexpr ArmCode kArmCode[2] = {   // how each begins, and where it reads whose body it is (log aef13b37)
    {0xED3BD0, {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57}, 12, 0x76, {0x48, 0x8B, 0x81, 0x40, 0x02, 0x00, 0x00}, "the tied hand"},
    {0x7B4FB0, {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20}, 15, 0x44, {0x48, 0x8B, 0xB1, 0x50, 0x02, 0x00, 0x00}, "the goals"}};
using ArmFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
uint8_t* g_armOn[2]{}; std::atomic<uintptr_t> g_armAt[2]{};
std::atomic<uintptr_t> g_tiePlayers{0}; std::atomic<size_t> g_tiePos{0}; std::atomic<uint64_t> g_tieThing{0}; std::atomic<bool> g_tieAlone{false}; std::atomic<unsigned long long> g_tieUntil{0};
struct TieSeen { uintptr_t what = 0; uint32_t id = 0; int whose = 0, did = 0, arm = 0, joint = 0; float thing = 0, us = 0, her = 0; unsigned times = 0; }; TieSeen g_ties[16]; unsigned g_tieN = 0; std::mutex g_tieMu; std::atomic<unsigned> g_goalsOurs{0}, g_goalsLeft{0};
bool TieRead(uintptr_t at, void* to, size_t n) { __try { std::memcpy(to, reinterpret_cast<const void*>(at), n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool TieWrite(uintptr_t at, const BodyHandle& h) { __try { *reinterpret_cast<uint64_t*>(at) = h.node; *reinterpret_cast<uint32_t*>(at + 8) = h.id; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool TiePlace(const BodyHandle& h, float (&p)[3]) {
    uintptr_t proc = 0; uint32_t id = 0; if (!h.node || !TieRead(h.node + 8, &proc, 8) || !proc || !TieRead(proc + 0x94, &id, 4) || id != h.id) return false;
    return TieRead(proc + g_tiePos, p, sizeof p);
}
void LookAtTie(uintptr_t self) {
    const uintptr_t players = g_tiePlayers; BodyHandle whose, what, us, her; if (!players || !TieRead(self + 0x240, &whose, 12) || !TieRead(self + 0x250, &what, 12) || !TieRead(players, &us, 12) || !TieRead(players + 16, &her, 12)) return;
    const bool ours = whose.Is(us); if (!ours) return;
    float thing[3], at[3], mine[3], hers[3]; std::memset(thing, 0, sizeof thing); const uint64_t t = g_tieThing; const uint32_t bits[2] = {static_cast<uint32_t>(t), static_cast<uint32_t>(t >> 32)}; std::memcpy(&thing[0], &bits[0], 4); std::memcpy(&thing[2], &bits[1], 4);
    if (!TiePlace(what, at) || !TiePlace(us, mine)) return;
    const auto away = [&](const float (&p)[3]) { return std::hypot(p[0] - at[0], p[2] - at[2]); }; const float fromThing = away(thing), fromUs = away(mine), fromHer = TiePlace(her, hers) ? away(hers) : 99.f;
    const Tie tie = TieFor(ours, fromThing, fromUs, fromHer); if (tie != Tie::Leave) TieWrite(self + 0x240, tie == Tie::Hers ? her : BodyHandle{});   // for as long as that process lives: it lets go by itself
    uint32_t id = 0; TieRead(self + 0x94, &id, 4); std::lock_guard lk(g_tieMu); unsigned i = 0; while (i < g_tieN && !(g_ties[i].what == self && g_ties[i].id == id && g_ties[i].whose == ours)) ++i;
    if (i == g_tieN) { if (i == std::size(g_ties)) return; ++g_tieN; auto& s = g_ties[i]; s = {self, id, ours, static_cast<int>(tie), 0, 0, fromThing, fromUs, fromHer, 0}; TieRead(self + 0x260, &s.arm, 4); TieRead(self + 0x264, &s.joint, 4); }
    ++g_ties[i].times;
}
uintptr_t HookedTie(uintptr_t self, uintptr_t b, uintptr_t c, uintptr_t d) {
    if (GetTickCount64() < g_tieUntil.load(std::memory_order_relaxed)) LookAtTie(self);
    return reinterpret_cast<ArmFn>(g_armOn[0])(self, b, c, d);
}
uintptr_t HookedGoals(uintptr_t job, uintptr_t b, uintptr_t c, uintptr_t d) {
    if (GetTickCount64() < g_tieUntil.load(std::memory_order_relaxed)) {
        BodyHandle whose, us; if (TieRead(job + 0x250, &whose, 12) && TieRead(g_tiePlayers, &us, 12) && whose.Is(us)) { ++g_goalsOurs; if (g_tieAlone) { ++g_goalsLeft; return 0; } }   // as it does itself when that body is gone
    }
    return reinterpret_cast<ArmFn>(g_armOn[1])(job, b, c, d);
}
void InstallArmCode() {
    const auto image = MainModule();
    for (int i = 0; i < 2; ++i) {
        const auto& k = kArmCode[i]; const uintptr_t at = image.base + k.rva; uint8_t head[15], reads[7];
        const bool same = k.rva + 0x100 < image.size && TieRead(at, head, sizeof head) && TieRead(at + k.field, reads, sizeof reads) && !std::memcmp(head, k.head, k.whole) && !std::memcmp(reads, k.reads, sizeof reads);
        uint8_t* t = same ? TrampolineSlot(at) : nullptr; if (!t) { Log("tie: %s: %s", k.name, same ? "no room" : "another code than expected, not used"); continue; }
        uint8_t copy[32]; const uint8_t jump[6] = {0xFF, 0x25}; const uintptr_t back = at + k.whole; std::memcpy(copy, head, k.whole); std::memcpy(copy + k.whole, jump, 6); std::memcpy(copy + k.whole + 6, &back, 8);
        std::memcpy(t, copy, k.whole + 14); FlushInstructionCache(GetCurrentProcess(), t, k.whole + 14); g_armOn[i] = t;
        uint8_t to[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; const auto mine = reinterpret_cast<uintptr_t>(i ? &HookedGoals : &HookedTie); std::memcpy(to + 2, &mine, 8);
        if (WriteCodeSafely(reinterpret_cast<void*>(at), to, sizeof to)) { g_armAt[i] = at; Log("tie: %s: seen", k.name); } else Log("tie: %s: could not be written", k.name);
    }
}
} // namespace
void HandTie(uintptr_t players, size_t pos, float x, float z, bool alone) {
    static bool tried = false; if (!players) return;
    uint32_t bits[2]; std::memcpy(&bits[0], &x, 4); std::memcpy(&bits[1], &z, 4); g_tiePlayers = players; g_tiePos = pos; g_tieThing = bits[0] | static_cast<uint64_t>(bits[1]) << 32; g_tieAlone = alone;
    if (!std::exchange(tried, true)) InstallArmCode();
    g_tieUntil = GetTickCount64() + 400;
}
std::vector<std::string> HandTieSaid() {
    std::vector<std::string> v; char b[240]; static const char* const did[] = {"left as it is", "given to her", "given to nobody"}; std::lock_guard lk(g_tieMu);
    for (unsigned i = 0; i < g_tieN; ++i) { const auto& s = g_ties[i]; snprintf(b, sizeof b, "a hand of %s (arm %d, joint %d), %.2f m from what she opens, %.2f from us, %.2f from her: %s, x%u", s.whose ? "OURS" : "hers", s.arm, s.joint, s.thing, s.us, s.her, did[s.did], s.times); v.push_back(b); }
    g_tieN = 0; snprintf(b, sizeof b, "%zu hands; the goals: ours %u times, left out %u", v.size(), g_goalsOurs.exchange(0), g_goalsLeft.exchange(0)); v.push_back(b); return v;
}
void HandTieRemove() { g_tieUntil = 0; for (int i = 0; i < 2; ++i) if (const uintptr_t at = g_armAt[i].exchange(0)) WriteCodeSafely(reinterpret_cast<void*>(at), kArmCode[i].head, 12); }
void ScriptFor(uintptr_t (*instance)(), uintptr_t (*clone)(), unsigned ms) {
    g_forScript = nullptr;
    for (auto& s : g_forSeen) { s.native = 0; s.times = 0; s.named = false; }
    if (!g_forAnimate) for (const auto& e : NativeRegistry()) {
        if (e.id == CombatFnv("animate_")) g_forAnimate = e.obj;
        for (size_t i = 0; i < std::size(kPadNatives); ++i) if (e.id == CombatFnv(kPadNatives[i].name)) g_forPad[i] = e.obj;
    }
    g_forLeave = false;
    g_forCalls = 0; g_forClone = clone; g_forUntil = GetTickCount64() + ms; g_forScript = instance;
}
unsigned ScriptForCalls(std::vector<ScriptCall>* list) {
    if (list) for (auto& s : g_forSeen) if (const uintptr_t n = s.native.load()) list->push_back({n, s.times.load(), s.named.load()});
    return g_forCalls.load();
}
void SetOwnPlayerSource(uintptr_t (*fn)()) { g_ownPlayerSource = fn; }
void SetCloneFacing(bool on, float yaw, uint32_t rotOffset) { g_faceYaw = yaw; g_faceRotOff = rotOffset; g_faceOn = on; }
uint32_t CloneRawHits() { return g_rawHits.load(); }

bool UserIdHookInstall(uintptr_t setUserId) {
    if (g_uidTarget) return true;
    static const uint8_t prefix[10] = {0x40, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x48};
    if (InstallRipMovTrampolineEx(setUserId, prefix, sizeof(prefix), reinterpret_cast<void*>(&HookedSetUserId), g_uidTramp, g_uidSaved) != 17) {
        Log("userid hook: prologue changed, not hooking");
        return false;
    }
    g_uidTarget = setUserId;
    Log("userid hook: Process::SetUserId hooked");
    return true;
}
void SetUserIdFix(uint64_t id) { g_userIdFix = id; }

void SetDemeanorOverride(uintptr_t npc, int demeanor) { if (npc != g_demNpc.load()) g_demGameAsked = -1; g_demNpc = npc; g_demWant = demeanor; }
int DemeanorGameAsked() { return g_demGameAsked.load(); }
uint32_t DemeanorOverrides(uintptr_t* lastCaller) { if (lastCaller) *lastCaller = g_demLastCaller.load(); return g_demOverrides.load(); }

bool VoxRequestHookInstall(uintptr_t target) {
    if (g_voxInstalled || !target) return g_voxInstalled;
    // mov [rsp+18h],rbx; push rbp; push rsi; push rdi; push r12; push r13; push r14
    static const uint8_t expect[14] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedVoxRequest), g_voxSaved, g_voxTramp)) {
        Log("vox hook: prologue changed, not hooking");
        return false;
    }
    g_voxTarget = target;
    g_voxInstalled = true;
    Log("vox hook: VoxController request (sub_140331A80) hooked");
    return true;
}

bool DialogFactsHookInstall(uintptr_t target, uintptr_t lockFn, uintptr_t unlockFn, uintptr_t keys, uintptr_t speakerFn) {
    g_factsSpeaker = speakerFn;
    if (g_factsInstalled || !target || !lockFn || !unlockFn || !keys) return g_factsInstalled;
    std::memcpy(g_speakerKeys, reinterpret_cast<void*>(keys), sizeof(g_speakerKeys));
    g_factsLock = lockFn; g_factsUnlock = unlockFn;
    // mov [rsp+10h],rbx; push rbp; push rsi; push rdi; push r12; push r13; push r14
    static const uint8_t expect[14] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedDialogFacts), g_factsSaved, g_factsTramp)) {
        Log("dialog facts hook: prologue changed, not hooking");
        return false;
    }
    g_factsTarget = target;
    g_factsInstalled = true;
    Log("dialog facts hook: sub_1403172A0 hooked (speaker keys %016llx..)", static_cast<unsigned long long>(g_speakerKeys[0]));
    return true;
}

void SetSpeakerMap(uint64_t from, uint64_t to) {
    std::lock_guard lk(g_dlgMu);
    for (auto& e : g_speakerMap) if (e.first == from) { e.second = to; return; }
    g_speakerMap.push_back({from, to});
}
void ClearSpeakerMap() { std::lock_guard lk(g_dlgMu); g_speakerMap.clear(); }
void SetDialogLog(bool on) { g_dlgLog = on; }

bool BumpHookInstall(uintptr_t target) {
    if (g_bumpInstalled || !target) return g_bumpInstalled;
    // mov r11,rsp; push rbp; push rdi; push r14; push r15; lea rbp,[r11-57h]
    static const uint8_t expect[] = {0x4C, 0x8B, 0xDC, 0x55, 0x57, 0x41, 0x56, 0x41, 0x57, 0x49, 0x8D, 0x6B, 0xA9};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedBump), g_bumpSaved, g_bumpTramp)) {
        Log("bump hook: prologue changed, not hooking");
        return false;
    }
    g_bumpTarget = target;
    g_bumpInstalled = true;
    Log("bump hook: player bump sender hooked");
    return true;
}
void SetNoBumpProcessId(uint32_t id) { g_noBumpId = id; }
uint64_t BumpsSkipped() { return g_bumpsSkipped.load(); }

void RunInScriptContext(std::function<void()> fn) {
    std::lock_guard lk(g_mu);
    g_queue.push_back({std::move(fn), true, 2});
    g_pending = true;
    g_scriptPending = true;
}

bool PhaseHookInstall(uintptr_t taskUpdate) {
    if (g_phaseInstalled || !taskUpdate) return g_phaseInstalled;
    static const uint8_t expect[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20};
    if (std::memcmp(reinterpret_cast<void*>(taskUpdate), expect, sizeof(expect)) != 0) {
        Log("phase hook: GameTaskGraphMgr::Update prologue changed, not hooking");
        return false;
    }
    g_phaseTramp = TrampolineSlot(taskUpdate);
    if (!g_phaseTramp) return false;
    std::memcpy(g_phaseTramp, reinterpret_cast<void*>(taskUpdate), kPhaseStolen);
    uint8_t back[14] = {0xFF, 0x25, 0, 0, 0, 0};
    uintptr_t ret = taskUpdate + kPhaseStolen;
    std::memcpy(back + 6, &ret, 8);
    std::memcpy(g_phaseTramp + kPhaseStolen, back, sizeof(back));
    uint8_t jmp[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    auto h = reinterpret_cast<uintptr_t>(&HookedTaskUpdate);
    std::memcpy(jmp + 2, &h, 8);
    std::memcpy(g_phaseSaved, reinterpret_cast<void*>(taskUpdate), kPhaseStolen);
    WriteCodeSafely(reinterpret_cast<void*>(taskUpdate), jmp, sizeof(jmp));   // threads may be running these bytes (code_patch.h)
    g_phaseTarget = taskUpdate;
    g_phaseInstalled = true;
    Log("phase hook: GameTaskGraphMgr::Update hooked");
    return true;
}

bool FiberHookInstall(uintptr_t getPlayer, uintptr_t playerHandle) {
    if (g_installed || !getPlayer || !playerHandle) return g_installed;
    // Calls inside GetPlayer: +0x13 IsDebug, +0x21 SlotHas(14), +0x34 SlotGet(14, &v).
    const uint8_t* p = reinterpret_cast<const uint8_t*>(getPlayer);
    if (p[0x13] != 0xE8 || p[0x21] != 0xE8 || p[0x34] != 0xE8) { Log("fiber hook: GetPlayer layout changed"); return false; }
    g_isDebug = reinterpret_cast<IsDebugFn>(CallTarget(getPlayer + 0x13));
    g_slotHas = reinterpret_cast<SlotHasFn>(CallTarget(getPlayer + 0x21));
    g_slotGet = reinterpret_cast<SlotGetFn>(CallTarget(getPlayer + 0x34));
    g_target = getPlayer;
    g_handle = playerHandle;

    uint8_t jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};           // jmp [rip+0]; dq target
    auto dst = reinterpret_cast<uintptr_t>(&HookedGetPlayer);
    std::memcpy(jmp + 6, &dst, 8);
    std::memcpy(g_saved, reinterpret_cast<void*>(getPlayer), sizeof(g_saved));
    // Job threads call GetPlayer all the time: a plain memcpy here tore the instruction under one of
    // them on a hot reload (PC A, 10-20 05:26, crash at GetPlayer+0).
    if (!WriteCodeSafely(reinterpret_cast<void*>(getPlayer), jmp, sizeof(jmp))) { Log("fiber hook: GetPlayer patch not written (threads stayed inside)"); return false; }
    g_installed = true;
    Log("fiber hook: GetPlayer redirected");
    return true;
}

// Facing through the game's own turn (2026-10-19). player-force-facing/f (native 0xC8CF20 ->
// sub_140DB63B0) sets a global flag (0x40FC87E, through the setting system) and a direction
// (0x40FC880). The movement controller update sub_140C31230(ctl, request) -> sub_140C31340 reads
// them and uses that direction as its desired facing ([ctl+0x1B0]); ctl+280 is the player. So for
// player 1 only, set both around her controller's update: the game turns her with its own animations
// (a raw rotation write put her in an A-pose, owner 12:10).
namespace {
uint8_t* g_faceTramp = nullptr;
uint8_t g_faceSaved[12];
uintptr_t g_faceTarget = 0, g_faceFlag = 0, g_faceDir = 0, g_faceStore = 0;
std::atomic<bool> g_faceStoredMode{false};
std::atomic<uintptr_t> g_facePlayer{0};
std::atomic<bool> g_faceForceOn{false};
std::atomic<float> g_faceX{0}, g_faceZ{1};
std::atomic<uint32_t> g_faceCalls1{0}, g_faceCallsOther{0};
std::pair<std::atomic<uintptr_t>, std::atomic<uintptr_t>> g_faceSeen[4];
std::atomic<uint32_t> g_faceNested{0};
thread_local bool t_faceForcing = false;
// Player updates run on parallel job threads: while her update has the global set, player 0's
// controller on another thread read it too and turned toward her target (13:36, PC B: its own body
// went -3.10 -> -0.18 with the force on). So the two updates take turns. Bounded spin (2 ms) so a
// fiber switch inside an update can never freeze the game; g_faceSpinMiss counts give-ups.
std::atomic<bool> g_faceLock{false};
// facediff: one forced update, diffing player 0 and its controller around it (what leaks).
std::atomic<uintptr_t> g_otherCtl{0}, g_otherPl{0}, g_herCtl{0}, g_herPl{0};
std::atomic<int> g_faceDiffReq{0};
constexpr size_t kDiffPl = 0x5800, kDiffCtl = 0x800;
void DiffLog(const char* what, const uint8_t* a, const uint8_t* b, size_t n) {
    std::string out; int cnt = 0;
    for (size_t o = 0; o + 4 <= n; o += 4) if (std::memcmp(a + o, b + o, 4) != 0) {
        if (++cnt <= 48) { float fa, fb; std::memcpy(&fa, a + o, 4); std::memcpy(&fb, b + o, 4); char t[64]; snprintf(t, sizeof(t), " +%zx(%.3g->%.3g)", o, fa, fb); out += t; }
    }
    Log("facediff: %s %d dwords changed:%s", what, cnt, out.c_str());
}
std::atomic<uint32_t> g_faceSpinMiss{0};
uintptr_t SafeQword(uintptr_t a) { __try { return *reinterpret_cast<uintptr_t*>(a); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }
bool FaceLockAcquire() {
    LARGE_INTEGER f, t0, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    for (;;) {
        bool exp = false;
        if (g_faceLock.compare_exchange_weak(exp, true, std::memory_order_acquire)) return true;
        YieldProcessor();
        QueryPerformanceCounter(&t);
        if ((t.QuadPart - t0.QuadPart) * 1000 > f.QuadPart * 2) { ++g_faceSpinMiss; return false; }
    }
}
thread_local uint8_t t_faceOldFlag = 0;
thread_local float t_faceOldDir[4] = {};
using Fwd2 = uint64_t (*)(uint64_t, uint64_t);
uint64_t HookedFaceCtl(uint64_t ctl, uint64_t req) {
    uintptr_t pl = 0;
    __try { pl = ctl ? *reinterpret_cast<uintptr_t*>(ctl + 280) : 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    for (auto& s : g_faceSeen) { uintptr_t z = 0; if (s.first.load() == ctl) break; if (s.first.compare_exchange_strong(z, ctl)) { s.second = pl; break; } }
    uintptr_t want = g_facePlayer.load();
    if (!want || pl != want) {
        ++g_faceCallsOther;
        // Another player's controller running while hers has the force set (nested): give it the
        // game's own values (12:5x: PC B's own player stopped turning with the force on).
        if (t_faceForcing) {
            ++g_faceNested;
            auto* flag = reinterpret_cast<uint8_t*>(g_faceFlag); auto* dir = reinterpret_cast<float*>(g_faceDir);
            uint8_t mine = *flag; float myDir[4]; std::memcpy(myDir, dir, sizeof(myDir));
            *flag = t_faceOldFlag; std::memcpy(dir, t_faceOldDir, sizeof(t_faceOldDir));
            t_faceForcing = false;
            uint64_t r = reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
            t_faceForcing = true;
            *flag = mine; std::memcpy(dir, myDir, sizeof(myDir));
            return r;
        }
        g_otherCtl = ctl; g_otherPl = pl;
        // Stored mode sets no global, so other controllers need not wait for hers.
        if (!g_faceForceOn.load() || g_faceStoredMode.load()) return reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
        bool locked = FaceLockAcquire();
        uint64_t r = reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
        if (locked) g_faceLock.store(false, std::memory_order_release);
        return r;
    }
    ++g_faceCalls1;
    g_herCtl = ctl; g_herPl = pl;
    if (!g_faceForceOn.load()) return reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
    // Stored mode (A/B for the leak): no global at all. sub_140C34C80(ctl, dir) is how the
    // controller keeps its last desired facing ([ctl+0x890] bound frame, [ctl+0x8E0] = 1); standing
    // without a move request, sub_140C31340 faces that stored direction.
    if (g_faceStoredMode.load() && g_faceStore) {
        alignas(16) float d[4] = {g_faceX.load(), 0.f, g_faceZ.load(), 0.f};
        reinterpret_cast<void (*)(uint64_t, const float*)>(g_faceStore)(ctl, d);
        return reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
    }
    auto* flag = reinterpret_cast<uint8_t*>(g_faceFlag);
    auto* dir = reinterpret_cast<float*>(g_faceDir);
    bool locked = FaceLockAcquire();
    uint8_t oldFlag = *flag; float oldDir[4]; std::memcpy(oldDir, dir, sizeof(oldDir));
    t_faceOldFlag = oldFlag; std::memcpy(t_faceOldDir, oldDir, sizeof(oldDir));
    float d[4] = {g_faceX.load(), 0.f, g_faceZ.load(), 0.f};
    std::memcpy(dir, d, sizeof(d)); *flag = 1;
    t_faceForcing = true;
    static uint8_t s_pl[kDiffPl], s_ctl[kDiffCtl], s_pl2[kDiffPl], s_ctl2[kDiffCtl];
    uintptr_t dPl = g_otherPl.load(), dCtl = g_otherCtl.load();
    bool diff = g_faceDiffReq.load() > 0 && dPl && dCtl;
    if (diff) { __try { std::memcpy(s_pl, reinterpret_cast<void*>(dPl), kDiffPl); std::memcpy(s_ctl, reinterpret_cast<void*>(dCtl), kDiffCtl); } __except (EXCEPTION_EXECUTE_HANDLER) { diff = false; } }
    uint64_t r = reinterpret_cast<Fwd2>(g_faceTramp)(ctl, req);
    if (diff) {
        __try { std::memcpy(s_pl2, reinterpret_cast<void*>(dPl), kDiffPl); std::memcpy(s_ctl2, reinterpret_cast<void*>(dCtl), kDiffCtl); } __except (EXCEPTION_EXECUTE_HANDLER) { diff = false; }
        if (diff) { --g_faceDiffReq; DiffLog("player 0", s_pl, s_pl2, kDiffPl); DiffLog("player 0 controller", s_ctl, s_ctl2, kDiffCtl); }
    }
    t_faceForcing = false;
    *flag = oldFlag; std::memcpy(dir, oldDir, sizeof(oldDir));
    if (locked) g_faceLock.store(false, std::memory_order_release);
    return r;
}
} // namespace

bool FaceCtlHookInstall(uintptr_t target, uintptr_t flag, uintptr_t dir, uintptr_t storeFacing) {
    if (g_faceTarget) return true;
    // mov [rsp+18h],rbx; push rbp; push rsi; push rdi; sub rsp,60h
    static const uint8_t expect[12] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x60};
    g_faceFlag = flag; g_faceDir = dir; g_faceStore = storeFacing;
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedFaceCtl), g_faceSaved, g_faceTramp)) {
        Log("face hook: prologue changed, not hooking"); return false;
    }
    g_faceTarget = target;
    Log("face hook: movement controller update hooked (player 1 desired facing)");
    return true;
}
void RequestFaceDiff(int n) { g_faceDiffReq = n; }
void SetFaceForceStored(bool on) { g_faceStoredMode = on; }
void FaceCtlHookRemove() { if (g_faceTarget) { RemoveTrampoline(g_faceTarget, g_faceSaved, sizeof(g_faceSaved)); g_faceTarget = 0; Log("face hook: removed"); } }
void SetCloneFaceDir(uintptr_t player, bool on, float x, float z) { g_facePlayer = player; g_faceX = x; g_faceZ = z; g_faceForceOn = on; }
void TakeFaceCtlCounts(uint32_t& clone, uint32_t& other) { clone = g_faceCalls1.exchange(0); other = g_faceCallsOther.exchange(0); }
std::string FaceCtlSeen() {
    std::string out; char b[64];
    snprintf(b, sizeof(b), " nested %u spin give-ups %u", g_faceNested.exchange(0), g_faceSpinMiss.exchange(0)); out += b;
    for (auto& s : g_faceSeen) if (uintptr_t c = s.first.exchange(0)) { snprintf(b, sizeof(b), " ctl %p -> %p", reinterpret_cast<void*>(c), reinterpret_cast<void*>(s.second.load())); out += b; }
    return out;
}

// facewatch: what reads the clone's forced facing. Her controller's desired facing [ctl+0x1B0]
// and stored-facing flag [ctl+0x8E0] (sub_140C34C80), and the force globals (only C31340 reads
// them in the static code, rva 0xC31A36/0xC31A44).
std::vector<HwWatchSlot> FaceWatchSlots(bool ctl, bool glob) {
    std::vector<HwWatchSlot> v;
    uintptr_t c = g_herCtl.load();
    if (ctl && c) { v.push_back({c + 0x1B0, 8, false, "clone ctl+1B0"}); v.push_back({c + 0x8E0, 1, false, "clone ctl+8E0"}); }
    if (glob && g_faceFlag) { v.push_back({g_faceFlag, 1, false, "force flag"}); v.push_back({g_faceDir, 8, false, "force dir"}); }
    return v;
}

// faceptrs: per-player pointers that could be shared between the two players (single-player
// engine): the key/value store (+0x50B8, desired facing key 0xF8EDCB8F4C46F387), the objects at
// +0x2E98 / +0x2F88 / +0x2FC0 / +0x2FC8 (virtual +0x150 callers), the move setting (+0x52C8).
std::string FacePtrs() {
    static const uint32_t offs[] = {0x50B8, 0x2E98, 0x2F88, 0x2FC0, 0x2FC8, 0x52C8};
    std::string out; char b[96];
    auto line = [&](const char* who, uintptr_t pl, uintptr_t ctl) {
        snprintf(b, sizeof(b), " %s pl %p ctl %p vt %p:", who, reinterpret_cast<void*>(pl), reinterpret_cast<void*>(ctl), reinterpret_cast<void*>(ctl ? SafeQword(ctl) : 0)); out += b;
        for (uint32_t o : offs) { snprintf(b, sizeof(b), " +%X=%p", o, reinterpret_cast<void*>(pl ? SafeQword(pl + o) : 0)); out += b; }
    };
    line("player 0", g_otherPl.load(), g_otherCtl.load());
    line("clone", g_herPl.load(), g_herCtl.load());
    return out;
}

// Player 1's camera locator (see CameraLocatorFor in clonedrive.h): sub_141B1A020(out, managerIndex) copies
// 0x50 bytes of the manager's current camera locator, or an identity locator when the manager has none (manager 1
// always). For index 1, overwrite the first 32 bytes (position + rotation) with a camera behind the clone looking
// along the partner's camera yaw. [clone] CameraAnswer (default off), `camanswer on|off`.
namespace {
uint8_t* g_cam1Tramp = nullptr;
uint8_t g_cam1Saved[13];
uintptr_t g_cam1Target = 0;
std::atomic<bool> g_cam1On{false};
std::atomic<float> g_cam1Loc[8];
std::atomic<uint32_t> g_cam1Answers{0};
using CamLocFn = uint64_t (*)(uint64_t, uint64_t);
// A second getter right after the first, called the same way by the player's code (+0xB90EC4, +0xD23AA5: out, index,
// then the rotation at out+16). Which of the camera's two placements each one gives is not known; ours answers both.
constexpr uint32_t kCamLocator2 = 0x1B1F600;
uint8_t* g_cam2Tramp = nullptr;
uint8_t g_cam2Saved[13];
uintptr_t g_cam2Target = 0;
uint64_t CamLocator(uint8_t* tramp, AimAsk kind, uintptr_t from, uint64_t out, uint64_t index) {
    uint64_t r = reinterpret_cast<CamLocFn>(tramp)(out, index);
    NoteAimCaller(kind, from, static_cast<int>(static_cast<uint32_t>(index)));
    if (static_cast<uint32_t>(index) == 1 && g_cam1On.load() && out) {
        __try {
            float* o = reinterpret_cast<float*>(out);
            for (int i = 0; i < 8; ++i) o[i] = g_cam1Loc[i].load();
            ++g_cam1Answers;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return r;
}
uint64_t HookedCamLocator(uint64_t out, uint64_t index) { return CamLocator(g_cam1Tramp, kAskCam, reinterpret_cast<uintptr_t>(_ReturnAddress()), out, index); }
uint64_t HookedCamLocator2(uint64_t out, uint64_t index) { return CamLocator(g_cam2Tramp, kAskCam2, reinterpret_cast<uintptr_t>(_ReturnAddress()), out, index); }
} // namespace

// The camera of a blow (+0x804A60, called when a blow at somebody starts and on every update of it). It looks for the
// place in the attacker's animation that belongs to it (+0xEDD010), and the clone has no camera and none of that: a
// null read at +0xEDD0BF, twice in the game (2026-12-23 17:03:46 and 2026-12-25 13:05:44), only with an enemy in front
// of her. The object of the blow was then left half made, and the game's own check stopped it 7 s later ("is being
// destroyed when it didn't finish spawning", +0x133F9AA). Her blows need no camera: it is not worked out for her. And
// where the animation is not known the game's own answer for "nothing there" is given, whoever asks.
namespace {
constexpr uint32_t kBlowCam = 0x804A60, kBlowPlace = 0xEDD010;   // read from this exe's own code; the bytes are checked
uint8_t *g_blowCamTramp = nullptr, *g_blowPlaceTramp = nullptr;
uint8_t g_blowCamSaved[15], g_blowPlaceSaved[19];
uintptr_t g_blowCamTarget = 0, g_blowPlaceTarget = 0, g_blowLookup = 0;
std::atomic<uint32_t> g_blowCamSkips{0}, g_blowPlaceNull{0};
bool IsCloneHandle(uint64_t at) {
    const auto node = Read<uint64_t>(at); const auto id = Read<uint32_t>(at + 8);
    return node && *node && id && *id && *node == g_throwNode[1] && *id == g_throwPid[1];
}
void HookedBlowCam(uint64_t cam) {
    if (cam && (IsCloneHandle(cam + 0x108) || IsCloneHandle(cam + 0x4A0))) { ++g_blowCamSkips; return; }
    reinterpret_cast<void (*)(uint64_t)>(g_blowCamTramp)(cam);
}
uint64_t HookedBlowPlace(uint64_t self, float* out, uint64_t who, float weight) {
    if (!reinterpret_cast<uint64_t (*)(uint64_t, uint64_t)>(g_blowLookup)(self, who)) {
        ++g_blowPlaceNull;
        for (int i = 0; i < 8; ++i) out[i] = i == 7 ? 1.f : 0.f;   // no offset, no turn
        return reinterpret_cast<uint64_t>(out);
    }
    return reinterpret_cast<uint64_t (*)(uint64_t, float*, uint64_t, float)>(g_blowPlaceTramp)(self, out, who, weight);
}
} // namespace
bool BlowCameraHooksInstall() {
    static bool tried = false; static bool ok = false;
    if (tried) return ok;
    tried = true;
    const uintptr_t base = MainModule().base;
    // mov rax,rsp; mov [rax+10h],rbx; mov [rax+18h],rsi; mov [rax+20h],rdi
    static const uint8_t cam[15] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20};
    // push rbx/rsi/rdi/r14; sub rsp,98h; vmovaps [rsp+70h],xmm7
    static const uint8_t place[19] = {0x40, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x81, 0xEC, 0x98, 0, 0, 0, 0xC5, 0xF8, 0x29, 0x7C, 0x24, 0x70};
    // ... mov rdx,r8; mov rbx,rcx; vmovaps xmm7,xmm3; call the lookup
    static const uint8_t ask[11] = {0x49, 0x8B, 0xD0, 0x48, 0x8B, 0xD9, 0xC5, 0xF8, 0x28, 0xFB, 0xE8};
    if (const auto body = Read<std::array<uint8_t, 56>>(base + kBlowPlace); body && !std::memcmp(body->data() + 40, ask, sizeof ask)) {
        int32_t rel; std::memcpy(&rel, body->data() + 51, 4);
        g_blowLookup = base + kBlowPlace + 55 + rel;
        if (InstallTrampoline(base + kBlowPlace, place, sizeof place, reinterpret_cast<void*>(&HookedBlowPlace), g_blowPlaceSaved, g_blowPlaceTramp)) g_blowPlaceTarget = base + kBlowPlace;
    }
    if (const auto head = Read<std::array<uint8_t, 15>>(base + kBlowCam); head && InstallTrampoline(base + kBlowCam, cam, sizeof cam, reinterpret_cast<void*>(&HookedBlowCam), g_blowCamSaved, g_blowCamTramp)) g_blowCamTarget = base + kBlowCam;
    ok = g_blowCamTarget && g_blowPlaceTarget;
    Log("blow camera hooks: update %s, place %s (lookup +0x%llx)", g_blowCamTarget ? "hooked" : "NOT hooked", g_blowPlaceTarget ? "hooked" : "NOT hooked", g_blowLookup ? (unsigned long long)(g_blowLookup - base) : 0ull);
    return ok;
}
void BlowCameraCounts(uint32_t& skipped, uint32_t& null) { skipped = g_blowCamSkips; null = g_blowPlaceNull; }

// How long a move of two bodies takes to blend in. Most moves say it as a number; some have a small script of the game
// for it, run from one place only (+0xE2E58E) with seven things about the fight. On the clone one of them is nothing and the
// script reads +0x80 of it (+0x135667B): the grab broke off there three times (friend's PC 2026-12-24 17:29:58, here
// 2026-12-25 13:21:46), the move was left half made and the game stopped itself when it was taken away. When she is in
// the move the script is not run and the number the move has anyway is given.
namespace {
constexpr uint32_t kBlendAsk = 0xE2E583, kBlendRun = 0x1355DE0;
uintptr_t g_blendTarget = 0; uint8_t g_blendSaved[16];
std::atomic<uint32_t> g_blendOwn{0};
uint64_t HookedBlendAsk(uint64_t sp, uint64_t script, uint64_t, const uint64_t* args) {
    const uint64_t out = sp + 0x38, her = g_cloneSid;
    if (her && (args[2] == her || args[3] == her)) {
        float whole, part; std::memcpy(&whole, &args[4], 4); std::memcpy(&part, &args[5], 4);   // args[5] = whole * the move's own number
        const float own = whole > 0.001f ? std::max(part / whole, 0.f) : 0.f;
        *reinterpret_cast<uint64_t*>(out) = 0; *reinterpret_cast<float*>(out) = own;
        if (const uint32_t n = ++g_blendOwn; n <= 12) {
            Log("blend: the move's own %.3f given for her (as %s; the script would get %llx %llx .. %.2f %.2f %llx)", own, args[2] == her ? "attacker" : "the other one", (unsigned long long)args[0], (unsigned long long)args[1], whole, part, (unsigned long long)args[6]);
            if (n == 1) if (const auto code = Read<uint64_t>(script)) LogCode("blend-script", *code, 384);
        }
        return out;
    }
    return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint32_t, const uint64_t*)>(MainModule().base + kBlendRun)(out, script, 7, args);
}
} // namespace
bool BlendHookInstall() {
    static bool tried = false;
    if (tried) return g_blendTarget != 0;
    tried = true;
    const auto image = MainModule(); const uintptr_t at = image.base + kBlendAsk;
    // mov r8d,7; lea rcx,[rsp+38h]; call the script
    static const uint8_t expect[12] = {0x41, 0xB8, 7, 0, 0, 0, 0x48, 0x8D, 0x4C, 0x24, 0x38, 0xE8};
    const auto code = Read<std::array<uint8_t, 16>>(at); int32_t rel = 0;
    if (code) std::memcpy(&rel, code->data() + 12, 4);
    if (!code || std::memcmp(code->data(), expect, sizeof expect) || at + 16 + rel != image.base + kBlendRun) { Log("blend hook: not the known code, no moves of two bodies"); return false; }
    // nop; mov rcx,rsp; mov rax,hook; call rax
    uint8_t now[16] = {0x90, 0x48, 0x89, 0xE1, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xD0};
    const auto h = reinterpret_cast<uint64_t>(&HookedBlendAsk); std::memcpy(now + 6, &h, 8);
    std::memcpy(g_blendSaved, code->data(), 16);
    if (WriteCodeSafely(reinterpret_cast<void*>(at), now, 16)) g_blendTarget = at;
    Log("blend hook: %s", g_blendTarget ? "hooked" : "could not write");
    return g_blendTarget != 0;
}

bool CamLocatorHookInstall(uintptr_t target) {
    if (g_cam1Target) return true;
    // mov [rsp+8],rbx; push rdi; sub rsp,30h; mov rbx,rcx
    static const uint8_t expect[13] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedCamLocator), g_cam1Saved, g_cam1Tramp)) {
        Log("camlocator hook: prologue changed, not hooking"); return false;
    }
    g_cam1Target = target;
    const uintptr_t second = MainModule().base + kCamLocator2;
    if (target != MainModule().base + 0x1B1F520) Log("camlocator hook: another build, the second getter is left alone");
    else if (InstallTrampoline(second, expect, sizeof(expect), reinterpret_cast<void*>(&HookedCamLocator2), g_cam2Saved, g_cam2Tramp)) g_cam2Target = second;
    else LogCode("camera2", second, 1024);
    Log("camlocator hook: camera locator getter hooked (player 1's camera answered when on), second getter %s", g_cam2Target ? "too" : "not");
    return true;
}
void SetCloneCameraLocator(bool on, const float loc[8]) { for (int i = 0; i < 8; ++i) g_cam1Loc[i] = loc[i]; g_cam1On = on; }
uint32_t CloneCameraAnswers() { return g_cam1Answers.load(); }
bool OwnCameraRotation(float (&q)[4], Vec3* at) {
    if (!g_cam1Target) return false;
    alignas(32) float o[64]{};
    __try { reinterpret_cast<CamLocFn>(g_cam1Tramp)(reinterpret_cast<uint64_t>(o), 0); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    for (int i = 0; i < 4; ++i) q[i] = o[4 + i];
    if (at) *at = {o[0], o[1], o[2]};
    return true;
}

namespace {
uintptr_t g_spawnInitTarget = 0;
uint8_t g_spawnInitSaved[19] = {}, *g_spawnInitTramp = nullptr;
FiberLocal<bool, 4> g_dinaSpawn;
using SpawnInitFn = uintptr_t (*)(uintptr_t, unsigned, uintptr_t, uintptr_t, uint64_t, uintptr_t);
uintptr_t HookedSpawnInit(uintptr_t out, unsigned index, uintptr_t data, uintptr_t extra, uint64_t look, uintptr_t aux) {
    if (g_dinaSpawn.Get(RunningFiber(), false)) {
        const uint64_t old = look;
        if (index == 1 && look == 0xc7b0f9ad15cf8832ull) look = 0x57e7ad8e62d36813ull;
        Log("P2.8 init: index %u look %016llx -> %016llx", index, static_cast<unsigned long long>(old), static_cast<unsigned long long>(look));
    }
    return reinterpret_cast<SpawnInitFn>(g_spawnInitTramp)(out, index, data, extra, look, aux);
}
}
bool SpawnInitHookInstall(uintptr_t target) {
    if (g_spawnInitTarget) return g_spawnInitTarget == target;
    static const uint8_t expect[] = {0x40,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x8d,0xac,0x24,0x40,0xed,0xff,0xff};
    if (!InstallTrampoline(target, expect, sizeof(expect), reinterpret_cast<void*>(&HookedSpawnInit), g_spawnInitSaved, g_spawnInitTramp)) return false;
    g_spawnInitTarget = target;
    return true;
}
void SetDinaSpawnOverride(bool on) { if (on) g_dinaSpawn.Set(RunningFiber(), true); else g_dinaSpawn.Clear(RunningFiber()); }

void FiberHookRemove() {
    g_frameTask = nullptr;
    AnimCopyRemove();
    HandTieRemove();
    GlassRemove();
    if (const uintptr_t at = g_relayAt.exchange(0)) { const uintptr_t was = g_relayWas; WriteCodeSafely(reinterpret_cast<void*>(at), &was, 8); }
    if (const uintptr_t at = g_promptsAt.exchange(0)) { const uintptr_t was = g_promptsWas; WriteCodeSafely(reinterpret_cast<void*>(at), &was, 8); }
    RemoveThrowStep();
    RemoveThrowCompare();
    RemoveThrowEmit();
    if (g_spawnInitTarget) { RemoveTrampoline(g_spawnInitTarget, g_spawnInitSaved, sizeof(g_spawnInitSaved)); g_spawnInitTarget = 0; }
    if (g_blendTarget) { WriteCodeSafely(reinterpret_cast<void*>(g_blendTarget), g_blendSaved, 16); g_blendTarget = 0; }
    if (g_blowCamTarget) { RemoveTrampoline(g_blowCamTarget, g_blowCamSaved, sizeof(g_blowCamSaved)); g_blowCamTarget = 0; }
    if (g_blowPlaceTarget) { RemoveTrampoline(g_blowPlaceTarget, g_blowPlaceSaved, sizeof(g_blowPlaceSaved)); g_blowPlaceTarget = 0; }
    if (g_bumpInstalled) { RemoveTrampoline(g_bumpTarget, g_bumpSaved, sizeof(g_bumpSaved)); g_bumpInstalled = false; Log("bump hook: removed"); }
    if (g_dlgInstalled) { RemoveTrampoline(g_dlgTarget, g_dlgSaved, sizeof(g_dlgSaved)); g_dlgInstalled = false; Log("dialog hook: removed"); }
    if (g_factsInstalled) { RemoveTrampoline(g_factsTarget, g_factsSaved, sizeof(g_factsSaved)); g_factsInstalled = false; Log("dialog facts hook: removed"); }
    if (g_voxInstalled) { RemoveTrampoline(g_voxTarget, g_voxSaved, sizeof(g_voxSaved)); g_voxInstalled = false; Log("vox hook: removed"); }
    SetDemeanorOverride(0, -1);
    DemeanorHooksRemove();
    if (g_uidTarget) { RemoveTrampoline(g_uidTarget, g_uidSaved, sizeof(g_uidSaved)); g_uidTarget = 0; }
    g_moveHoldUntil = 0;
    if (g_moveTarget) { RemoveTrampoline(g_moveTarget, g_moveSaved, sizeof(g_moveSaved)); g_moveTarget = 0; }
    g_afterUpdate = nullptr;
    if (g_fireRayTarget) { RemoveTrampoline(g_fireRayTarget, g_fireRaySaved, sizeof(g_fireRaySaved)); g_fireRayTarget = 0; }
    if (g_actTarget) { RemoveTrampoline(g_actTarget, g_actSaved, sizeof(g_actSaved)); g_actTarget = 0; }
    if (g_faceTarget) { RemoveTrampoline(g_faceTarget, g_faceSaved, sizeof(g_faceSaved)); g_faceTarget = 0; }
    if (g_camTarget) { RemoveTrampoline(g_camTarget, g_camSaved, sizeof(g_camSaved)); g_camTarget = 0; }
    g_cam1On = false;
    if (g_cam1Target) { RemoveTrampoline(g_cam1Target, g_cam1Saved, sizeof(g_cam1Saved)); g_cam1Target = 0; }
    if (g_cam2Target) { RemoveTrampoline(g_cam2Target, g_cam2Saved, sizeof(g_cam2Saved)); g_cam2Target = 0; }
    if (g_pickTarget) { RemoveTrampoline(g_pickTarget, g_pickSaved, sizeof(g_pickSaved)); g_pickTarget = 0; }
    if (g_regionTarget) { RemoveTrampoline(g_regionTarget, kRegionAfter, sizeof(kRegionAfter)); g_regionTarget = 0; }
    FaultWatchStop();
    if (g_pushTarget) { RemoveTrampoline(g_pushTarget, g_pushSaved, sizeof(g_pushSaved)); g_pushTarget = 0; }
    if (g_popTarget) { RemoveTrampoline(g_popTarget, g_popSaved, sizeof(g_popSaved)); g_popTarget = 0; }
    if (g_pickTarget2) { RemoveTrampoline(g_pickTarget2, g_pickSaved2, sizeof(g_pickSaved2)); g_pickTarget2 = 0; }
    g_atkOn = false;
    {
        uint8_t* sv[3] = {g_atkSaved0, g_atkSaved1, g_atkSaved2};
        const size_t n[3] = {sizeof(g_atkSaved0), sizeof(g_atkSaved1), sizeof(g_atkSaved2)};
        for (int i = 0; i < 3; ++i) if (g_atkTarget[i]) { RemoveTrampoline(g_atkTarget[i], sv[i], n[i]); g_atkTarget[i] = 0; }
    }
    if (g_relTarget) { RemoveTrampoline(g_relTarget, g_relSaved, sizeof(g_relSaved)); g_relTarget = 0; }
    if (g_speedTarget) { RemoveTrampoline(g_speedTarget, g_speedSaved, sizeof(g_speedSaved)); g_speedTarget = 0; }
    if (g_lchTarget) { RemoveTrampoline(g_lchTarget, g_lchSaved, sizeof(g_lchSaved)); g_lchTarget = 0; }
    if (g_aimDirTarget) { RemoveTrampoline(g_aimDirTarget, g_aimDirSaved, sizeof(g_aimDirSaved)); g_aimDirTarget = 0; }
    if (g_aimRayTarget) { RemoveTrampoline(g_aimRayTarget, g_aimRaySaved, sizeof(g_aimRaySaved)); g_aimRayTarget = 0; }
    if (g_addTarget) { RemoveTrampoline(g_addTarget, g_addSaved, sizeof(g_addSaved)); g_addTarget = 0; }
    if (g_remTarget) { RemoveTrampoline(g_remTarget, g_remSaved, sizeof(g_remSaved)); g_remTarget = 0; }
    if (g_edgeTarget) { RemoveTrampoline(g_edgeTarget, g_edgeSaved, sizeof(g_edgeSaved)); g_edgeTarget = 0; }
    g_lrCallback = nullptr;
    if (g_lrTarget) { RemoveTrampoline(g_lrTarget, g_lrSaved, sizeof(g_lrSaved)); g_lrTarget = 0; }
    g_rawOn = false;
    if (g_rawTarget) { RemoveTrampoline(g_rawTarget, g_rawSaved, sizeof(g_rawSaved)); g_rawTarget = 0; }
    if (g_cpInstalled) { RemoveTrampoline(g_cpTarget, g_cpSaved, sizeof(g_cpSaved)); g_cpInstalled = false; Log("checkpoint hook: RememberCheckpoint removed"); }
    if (g_rsInstalled) { RemoveTrampoline(g_rsTarget, g_rsSaved, sizeof(g_rsSaved)); g_rsInstalled = false; Log("checkpoint hook: GameRestartCheckpoint removed"); }
    if (g_reTarget) { RemoveTrampoline(g_reTarget, g_reSaved, sizeof(g_reSaved)); g_reTarget = 0; }
    g_printMode = 0;
    for (auto& p : g_print) if (p.on) { RemoveTrampoline(p.target, p.saved, sizeof(p.saved)); p.on = false; }
    if (g_nativeInstalled) { RemoveTrampoline(g_nativeTarget, g_nativeSaved, sizeof(g_nativeSaved)); g_nativeInstalled = false; Log("script hook: removed"); }
    if (g_phaseInstalled) {
        WriteCodeSafely(reinterpret_cast<void*>(g_phaseTarget), g_phaseSaved, kPhaseStolen);   // threads may be running these bytes (code_patch.h)
        g_phaseInstalled = false;   // trampoline is leaked on purpose (a caller may be in it)
        Log("phase hook: removed");
    }
    if (!g_installed) return;
    WriteCodeSafely(reinterpret_cast<void*>(g_target), g_saved, sizeof(g_saved));   // threads may be running these bytes (code_patch.h)
    g_installed = false;
    // Let any thread still inside HookedGetPlayer leave before the DLL unloads.
    for (int i = 0; i < 100 && g_inside > 0; ++i) Sleep(10);
    Sleep(100);
    Log("fiber hook: removed");
}

bool FiberHookActive() { return g_installed; }

void FiberLogStats() {
    std::lock_guard lk(g_mu);
    Log("fiber: %u drains, %u tasks ran, draining=%d, headroom min %zu KB max %zu KB, %zu queued (front heavy=%d)",
        g_drains.load(), g_ran.load(), (int)g_draining.load(), g_minRoom == ~size_t(0) ? 0 : g_minRoom.load() >> 10,
        g_maxRoom.load() >> 10, g_queue.size(), g_queue.empty() ? -1 : (int)g_queue.front().heavy);
    Log("fiber: script call ctx argument looked like an SsContext %u times, did not %u times", g_ctxShaped.load(), g_ctxOdd.load());
    Log("fiber: best headroom by site: GetPlayer %zu KB, task update %zu KB, script native %zu KB (heavy tasks need %zu KB)",
        g_siteMaxRoom[0].load() >> 10, g_siteMaxRoom[1].load() >> 10, g_siteMaxRoom[2].load() >> 10, kHeavyHeadroom >> 10);
}

bool RunsOnGameFiber() { return OnGameFiber(); }
void RunOnGameFiber(std::function<void()> fn, bool heavy) {
    std::lock_guard lk(g_mu);
    g_queue.push_back({std::move(fn), heavy, heavy ? 1 : 0});
    g_pending = true;
}

} // namespace coop
