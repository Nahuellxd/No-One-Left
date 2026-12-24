#include "core/combatsync.h"
#include <cassert>
#include <iostream>
using namespace coop;
static constexpr uint64_t pistol=101,rifle=202;

static void queued_shot() {
    CombatReplay replay;
    CombatWire wire; wire.weapon=pistol; wire.clip=6;
    CombatReading clone; clone.weapon=pistol; clone.clip=6;
    assert(replay.Update(1000,wire,clone,true).triggerUntil==0);
    wire.weapon=rifle; wire.clip=4;
    replay.Update(1130,wire,clone,true);
    --wire.clip; ++wire.fireSeq;
    assert(!replay.Update(1163,wire,clone,true).triggerUntil&&replay.PendingShots()==1);
    clone.weapon=rifle; clone.switching=true;
    assert(!replay.Update(1196,wire,clone,true).triggerUntil&&replay.PendingShots()==1);
    clone.switching=false; clone.clip=0;
    const auto empty=replay.Update(1229,wire,clone,true);
    assert(!empty.triggerUntil&&empty.setClip==4&&replay.PendingShots()==1);
    clone.clip=4;
    assert(replay.Update(1262,wire,clone,true).triggerUntil==1332&&replay.PendingShots()==0);
    wire.weapon=pistol;
    assert(!replay.Update(1300,wire,clone,true).triggerUntil);
    assert(!replay.Update(1500,wire,clone,true).triggerUntil);
}

static void ambiguous_then_native() {
    CombatReplay replay; replay.padFire=false;
    CombatWire wire; wire.weapon=pistol; wire.clip=6;
    CombatReading clone; clone.weapon=pistol; clone.clip=6;
    replay.Update(1000,wire,clone,true);
    wire.weapon=rifle; wire.clip=3; ++wire.fireSeq;
    clone.weapon=rifle; clone.clip=4;
    assert(!replay.Update(1100,wire,clone,true).fire&&replay.PendingShots()==0);
    wire.clip=2; ++wire.fireSeq;
    assert(replay.Update(1200,wire,clone,true).fire==1);
    assert(!replay.Update(1400,wire,clone,true).fire);
    wire.weapon=0; wire.clip=-1; ++wire.fireSeq;
    assert(!replay.Update(1500,wire,clone,true).fire&&replay.PendingShots()==0);
    wire.weapon=rifle; wire.clip=2;
    assert(!replay.Update(1600,wire,clone,true).fire);
}

static void expire_or_revert(bool expire) {
    CombatReplay replay;
    CombatWire wire; wire.weapon=rifle; wire.clip=6;
    CombatReading clone; clone.weapon=pistol; clone.clip=6;
    replay.Update(100,wire,clone,true);
    wire.clip=5; ++wire.fireSeq;
    assert(!replay.Update(150,wire,clone,true).triggerUntil&&replay.PendingShots()==1);
    if (expire) clone.weapon=rifle;
    else wire.weapon=pistol;
    const auto t=expire?1650:200;
    assert(!replay.Update(t,wire,clone,true).triggerUntil&&replay.PendingShots()==0);
    assert(!replay.Update(t+120,wire,clone,true).triggerUntil);
}

static void unrelated_pulses_intact() {
    CombatReplay replay;
    CombatWire wire;
    CombatReading clone;
    replay.Update(1000,wire,clone,true);
    ++wire.meleeSeq;
    assert(replay.Update(1030,wire,clone,true).meleeUntil==1130);
    ++wire.throwSeq;
    const auto thrown=replay.Update(1060,wire,clone,true);
    assert(thrown.throwPressed&&thrown.triggerUntil==1130);
    assert(replay.Update(1090,wire,clone,true).triggerUntil==1130);
    assert(!replay.Update(1110,wire,clone,false).triggerUntil);
}

int main() {
    queued_shot(); ambiguous_then_native(); expire_or_revert(true); expire_or_revert(false);
    unrelated_pulses_intact();
    std::cout<<"PASS: matched weapon, switch, empty clip, ambiguity, expiry, reversal, throws and melee\n";
}
