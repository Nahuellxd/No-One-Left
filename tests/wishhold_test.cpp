#include "core/wishhold.h"
#include <cstdio>
#include <vector>
using namespace coop;
struct Entry { uint64_t a, sid; };
struct Registry {   // as the game's: two lists, 168 bytes apart
    alignas(8) uint8_t raw[192]{}; std::vector<Entry> e[2]; std::vector<Entry*> p[2];
    void Set(int k, std::vector<uint64_t> sids) {
        e[k].clear(); p[k].clear(); for (auto s : sids) e[k].push_back({0, s}); for (auto& x : e[k]) p[k].push_back(&x);
        *reinterpret_cast<uint32_t*>(raw + 168 * k) = uint32_t(p[k].size()); *reinterpret_cast<Entry***>(raw + 168 * k + 8) = p[k].data();
    }
    uintptr_t At() const { return reinterpret_cast<uintptr_t>(raw); }
};
int main() {
    int bad = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) { ++bad; printf("FAIL %s\n", what); } };
    Registry r; const uint64_t dina[3] = {11, 12, 13}, ellie[2] = {21, 22};
    r.Set(0, {1, 2, 11, 12, 21, 22}); r.Set(1, {13});
    check(MissingWishes(r.At(), dina, 3) == 0 && MissingWishes(r.At(), ellie, 2) == 0, "all wanted, over both lists");
    r.Set(0, {1, 2, 21, 22}); r.Set(1, {});   // the partner's PC, 14:08:17: rewritten by the level, with Ellie, without Dina
    check(MissingWishes(r.At(), dina, 3) == 7, "our own body's files are missed");
    check(MissingWishes(r.At(), ellie, 2) == 0, "the clone's, wanted by the level, are not asked twice");
    r.Set(0, {11, 13}); check(MissingWishes(r.At(), dina, 3) == 2, "only the lost one");
    r.p[0][0] = nullptr; check(MissingWishes(r.At(), dina, 3) == 3, "an empty entry is skipped");
    std::vector<uint64_t> many(64); for (int i = 0; i < 64; ++i) many[i] = 100 + i;
    check(MissingWishes(r.At(), many.data(), 64) == ~0ull, "64 names"); check(!MissingWishes(r.At(), many.data(), 65) && !MissingWishes(0, dina, 3), "refused");

    using A = OwnLookHold::Act; OwnLookHold h;
    check(h.Poll(0, true, 5, false, false) == A::None, "no look asked for (host)");
    h.look = 7;
    check(h.Poll(10, true, 5, true, true) == A::None, "kept while it changes");
    check(h.Poll(20, true, 7, false, true) == A::None, "kept while worn");
    check(h.Poll(30, false, 0, false, true) == A::None && h.Poll(400, false, 0, false, true) == A::None && h.Poll(410, true, 7, false, true) == A::None, "moved in memory");
    check(h.Poll(500, false, 0, false, true) == A::None && h.Poll(1000, false, 0, false, true) == A::Release, "taken by a load");
    check(h.Poll(1100, false, 0, false, false) == A::None, "released once");
    check(h.Poll(1200, true, 5, false, false) == A::None && h.Poll(1300, true, 7, false, false) == A::Hold, "back as Ellie, then as Dina");
    check(h.Poll(1400, true, 0, false, true) == A::None, "look not readable");
    check(h.Poll(1500, true, 5, false, true) == A::Release, "wears something else");
    puts(bad ? "FAIL wishhold" : "PASS wishhold"); return bad;
}
