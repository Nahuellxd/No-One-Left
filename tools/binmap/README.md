# binmap: move the mod's fixed rvas to another build of tlou-ii.exe

`make_map.py OLD.exe NEW.exe --used used_rvas.txt --out ../../src/mod/build_map_<NEW timestamp>.h`

OLD is the April 2025 exe (PE timestamp 67ED75F7), NEW is the patched one. `used_rvas.txt` lists the old rvas the mod
uses (every `BuildRva(0x...)` plus the natives called through helpers). It needs Python 3 and `objdump` (binutils;
on Windows: WSL or MSYS2). It reads both exes and writes a header with `old rva -> new rva`; `BuildRva()` in
`game_bridge.cpp` includes it. For a new patch, copy `build_map_687DF976.h`, adjust the `#include` and the timestamp
test in `BuildRva`, and run it again.

Checked on the 1.6 patch (687DF976) against 54 script natives found a second way (the exe's own registry): 53 agree,
the other one was a false positive of the registry method. Hook targets are still verified by their prologue bytes
when installed, so a wrong entry shows up as "prologue changed, not hooking" and not as a crash.
