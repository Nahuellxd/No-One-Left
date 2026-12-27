// The partner in the story Dina's part.
#undef NDEBUG
#include "core/scenehelp.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
using namespace coop;
int main() {
    using Do = SceneHelp::Do;
    SceneHelp h; uint64_t t = 1000;
    assert(h.Update(t, true, true, true) == Do::None && !h.Holds());   // nothing was given to her
    h.Sent(t); assert(h.Holds() && !h.Shown());
    assert(h.Update(t += 60, false, false, false) == Do::None && h.Holds());   // the story's turn begins a little later
    assert(h.Update(t += 60, true, false, true) == Do::None);                  // not there yet
    assert(h.Update(t += 60, true, true, true) == Do::ShowPartner && h.Shown());
    for (int i = 0; i < 200; ++i) assert(h.Update(t += 60, true, true, true) == Do::None);
    assert(h.Update(t += 200, false, true, true) == Do::None && h.Update(t += 60, true, true, true) == Do::None);   // between two animations
    h.Sent(t += 60); assert(h.Shown());                                        // the next one: still she
    assert(h.Update(t += 3000, true, true, false) == Do::Over && !h.Holds() && !h.Failed());
    // She never plays it: the story's Dina keeps the whole scene, and the next scene is tried again.
    h.Sent(t += 60); assert(h.Update(t += 1100, false, true, true) == Do::None);
    assert(h.Update(t += 200, false, true, true) == Do::ShowStory && !h.Holds() && h.Failed());
    h.Sent(t += 60); assert(!h.Holds() && h.Update(t += 60, true, true, true) == Do::None);
    h.Update(t += 60, false, false, false); h.Sent(t += 60); assert(h.Holds());
    // She drops out half-way.
    assert(h.Update(t += 60, true, true, true) == Do::ShowPartner);
    assert(h.Update(t += 400, true, false, true) == Do::None && h.Update(t += 200, true, false, true) == Do::ShowStory && !h.Shown());
    h.Reset(); assert(!h.Failed());
    // The end: the story's Dina is done and walks off. The clone stays, held still, until the story's turn is over.
    for (const bool plays : {false, true}) {
        h.Sent(t += 60); assert(h.Update(t += 60, true, true, true, true) == Do::ShowPartner);
        for (int i = 0; i < 20; ++i) assert(h.Update(t += 60, plays, false, true, false) == Do::None && h.Shown() && h.Holds());
        assert(h.Update(t += 60, plays, false, false, false) == Do::Over && !h.Holds() && !h.Failed());
    }
    std::puts("PASS: scenehelp");
}
