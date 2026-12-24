#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop {

// Hardware data watchpoints (debug registers) on every thread of the game, for research: which
// code reads or writes an address. Arm from the mod's own thread (it is skipped). Hits are counted
// per instruction in the exception handler (no logging there); HwWatchReport() disarms and returns
// one line per slot and instruction (rva, count, up to 3 return addresses found on the stack).
struct HwWatchSlot {
    uintptr_t addr = 0;
    uint8_t len = 8;        // 1, 2, 4 or 8 (addr aligned to it)
    bool writeOnly = false; // false: reads and writes
    std::string name;
    bool execute = false;   // stop when the code at addr is about to run (len and writeOnly unused)
    // Keep the whole call stack of each different hit: HwWatchStacks(). take (may be null: every hit) says which hits
    // count and what to note of them; data[0] and the nearest callers tell one hit from another. It runs inside the
    // exception handler and may read bad memory: no locks, no allocation, no logging.
    bool stack = false;
    bool (*take)(const void* context, uint64_t data[24]) = nullptr;
};
struct HwWatchStack { int slot; uint32_t thread; uintptr_t at; uintptr_t callers[24]; uint64_t data[24]; };
bool HwWatchArm(const std::vector<HwWatchSlot>& slots, std::string& err);
bool HwWatchAdd(const HwWatchSlot& slot, std::string& err);   // one more, without stopping the others
bool HwWatchArmed();
std::vector<HwWatchStack> HwWatchStacks();   // new ones since the last call; stays armed
std::vector<std::string> HwWatchReport();   // disarms
void HwWatchStop();                         // disarms without a report (unload)

} // namespace coop
