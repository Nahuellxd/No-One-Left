#pragma once
#include "core/glass.h"
#include <cstdint>
#include <string>
#include <vector>
namespace coop {
struct GlassSeen { GlassBreak b; uintptr_t thing = 0; Vec3 at; bool fresh = false; };
bool GlassInstall(uintptr_t base, unsigned placeAt);   // once; false: this game is not the one we know
void GlassRemove();
std::vector<GlassSeen> GlassTake(unsigned& lost);      // what broke here since the last call
enum class GlassDid : uint8_t { NotHere, Before, Broke, Sent, Failed, Quiet };   // Broke: the game itself has that piece as broken now; Quiet: the same, but without noise; Sent: asked, and it has not
GlassDid GlassDo(const GlassBreak& b, uintptr_t* thing = nullptr);   // in the script context only
bool GlassSame(uint64_t name, uintptr_t thing, uintptr_t& found);   // whether the game finds this very one by its name; script context
uintptr_t GameThing(uint64_t name);                      // a thing of the world by its name, 0: none (or this game is not the one we know); script context
unsigned GlassKnown();                                 // panes that have been seen
}
