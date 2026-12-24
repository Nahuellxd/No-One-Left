// hw_watch: what the clone's removal is traced with. Another thread calls a function with two arguments and writes a
// field; the watch must see the one call that matters and the write, with the caller, and the program must go on.
#include "mod/hw_watch.h"
#include "core/regionstub.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <utility>
using namespace coop;
static std::atomic<int> go{0}, ran{0};
alignas(8) static volatile uint32_t field = 7;
extern "C" __declspec(noinline) void Victim(uint64_t* p) { *p += 1; ran++; }
static uint64_t a, b;
__declspec(noinline) static void Caller() { for (int i = 0; i < 1000; ++i) Victim(&a); Victim(&b); Victim(&b); for (int i = 0; i < 1000; ++i) Victim(&a); field = 0; ran++; }
static bool Wanted(const void* c, uint64_t* d) { d[0] = *reinterpret_cast<uint64_t*>(static_cast<const CONTEXT*>(c)->Rcx); return static_cast<const CONTEXT*>(c)->Rcx == reinterpret_cast<uint64_t>(&b); }
static DWORD WINAPI Work(void*) { while (!go) Sleep(1); Caller(); return 0; }
static int g_after = 0; static bool g_aligned = false;
__declspec(noinline) static void After() { alignas(16) volatile float v[4] = {}; ++g_after; g_aligned = (reinterpret_cast<uintptr_t>(v) & 15) == 0; }
// The stub in a small function shaped like the game's: result kept, both registers restored from the stack, stack intact.
static bool StubWorks() {
    const uint8_t head[] = {0x57, 0x56, 0x48,0x81,0xEC,0x68,1,0,0, 0x48,0xC7,0x84,0x24,0x60,1,0,0,5,0,0,0, 0x48,0xC7,0x84,0x24,0x58,1,0,0,7,0,0,0,
                            0xBF,1,0,0,0, 0xBE,2,0,0,0, 0xB8,100,0,0,0};
    const uint8_t after[16] = {0x48,0x8B,0xBC,0x24,0x60,1,0,0, 0x48,0x8B,0xB4,0x24,0x58,1,0,0};
    const uint8_t tail[] = {0x48,1,0xF8, 0x48,1,0xF0, 0x48,0x81,0xC4,0x68,1,0,0, 0x5E, 0x5F, 0xC3};
    auto* m = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!m) return false;
    std::memcpy(m, head, sizeof head); uint8_t* at = m + sizeof head;
    std::memcpy(at, after, 16); std::memcpy(at + 16, tail, sizeof tail);
    const auto run = reinterpret_cast<uint64_t (*)()>(m);
    const bool plain = run() == 112 && g_after == 0;
    const auto stub = RegionStub(reinterpret_cast<uintptr_t>(&After), reinterpret_cast<uintptr_t>(at + 16), after);
    uint8_t* s = m + 1024; std::memcpy(s, stub.data(), stub.size());
    const uint8_t jmp[6] = {0xFF, 0x25}; std::memcpy(at, jmp, 6); std::memcpy(at + 6, &s, 8);
    return plain && run() == 112 && run() == 112 && g_after == 2 && g_aligned;
}
int main() {
    int bad = 0;
    if (!StubWorks()) { puts("FAIL stub"); ++bad; }
    for (int round = 0; round < 2; ++round) {
        go = 0; ran = 0; field = 7;
        HANDLE t = CreateThread(nullptr, 0, Work, nullptr, 0, nullptr); Sleep(30);
        HwWatchSlot w; w.addr = reinterpret_cast<uintptr_t>(&field); w.len = 4; w.writeOnly = true; w.stack = true; w.name = "field";
        HwWatchSlot k; k.addr = reinterpret_cast<uintptr_t>(&Victim); k.execute = true; k.take = Wanted; k.stack = true; k.name = "call";
        std::string err; bool armed;
        if (round) { armed = HwWatchArm({k}, err) && HwWatchAdd(w, err); std::swap(k, w); }   // the second one added while the first runs
        else armed = HwWatchArm({w, k}, err);
        go = 1; const bool done = WaitForSingleObject(t, 10000) == WAIT_OBJECT_0;
        const auto s = HwWatchStacks(); HwWatchStop();
        int calls = 0, writes = 0, named = 0;
        const auto lo = reinterpret_cast<uintptr_t>(&Caller);
        for (const auto& h : s) { ((h.slot != 0) != (round != 0) ? calls : writes)++; for (auto c : h.callers) if ((h.slot || true) && c > lo && c < lo + 400) { ++named; break; } }
        printf("round %d armed %d (%s) done %d ran %d calls %d writes %d with the caller %d\n", round, armed, err.c_str(), done, ran.load(), calls, writes, named);
        if (!armed || !done || ran != 2003 || calls != 2 || writes != 1 || named < 1) ++bad;
    }
    puts(bad ? "FAIL hwwatch" : "PASS hwwatch: the two different calls with that argument and the write");
    return bad;
}
