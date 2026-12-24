// How soon the clone is there (core/clonestart.h) and the settings that outlive the mod's folder (core/remembered.h).
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include "core/clonestart.h"
#include "core/remembered.h"
using namespace coop;

int main() {
    const std::vector<std::string> ours{"dina-player-skel", "dina-player-head", "backpack-rogue-ellie-base"};
    assert(OnlyOurs({"dina-player-skel", "dina-player-head"}, ours));
    assert(!OnlyOurs({"dina-player-skel", "wat-explore-crossover"}, ours) && !OnlyOurs({}, ours) && !OnlyOurs({"x"}, {}));
    {   // the host's v4 log: level quiet for 118 s when the partner came in, our files landed 1.3 s later
        SpawnQuiet q; q.level = 118000; q.task = 150000; q.ours = 1000; assert(!q.Ok(20000, true)); q.ours = 1500; assert(q.Ok(20000, true));
        q.level = 19999; assert(!q.Ok(20000, true)); q.level = 20000; q.task = 5; assert(!q.Ok(20000, true) && q.Ok(20000, false));
        assert(SpawnQuiet{}.Ok(20000, true));
    }
    {
        CloneStart c;
        assert(!c.MayMove(true, 1, 99999) && !c.MayMove(true, 2, 99999) && !c.MayMove(true, 7, 99999) && !c.MayMove(true, 3, 1999) && c.MayMove(true, 3, 2000) && c.MayMove(true, 0, 0));
        assert(!c.MayMove(false, 3, 99999) && !c.MayMove(false, 4, 1499) && c.MayMove(false, 4, 1500) && c.MayMove(false, 0, 0));
        assert(!c.Dress(1999, true) && c.Dress(2000, true) && !c.Dress(9999, false) && c.Dress(10000, false));
        c.fast = false; assert(!c.MayMove(true, 3, 29999) && !c.MayMove(false, 4, 14999) && !c.Dress(29999, true) && c.Dress(30000, false) && c.CheckMs() == 15000);
    }
    const std::vector<OldFolder> old{{"client", "Pepe", "10.0.0.1", 5}, {"client", "Dina", "10.0.0.2", 9}, {"host", "Ana", "", 20}, {"client", "Pepa", "", 7}};
    assert((ChoosePlayerData(true, {"Dina", ""}, {}, old) == PlayerData{"Pepa", "10.0.0.2"}));       // newest of each, never the shipped name
    assert((ChoosePlayerData(true, {"", ""}, {"Luz", "10.0.0.9"}, old) == PlayerData{"Luz", "10.0.0.9"}));
    assert((ChoosePlayerData(true, {"Sol", "10.0.0.7"}, {"Luz", "10.0.0.9"}, old) == PlayerData{"Sol", "10.0.0.7"}));   // typed wins
    assert((ChoosePlayerData(true, {"", ""}, {"Dina", ""}, old) == PlayerData{"Pepa", "10.0.0.2"}));   // a default that was saved is no choice
    assert((ChoosePlayerData(false, {"Ellie", ""}, {}, old) == PlayerData{"Ana", ""}));
    assert((ChoosePlayerData(true, {"", ""}, {}, {}) == PlayerData{"Dina", ""}) && (ChoosePlayerData(false, {"", "1.2.3.4"}, {}, {}) == PlayerData{"Ellie", ""}));
    const PlayerData d{"Jos\xC3\xA9 2", "10.0.0.7"};
    assert(ParsePlayerData(PlayerDataText(d)) == d && ParsePlayerData(PlayerDataText({"a\r\nHostAddress = x", "1.2.3.4"})).host == "1.2.3.4" && ParsePlayerData("") == PlayerData{});
    std::puts("PASS: start");
}
