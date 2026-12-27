// The partner shown with the very pose the other player has, frame by frame (core/animlist.h, core/animwire.h).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include "core/bodypose.h"

namespace coop {
// Each script tick. players: the game's table of player handles (16 bytes each: node, id). take: write down the pose of player
// `from`; give: show player 1 (toProc) with the poses received. Both off leaves the game's own pose at once. The first call with
// either on puts the hook in.
void AnimCopyTick(bool take, bool give, uintptr_t players, unsigned from, uintptr_t toProc);
std::vector<std::vector<uint8_t>> AnimCopyPackets();        // the newest pose taken, packed; none when there is none since the last time
void AnimCopyReceive(const std::vector<uint8_t>& packed);    // from the other PC, or our own to prove it
void AnimCopyRemove();
// Where the turn of a joint (a bodypose::Bone) of this body is right now, 0 when not known. Only to look at.
uintptr_t JointTurnAt(uintptr_t proc, int bone);
// Our own animations (core/bodypose.h) over whatever the game shows on player `index`. Each script tick while wanted; proc: that
// player. False: they cannot be shown on this body (said once in the log), the game's own have to do.
bool OwnPoseTick(unsigned index, uintptr_t players, uintptr_t proc, const bodypose::Order& order);
// Once: a hand that takes something or two that go through a drawer, over whatever the body does. Not while it is down. Script tick.
bool OwnGrab(unsigned index, uintptr_t players, uintptr_t proc, const bodypose::Grab& what);
unsigned OwnGrabFrames(unsigned index);   // in how many frames the last one has been seen
bool OwnPoseShown(unsigned index);   // it is on her right now
}
