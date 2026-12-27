#undef NDEBUG
#include "core/viewstuck.h"
#include <cassert>
#include <cstdio>
using namespace coop;
int main() {
    ViewStuck v; uint64_t t = 1000; Vec3 cam{0, 2, 0}, me{0, 0, 0};
    for (int i = 0; i < 200; ++i) { me.x += 0.1f; cam.x += 0.1f; assert(!v.Update(t += 50, cam, me, false)); }   // it follows
    for (int i = 0; i < 400; ++i) assert(!v.Update(t += 50, cam, me, false));                                    // both stand: reading
    int said = 0;
    for (int i = 0; i < 200; ++i) { me.x += 0.1f; said += v.Update(t += 50, cam, me, false); }                   // walks off, it stays
    assert(said == 1 && v.Stuck());
    cam.x = me.x; assert(!v.Update(t += 50, cam, me, false) && !v.Stuck());                                      // let go
    for (int i = 0; i < 200; ++i) { me.x += 0.1f; assert(!v.Update(t += 50, cam, me, true)); }                   // a scene's camera
    std::puts("PASS: viewstuck");
}
