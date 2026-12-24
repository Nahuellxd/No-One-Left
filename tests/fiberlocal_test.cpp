// A fiber starts on one thread and goes on in another, as the game's jobs do.
#include "core/fiberlocal.h"
#include <windows.h>
#include <cstdio>
using namespace coop;
static FiberLocal<int> g_mark;
static thread_local int t_mark = 0;   // what the mod used before
static void* g_main[2];
static void* g_job;
static int g_step = 0, g_seenAfter = 0, g_threadAfter = -1;
__declspec(noinline) static uintptr_t Me() { return reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->FiberData); }
__declspec(noinline) static int Old() { return t_mark; }
__declspec(noinline) static void SetOld(int v) { t_mark = v; }
static void CALLBACK Job(void*) {
    g_mark.Set(Me(), 7); SetOld(7);
    g_step = 1; SwitchToFiber(g_main[0]);          // waits; the other thread picks it up
    g_seenAfter = g_mark.Get(Me(), 0); g_threadAfter = Old();
    g_mark.Clear(Me()); SetOld(0);
    g_step = 2; SwitchToFiber(g_main[1]);
}
static DWORD WINAPI Second(void*) {
    g_main[1] = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    SwitchToFiber(g_job);
    return 0;
}
int main() {
    int bad = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) { ++bad; printf("FAIL %s\n", what); } };
    g_main[0] = ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    g_job = CreateFiberEx(0, 0x10000, FIBER_FLAG_FLOAT_SWITCH, Job, nullptr);
    SwitchToFiber(g_job);
    check(g_step == 1 && Old() == 7, "the old way leaves the mark on this thread");
    check(g_mark.Get(Me(), 0) == 0 && g_mark.Used() == 1, "another fiber on this thread does not see it");
    HANDLE t = CreateThread(nullptr, 0, Second, nullptr, 0, nullptr);
    WaitForSingleObject(t, 5000);
    check(g_step == 2 && g_seenAfter == 7, "the fiber still has it on the second thread");
    check(g_threadAfter == 0 && Old() == 7, "the old way lost it there and never cleared it here");
    check(g_mark.Used() == 0 && g_mark.Get(Me(), 0) == 0, "nothing is left");
    FiberLocal<int, 2> little;
    check(little.Set(1, 5) && little.Set(1, 6) && little.Get(1, 0) == 6 && little.Used() == 1, "set twice");
    check(little.Set(2, 8) && !little.Set(3, 9) && little.Get(3, -1) == -1, "full");
    little.Clear(3); little.Clear(1);
    check(little.Set(3, 9) && little.Get(3, 0) == 9 && little.Get(2, 0) == 8 && little.Get(1, 0) == 0, "reused");
    printf("%s fiberlocal: %d failed\n", bad ? "FAIL" : "PASS", bad);
    return bad != 0;
}
