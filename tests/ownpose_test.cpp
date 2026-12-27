// The part of our own animations that touches the game's memory (src/mod/anim_copy.cpp), on a body laid out in memory as the game
// has it, and with the list of steps carried out here as the game would.
#include "../src/mod/anim_copy.cpp"
#include "made_body.h"
#include <array>
#include <cstdarg>
namespace coop {
void Log(const char* f, ...) { va_list a; va_start(a, f); std::vprintf(f, a); va_end(a); std::puts(""); }
uint8_t* TrampolineSlot(uintptr_t) { return nullptr; }
ModuleRange MainModule() { return {}; }
bool SafeRead(uintptr_t, void*, size_t) { return false; }
}
using namespace coop;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { ++bad; std::printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
template <class T> static void Put(std::vector<uint8_t>& m, size_t at, T v) { std::memcpy(m.data() + at, &v, sizeof v); }
int main() {
    const auto g = Body(11, false, 1, false); CHECK(!g->wrong);
    const int n = g->n, all = n + 3, nf = 7, nv = 2;                       // three more that hang elsewhere, as the game's helpers do
    std::vector<uint8_t> rig(256), h(200000), names(16 * all); std::vector<std::string> word(all, "helper");
    word[0] = "root"; for (int j = 0; j < kJoints; ++j) if (g->at[j] >= 0) word[g->at[j]] = kNames[j];
    for (int s = 0; s < 2; ++s) for (int f = 0; f < 5; ++f) for (int i = 0; i < 3; ++i) word[g->finger[s][f][i]] = std::string(s ? "r_" : "l_") + std::array{"index", "middle", "ring", "pinky", "thumb"}[f] + char('a' + i);
    const auto at = [](auto& v) { return reinterpret_cast<uintptr_t>(v.data()); };
    for (int i = 0; i < all; ++i) Put(names, 16 * i + 8, reinterpret_cast<uintptr_t>(word[i].c_str()));
    Put<uint32_t>(rig, 0x44, all); Put(rig, 0x50, at(h)); Put(rig, 0x68, at(names));
    Put<uint32_t>(h, 4, 0xABCD1234); Put<uint16_t>(h, 0x12, n); Put<uint16_t>(h, 0x14, nf); Put<uint16_t>(h, 0x18, nv);
    const uint32_t rest = 256, tree = 100000; Put(h, 0x20, rest); Put(h, 0x3C, tree); std::memcpy(h.data() + rest, g->rest, 48 * n);
    Put<uint32_t>(h, tree + 20, 40); const size_t ps = tree + 20 + 4 + 40 - 24;
    for (int i = 0; i < all; ++i) Put<int32_t>(h, ps + 16 * i + 4, i < n ? g->parent[i] : i == n ? -1 : n);
    static bodypose::Rig read; int floats = 0, masks = 0; std::string what;
    CHECK(ReadRig(at(rig), read, floats, masks, what)); std::printf("%s\n", what.c_str());
    CHECK(read.n == n && floats == 28 && masks == 64); for (int j = 0; j < kJoints; ++j) CHECK(read.at[j] == g->at[j]);
    for (int i = 0; i < n; ++i) CHECK(read.parent[i] == g->parent[i]);
    CHECK(read.fingers[0] && read.fingers[1]); for (int s = 0; s < 2; ++s) for (int f = 0; f < 5; ++f) for (int i = 0; i < 3; ++i) CHECK(read.finger[s][f][i] == g->finger[s][f][i]);
    { static bodypose::Rig r; std::string w; word[g->at[KneeL]] = "l_kneX"; CHECK(!ReadRig(at(rig), r, floats, masks, w)); std::printf("%s\n", w.c_str()); word[g->at[KneeL]] = "l_knee"; CHECK(!ReadRig(16, r, floats, masks, w)); }
    // The list, frame by frame.
    Own& o = g_mine[0]; o.rig = read; o.floats = floats; o.masks = masks; o.ready = true; Seed(o, {}); o.order.what = bodypose::Order::Down;
    std::vector<uint32_t> buf(4096); struct { uintptr_t buf; uint32_t room, end; uint64_t a; uint32_t b, c; } cmds{}; uintptr_t ctx[2] = {at(rig), 0};
    struct Slot { std::vector<Row> r; float w = -1; }; float low = 9, hand = 9; int with = 0;
    for (int f = 0; f < 330; ++f) {
        if (f == 240) { o.grab.kind = bodypose::Grab::Take; o.grab.height = 0.55f; o.grabAt = static_cast<double>(NowMs()); }   // a hand to the floor over what the game shows
        if (f == 200) o.order.what = bodypose::Order::None;
        const uint32_t begin = 5; const uint32_t list[] = {2u << 16 | animlist::Header, 3, 2u << 16 | Empty, 0, 2u << 16 | Empty, 1, 2u << 16 | End, 77};
        std::memcpy(buf.data() + begin, list, sizeof list); cmds = {reinterpret_cast<uintptr_t>(buf.data()), 4096, begin + 8, 0, 0, 0};
        ShowOwn(o, reinterpret_cast<uintptr_t>(ctx), reinterpret_cast<uintptr_t>(&cmds), begin);
        const uint32_t slots = buf[begin + 1]; std::vector<Slot> s(slots); bool end = false; const bool grew = cmds.end != begin + 8; CHECK(!grew || slots == 4);
        for (uint32_t i = begin; i < cmds.end; i += buf[i] >> 16) {
            CHECK(!end && (buf[i] >> 16) > 0); const uint32_t* c = &buf[i];
            switch (c[0] & 0xFFFF) {
            case Empty: CHECK(c[1] < slots); s[c[1]].r.assign(g->rest, g->rest + n); break;
            case Capture: { CHECK(c[1] == 0 && !s[0].r.empty()); const auto* b = reinterpret_cast<const Sub*>(Get64(c + 2)); CHECK(b->id == 0xABCD1234 && b->floats && b->masks && !(reinterpret_cast<uintptr_t>(b->joints) & 15)); 
                // Only the joints the pose has are written, the rest is left as it was (log e95e8cfc: no pose was ever taken for whole).
                for (int j = 0; j < n; ++j) if (word[j] != "helper" || j == 1 || j == g->at[HeadB] + 1) { static_cast<Row*>(b->joints)[j] = s[0].r[j]; if (j == g->at[HeadB] + 1) for (float& v : static_cast<Row*>(b->joints)[j].q) v *= f % 2 ? 1.3f : 0.8f; }   // the face: mixed turns that are not of length 1 (log 2f74458d)
                std::memset(b->masks, 0xFF, 16 * nv); break; }
            case Restore: { const int face = g->at[HeadB] + 1; for (int k = 0; k < 4; ++k) CHECK(std::fabs(static_cast<const Row*>(reinterpret_cast<const Sub*>(Get64(c + 2))->joints)[face].q[k] - g->rest[face].q[k]) < 1e-4f); CHECK(c[1] < slots); const auto* b = reinterpret_cast<const Sub*>(Get64(c + 2)); CHECK(b->id == 0xABCD1234 && *static_cast<uint8_t*>(b->masks) == 0xFF); const auto* r = static_cast<const Row*>(b->joints); s[c[1]].r.assign(r, r + n); break; }
            case Blend: { CHECK(c[1] < slots && c[2] < slots && c[3] == 0 && !s[c[2]].r.empty()); std::memcpy(&s[0].w, c + 5, 4); if (s[0].w > 0.99f) { s[0].r = s[c[2]].r; ++with; } break; }
            case End: CHECK(c[1] == 77); end = true; break;
            }
        }
        CHECK(end); Q q; V p; read.WorldOf(s[0].r.data(), read.at[HeadB], q, p); if (f > 120 && f < 198) low = std::min(low, p.y);
        if ((f > 236 && f < 240) || f > 320) CHECK(!grew);
        if (f > 262 && f < 268) { read.WorldOf(s[0].r.data(), read.at[WristR], q, p); hand = std::min(hand, p.y); }
        Sleep(16);
    }
    std::printf("whole in %d frames, head down to %.2f m, shown %u, waited %u, unfit %u; the hand down to %.2f m, in %u frames\n", with, low, o.shown.load(), o.waited.load(), o.unfit.load(), hand, o.grabbed.load());
    CHECK(o.odd == 0 && with > 150 && low < 0.75f && low > 0.3f && !o.unfit && o.waited <= 4 && hand < 0.75f && o.grabbed > 40 && !g_ownBroke);
    { uint32_t none = 0; ctx[0] = 64; cmds.end = 13; ShowOwn(o, reinterpret_cast<uintptr_t>(ctx), reinterpret_cast<uintptr_t>(&cmds), 5); CHECK(cmds.end == 13); (void)none; }   // a body that is gone
    std::printf(bad ? "ownpose: FAILED %d\n" : "ownpose: PASS\n", bad); return bad != 0;
}
