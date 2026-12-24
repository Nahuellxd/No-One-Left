// Recreated regression from the documented 2026-12-20 behavior. Not original bytes.
#include "core/combatsync.h"
#include <iostream>
using namespace coop;
int main() {
    CombatReplay r;
    CombatWire w;
    CombatReading c;
    if (r.Update(1000,w,c,true).meleeUntil) return 1;
    w.meleeSeq=2;
    if (r.Update(1010,w,c,true).meleeUntil!=1110) return 2;
    if (r.Update(1020,w,c,false).meleeUntil) return 3;
    w.meleeSeq=200;
    if (r.Update(1021,w,c,true).meleeUntil) return 4;
    w.meleeSeq=201;
    if (r.Update(1022,w,c,true).meleeUntil!=1122) return 5;
    if (r.Update(1300,w,c,true).meleeUntil>1300) return 6;
    std::cout << "PASS combat_relink_cadence: stale clear, rebaseline, immediate new pulse\n";
}
