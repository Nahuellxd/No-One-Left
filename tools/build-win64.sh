#!/usr/bin/env bash
# Cross-build a DLL update and the test programs on Debian with clang-19,
# g++-mingw-w64-x86-64-posix and the matching MinGW headers.
set -euo pipefail
cd "$(dirname "$0")/.."
out=build/win64
mkdir -p "$out"
root=${MINGW_ROOT:-/usr}
gcc=x86_64-w64-mingw32-g++-posix
cpp=$(dirname "$("$gcc" -print-libgcc-file-name)")/include/c++
flags=(-std=c++20 -O2 -Isrc)
core=()
for unit in config protocol session roster teleport relay lossy_proxy; do
    "$gcc" "${flags[@]}" -c "src/core/$unit.cpp" -o "$out/$unit.o"
    core+=("$out/$unit.o")
done
for file in tests/tests.cpp tests/fuzz.cpp tests/patch_race.cpp tests/module_load.cpp tools/lan_sim.cpp; do
    "$gcc" "${flags[@]}" -static "$file" "${core[@]}" -lws2_32 -o "$out/coop_$(basename "$file" .cpp).exe"
done
mod=()
for unit in dllmain game_bridge log sigscan overlay main_thread fiber_hook anim_copy glass hw_watch input_inject; do
    clang++-19 --target=x86_64-w64-windows-gnu --sysroot="$root" \
        -isystem "$cpp" -isystem "$cpp/x86_64-w64-mingw32" -isystem "$root/x86_64-w64-mingw32/include" \
        -fms-extensions -DUNICODE -D_UNICODE -DNOMINMAX "${flags[@]}" \
        -c "src/mod/$unit.cpp" -o "$out/$unit.o"
    mod+=("$out/$unit.o")
done
"$gcc" -static -shared "${mod[@]}" "${core[@]}" -lws2_32 -lole32 -luser32 -lgdi32 \
    -lsapi -lurlmon -lwininet -luuid -loleaut32 -o "$out/coop.dll"
