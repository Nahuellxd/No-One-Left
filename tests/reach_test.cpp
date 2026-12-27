#undef NDEBUG
#include "core/reach.h"
#include <cassert>
#include <cstdio>
using namespace coop;
static ReachIn At(uint64_t t) { ReachIn in; in.now = t; return in; }
int main() {
    int n = 0;
    {   // on the move: the button down with something near, the hand goes out on layer 1
        ReachWatch w; assert(!w.Update(At(1000)).why);
        auto in = At(1033); in.pressed = true; in.usable = 7; assert(!w.Update(in).why); assert(w.Thing() == 7);
        in = At(1200); in.gesture[1] = 0xAB; auto r = w.Update(in);
        assert(r.why == Reach::Gesture && r.gesture == 0xAB && r.thing == 7);
        // the game says "taken" and the thing goes: the same taking, once
        in = At(1500); in.gesture[1] = 0xAB; in.taken = 1; in.gone = true; assert(!w.Update(in).why);
        for (uint64_t t = 1533; t < 6000; t += 33) { in.now = t; in.gesture[1] = t < 2000 ? 0xAB : 0; assert(!w.Update(in).why); }
        // the same gesture again is a new one
        in = At(6100); in.taken = 1; in.pressed = true; in.usable = 8; w.Update(in);
        in.now = 6133; in.gesture[1] = 0xAB; r = w.Update(in); assert(r.why == Reach::Gesture && r.thing == 8); ++n;
    }
    {   // an idle one, nobody pressed: not a taking. Nor with the button down and nothing near.
        ReachWatch w; w.Update(At(1000)); auto in = At(1100); in.gesture[1] = 5; assert(!w.Update(in).why);
        in = At(1200); in.gesture[1] = 5; in.pressed = true; assert(!w.Watching(1200)); assert(!w.Update(in).why); assert(w.Watching(1300));
        in.now = 1300; in.gesture[1] = 6; assert(!w.Update(in).why); ++n;
    }
    {   // what was already playing when the button went down is not it, even at the start
        ReachWatch w; auto in = At(1000); in.gesture[1] = 5; w.Update(in);
        in = At(2000); in.gesture[1] = 5; in.pressed = true; in.usable = 7; assert(!w.Update(in).why); ++n;
    }
    {   // only the game's word: a hand that began shortly before counts, else 0 after a moment
        ReachWatch w; w.Update(At(1000)); auto in = At(1100); in.gesture[2] = 9; assert(!w.Update(in).why);
        in = At(2000); in.gesture[2] = 9; in.taken = 1; auto r = w.Update(in); assert(r.why == Reach::Gesture && r.gesture == 9);
        ReachWatch v; in = At(1000); in.taken = 4; v.Update(in); in.now = 1033; in.taken = 5; assert(!v.Update(in).why);
        in.now = 1500; r = v.Update(in); assert(r.why == Reach::Taken && !r.gesture); in.now = 1600; assert(!v.Update(in).why); ++n;
    }
    {   // nothing on the body, nothing said, but the thing is gone
        ReachWatch w; w.Update(At(1000)); auto in = At(1100); in.pressed = true; in.usable = 7; w.Update(in);
        in = At(1700); in.gone = true; auto r = w.Update(in); assert(r.why == Reach::Gone && r.thing == 7 && !w.Thing());
        in = At(9000); in.pressed = true; in.usable = 7; w.Update(in); assert(w.Thing()); w.Update(At(12000)); assert(!w.Thing()); ++n;   // not for ever
    }
    {   // a door, a throw and the layer of looks
        ReachWatch w; w.Update(At(1000)); auto in = At(1100); in.pressed = true; in.usable = 7; w.Update(in);
        in = At(1200); in.blocked = true; in.gesture[1] = 3; assert(!w.Update(in).why); in.now = 1300; in.blocked = false; assert(!w.Update(in).why);
        in = At(3000); in.pressed = true; in.usable = 7; w.Update(in); in.now = 3033; in.gesture[1] = 0x9f9110dcbdc3183dull; assert(!w.Update(in).why);
        in.now = 3066; in.gesture[0] = 4; assert(!w.Update(in).why); ++n;
    }
    {   // the wire
        Reach r{0x1122334455667788ull, 0x99AABBCCDDEEFF00ull, Reach::Gesture}, s; assert(ReadReach(ReachArgs(r), s) && s.gesture == r.gesture && s.thing == r.thing && s.why == r.why);
        auto a = ReachArgs(r); a[16] = 9; assert(!ReadReach(a, s)); a[16] = 0; assert(!ReadReach(a, s)); a.resize(5); assert(!ReadReach(a, s));
        r.gesture = 0xf290644379a2a05eull; assert(!ReadReach(ReachArgs(r), s)); ++n;
    }
    {   // containers by name, as in log 8911e77c; a door is not one
        assert(IsContainer("cab-short-lock...-r-in5-ix161-1") && IsContainer("drawer-kitchen...er-lb4-ps809-1") && IsContainer("interact-drawer-3"));
        assert(!IsContainer("door-1332") && !IsContainer("door-cabin-4") && !IsContainer("item-pickup-rag-small-72") && !IsContainer("ItemPickup") && !IsContainer("")); ++n;
    }
    {   // opened: told once, with the clips as they were seen last
        constexpr uint64_t S = OpenWatch::kScript, M = 0xd4dbd407aeb91987ull; OpenWatch w; Opened o; const Vec3 at{1, 2, 3};
        assert(!w.Update(1000, M, 7, at, 40, 0, 0, o)); assert(!w.Update(1033, S, 7, at, 40, 0, 5, o)); assert(w.Thing() == 7);
        assert(!w.Update(1200, S, 0, {}, 0, 11, 12, o)); assert(!w.Update(1400, S, 0, {}, 0, 0, 0, o)); assert(w.Update(1490, S, 0, {}, 0, 11, 12, o));
        assert(o.thing == 7 && o.thingClip == 11 && o.bodyClip == 12 && o.pos.y == 2 && o.yaw == 40); assert(!w.Update(1600, S, 7, at, 40, 11, 12, o)); assert(!w.Update(3000, M, 7, at, 40, 0, 0, o));
        assert(!w.Update(4000, S, 7, at, 0, 0, 0, o)); assert(!w.Update(4100, M, 7, at, 0, 0, 0, o)); assert(!w.Thing());        // broken off
        assert(!w.Update(5000, S, 0, at, 0, 0, 0, o)); assert(!w.Thing()); ++n;                                                    // a script, no container
        OpenWatch v; assert(!v.Update(1000, S, 7, at, 0, 0, 0, o)); assert(!v.Thing());                                            // in it from the start: unknown
        Opened r; assert(ReadOpened(OpenedArgs({7, 8, 9, at, 40}), r) && r.bodyClip == 9 && r.thingClip == 8 && r.pos.z == 3 && r.yaw == 40);
        auto a = OpenedArgs({7, 8, 9, {NAN, 0, 0}, 0}); assert(!ReadOpened(a, r)); a.resize(20); assert(!ReadOpened(a, r)); assert(!ReadOpened(OpenedArgs({}), r)); ++n;
    }
    {   // the game's own hands
        const auto all = [](const Hand&) { return true; }; const auto name = [](const Hand* h) { return std::string(h->name); };
        assert(kHands[6].gesture == 0x24e8b3ec7bb46927ull);   // as the game has it
        assert(name(PickHand(false, 5, false, all)) == "ellie-scav-tense-pickup-50cm-right-arm" && name(PickHand(false, 95, true, all)) == "ellie-scav-tense-pickup-110cm-left-arm");
        assert(name(PickHand(true, 5, false, all)) == "ellie-scav-tense-crouch-pickup-0cm-right-arm" && name(PickHand(true, 55, true, all)) == "ellie-scav-tense-crouch-pickup-60cm-left-arm");
        assert(name(PickHand(false, 50, true, [](const Hand& h) { return !h.left; })) == "ellie-scav-tense-pickup-50cm-right-arm"); assert(!PickHand(false, 50, true, [](const Hand&) { return false; }));
        for (const auto& h : kHands) { assert(HandOf(h.gesture) == &h && h.clip != h.gesture); Reach r{h.gesture, 7, Reach::Gone}, s; assert(ReadReach(ReachArgs(r), s) && s.gesture == h.gesture); } assert(!HandOf(5)); ++n;
    }
    {   // places: what an animation is laid out around, worked out from where the body is, and the same at another locker
        const auto at = [](float x, float y, float z, float yaw) { Place p; p.p[0] = x; p.p[1] = y; p.p[2] = z; p.q[1] = std::sin(yaw / 2); p.q[3] = std::cos(yaw / 2); return p; };
        const auto same = [](const Place& a, const Place& b) { return a.From(b) < 0.002f; };
        const Place ap = at(48.846f, 2.56f, -270.521f, 0.4f), clip = at(0.1f, 0, -0.65f, -0.3f), body = ap * clip;
        assert(same(body * clip.Back(), ap) && same(ap * ap.Back(), Place{}) && std::fabs(body.Yaw() - 0.1f) < 1e-3f);
        Place tilt; tilt.q[0] = 0.5f; tilt.q[1] = 0.5f; tilt.q[2] = -0.5f; tilt.q[3] = 0.5f; tilt.p[1] = 2; assert(same((ap * tilt) * tilt.Back(), ap) && same((ap * tilt).Back() * (ap * tilt), Place{}));
        const float ahead[3] = {0, 0, 1}; float o[3]; Place::Turn(at(0, 0, 0, 1.5707963f).q, ahead, o); assert(o[0] > 0.999f && std::fabs(o[2]) < 1e-3f);   // yaw turns as the game's: ahead becomes +x
        Opened d; d.thing = 7; d.thingClip = 8; d.bodyClip = 9; d.pos = {body.p[0], body.p[1], body.p[2]}; d.yaw = body.Yaw(); d.fixed = true; d.at = ap;
        Opened r; assert(ReadOpened(OpenedArgs(d), r) && r.fixed && same(r.at, ap) && OpenedArgs(d).size() == 68); auto w = OpenedArgs(d); w.resize(40); assert(ReadOpened(w, r) && !r.fixed && r.thing == 7);   // as v8.43 reads and writes it
        w = OpenedArgs(d); const float bad = NAN; std::memcpy(w.data() + 40, &bad, 4); assert(ReadOpened(w, r) && !r.fixed);
        const Place a1 = at(48.846f, 3.728f, -270.521f, 3.1f), a2 = at(50.462f, 3.728f, -270.521f, 3.1f + 1.5707963f); const Opened t = Twin(d, a1, 11, a2);
        assert(t.thing == 11 && t.twin && t.fixed && t.bodyClip == 9 && same(a2.Back() * t.at, a1.Back() * d.at) && std::fabs(std::hypot(t.pos.x - 50.462f, t.pos.z + 270.521f) - std::hypot(d.pos.x - 48.846f, d.pos.z + 270.521f)) < 1e-3f);
        OpenWatch v; constexpr uint64_t S = OpenWatch::kScript; Opened u; v.Update(1000, 5, 7, {1, 2, 3}, 0, 0, 0, u); v.Update(1033, S, 7, {1, 2, 3}, 0, 8, 9, u, &a1); v.Update(1300, S, 7, {}, 0, 8, 9, u, &ap); assert(v.Update(1500, S, 7, {}, 0, 8, 9, u) && u.fixed && same(u.at, ap)); ++n;
    }
    {   // standing at a locker what lies in it was chosen: log 776441e9, 10:32:48.982 and 10:32:50.211
        Lately l; l.Saw(48982, 7); l.Saw(49000, 8); l.Saw(49010, 7); assert((l.Since(50489) == std::vector<uint64_t>{7, 8}) && l.Since(60000).empty());
        for (uint64_t i = 20; i < 30; ++i) l.Saw(50000, i);
        assert(l.Since(50000).size() == 4 && l.Since(50000)[0] == 29);
        constexpr uint64_t S = OpenWatch::kScript; OpenWatch w; Opened o; w.Update(50211, 5, 0, {}, 0, 0, 0, o); w.Update(50489, S, 7, {1, 2, 3}, 0, 4, 9, o); w.Is(8); assert(w.Thing() == 8);
        assert(w.Update(50950, S, 7, {}, 0, 11, 9, o) && o.thing == 8 && o.thingClip == 11 && o.pos.y == 2); ++n;
    }
    {   // furniture that does not run by itself. A small game: how it takes each way
        struct Said { int way; bool over; float phase, path; };
        const auto play = [](float length, bool runs, bool setGoing, bool obeys, bool again, bool parts) {
            ClipRun r; r.Begin(1000, length); float ph = 0, path = 0; bool going = runs; uint64_t t = 1000;
            for (int i = 0; i < 120; ++i) {
                t += i % 3 ? 33 : 50; const float dt = i % 3 ? 0.033f : 0.05f, before = ph;
                if (going && ph < 1) ph += dt / length;
                const auto go = r.Update(t, ph >= 1 ? 0.f : ph, parts ? path : -1.f);
                if (go.what == ClipRun::Do::Speed && setGoing) going = true;
                if (go.what == ClipRun::Do::Phase && obeys) ph = go.value;
                if (go.what == ClipRun::Do::Again && again) ph = go.value;
                assert(go.what != ClipRun::Do::Phase || go.value <= 0.995f); if (ph > 0.3f && before < 0.8f) path += (ph - before) * 2;
            }
            return Said{r.Way(), r.Over(), ph, path};
        };
        for (const float len : {1.63f, 2.10f}) for (const bool parts : {true, false}) {
            Said s = play(len, true, false, false, false, parts); assert(s.way == 1 && s.over && s.phase >= 1);          // the drawers of log 8afb5f63: left alone
            s = play(len, false, true, false, false, parts); assert(s.way == 2 && s.over && s.phase >= 1);
            s = play(len, false, false, true, false, parts); assert(s.way == 3 && s.over && s.phase > 0.99f && s.path > 0.9f);
            s = play(len, false, false, false, true, parts); assert(s.way == 4 && s.over && s.phase > 0.99f && s.path > 0.8f);
        }
        Said s = play(1.63f, false, false, false, false, true); assert(s.way == 4 && s.over); ++n;                        // nothing helps: it ends all the same
    }
    {   // the clone in our player's place, and only there
        const uint64_t in[4] = {5, kPlayerName, 0, kPlayerName}; uint64_t out[24] = {};
        assert(SpeakOfClone(in, 4, out, 24) && out[0] == 5 && out[1] == kCloneName && out[2] == 0 && out[3] == kCloneName && in[1] == kPlayerName);
        assert(!SpeakOfClone(in, 1, out, 24) && !SpeakOfClone(in, 4, out, 3) && !SpeakOfClone(nullptr, 0, out, 24)); ++n;
    }
    {   // opened by its own script. A small game: when the script answers, whom it moves
        using Do = RealOpen::Do; constexpr uint64_t M = RealOpen::kScriptMove, S = OpenWatch::kScript;
        struct Got { std::vector<Do> all; uint64_t end = 0; };
        const auto play = [](int byUse, int byTell, bool movesHer, bool movesUs, bool oursBefore, float length) {
            RealOpen r; Got g; uint64_t t = 1000, began = 0; const uint64_t us = oursBefore ? S : 1; r.Begin({t, 0, 1, us, 0});
            for (int i = 0; i < 400 && r.On(); ++i) {
                t += 33; const bool runs = began && t >= began; const float ph = runs && t > began + 300 ? std::min(1.f, float(t - began - 300) / 1000 / length) : 0.f;
                const Do d = r.Update({t, ph, runs && movesHer ? (t < began + 300 ? M : S) : 1, runs && movesUs ? M : us, runs ? 9u : 0u});
                if (d == Do::Use && byUse) began = t + byUse;
                if (d == Do::Tell && byTell) began = t + byTell;
                if (d != Do::Nothing) g.all.push_back(d);
            }
            assert(!r.On()); g.end = t; return g;
        };
        assert((play(60, 0, true, false, false, 1.6f).all == std::vector<Do>{Do::Use, Do::Began, Do::Over}));
        assert((play(0, 60, true, false, false, 2.1f).all == std::vector<Do>{Do::Use, Do::Tell, Do::Began, Do::Over}));
        assert((play(60, 0, false, false, false, 1.6f).all == std::vector<Do>{Do::Use, Do::Began, Do::Over}));                    // it opens, she stands still
        const Got no = play(0, 0, false, false, false, 1.6f); assert((no.all == std::vector<Do>{Do::Use, Do::Tell, Do::GaveUp}) && no.end < 3000);
        assert(play(60, 0, false, false, false, 1.6f).end < 1000 + 100 + 60 + 300 + 1600 + 900);                                 // over soon after its animation
        assert(play(60, 0, false, true, false, 1.6f).all.back() == Do::TookOurs);                                                   // our player walks off by herself: never again
        assert((play(60, 0, true, false, true, 1.6f).all == std::vector<Do>{Do::Use, Do::Began, Do::Over})); ++n;                   // ours was opening another one meanwhile
    }
    {   // a kind known from earlier days, laid out at another place; the floor is ours
        assert(IsLocker("cab-short-lock...-r-iv7-de419-1") && !IsLocker("drawer-small-g...et-zr5-mp754-1"));
        for (const bool locker : {false, true}) {
            const auto k = KnownOpening(locker); Place to = k.second; to.p[0] += 10; to.p[2] -= 4; to.p[1] += 3; Opened t = Twin(k.first, k.second, 9, to); OnFloor(t, 2.6f);
            assert(t.thing == 9 && t.twin && t.fixed && t.thingClip && t.bodyClip && t.pos.y == 2.6f && t.at.p[1] == 2.6f && std::fabs(t.pos.x - k.first.pos.x - 10) < 0.01f && std::fabs(t.pos.z - k.first.pos.z + 4) < 0.01f);
        }
        ++n;
    }
    {   // what starts a container's script
        const Heard h = Heard::Open(9); assert(h.name == 0x46bd086be1d40cf2ull && h.value[0] == 9 && h.kind[0] == 7 && h.value[1] && h.kind[1] == 7 && !h.kind[2] && !h.kind[3]); ++n;
    }
    {   // an arm that goes to the thing, and one that swings
        assert(std::fabs(ArmWatch::Towards({0, 1.4f, 0}, {0.5f, 1.3f, 0.2f}, {3, 0, 0}) - 0.5f) < 1e-4f && ArmWatch::Towards({0, 1, 0}, {-0.3f, 1, 0}, {3, 0, 0}) < 0);
        ArmWatch still, reach, walk;
        for (int i = 0; i < 25; ++i) { still.Saw(0.1f); reach.Saw(i < 7 ? 0.1f : 0.5f); walk.Saw(0.4f * std::sin(i * 0.8f)); }
        assert(!still.Reached() && reach.Reached() && !walk.Reached() && std::fabs(reach.Most() - 0.5f) < 1e-5f && reach.Looks() == 25); ++n;
    }
    {   // one way after another until the arm stays
        ArmProbe p; assert(p.Now() == ArmProbe::Tied && p.Result(true) && p.Now() == ArmProbe::Alone && p.Result(false) && p.Kept() && !p.Result(false) && p.Now() == ArmProbe::Alone);
        assert(p.Result(true) && p.Failed() && p.Now() == ArmProbe::Tied && !p.Result(true)); ++n;
    }
    {   // whose hand it is
        assert(TieFor(false, 0, 9, 0) == Tie::Leave && TieFor(true, 0.3f, 4.3f, 0.5f) == Tie::Hers && TieFor(true, 0.3f, 1.f, 0.5f) == Tie::Hers && TieFor(true, 0.3f, 4.f, 5.f) == Tie::Nobody && TieFor(true, 6.f, 0.5f, 6.f) == Tie::Leave && TieFor(true, 6.f, 5.f, 6.f) == Tie::Nobody && TieFor(true, 280.f, 282.f, 281.f) == Tie::Hers && TieFor(false, 280.f, 282.f, 281.f) == Tie::Leave);
        BodyHandle a{1, 2, 0}, b{1, 3, 0}, none; assert(a.Is(a) && !a.Is(b) && !none.Is(none)); ++n;
    }
    {   // the settings of her animation, and what the pad says
        AnimSetting s{33, 0, kPlayerName}; assert(ForHer(s) && s.value == kCloneName && s.key == 33 && !ForHer(s));
        const uint64_t one = PadAnswer(PadAsk::Stick, true); float f; std::memcpy(&f, &one, 4); assert(f == 1.f && !PadAnswer(PadAsk::Stick, false) && !PadAnswer(PadAsk::Button, true)); ++n;
    }
    printf("reach_test: %d groups PASS\n", n);
}
