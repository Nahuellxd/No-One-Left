// IDA-style byte patterns ("48 8B 05 ?? ?? ?? ??") scanned in the game's .text.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace coop {

struct ModuleRange { uintptr_t base = 0; size_t size = 0; uintptr_t text = 0; size_t textSize = 0; uintptr_t rdata = 0; size_t rdataSize = 0; };
ModuleRange MainModule();

std::optional<uintptr_t> FindPattern(const ModuleRange& m, const std::string& pattern);
// For `mov rax, [rip+disp32]` style hits: address = hit + instrLen + disp32 at hit+dispOffset.
uintptr_t ResolveRip(uintptr_t hit, int dispOffset, int instrLen);

// Start of the function whose code loads the address of string `text` with a
// rip-relative LEA (how the engine passes assert/function-name strings).
// Survives patches better than byte patterns. Uses .pdata to find the start.
std::optional<uintptr_t> FindFunctionByString(const ModuleRange& m, const std::string& text, int which = 0);

// ---- script natives of the running exe, found by name ------------------------------------
// The exe registers every script native at start-up through small thunks that hold the FNV-1a
// id of its name; this reads them, so a native can be found on any build of the exe.
struct NativeRegEntry { uint64_t id; uintptr_t fn; uintptr_t obj; };   // obj = the registered native object (vtable pointer first)
const std::vector<NativeRegEntry>& NativeRegistry();       // scanned once, on first use
// For another build of the exe: the rva that the April 2025 exe had for a script native ->
// its address here (0 = not a unique registered native). Unless SetNativeReloc(true) was called
// it only logs what it would do and returns 0, so nothing new runs until the log has been checked.
uintptr_t RelocatedNative(uint32_t oldRva);
void SetNativeReloc(bool use);
bool NativeRelocOn();
// NativeObject::Invoke (the function the script VM calls every native through) of THIS exe: it is a virtual
// method of the class all registered natives are instances of, and its first 15 bytes are known. Logs what it
// sees; returns the address, or 0 when there is not exactly one match at a plausible place.
uintptr_t FindNativeInvoke();
// Logs, for each script native name, where this exe registers it (or that it does not). For finding natives by guess.
void LogNativesByName(const std::vector<std::string>& names);
// Address of the script native registered under this name in THIS exe (0 = none), whatever the build.
uintptr_t NativeByName(const std::string& name);
void RelocReport();                                        // log how many of the mod's fixed rvas resolve

// Safe reads that never crash the game on a bad pointer.
bool SafeRead(uintptr_t addr, void* out, size_t n);
template <class T> std::optional<T> Read(uintptr_t addr) { T v; if (!SafeRead(addr, &v, sizeof(T))) return std::nullopt; return v; }
bool SafeWrite(uintptr_t addr, const void* in, size_t n);

} // namespace coop
