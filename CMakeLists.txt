cmake_minimum_required(VERSION 3.20)
project(tlou2_coop LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Game-independent core: protocol, sessions, teleport rules, roster.
add_library(coop_core STATIC
    src/core/protocol.cpp
    src/core/session.cpp
    src/core/teleport.cpp
    src/core/roster.cpp
    src/core/config.cpp
    src/core/relay.cpp
    src/core/lossy_proxy.cpp
)
target_include_directories(coop_core PUBLIC src)
target_link_libraries(coop_core PUBLIC ws2_32)

# coop.dll: the co-op runtime, hot-reloaded by the loader.
add_library(coop_mod SHARED
    src/mod/dllmain.cpp
    src/mod/log.cpp
    src/mod/game_bridge.cpp
    src/mod/sigscan.cpp
    src/mod/overlay.cpp
    src/mod/main_thread.cpp
    src/mod/fiber_hook.cpp
    src/mod/anim_copy.cpp
    src/mod/glass.cpp
    src/mod/hw_watch.cpp
    src/mod/input_inject.cpp
)
set_target_properties(coop_mod PROPERTIES OUTPUT_NAME "coop")
target_link_options(coop_mod PRIVATE /MAP)
target_compile_definitions(coop_mod PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(coop_mod PRIVATE coop_core ole32 user32 gdi32 sapi urlmon wininet)

# version.dll: proxy the game loads from its folder; loads coop.dll.
add_library(coop_loader SHARED
    src/loader/loader.cpp
    src/loader/version_proxy.cpp
)
set_target_properties(coop_loader PROPERTIES OUTPUT_NAME "version")
target_compile_definitions(coop_loader PRIVATE UNICODE _UNICODE NOMINMAX)

# coop_inject.dll + coop_launcher.exe: the same loader, attached to a running game by a
# separate program instead of being loaded by the game.
add_library(coop_inject SHARED src/loader/loader.cpp)
target_compile_definitions(coop_inject PRIVATE UNICODE _UNICODE NOMINMAX)
# fp_launcher.exe (10-20): loads a third-party ASI (TLOU2FirstPerson.asi) into a running game from its own folder,
# so nothing goes into the game folder. Independent of the co-op mod.
add_executable(fp_launcher tools/fp_launcher/fp_launcher.cpp)
target_compile_definitions(fp_launcher PRIVATE UNICODE _UNICODE NOMINMAX)
# TLOU2Viewmodel.dll (10-20): research toward a real first-person weapon viewmodel. Separate from the co-op
# mod; loaded with fp_launcher --asi. Moves player 0's drawn mesh through her GPU skinning matrices.
add_library(tlou2_vm SHARED src/vm/vm_main.cpp src/mod/log.cpp)
set_target_properties(tlou2_vm PROPERTIES OUTPUT_NAME "TLOU2Viewmodel")
target_include_directories(tlou2_vm PRIVATE src)
target_compile_definitions(tlou2_vm PRIVATE UNICODE _UNICODE NOMINMAX)
add_executable(coop_launcher src/launcher/launcher.cpp)
target_compile_definitions(coop_launcher PRIVATE UNICODE _UNICODE NOMINMAX)

enable_testing()
add_executable(coop_tests tests/tests.cpp)
target_link_libraries(coop_tests PRIVATE coop_core)
add_test(NAME coop_tests COMMAND coop_tests)
# Protocol fuzz (2026-10-20): random, truncated and bit-flipped input through every message Read.
add_executable(coop_fuzz tests/fuzz.cpp)
target_link_libraries(coop_fuzz PRIVATE coop_core)
add_test(NAME fuzz COMMAND coop_fuzz 4000)
# Hot-reload code patching (2026-10-20): code swapped under running threads must never tear.
add_executable(coop_patch_race tests/patch_race.cpp)
target_include_directories(coop_patch_race PRIVATE src)
target_compile_definitions(coop_patch_race PRIVATE NOMINMAX)
add_test(NAME patch_race COMMAND coop_patch_race safe 100)
set_tests_properties(patch_race PROPERTIES TIMEOUT 120)

# Two-process LAN smoke test without the game: host + client on loopback.
add_executable(coop_relay tools/relay_main.cpp)
target_link_libraries(coop_relay PRIVATE coop_core)
add_executable(coop_lan_sim tools/lan_sim.cpp)
target_link_libraries(coop_lan_sim PRIVATE coop_core)

# Standalone checks: each file is one program, exit code 0 = pass. assert() must stay on in Release.
foreach(t seh_test bagmotion_test meleeswing_test throwimpact_test bag_phase_historia_fixture bag_phase_sample_test bag_unknown_edge baglan_test combat_relink_cadence_test
          combat_weapon_gate_test enemy_report_outbox_test enemyscene_test flightwire_test integrated_test
          quickthrow_test throwcompare_test throwcontact_test throwdiag_test throwemit_test throwid_test
          throwpanel_test throwpayload_test throwphysics_test throwref_test throwroutines_test throwsite_test
          glass_test reach_test throwstep_test throwtrack_test wishhold_test enemyplace_test glide_test shotray_test follow_test start_test meleepair_test solopartner_test solotour_test viewstuck_test movefollow_test storyswap_test scenehelp_test animlist_test animwire_test downed_test simlink_test bodypose_test)
    add_executable(coop_${t} tests/${t}.cpp)
    target_link_libraries(coop_${t} PRIVATE coop_core)
    target_compile_options(coop_${t} PRIVATE $<IF:$<BOOL:${MSVC}>,/UNDEBUG,-UNDEBUG>)
    add_test(NAME ${t} COMMAND coop_${t})
endforeach()

# Debug-register watch: a write and a call of one function with one argument, with their call stacks.
add_executable(coop_hwwatch_test tests/hwwatch_test.cpp src/mod/hw_watch.cpp)
target_include_directories(coop_hwwatch_test PRIVATE src)
target_compile_definitions(coop_hwwatch_test PRIVATE NOMINMAX)
add_test(NAME hwwatch_test COMMAND coop_hwwatch_test)
add_executable(coop_fiberlocal_test tests/fiberlocal_test.cpp)
target_include_directories(coop_fiberlocal_test PRIVATE src)
target_compile_definitions(coop_fiberlocal_test PRIVATE NOMINMAX)
add_test(NAME fiberlocal_test COMMAND coop_fiberlocal_test)
add_executable(coop_throwowner_test tests/throwowner_test.cpp src/core/protocol.cpp)
target_include_directories(coop_throwowner_test PRIVATE src)
target_compile_definitions(coop_throwowner_test PRIVATE NOMINMAX)
add_test(NAME throwowner_test COMMAND coop_throwowner_test)

# Catch missing runtime dependencies and accidental changes to the loader ABI.
add_executable(coop_module_load tests/module_load.cpp)
add_dependencies(coop_module_load coop_mod)
add_test(NAME module_load COMMAND coop_module_load "$<TARGET_FILE:coop_mod>")
