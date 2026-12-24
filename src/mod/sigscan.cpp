#include "mod/sigscan.h"
#include "core/relocate.h"
#include "mod/log.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace coop {

ModuleRange MainModule() {
    ModuleRange r;
    auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    r.base = base;
    r.size = nt->OptionalHeader.SizeOfImage;
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (std::memcmp(sec->Name, ".text", 5) == 0) { r.text = base + sec->VirtualAddress; r.textSize = sec->Misc.VirtualSize; }
        if (std::memcmp(sec->Name, ".rdata", 6) == 0) { r.rdata = base + sec->VirtualAddress; r.rdataSize = sec->Misc.VirtualSize; }
    }
    if (!r.text) { r.text = base; r.textSize = r.size; }
    return r;
}

std::optional<uintptr_t> FindPattern(const ModuleRange& m, const std::string& pattern) {
    std::vector<int> bytes;
    std::istringstream in(pattern);
    std::string tok;
    while (in >> tok) {
        if (tok == "?" || tok == "??") bytes.push_back(-1);
        else bytes.push_back(static_cast<int>(std::stoul(tok, nullptr, 16)));
    }
    if (bytes.empty() || bytes.size() > m.textSize) return std::nullopt;
    auto* p = reinterpret_cast<const uint8_t*>(m.text);
    size_t last = m.textSize - bytes.size();
    for (size_t i = 0; i <= last; ++i) {
        size_t j = 0;
        for (; j < bytes.size(); ++j) if (bytes[j] >= 0 && p[i + j] != bytes[j]) break;
        if (j == bytes.size()) return m.text + i;
    }
    return std::nullopt;
}

uintptr_t ResolveRip(uintptr_t hit, int dispOffset, int instrLen) {
    int32_t disp = 0;
    std::memcpy(&disp, reinterpret_cast<void*>(hit + dispOffset), 4);
    return hit + instrLen + disp;
}

std::optional<uintptr_t> FindFunctionByString(const ModuleRange& m, const std::string& text, int which) {
    // 1. The string itself, NUL-terminated, in .rdata.
    const auto* img = reinterpret_cast<const uint8_t*>(m.rdata);
    const size_t n = text.size() + 1;
    uintptr_t str = 0;
    for (size_t i = 0; m.rdata && i + n <= m.rdataSize; ++i) {
        if (img[i] == static_cast<uint8_t>(text[0]) && std::memcmp(img + i, text.c_str(), n) == 0 &&
            (i == 0 || img[i - 1] == 0)) { str = m.rdata + i; break; }
    }
    if (!str) return std::nullopt;
    // 2. LEA r64, [rip+disp32] in .text that targets it: REX.W(+R) 8D modrm(rip).
    const auto* t = reinterpret_cast<const uint8_t*>(m.text);
    int found = 0;
    for (size_t i = 0; i + 7 <= m.textSize; ++i) {
        if ((t[i] != 0x48 && t[i] != 0x4C) || t[i + 1] != 0x8D || (t[i + 2] & 0xC7) != 0x05) continue;
        int32_t disp; std::memcpy(&disp, t + i + 3, 4);
        if (m.text + i + 7 + disp != str) continue;
        if (found++ != which) continue;
        // 3. Function start from the unwind table.
        DWORD64 base = 0;
        auto* fe = RtlLookupFunctionEntry(m.text + i, &base, nullptr);
        if (!fe) return std::nullopt;
        // Chained unwind info: walk back to the primary entry.
        for (int guard = 0; guard < 8; ++guard) {
            auto* ui = reinterpret_cast<const uint8_t*>(base + fe->UnwindData);
            if (!(ui[0] >> 3 & 0x4)) break;                    // UNW_FLAG_CHAININFO
            uint8_t codes = ui[2];
            fe = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<uint8_t*>(ui + 4 + ((codes + 1) & ~1) * 2));
        }
        return base + fe->BeginAddress;
    }
    return std::nullopt;
}

bool SafeRead(uintptr_t addr, void* out, size_t n) {
    SIZE_T got = 0;
    return addr && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), out, n, &got) && got == n;
}

bool SafeWrite(uintptr_t addr, const void* in, size_t n) {
    SIZE_T put = 0;
    return addr && WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<LPVOID>(addr), in, n, &put) && put == n;
}

// ---- script natives, found by name ---------------------------------------------------------
// Two start-up thunks per native (seen in the April 2025 exe and in the 2025-07 one):
//   hash thunk:  48 83 EC 28 | 48 8D 05 d32 (lea rax,[object]) | 49 B8 imm64 (mov r8, name id)
//   sibling:     48 8D 15 d32 (lea rdx,[function]) | 48 8D 0D d32 (lea rcx,[object]) | E9 rel32
// The object is the same in both, so it joins an id to its function.
namespace {

struct ThunkScan {
    std::vector<std::pair<uintptr_t, uint64_t>> hashThunks;    // object, name id
    std::vector<std::pair<uintptr_t, uintptr_t>> fnThunks;     // object, function
};

bool ScanThunks(uintptr_t text, size_t size, ThunkScan& out) {
    __try {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(text);
        for (size_t i = 0; i + 21 <= size; ++i) {
            if (p[i] != 0x48) continue;
            if (p[i + 1] == 0x83 && p[i + 2] == 0xEC && p[i + 3] == 0x28 && p[i + 4] == 0x48 && p[i + 5] == 0x8D &&
                p[i + 6] == 0x05 && p[i + 11] == 0x49 && p[i + 12] == 0xB8) {
                int32_t d = 0; uint64_t id = 0;
                std::memcpy(&d, p + i + 7, 4); std::memcpy(&id, p + i + 13, 8);
                out.hashThunks.push_back({text + i + 11 + static_cast<intptr_t>(d), id});
            } else if (p[i + 1] == 0x8D && p[i + 2] == 0x15 && p[i + 7] == 0x48 && p[i + 8] == 0x8D &&
                       p[i + 9] == 0x0D && p[i + 14] == 0xE9) {
                int32_t da = 0, db = 0;
                std::memcpy(&da, p + i + 3, 4); std::memcpy(&db, p + i + 10, 4);
                out.fnThunks.push_back({text + i + 14 + static_cast<intptr_t>(db), text + i + 7 + static_cast<intptr_t>(da)});
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}

std::vector<NativeRegEntry> BuildNativeRegistry() {
    const ModuleRange m = MainModule();
    ThunkScan t;
    if (!ScanThunks(m.text, m.textSize, t)) Log("natives: scan hit unreadable memory, using what was read");
    // An object that appears in several function thunks cannot be joined safely: skip it.
    std::unordered_map<uintptr_t, std::vector<uintptr_t>> fnByObject;
    for (auto& f : t.fnThunks) fnByObject[f.first].push_back(f.second);
    std::vector<NativeRegEntry> reg;
    size_t ambiguous = 0;
    for (auto& h : t.hashThunks) {
        auto it = fnByObject.find(h.first);
        if (it == fnByObject.end()) continue;
        if (it->second.size() != 1) { ++ambiguous; continue; }
        const uintptr_t fn = it->second[0];
        if (fn >= m.text && fn < m.text + m.textSize) reg.push_back({h.second, fn, h.first});
    }
    Log("natives: %zu registered (%zu name thunks, %zu function thunks, %zu skipped as ambiguous)", reg.size(), t.hashThunks.size(), t.fnThunks.size(), ambiguous);
    return reg;
}

// "+0x3360" / "-0x20" for a delta, so a negative one does not print as a huge unsigned number.
std::string SignedHex(int64_t d) {
    char b[32];
    snprintf(b, sizeof(b), "%s0x%llx", d < 0 ? "-" : "+", static_cast<unsigned long long>(d < 0 ? -d : d));
    return b;
}

uint64_t NameId(const char* s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; ++s) { h ^= static_cast<unsigned char>(*s); h *= 0x100000001b3ull; }
    return h;
}

// Natives whose April 2025 rva and name are certain (from the exe's own strings and the logs of the
// first port tests). Only used to bracket how far code moved; a wrong one is filtered out.
struct KnownNative { uint32_t oldRva; const char* name; };
const KnownNative kKnownNatives[] = {
    {0x407A70, "camera-get-dir-through-reticle"}, {0x40F7A0, "get-object-health"},
    {0x41FF10, "set-all-character-weapons-visible"}, {0x421FF0, "set-invisible-to-npcs"},
    {0x422FB0, "set-object-faction"}, {0x427500, "task-restart-from-continue"},
    {0x626710, "c-spawn-npc-with-look"}, {0x631C70, "npc-disable-character-collider"},
    {0x632260, "npc-disable-perception"}, {0x63A8E0, "npc-holster-weapon"},
    {0x63AC80, "npc-in-combat?"}, {0x63E7F0, "npc-move-in-direction"}, {0x63F0E0, "npc-move-to"},
    {0x646740, "npc-set-movement-speed-scale"}, {0x647210, "npc-set-script-mode"}, {0x649B90, "npc-teleport"},
    /* 0xB92990 "player-is-firing?" is in kNativeAliases: that rva was not the registered native */ {0xC9C070, "player-get-target"}, {0xC9DA80, "player-instant-draw-weapon-by-name"},
    {0xCA1880, "player-request-set-look-id"}, {0xD3BA00, "entity-exists?"}, {0xD48660, "is-level-loaded?"},
    {0xD4BB40, "kill-entity"}, {0xD4D170, "load-level"}, {0xD54D00, "set-all-meshes-visible"},
    // from the tables of docs/ROADMAP.md (one name per rva, no other name for it anywhere in the docs)
    {0x423490, "set-object-invisible-to-ai"}, {0x4230A0, "set-object-health"}, {0x626240, "c-spawn-npc"},
    {0x62D110, "npc-alive?"}, {0x63D260, "npc-kill"}, {0x63DDD0, "npc-make-aware-of"}, {0x644620, "npc-set-demeanor"},
    {0xC8ED20, "get-player-slotted-pistol"}, {0xC8F1D0, "get-player-weapon-id"}, {0xC8F870, "give-player-weapon"},
    {0xC9B110, "player-get-aimed-grenade"}, {0xC9C980, "player-has-weapon?"}, {0xC9DEC0, "player-is-aiming?"},
    {0xC9DF90, "player-is-crouched?"}, {0xC9E260, "player-is-prone?"},
};

// Every fixed rva the mod uses (from the April 2025 exe). The non-natives among them (hook targets, globals)
// are simply not found in the registry and stay unresolved.
const uint32_t kUsedRvas[] = {0x313FB0, 0x316C50, 0x3172A0, 0x331A80, 0x392070, 0x3921E0, 0x3FF7D0, 0x407A70, 0x41FF10, 0x421FF0, 0x422FB0, 0x4230A0, 0x423490, 0x427500, 0x626240, 0x626710, 0x62D110, 0x631C70, 0x632260, 0x632E20, 0x634350, 0x6346A0, 0x6351A0, 0x636280, 0x63A8E0, 0x63AC80, 0x63C270, 0x63D260, 0x63DDD0, 0x63E7F0, 0x63F0E0, 0x644620, 0x645800, 0x646740, 0x647210, 0x648B60, 0x64BB40, 0x7FA650, 0x7FAAD0, 0x8215E0, 0x88FBF0, 0xA83F30, 0xAB04F0, 0xAD61E0, 0xB3C330, 0xB7AF30, 0xB8D9A0, 0xB92990, 0xC31230, 0xC34C80, 0xC5A3B0, 0xC6E800, 0xC6F020, 0xC8ED20, 0xC8F1D0, 0xC8F870, 0xC9B110, 0xC9C070, 0xC9C980, 0xC9CC10, 0xC9DA80, 0xC9DEC0, 0xC9DF90, 0xC9E260, 0xCA1880, 0xD1E150, 0xD3BA00, 0xD45850, 0xD48660, 0xD4BB40, 0xD4D170, 0xD54D00, 0xD61500, 0xDA8A80, 0xDBB470, 0xDC1440, 0x105E5E0, 0x105F4E0, 0x105F8F0, 0x1200770, 0x122D520, 0x1240C70, 0x12432F0, 0x1243A50, 0x133B8C0, 0x133C140, 0x133D360, 0x133D550, 0x133D6B0, 0x133DD70, 0x133EC60, 0x1353DF0, 0x1440CD0, 0x1447EB0, 0x1448C10, 0x147ECD0, 0x1484610, 0x156B280, 0x156F870, 0x158F710, 0x15B6C90, 0x15B6D70, 0x15FDC10, 0x160F950, 0x187B110, 0x1A4D870, 0x1A4E210, 0x1AAEE20, 0x1AEDF40, 0x1AF1270, 0x1AFCAD0, 0x1AFD810, 0x1B1A020, 0x1B6E4C0, 0x1B6F4D0, 0x1BBE450, 0x1C129D0, 0x1C3F180, 0x1D4A120, 0x1D51060, 0x1D91F80, 0x1DDA660, 0x1E1D050, 0x1E1D2D0, 0x28F2010, 0x2B049E0, 0x35F71A0, 0x3603768, 0x3603788, 0x3603798, 0x40FC87E, 0x40FC880, 0x411A510, 0x824C860, 0x9334570};

// An rva the mod calls as a native whose registered native lives somewhere else in the other build (the rva was
// an inner function, or was named loosely in the notes): resolve by NAME, whatever the distance.
// 0xB92990 was called as player-is-firing?; this exe registers that name at +0xCA1420, next to player-is-crouched?
// and player-is-prone?, so shots were never detected and never mirrored (2026-12-12).
const KnownNative kNativeAliases[] = {
    {0xB92990, "player-is-firing?"},
};

struct RelocState {
    std::mutex mu;
    bool ready = false, use = false;
    std::vector<RvaAnchor> anchors;                // kept name anchors
    std::vector<uint32_t> starts;                  // rvas of every registered native
    std::map<uint32_t, uintptr_t> cache;           // old rva -> address (0 = none)
};
RelocState& Reloc() { static RelocState s; return s; }

void PrepareReloc(RelocState& st) {
    if (st.ready) return;
    st.ready = true;
    const ModuleRange m = MainModule();
    const auto& reg = NativeRegistry();
    std::unordered_map<uint64_t, uintptr_t> byId;
    for (auto& e : reg) { byId[e.id] = e.fn; st.starts.push_back(static_cast<uint32_t>(e.fn - m.base)); }
    std::sort(st.starts.begin(), st.starts.end());
    st.starts.erase(std::unique(st.starts.begin(), st.starts.end()), st.starts.end());
    std::vector<RvaAnchor> raw;
    for (auto& k : kKnownNatives) {
        auto it = byId.find(NameId(k.name));
        if (it == byId.end()) { Log("reloc: anchor '%s' is not registered in this exe", k.name); continue; }
        raw.push_back({k.oldRva, static_cast<uint32_t>(it->second - m.base)});
    }
    st.anchors = MonotoneAnchors(raw);
    int64_t dMin = 0, dMax = 0;
    for (size_t i = 0; i < st.anchors.size(); ++i) {
        int64_t d = st.anchors[i].delta();
        if (i == 0 || d < dMin) dMin = d;
        if (i == 0 || d > dMax) dMax = d;
    }
    Log("reloc: %zu anchors found by name, %zu kept (code moved by %s..%s), %zu natives registered",
        raw.size(), st.anchors.size(), SignedHex(dMin).c_str(), SignedHex(dMax).c_str(), st.starts.size());
    // An old rva whose name IS registered, but far from where the code moved, is not that native: reject it,
    // do not let the position window pick some other native that happens to sit there.
    for (auto& a : raw) {
        bool kept = false;
        for (auto& b : st.anchors) if (b.oldRva == a.oldRva) kept = true;
        if (!kept) {
            st.cache[a.oldRva] = 0;
            Log("reloc: 0x%X rejected: its name is registered %s away, so this rva is not that native", a.oldRva, SignedHex(a.delta()).c_str());
        }
    }
    for (auto& al : kNativeAliases) {
        auto it = byId.find(NameId(al.name));
        if (it == byId.end()) { Log("reloc: alias 0x%X '%s' is not registered in this exe", al.oldRva, al.name); st.cache[al.oldRva] = 0; continue; }
        st.cache[al.oldRva] = it->second;
        Log("reloc: 0x%X -> +0x%llX (by name '%s')%s", al.oldRva, static_cast<unsigned long long>(it->second - m.base), al.name,
            st.use ? "" : "   [dry run: not used]");
    }
    // Every rva the mod uses, in ascending order; each unique match narrows the window of the next ones.
    std::vector<uint32_t> todo;
    for (uint32_t r : kUsedRvas) if (!st.cache.count(r)) todo.push_back(r);
    ResolveAllResult all = ResolveAll(todo, st.anchors, st.starts);
    size_t ok = 0;
    for (size_t i = 0; i < all.sortedRvas.size(); ++i) {
        const uint32_t r = all.sortedRvas[i];
        if (all.matches[i]) {
            const NativeMatch& mm = *all.matches[i];
            st.cache[r] = m.base + mm.newRva; ++ok;
            Log("reloc: 0x%X -> +0x%X (native, moved %s, %d candidate%s)%s", r, mm.newRva, SignedHex(mm.delta).c_str(),
                mm.candidates, mm.candidates == 1 ? "" : "s", st.use ? "" : "   [dry run: not used]");
        } else {
            st.cache[r] = 0;
            Log("reloc: 0x%X not a unique native (%d in the expected window)", r, all.candidates[i]);
        }
    }
    Log("reloc: %zu of %zu fixed rvas resolve to a registered native", ok, sizeof(kUsedRvas) / sizeof(kUsedRvas[0]));
}

uintptr_t ResolveCached(RelocState& st, uint32_t oldRva) {   // caller holds st.mu
    PrepareReloc(st);
    auto c = st.cache.find(oldRva);
    if (c != st.cache.end()) return c->second;
    // an rva outside the list above: same window rule, no refinement
    const ModuleRange m = MainModule();
    int cands = 0;
    uintptr_t addr = 0;
    if (st.anchors.size() >= 3) {
        auto r = ResolveNative(oldRva, st.anchors, st.starts, 0x20, &cands);
        if (r) {
            addr = m.base + r->newRva;
            Log("reloc: 0x%X -> +0x%X (native, moved %s, %d candidate%s)%s", oldRva, r->newRva, SignedHex(r->delta).c_str(),
                r->candidates, r->candidates == 1 ? "" : "s", st.use ? "" : "   [dry run: not used]");
        }
    }
    if (!addr) Log("reloc: 0x%X not a unique native (%d in the expected window)", oldRva, cands);
    st.cache[oldRva] = addr;
    return addr;
}

}  // namespace

const std::vector<NativeRegEntry>& NativeRegistry() {
    static const std::vector<NativeRegEntry> reg = BuildNativeRegistry();
    return reg;
}

void SetNativeReloc(bool use) { auto& st = Reloc(); std::lock_guard<std::mutex> lk(st.mu); st.use = use; }
bool NativeRelocOn() { auto& st = Reloc(); std::lock_guard<std::mutex> lk(st.mu); return st.use; }

uintptr_t NativeByName(const std::string& name) {
    const uint64_t id = NameId(name.c_str());
    for (const auto& e : NativeRegistry()) if (e.id == id) return e.fn;
    return 0;
}

void LogNativesByName(const std::vector<std::string>& names) {
    const ModuleRange m = MainModule();
    const auto& reg = NativeRegistry();
    std::unordered_map<uint64_t, uintptr_t> byId;
    for (auto& e : reg) byId[e.id] = e.fn;
    for (const auto& n : names) {
        auto it = byId.find(NameId(n.c_str()));
        if (it == byId.end()) Log("hasnative: '%s' is not registered in this exe", n.c_str());
        else Log("hasnative: '%s' is at +0x%llx", n.c_str(), static_cast<unsigned long long>(it->second - m.base));
    }
}

uintptr_t FindNativeInvoke() {
    const ModuleRange m = MainModule();
    const auto& reg = NativeRegistry();
    // Prologue of NativeObject::Invoke in the April 2025 exe (rva 0x160F950): 7 pushes + sub rsp,40h.
    static const uint8_t expect[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40};
    const uint32_t kOldRva = 0x160F950;
    std::map<uintptr_t, int> vptrs;
    int looked = 0;
    for (auto& e : reg) {
        if (looked >= 64) break;
        uintptr_t vp = 0;
        if (e.obj && SafeRead(e.obj, &vp, sizeof(vp)) && vp >= m.base && vp < m.base + m.size && !(vp >= m.text && vp < m.text + m.textSize)) ++vptrs[vp];
        ++looked;
    }
    uintptr_t vt = 0; int best = 0;
    for (auto& kv : vptrs) if (kv.second > best) { best = kv.second; vt = kv.first; }
    if (!vt || best * 2 < looked) { Log("invoke: the registered natives do not share one vtable (%d of %d), not looking further", best, looked); return 0; }
    Log("invoke: %d of %d native objects use the vtable at +0x%llx", best, looked, static_cast<unsigned long long>(vt - m.base));
    uintptr_t found = 0; int matches = 0;
    for (int slot = 0; slot < 32; ++slot) {
        uintptr_t t = 0;
        if (!SafeRead(vt + 8 * slot, &t, sizeof(t))) break;
        if (t < m.text || t >= m.text + m.textSize) continue;
        uint8_t b[sizeof(expect)] = {};
        const bool same = SafeRead(t, b, sizeof(b)) && std::memcmp(b, expect, sizeof(b)) == 0;
        const int64_t moved = static_cast<int64_t>(t - m.base) - static_cast<int64_t>(kOldRva);
        Log("invoke: vtable slot %d -> +0x%llx%s", slot, static_cast<unsigned long long>(t - m.base), same ? "  (prologue matches)" : "");
        if (same && moved >= 0x3000 && moved <= 0x4800) { ++matches; found = t; }
        else if (same) Log("invoke:   ...but it moved %s from 0x160F950, outside the 0x3000..0x4800 expected", SignedHex(moved).c_str());
    }
    if (matches != 1) { Log("invoke: %d plausible match(es); NativeObject::Invoke not identified", matches); return 0; }
    Log("invoke: NativeObject::Invoke = +0x%llx (moved %s from 0x160F950)", static_cast<unsigned long long>(found - m.base),
        SignedHex(static_cast<int64_t>(found - m.base) - kOldRva).c_str());
    return found;
}

uintptr_t RelocatedNative(uint32_t oldRva) {
    auto& st = Reloc();
    std::lock_guard<std::mutex> lk(st.mu);
    uintptr_t a = ResolveCached(st, oldRva);
    return st.use ? a : 0;
}

void RelocReport() {
    auto& st = Reloc();
    std::lock_guard<std::mutex> lk(st.mu);
    size_t ok = 0;
    for (uint32_t r : kUsedRvas) if (ResolveCached(st, r)) ++ok;
    Log("reloc report: %zu of %zu rvas resolve to a registered native%s", ok, sizeof(kUsedRvas) / sizeof(kUsedRvas[0]),
        st.use ? " (in use)" : " (dry run: not used)");
}

} // namespace coop
