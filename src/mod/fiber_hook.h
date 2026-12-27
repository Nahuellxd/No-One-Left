#include "core/flightwire.h"
#include "core/protocol.h"
#include "core/shotray.h"
#include <optional>
// Runs work inside the game's own job fibers.
// Engine code reads per-fiber context from TEB FiberData; on any other thread
// (our thread, the window thread) that is 0x1E00 and the engine faults.
// We replace GetPlayer(), which game jobs call every frame, with an exact
// re-implementation that first drains our queue when called on a fiber.
#pragma once
#include "core/throwimpact.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <utility>
#include "mod/hw_watch.h"
#include "core/combat.h"

namespace coop {

// getPlayer: start of GetPlayer(); playerHandle: the {ptr,id} global it reads.
bool RunsOnGameFiber();   // is the caller one of the game's own fibers
bool FiberHookInstall(uintptr_t getPlayer, uintptr_t playerHandle);
void FiberHookRemove();
bool SpawnInitHookInstall(uintptr_t target);
void SetDinaSpawnOverride(bool on);
// Heavy tasks run only from GameTaskGraphMgr::Update (game-logic phase).
bool PhaseHookInstall(uintptr_t taskUpdate);
// Script-owned commands (npc-move-to, script modes) run inside a real native call,
// so the engine sees a live state-script context. Hooks NativeObject::Invoke.
bool ScriptHookInstall(uintptr_t nativeInvoke, uintptr_t ssContextGetter);
void RunInScriptContext(std::function<void()> fn);
// While on, a state script speaks of the clone wherever it says "player" (core/reach.h RealOpen); off by itself after ms. Both are asked for
// anew, never kept: the game moves its things about in memory (log 474e9fbe: the clone was elsewhere three times in a second, and it crashed).
void ScriptFor(uintptr_t (*instance)(), uintptr_t (*clone)(), unsigned ms);
void ScriptForEnd();
void SetScriptAsker(uintptr_t fn);   // the game's own "which script is this": fn(context, -1)
// Leave: she is done with it, so that script hears our pad's stick moved away (core/reach.h PadAsk).
void ScriptForLeave();
// While called (each script tick): a hand of our own player tied to what the partner opens (at x, z) is hers. players: their table; pos: where a body
// keeps its place; alone: also the other job that bends arms leaves ours. Said: since the last time, a line each.
void HandTie(uintptr_t players, size_t pos, float x, float z, bool alone); std::vector<std::string> HandTieSaid(); void HandTieRemove();
struct ScriptCall { uintptr_t native; unsigned times; bool named; };   // named: our player was among its values
unsigned ScriptForCalls(std::vector<ScriptCall>* list = nullptr);      // how many since it was turned on
// Player bump sender (rva 0xB3C330): skip bumps against the process with this id
// (the reverse puppet), so she does not step out of the hidden player's way. 0 = off.
bool BumpHookInstall(uintptr_t target);
void SetNoBumpProcessId(uint32_t id);
uint64_t BumpsSkipped();
// Engine print functions (script error print rva 0x156B280, TTY print rva 0x1240C70) copied
// into the mod log. mode 0 off, 1 only lines containing filter, 2 everything.
bool PrintHookInstall(uintptr_t scriptPrint, uintptr_t ttyPrint);
void SetEngineLog(int mode, const std::string& filter);
// DialogManager::RequestDialog (rva 0x316C50): log requests, remap speaker names.
bool DialogHookInstall(uintptr_t target);
// Speaker remap on the path every RequestDialog overload ends in (sub_1403172A0).
// Barks/callouts: per-actor VoxController requests (sub_140331A80), remapped by owner.
bool VoxRequestHookInstall(uintptr_t target);
// M7, log-only: count checkpoint writes (sub_141200770) and restarts (sub_14105F4E0).
bool CheckpointHooksInstall(uintptr_t remember, uintptr_t restart);
// Npc demeanor setters (rva 0x1D4A120 forced, 0x1D51060 normal): the puppet NPC keeps the
// demeanor SetDemeanorOverride asks for (-1 = no override).
bool DemeanorHooksInstall(uintptr_t forced, uintptr_t normal);
void DemeanorHooksRemove();
void SetDemeanorOverride(uintptr_t npc, int demeanor);
int DemeanorGameAsked();   // last demeanor the game itself asked for on the puppet (-1 = none yet)
uint32_t DemeanorOverrides(uintptr_t* lastCaller);
// Process::SetUserId (rva 0x133EC60): while a fix id is set, a 0 id becomes it (second player).
bool UserIdHookInstall(uintptr_t setUserId);
void SetUserIdFix(uint64_t id);
// Player::Active::Update (rva 0xAD61E0): per-player call counts since the last read.
bool ActiveUpdateHookInstall(uintptr_t target);
// Trace script natives whose first argument is `sid` (0 stops); dump = {NativeObject*, calls}.
void NativeTraceStart(uint64_t sid);
std::vector<std::pair<uintptr_t, uint32_t>> NativeTraceDump();
std::string ActiveUpdateCounts();
// Player 1 without the Move part of her update until `until` (GetTickCount64; 0 = normal), only the part every state
// shares: what our own body runs while its backpack is open. False if the exe does not hold the code that was read.
bool MoveHoldInstall();
void MoveHold(unsigned long long until);
void MoveHoldTrace(int frames);                    // note her action queue in the next frames
void MoveHoldLog();                                // write down what was noted
// Clone drive: write this world stick into player 1 before each Active::Update (needs the hook).
void SetCloneWorldStick(bool on, float x, float z);
void SetCloneAimHeld(bool on);   // combat sync: player 1's joypad aim bytes before her update
bool FaceCtlHookInstall(uintptr_t target, uintptr_t flag, uintptr_t dir, uintptr_t storeFacing);
void SetFaceForceStored(bool on);   // true: her stored facing (sub_140C34C80) instead of the force globals
void SetCloneFaceDir(uintptr_t player, bool on, float x, float z);
void TakeFaceCtlCounts(uint32_t& clone, uint32_t& other);
std::string FaceCtlSeen();
void FaceCtlHookRemove();
void RequestFaceDiff(int n);
std::vector<HwWatchSlot> FaceWatchSlots(bool ctl, bool glob);   // facewatch targets (empty: hook or clone not seen)
std::string FacePtrs();                                         // faceptrs: per-player pointers to compare
// Raw pad -> slot copy (rva 0x158F710): slot 3 gets this stick (slot space) while on.
bool RawCopyHookInstall(uintptr_t target);
void SetCloneRawStick(bool on, float x, float y);
void SetCloneRawRightStick(float x, float y);
void SetCloneRawButtons(uint64_t held);
uint32_t CloneRawHits();
// CameraControlStrafe::UpdateCameraAssist (rva 0x8215E0) runs for player 0 only.
bool CamAssistHookInstall(uintptr_t target);
uint32_t CamAssistSkips();
uint32_t CamAssistFaults();
bool CamLocatorHookInstall(uintptr_t target);
bool BlendHookInstall();   // false = moves of two bodies are not safe on the clone
bool BlowCameraHooksInstall();   // no camera for the clone's blows; false = one of the two could not be hooked
void BlowCameraCounts(uint32_t& skipped, uint32_t& null);
void SetCloneCameraLocator(bool on, const float loc[8]);
void AimTrace(bool on);            // note who asks for our aim and camera, and for hers
void AimTraceLog(bool counts);     // write it down, and the code of one new caller
bool OneFrameSwitch(const char* native);
void LogCodeOnce(const char* name, uintptr_t inside, size_t most);
bool OwnCameraRotation(float (&q)[4], Vec3* at = nullptr);   // game fiber, needs the locator hook
uint32_t CloneCameraAnswers();   // access violations caught in the camera assist (removed clone)
bool CamPickHookInstall(uintptr_t target);
bool CloneAimHooksInstall(uintptr_t dirFn, uintptr_t rayFn);
void SetCloneAim(bool on, float dx, float dy, float dz, float ex, float ey, float ez);
uint32_t CloneAimHits();
bool PickupHookInstall(uintptr_t target);
struct PickedUp { char name[96]; };   // read when it is taken: a moment later the process may be gone
std::vector<PickedUp> TakePickedUp();
uint32_t PickedUpCount();
// Friendly fire (core/combat.h): SendAttack (rva 0x3921E0), PostAttack (0x392070) and
// Player::HandleAttackEvent (0xB7AF30) judge every attack by its two ends; curProc = the current
// process getter (0x133D360), the attacker when the AttackInfo names none.
bool AttackHooksInstall(uintptr_t sendAttack, uintptr_t postAttack, uintptr_t handleAttack, uintptr_t curProc);
void SetCombatRules(const CombatRules& r);
void SetAttackLogAll(bool on);   // also record attacks between non-players (research)
std::vector<AttackRecord> TakeAttackRecords(uint32_t* dropped);
void AttackCounts(uint32_t out[6]);   // totals by AttackVerdict since load
// An attack on something that is not a player, by our player (clone = false) or by the clone (true: only if it is an
// enemy may it go on). The handler calls `pass` for the game's own work and returns its result, or 0 to drop it.
using EnemyAttackFn = uint64_t (*)(uint64_t info, uint64_t target, const char* name, bool clone, bool posted, uint32_t kind, AttackPassFn pass);
// Fire on the clone: `burn` calls `pass` with the same arguments and puts her health back.
using CloneBurnFn = void (*)(uint64_t player, uint64_t event, uint64_t info, CloneBurnPassFn pass);
void SetAttackHandlers(EnemyAttackFn enemy, CloneBurnFn burn);
bool OwnPlayerBurning(unsigned long long now);   // fire hurt our player in the last 700 ms
void SetCloneBurning(bool on);
// Own throws (core/weaponsync.h): FastGrenadeController::Release (rva 0xB8D9A0) and the throw-object launch
// (0xD1E150) count throws per player index (0 or 1).
bool ThrowHooksInstall(uintptr_t release, uintptr_t launch);
enum class ThrowReport { Path, Candidate, Source, Step };
void ThrowRoutineReport(ThrowReport mode);
bool ThrowIdBegin(bool flight = false);
std::optional<FlightWire> ThrowFlightSample(uint64_t section,uint64_t now);
void ThrowIdDrain(bool end);
// Flight capture only: first measured contact of an object thrown by the clone (core/throwimpact.h), once each.
std::optional<ThrowImpact> TakeCloneImpact();
std::optional<ThrowImpact> TakeOwnImpact();
void SetThrowPlayers(uintptr_t own, uintptr_t clone);   // every tick: whose launch is whose (core/throwowner.h)
void ThrowProbe(bool on);      // `prueba`: write down each launch and the object thrown
bool ThrowProbing();
std::optional<ThrowLanding> OwnThrowLanding(unsigned maxAgeMs);   // our last launch, as the game computed it (core/throwland.h)
void SetPartnerLanding(const ThrowLanding& l);   // theirs: the clone's next launch goes there
// The line of each bullet (core/shotray.h): ours is noted as the game works it out, hers is replaced by the partner's.
bool FireRayHookInstall();
void SceneRelayArm(uintptr_t dina, uintptr_t clone, uintptr_t send);   // send: the game's own event sender; the animations the game gives dina are given to the clone too; 0, 0 stops it
int SceneRelayTake();                                  // how many since last asked, -1 after an error
void SetExactShots(bool on);
ShotRayLog& OwnShotRays();
ShotRayBook& PartnerShotRays();
struct CloneShotNote { uint8_t seq = 0; bool replaced = false; float fromOff = 0, degOff = 0; Vec3 from, dir; };
bool TakeCloneShotNote(CloneShotNote& out);   // one per bullet of hers, for the log
// Called after each update of player 0 (ours) and 1 (the clone), every frame.
void SetAfterUpdate(void (*fn)(uintptr_t player, int index));
void SetBeforeUpdate(void (*fn)(uintptr_t player, int index));   // player 1 only, right before her own update
void SetFrameTask(void (*fn)());         // once a frame, where the game's scripts do their work
void HideClonePrompts(uintptr_t clone, bool hide);   // game fiber, asked again within 300 ms
void ClonePromptsFree(unsigned ms);      // a blow is about to be started for her: her controller answers for itself
uintptr_t PromptSwitch(const char* native);
void PlaceWatchStart(uintptr_t place, uintptr_t second = 0, bool code = true);   // mod thread; code: also what the code that writes is
void PlaceWatchTick();                   // mod thread
bool OwnAimRay(float (&out)[6], unsigned maxAgeMs);   // the game's last aim ray for our own player: start, direction
// Logs the first bytes of a few named natives (read only), to settle how they are called.
void LogNativeCode(uintptr_t player);
// Who takes the clone away: armed before her spawn, followed until she is gone. All on the mod's own thread.
void DeathWatchArm(uintptr_t registry, uintptr_t removeWant, uintptr_t playerTable);
void DeathWatchFollow(uintptr_t node, bool present);
uint64_t MissingWishesSafe(uintptr_t registry, const uint64_t* sids, size_t n);   // core/wishhold.h; unreadable: none missing
bool RegionHookInstall(void (*after)());   // runs after the game's per-frame region check, on its thread
void FaultWatchStart();
void FaultWatchStop();
void FaultWatchLog();   // the mod's own thread
uint32_t PlayerThrows(int index);
void ThrowHookHits(uint32_t& release, uint32_t& launch);   // raw hook calls (any player), research
// Callback context only (not projectile ownership): release/launch x slot0/slot1/unresolved.
void ThrowContextHits(uint32_t (&out)[2][3]);
// Reload-proof trampoline memory: the same slot for the same hooked address in every instance.
uint8_t* TrampolineSlot(uintptr_t target);
size_t TrampolineSlotsUsed();
bool RestartEncounterHookInstall(uintptr_t target);
bool LevelListenerHooksInstall(uintptr_t add, uintptr_t remove);
bool EdgeLogoutHookInstall(uintptr_t target, uintptr_t ownerOf);
bool LoadRequestHookInstall(uintptr_t target, void (*onRequest)(unsigned mode));   // game load requests (sub_141B6F4D0)   // NearbyEdgeMgr::NotifyFeatureDbLogout guard
bool CommandGroupHooksInstall(uintptr_t push, uintptr_t pop);
// GetPlayer() returns this player on the calling thread until reset with 0.
void SetPlayerOverride(uintptr_t player);   // 0: back to this PC's own player
void SetOwnPlayerSource(uintptr_t (*fn)());  // who GetPlayer() is while our queued work runs
// Player 1's facing, written around her Player::Active::Update each frame (yaw in radians).
void SetCloneFacing(bool on, float yaw, uint32_t rotOffset);
uint32_t CommandGroupSkips();
std::string CommandGroupsOn();   // " group:ours/hers/left out" for each that is not even
std::string LevelListenerSkips();
uint32_t CamPickSkips();
uint32_t CheckpointWrites();
uint32_t CheckpointRestarts();
bool DialogFactsHookInstall(uintptr_t target, uintptr_t lockFn, uintptr_t unlockFn, uintptr_t speakerKeys, uintptr_t speakerFn);
void SetSpeakerMap(uint64_t from, uint64_t to);
void ClearSpeakerMap();
void SetDialogLog(bool on);
bool FiberHookActive();
// heavy = needs a deep stack (spawning, script natives); waits for a caller with room.
void RunOnGameFiber(std::function<void()> fn, bool heavy = false);
void FiberLogStats();

} // namespace coop
