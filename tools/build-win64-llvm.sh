#!/usr/bin/env bash
# Cross-build coop.dll, the launcher and the test programs with LLVM-MinGW (https://github.com/mstorsjo/llvm-mingw).
# usage: LLVM_MINGW=/path/to/llvm-mingw tools/build-win64-llvm.sh [out dir]
# Unlike build-win64.sh, __try also catches bad accesses made directly in its body (tools/seh_ir.py, tests/seh_test.cpp).
set -euo pipefail
cd "$(dirname "$0")/.."
out=${1:-build/win64-llvm}; mkdir -p "$out"
export out cxx="$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++"
export base="-std=c++20 -O2 -Isrc -DNOMINMAX -w" uni="-DUNICODE -D_UNICODE -fms-extensions"
seh() {   # a unit that uses __try: $1 source, $2 object
    local ir="$base $uni -Xclang -disable-llvm-passes -S -emit-llvm"
    $cxx $ir "$1" -o "$2.a.ll"
    $cxx $ir -Xclang -fasync-exceptions "$1" -o "$2.b.ll"
    python3 -I tools/seh_ir.py "$2.a.ll" "$2.b.ll" "$2.ll"
    $cxx -O2 -w -c -x ir "$2.ll" -o "$2"
    rm "$2.a.ll" "$2.b.ll" "$2.ll"
}
core() { $cxx $base -c "src/core/$1.cpp" -o "$out/core_$1.o"; }
mod() { seh "src/mod/$1.cpp" "$out/mod_$1.o"; }
prog() { local n; n=$(basename "$1" .cpp)
    if [ "$n" = seh_test ]; then seh "$1" "$out/$n.o"; $cxx -static "$out/$n.o" -o "$out/$n.exe"; rm "$out/$n.o"
    elif [ "$n" = ownpose_test ] || [ "$n" = glasshook_test ]; then seh "$1" "$out/$n.o"; $cxx -static "$out/$n.o" "$out"/core_*.o -lws2_32 -o "$out/$n.exe"; rm "$out/$n.o"
    elif [ "$n" = hwwatch_test ]; then $cxx $base -static "$1" "$out/mod_hw_watch.o" -o "$out/$n.exe"
    else $cxx $base -static "$1" "$out"/core_*.o -lws2_32 -o "$out/$n.exe"; fi; }
export -f seh core mod prog
rm -f "$out"/core_*.o "$out"/mod_*.o
run() { xargs -P"$(nproc)" -I{} bash -euo pipefail -c "$1 {}"; }
{ printf 'core %s\n' config protocol session roster teleport relay lossy_proxy
  printf 'mod %s\n' dllmain game_bridge log sigscan overlay main_thread fiber_hook anim_copy glass hw_watch input_inject; } | run ""
{ printf 'prog %s\n' tests/*.cpp tools/lan_sim.cpp; } | run "" 
$cxx -static -shared "$out"/mod_*.o "$out"/core_*.o -lws2_32 -lole32 -luser32 -lgdi32 -lsapi -lurlmon -lwininet -luuid -loleaut32 -o "$out/coop.dll"
$cxx $base $uni -static -shared src/loader/loader.cpp -o "$out/coop_inject.dll"
$cxx $base $uni -static -municode src/launcher/launcher.cpp -o "$out/coop_launcher.exe"
echo "built in $out"
